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

#include "librarysyncsource.h"

#include <QModelIndex>
#include <QSet>

#include "libraryitem.h"
#include "librarymodel.h"
#include "networkremote/sync/syncsourceid.h"

namespace {

cpb::remote::SyncSource Source(const SyncSourceId& id, const QString& title,
                               cpb::remote::SyncSourceKind kind) {
  cpb::remote::SyncSource source;
  source.set_source_id(id.ToString().toStdString());
  source.set_title(title.toStdString());
  source.set_kind(kind);
  return source;
}

// Each album in |songs|, told apart by album artist as well as name.
QList<cpb::remote::SyncSource> Albums(const SongList& songs) {
  QList<cpb::remote::SyncSource> ret;
  QSet<QString> seen;
  for (const Song& song : songs) {
    if (song.album().isEmpty()) continue;
    const SyncSourceId id =
        SyncSourceId::ForAlbum(song.effective_albumartist(), song.album());
    if (!id.is_valid() || seen.contains(id.ToString())) continue;
    seen << id.ToString();
    ret << Source(id, song.album(), cpb::remote::SYNC_SOURCE_KIND_ALBUM);
  }
  return ret;
}

}  // namespace

QList<cpb::remote::SyncSource> LibrarySyncSources(const LibraryModel& model,
                                                  const QModelIndex& index) {
  if (!index.isValid()) return {};

  switch (model.data(index, LibraryModel::Role_Type).toInt()) {
    case LibraryItem::Type_Song: {
      const SongList songs = model.GetChildSongs(index);
      if (songs.size() != 1) return {};
      return SongSyncSources(songs);
    }

    case LibraryItem::Type_SmartPlaylist: {
      const QString uuid =
          model.data(index, LibraryModel::Role_SmartPlaylistUuid).toString();
      if (uuid.isEmpty()) return {};
      return {Source(SyncSourceId::ForSmartPlaylist(
                         SyncSourceId::kLibrarySmartPlaylists, uuid),
                     model.data(index, Qt::DisplayRole).toString(),
                     cpb::remote::SYNC_SOURCE_KIND_SMART_PLAYLIST)};
    }

    case LibraryItem::Type_Container:
      break;

    default:
      return {};
  }

  if (model.data(index, LibraryModel::Role_IsCompilationArtist).toBool()) {
    return {};
  }

  switch (model.data(index, LibraryModel::Role_ContainerType).toInt()) {
    case LibraryModel::GroupBy_Album:
    case LibraryModel::GroupBy_YearAlbum:
    case LibraryModel::GroupBy_OriginalYearAlbum:
    // An artist source is the songs' own artist, which can differ from the
    // album artist, so an album artist is synced as its albums.
    case LibraryModel::GroupBy_AlbumArtist:
      return Albums(model.GetChildSongs(index));

    case LibraryModel::GroupBy_Artist: {
      const QString artist =
          model.data(index, LibraryModel::Role_Key).toString();
      if (artist.isEmpty()) return {};
      return {Source(SyncSourceId::ForArtist(artist), artist,
                     cpb::remote::SYNC_SOURCE_KIND_ARTIST)};
    }

    default:
      return {};
  }
}

QList<cpb::remote::SyncSource> ServiceSyncSources(const LibraryModel& model,
                                                  const QModelIndex& index,
                                                  const QString& service) {
  if (!index.isValid() || service.isEmpty()) return {};

  switch (model.data(index, LibraryModel::Role_Type).toInt()) {
    case LibraryItem::Type_Song: {
      // By URL: ids in the service's table change when it's loaded afresh.
      const SongList songs = model.GetChildSongs(index);
      if (songs.size() != 1 || songs[0].url().isEmpty() ||
          songs[0].is_unavailable() || songs[0].has_cue()) {
        return {};
      }
      return {Source(SyncSourceId::ForInternetNode(
                         service, songs[0].url().toString(QUrl::FullyEncoded)),
                     songs[0].PrettyTitle(),
                     cpb::remote::SYNC_SOURCE_KIND_SONG)};
    }
    case LibraryItem::Type_Container:
      break;
    default:
      return {};
  }

  // An album or artist, as the library's, in the service's library.
  QList<cpb::remote::SyncSource> ret;
  for (cpb::remote::SyncSource source : LibrarySyncSources(model, index)) {
    source.set_source_id(
        SyncSourceId::ForInternetNode(
            service, QString::fromStdString(source.source_id()))
            .ToString()
            .toStdString());
    ret << source;
  }
  return ret;
}

QList<cpb::remote::SyncSource> SongSyncSources(const SongList& songs) {
  QList<cpb::remote::SyncSource> ret;
  for (const Song& song : songs) {
    if (!song.is_library_song() || !song.url().isLocalFile() ||
        song.is_unavailable() || song.has_cue()) {
      continue;
    }
    ret << Source(SyncSourceId::ForSong(song.id()), song.PrettyTitle(),
                  cpb::remote::SYNC_SOURCE_KIND_SONG);
  }
  return ret;
}
