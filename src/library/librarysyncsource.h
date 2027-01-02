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

#ifndef LIBRARY_LIBRARYSYNCSOURCE_H_
#define LIBRARY_LIBRARYSYNCSOURCE_H_

#include <QList>

#include "core/song.h"
#include "remotecontrolmessages.pb.h"

class LibraryModel;
class QModelIndex;

// What a paired remote keeps for the library item at |index|, so that it can
// be synced to one from the library's menu. The same as keeping it on the
// remote: a song, artist or smart playlist as itself, and an album artist or
// album as each album it holds, by album artist. Empty for anything else,
// such as a genre, a year or the Various artists node.
QList<cpb::remote::SyncSource> LibrarySyncSources(const LibraryModel& model,
                                                  const QModelIndex& index);

// As LibrarySyncSources, for an item in the library that the Internet service
// called |service| keeps of its songs, such as Plex's: a song, or an album or
// artist as in the library. Empty for smart playlists, and anything the
// library's would be empty for.
QList<cpb::remote::SyncSource> ServiceSyncSources(const LibraryModel& model,
                                                  const QModelIndex& index,
                                                  const QString& service);

// What a paired remote keeps for each of |songs|, which are from the library,
// so that they can be synced to one from other menus. Leaves out songs whose
// file is missing, tracks of a CUE sheet, which have no file of their own, and
// songs of services, which are synced from the Internet tab.
QList<cpb::remote::SyncSource> SongSyncSources(const SongList& songs);

#endif  // LIBRARY_LIBRARYSYNCSOURCE_H_
