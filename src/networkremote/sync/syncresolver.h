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

#ifndef NETWORKREMOTE_SYNC_SYNCRESOLVER_H_
#define NETWORKREMOTE_SYNC_SYNCRESOLVER_H_

#include <functional>

#include "core/song.h"
#include "networkremote/sync/syncsourceid.h"
#include "smartplaylists/generator_fwd.h"

class LibraryBackend;

// Finds the songs a sync source holds now, in the source's order: what a
// remote's rule asks for, before limits and delivery.
class SyncResolver {
 public:
  enum class State {
    Ready,
    // The source no longer exists: the song, album, artist, playlist or
    // smart playlist is gone.
    Gone,
    // A kind of source this Clementine can't sync yet.
    Unsupported,
    // On an Internet service that isn't there now: not set up, or its
    // library not loaded yet. It may be later, so the source isn't gone.
    ServiceUnavailable,
  };

  struct Result {
    State state = State::Gone;
    SongList songs;
  };

  // Where playlists come from. NetworkRemote's reads an open playlist as it
  // is now, and a closed one as it was saved.
  struct Playlists {
    // Whether the playlist exists, and its songs if it does.
    std::function<bool(int id, SongList* songs)> songs;
  };

  // Where smart playlists come from.
  struct SmartPlaylists {
    // The smart playlist of |backend|'s with |uuid|, or null if there's
    // none.
    std::function<smart_playlists::GeneratorPtr(const QString& backend,
                                                const QString& uuid)>
        generator;
  };

  // Where the libraries of Internet services that keep one, such as Plex,
  // come from.
  struct Services {
    // The library of the service called |name|, or null if there's none.
    std::function<LibraryBackend*(const QString& name)> library;
  };

  SyncResolver(LibraryBackend* library, const Playlists& playlists,
               const SmartPlaylists& smart_playlists = SmartPlaylists(),
               const Services& services = Services());

  Result Resolve(const SyncSourceId& source, bool has_seed = false,
                 qint64 seed = 0) const;

 private:
  // A song, album or artist in |library|.
  static Result Library(LibraryBackend* library, const SyncSourceId& source);
  Result InternetNode(const SyncSourceId& source) const;

  LibraryBackend* library_;
  Playlists playlists_;
  SmartPlaylists smart_playlists_;
  Services services_;
};

#endif  // NETWORKREMOTE_SYNC_SYNCRESOLVER_H_
