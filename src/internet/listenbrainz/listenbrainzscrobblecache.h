/* This file is part of Clementine.
   Copyright 2026, Clementine contributors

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

#ifndef INTERNET_LISTENBRAINZ_LISTENBRAINZSCROBBLECACHE_H_
#define INTERNET_LISTENBRAINZ_LISTENBRAINZSCROBBLECACHE_H_

#include <QList>
#include <QString>

#include "listenbrainztrack.h"

// Persistent on-disk queue of listens waiting to be submitted to ListenBrainz
// via /1/submit-listens. Mirrors LastFmScrobbleCache.
class ListenBrainzScrobbleCache {
 public:
  explicit ListenBrainzScrobbleCache(const QString& username);

  void Add(const ListenBrainzTrack& track);
  QList<ListenBrainzTrack> tracks() const { return tracks_; }
  bool isEmpty() const { return tracks_.isEmpty(); }
  void RemoveFirst(int count);

 private:
  QString FilePath() const;
  void Load();
  void Save() const;

  QString username_;
  QList<ListenBrainzTrack> tracks_;
};

#endif  // INTERNET_LISTENBRAINZ_LISTENBRAINZSCROBBLECACHE_H_
