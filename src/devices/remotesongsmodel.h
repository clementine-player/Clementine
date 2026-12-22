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

#ifndef DEVICES_REMOTESONGSMODEL_H_
#define DEVICES_REMOTESONGSMODEL_H_

#include <QHash>
#include <QIcon>
#include <QPixmap>
#include <QSet>
#include <QStandardItemModel>
#include <QStringList>
#include <QThreadPool>

#include "core/song.h"
#include "covers/albumcoverloaderoptions.h"
#include "networkremote/sync/remotesyncedmusic.h"

class Application;
class LibraryBackend;
class QImage;

// The songs a paired remote keeps, as it last reported them, by artist and
// album as the library shows them. DeviceView puts one under each remote in the
// Devices tab. With --media-sync.
//
// A remote names its library songs only by their ids, so they're looked up in
// the library. The ones that have gone from it are counted in a row at the end.
// Sort it by LibraryModel::Role_SortText.
class RemoteSongsModel : public QStandardItemModel {
  Q_OBJECT

 public:
  // Tests pass null for both, and don't look up songs or load covers.
  RemoteSongsModel(LibraryBackend* backend, Application* app,
                   QObject* parent = nullptr);
  ~RemoteSongsModel() override;

  // One of the remote's sync rules.
  struct Rule {
    QString id;
    QString title;
  };

  // Why the remote keeps some songs.
  struct Reasons {
    // In the remote's order.
    QList<Rule> rules;
    // Whether the user downloaded any of them on the remote itself.
    bool downloaded_there = false;
  };

  Reasons ReasonsFor(const QModelIndexList& indexes) const;

  // The songs in |indexes|, and in the artists and albums among them, each
  // once.
  SongList Songs(const QModelIndexList& indexes) const;

  // Takes what the remote keeps now, and looks up its library songs to show.
  void SetMusic(const RemoteSyncedMusic& music);

  // Shows what SetMusic() was last given, with |library_songs| as the library
  // has them. Rows that stay the same are kept, so they stay expanded.
  void Show(const SongList& library_songs);

  // QAbstractItemModel
  QVariant data(const QModelIndex& index,
                int role = Qt::DisplayRole) const override;
  QStringList mimeTypes() const override;
  QMimeData* mimeData(const QModelIndexList& indexes) const override;

 private slots:
  void LibrarySongsChanged(const SongList& songs);
  void LookUpSongs();
  void SongsLookedUp(const SongList& songs);
  void CoverLoaded(quint64 id, const QImage& image);

 private:
  void AddSongs(const QHash<QString, Song>& songs);
  // Removes the song's row, and its album and artist if they're left empty.
  void RemoveSong(const QString& item_key);
  void ShowMissing(int count);
  void LoadCover(const QModelIndex& album);
  // The item keys of the songs in and under |indexes|, in the order they're
  // shown.
  QStringList ItemKeys(const QModelIndexList& indexes) const;

  LibraryBackend* backend_;
  Application* app_;

  cpb::remote::RequestReportSyncState state_;
  // The library songs in |state_|.
  QSet<int> library_ids_;

  // By item key.
  QHash<QString, Song> songs_;
  QHash<QString, QStandardItem*> song_items_;
  // By artist, and by artist and album.
  QHash<QString, QStandardItem*> artist_items_;
  QHash<QPair<QString, QString>, QStandardItem*> album_items_;
  QStandardItem* missing_item_ = nullptr;

  QIcon artist_icon_;
  QIcon album_icon_;
  AlbumCoverLoaderOptions cover_options_;
  // The albums whose covers are loading, by the loader's id.
  QHash<quint64, QPersistentModelIndex> loading_covers_;

  QThreadPool thread_pool_;
  bool looking_up_ = false;
  // Whether something changed while looking up songs.
  bool look_up_again_ = false;
};

#endif  // DEVICES_REMOTESONGSMODEL_H_
