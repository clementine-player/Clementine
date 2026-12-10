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

#ifndef INTERNET_LISTENBRAINZ_LISTENBRAINZTRACK_H_
#define INTERNET_LISTENBRAINZ_LISTENBRAINZTRACK_H_

#include <QDateTime>
#include <QString>
#include <QtGlobal>

struct ListenBrainzTrack {
  enum Source {
    Player,
    NonPersonalisedBroadcast,
  };

  QString artist;
  QString album_artist;
  QString album;
  QString title;
  int track_number = 0;
  int disc_number = 0;
  qint64 duration_ms = 0;
  QDateTime timestamp;
  Source source = Player;

  bool is_valid() const { return !artist.isEmpty() && !title.isEmpty(); }
};

#endif  // INTERNET_LISTENBRAINZ_LISTENBRAINZTRACK_H_
