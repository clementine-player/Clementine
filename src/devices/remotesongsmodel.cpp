/* This file is part of Clementine.
   Copyright 2026, John Maguire <john.maguire@gmail.com>

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "remotesongsmodel.h"

#include <QFont>
#include <QImage>
#include <QPalette>
#include <QSignalBlocker>
#include <QtConcurrentRun>
#include <algorithm>

#include "core/application.h"
#include "core/closure.h"
#include "core/timeconstants.h"
#include "core/utilities.h"
#include "covers/albumcoverloader.h"
#include "devicemanager.h"
#include "library/librarybackend.h"
#include "library/librarymodel.h"
#include "networkremote/sync/syncsong.h"
#include "playlist/playlistmanager.h"
#include "playlist/songmimedata.h"
#include "ui/iconloader.h"

namespace {

// Follow the Devices tab's own roles, which its delegate tells devices by.
enum Role {
  Role_ItemKey = DeviceManager::LastRole + 1,
  // The artist's key, on its row and its albums'.
  Role_ArtistKey,
  Role_AlbumKey,
  // Set once an album's cover has been asked for.
  Role_CoverRequested,
};

const Qt::ItemFlags kFlags =
    Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;

// Sorts after any artist.
const QChar kLast(0xffff);

// A song that isn't in the library, as the remote describes it.
Song SongFromItem(const cpb::remote::SyncItemState& item) {
  const cpb::remote::SongMetadata& metadata = item.song();
  Song song;
  song.Init(QString::fromStdString(metadata.title()),
            QString::fromStdString(metadata.artist()),
            QString::fromStdString(metadata.album()),
            qint64(metadata.length()) * kNsecPerSec);
  song.set_albumartist(QString::fromStdString(metadata.albumartist()));
  song.set_track(metadata.has_track() ? metadata.track() : -1);
  song.set_disc(metadata.has_disc() ? metadata.disc() : -1);
  song.set_genre(QString::fromStdString(metadata.genre()));
  if (metadata.has_type()) {
    song.set_filetype(static_cast<Song::FileType>(metadata.type()));
  }
  song.set_art_automatic(QString::fromStdString(metadata.art_automatic()));
  song.set_art_manual(QString::fromStdString(metadata.art_manual()));
  song.set_url(
      SyncSong::UrlFromItemKey(QString::fromStdString(item.item_key())));
  return song;
}

QString ArtistKey(const Song& song) {
  // As the library groups them.
  return song.is_compilation() ? LibraryModel::tr("Various artists")
                               : song.effective_albumartist();
}

QString SongTitle(const Song& song) {
  const QString title = song.TitleWithCompilationArtist();
  return title.isEmpty() ? song.PrettyTitle() : title;
}

// Whether |a| and |b| have the same row.
bool SameRow(const Song& a, const Song& b) {
  return ArtistKey(a) == ArtistKey(b) && a.album() == b.album() &&
         SongTitle(a) == SongTitle(b) && a.art_manual() == b.art_manual() &&
         a.art_automatic() == b.art_automatic() &&
         LibraryModel::SortTextForSong(a) == LibraryModel::SortTextForSong(b);
}

QStandardItem* NewItem(const QString& text, const QString& sort_text) {
  QStandardItem* item = new QStandardItem(text);
  item->setFlags(kFlags);
  item->setToolTip(Utilities::AsPlainText(text));
  item->setData(sort_text, LibraryModel::Role_SortText);
  return item;
}

}  // namespace

RemoteSongsModel::RemoteSongsModel(LibraryBackend* backend, Application* app,
                                   QObject* parent)
    : QStandardItemModel(parent),
      backend_(backend),
      app_(app),
      artist_icon_(IconLoader::Load("x-clementine-artist", IconLoader::Base)),
      album_icon_(IconLoader::Load("x-clementine-album", IconLoader::Base)) {
  thread_pool_.setMaxThreadCount(1);
  thread_pool_.setObjectName("Remote songs");

  cover_options_.desired_height_ = LibraryModel::kPrettyCoverSize;
  cover_options_.pad_output_image_ = true;
  cover_options_.scale_output_image_ = true;

  if (backend_) {
    connect(backend_, &LibraryBackend::SongsDiscovered, this,
            &RemoteSongsModel::LibrarySongsChanged);
    connect(backend_, &LibraryBackend::SongsDeleted, this,
            &RemoteSongsModel::LibrarySongsChanged);
    connect(backend_, &LibraryBackend::DatabaseReset, this,
            &RemoteSongsModel::LookUpSongs);
  }
  if (app_) {
    connect(app_->album_cover_loader(),
            qOverload<quint64, const QImage&>(&AlbumCoverLoader::ImageLoaded),
            this, &RemoteSongsModel::CoverLoaded);
  }
}

RemoteSongsModel::~RemoteSongsModel() { thread_pool_.waitForDone(); }

void RemoteSongsModel::SetMusic(const RemoteSyncedMusic& music) {
  state_ = music.state;
  library_ids_.clear();
  for (const cpb::remote::SyncItemState& item : state_.items()) {
    const int id =
        SyncSong::LibraryIdFromItemKey(QString::fromStdString(item.item_key()));
    if (id != -1) library_ids_ << id;
  }
  LookUpSongs();
}

void RemoteSongsModel::LibrarySongsChanged(const SongList& songs) {
  const bool ours = std::any_of(
      songs.begin(), songs.end(),
      [this](const Song& song) { return library_ids_.contains(song.id()); });
  if (ours) LookUpSongs();
}

void RemoteSongsModel::LookUpSongs() {
  if (!backend_) return;
  if (looking_up_) {
    look_up_again_ = true;
    return;
  }
  looking_up_ = true;
  // The database can be busy for a while, such as during a library scan.
  QFuture<SongList> future = QtConcurrent::run(
      &thread_pool_, [backend = backend_, ids = library_ids_.values()]() {
        return ids.isEmpty() ? SongList() : backend->GetSongsById(ids);
      });
  NewClosure(future, this, &RemoteSongsModel::SongsLookedUp);
}

void RemoteSongsModel::SongsLookedUp(const SongList& songs) {
  looking_up_ = false;
  if (look_up_again_) {
    look_up_again_ = false;
    LookUpSongs();
    return;
  }
  Show(songs);
}

void RemoteSongsModel::Show(const SongList& library_songs) {
  QHash<int, Song> by_id;
  for (const Song& song : library_songs) by_id.insert(song.id(), song);

  QHash<QString, Song> songs;
  int missing = 0;
  for (const cpb::remote::SyncItemState& item : state_.items()) {
    const QString item_key = QString::fromStdString(item.item_key());
    const int id = SyncSong::LibraryIdFromItemKey(item_key);
    if (id == -1) {
      songs.insert(item_key, SongFromItem(item));
    } else if (by_id.contains(id)) {
      songs.insert(item_key, by_id.value(id));
    } else {
      ++missing;
    }
  }

  for (const QString& item_key : song_items_.keys()) {
    const auto it = songs.constFind(item_key);
    if (it == songs.constEnd() || !SameRow(*it, songs_.value(item_key))) {
      RemoveSong(item_key);
    }
  }
  songs_ = songs;
  AddSongs(songs);
  ShowMissing(missing);
}

void RemoteSongsModel::AddSongs(const QHash<QString, Song>& songs) {
  // New artists and albums are filled before they're added to the model, so
  // that views hear of each once.
  QList<QStandardItem*> new_artists;
  QList<QPair<QStandardItem*, QStandardItem*>> new_albums;

  for (auto it = songs.constBegin(); it != songs.constEnd(); ++it) {
    if (song_items_.contains(it.key())) continue;
    const Song& song = it.value();

    const QString artist_key = ArtistKey(song);
    QStandardItem* artist = artist_items_.value(artist_key);
    if (!artist) {
      artist = NewItem(LibraryModel::TextOrUnknown(artist_key),
                       // As in the library, various artists come first.
                       song.is_compilation()
                           ? " various"
                           : LibraryModel::SortTextForArtist(artist_key));
      artist->setIcon(artist_icon_);
      artist->setData(artist_key, Role_ArtistKey);
      artist_items_.insert(artist_key, artist);
      new_artists << artist;
    }

    const QPair<QString, QString> album_key(artist_key, song.album());
    QStandardItem* album = album_items_.value(album_key);
    if (!album) {
      album = NewItem(LibraryModel::TextOrUnknown(song.album()),
                      LibraryModel::SortTextForArtist(song.album()));
      album->setIcon(album_icon_);
      album->setData(artist_key, Role_ArtistKey);
      album->setData(song.album(), Role_AlbumKey);
      album_items_.insert(album_key, album);
      new_albums << qMakePair(artist, album);
    }

    QStandardItem* item =
        NewItem(SongTitle(song), LibraryModel::SortTextForSong(song));
    item->setData(it.key(), Role_ItemKey);
    song_items_.insert(it.key(), item);
    album->appendRow(item);
  }

  for (const auto& [artist, album] : new_albums) artist->appendRow(album);
  for (QStandardItem* artist : new_artists) appendRow(artist);
}

void RemoteSongsModel::RemoveSong(const QString& item_key) {
  QStandardItem* item = song_items_.take(item_key);
  QStandardItem* album = item->parent();
  QStandardItem* artist = album->parent();
  album->removeRow(item->row());
  if (album->rowCount() > 0) return;

  const QString artist_key = artist->data(Role_ArtistKey).toString();
  album_items_.remove(
      qMakePair(artist_key, album->data(Role_AlbumKey).toString()));
  artist->removeRow(album->row());
  if (artist->rowCount() > 0) return;

  artist_items_.remove(artist_key);
  removeRow(artist->row());
}

void RemoteSongsModel::ShowMissing(int count) {
  if (count == 0) {
    if (missing_item_) removeRow(missing_item_->row());
    missing_item_ = nullptr;
    return;
  }

  const QString text =
      count == 1
          // TRANSLATORS: In the Devices tab, after the songs a paired phone
          // keeps, for one that Clementine can't name.
          ? tr("1 song no longer in your library")
          // TRANSLATORS: In the Devices tab, after the songs a paired phone
          // keeps, for the ones that Clementine can't name. %Ln is how many.
          : tr("%Ln songs no longer in your library", "", count);
  if (missing_item_) {
    missing_item_->setText(text);
    return;
  }
  missing_item_ = NewItem(text, kLast);
  // There's nothing to play.
  missing_item_->setFlags(Qt::ItemIsEnabled);
  QFont font;
  font.setItalic(true);
  missing_item_->setFont(font);
  missing_item_->setForeground(
      QPalette().color(QPalette::Disabled, QPalette::Text));
  appendRow(missing_item_);
}

QVariant RemoteSongsModel::data(const QModelIndex& index, int role) const {
  // Covers load as albums are first drawn.
  if (role == Qt::DecorationRole && app_ &&
      QStandardItemModel::data(index, Role_AlbumKey).isValid() &&
      !QStandardItemModel::data(index, Role_CoverRequested).toBool() &&
      app_->library_model()->use_pretty_covers()) {
    const_cast<RemoteSongsModel*>(this)->LoadCover(index);
  }
  return QStandardItemModel::data(index, role);
}

void RemoteSongsModel::LoadCover(const QModelIndex& album) {
  const SongList songs = Songs({album});
  if (songs.isEmpty()) return;
  {
    // Nothing shows this role, and a view is drawing.
    const QSignalBlocker blocker(this);
    setData(album, true, Role_CoverRequested);
  }
  loading_covers_.insert(
      app_->album_cover_loader()->LoadImageAsync(cover_options_, songs.first()),
      album);
}

void RemoteSongsModel::CoverLoaded(quint64 id, const QImage& image) {
  // The loader is shared, so most ids are for others.
  const QPersistentModelIndex album = loading_covers_.take(id);
  if (!album.isValid() || image.isNull()) return;
  setData(album, QPixmap::fromImage(image), Qt::DecorationRole);
}

QStringList RemoteSongsModel::ItemKeys(const QModelIndexList& indexes) const {
  QStringList ret;
  QSet<QString> seen;
  for (const QModelIndex& index : indexes) {
    const QString item_key = index.data(Role_ItemKey).toString();
    if (!item_key.isEmpty()) {
      if (!seen.contains(item_key)) ret << item_key;
      seen << item_key;
      continue;
    }

    QModelIndexList children;
    for (int i = 0; i < rowCount(index); ++i) {
      children << this->index(i, 0, index);
    }
    std::sort(children.begin(), children.end(),
              [](const QModelIndex& a, const QModelIndex& b) {
                return a.data(LibraryModel::Role_SortText).toString() <
                       b.data(LibraryModel::Role_SortText).toString();
              });
    for (const QString& child : ItemKeys(children)) {
      if (!seen.contains(child)) ret << child;
      seen << child;
    }
  }
  return ret;
}

SongList RemoteSongsModel::Songs(const QModelIndexList& indexes) const {
  SongList ret;
  for (const QString& item_key : ItemKeys(indexes)) {
    ret << songs_.value(item_key);
  }
  return ret;
}

RemoteSongsModel::Reasons RemoteSongsModel::ReasonsFor(
    const QModelIndexList& indexes) const {
  const QStringList list = ItemKeys(indexes);
  const QSet<QString> item_keys(list.begin(), list.end());

  Reasons ret;
  for (const cpb::remote::SyncRuleState& rule : state_.rules()) {
    const bool keeps_any = std::any_of(
        rule.item_keys().begin(), rule.item_keys().end(),
        [&item_keys](const std::string& item_key) {
          return item_keys.contains(QString::fromStdString(item_key));
        });
    if (keeps_any) {
      ret.rules << Rule{QString::fromStdString(rule.rule_id()),
                        QString::fromStdString(rule.title())};
    }
  }
  ret.downloaded_there = std::any_of(
      state_.items().begin(), state_.items().end(),
      [&item_keys](const cpb::remote::SyncItemState& item) {
        return item.hold() == cpb::remote::SYNC_ITEM_HOLD_PINNED &&
               item_keys.contains(QString::fromStdString(item.item_key()));
      });
  return ret;
}

QStringList RemoteSongsModel::mimeTypes() const {
  return QStringList() << "text/uri-list";
}

QMimeData* RemoteSongsModel::mimeData(const QModelIndexList& indexes) const {
  const SongList songs = Songs(indexes);
  if (songs.isEmpty()) return nullptr;

  SongMimeData* data = new SongMimeData;
  data->songs = songs;
  // With a backend, playlists take them all to be the library's.
  if (std::all_of(songs.begin(), songs.end(),
                  [](const Song& song) { return song.is_library_song(); })) {
    data->backend = backend_;
  }
  QList<QUrl> urls;
  for (const Song& song : songs) urls << song.url();
  data->setUrls(urls);
  data->name_for_new_playlist_ = PlaylistManager::GetNameForNewPlaylist(songs);
  return data;
}
