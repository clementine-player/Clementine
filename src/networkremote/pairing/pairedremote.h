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

#ifndef NETWORKREMOTE_PAIRING_PAIREDREMOTE_H_
#define NETWORKREMOTE_PAIRING_PAIREDREMOTE_H_

#include <QDateTime>
#include <QList>
#include <QString>

// A paired remote as the rest of Clementine sees it, such as the Devices tab:
// who it is and whether it's connected, without its keys.
struct PairedRemote {
  QString device_id;
  // As the client gave it when it paired.
  QString name;
  // A cpb::remote::ClientPlatform.
  int platform = 0;
  // Whether it has a connection open now, made with its own key.
  bool connected = false;

  // From the last report of what it keeps, with --media-sync: how many songs,
  // the space they take and the space free beside them. songs is -1 if it
  // hasn't reported, and free_bytes if it didn't say.
  int songs = -1;
  qint64 used_bytes = 0;
  qint64 free_bytes = -1;
  QDateTime reported_at;
  // Whether it said it takes changes to its rules made here.
  bool takes_sync_edits = false;
  // Changes to its rules made here that it hasn't taken yet.
  int waiting_edits = 0;

  bool operator==(const PairedRemote& other) const {
    return device_id == other.device_id && name == other.name &&
           platform == other.platform && connected == other.connected &&
           songs == other.songs && used_bytes == other.used_bytes &&
           free_bytes == other.free_bytes && reported_at == other.reported_at &&
           takes_sync_edits == other.takes_sync_edits &&
           waiting_edits == other.waiting_edits;
  }
  bool operator!=(const PairedRemote& other) const { return !(*this == other); }
};

using PairedRemoteList = QList<PairedRemote>;

#endif  // NETWORKREMOTE_PAIRING_PAIREDREMOTE_H_
