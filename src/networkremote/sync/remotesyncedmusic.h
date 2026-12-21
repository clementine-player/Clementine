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

#ifndef NETWORKREMOTE_SYNC_REMOTESYNCEDMUSIC_H_
#define NETWORKREMOTE_SYNC_REMOTESYNCEDMUSIC_H_

#include <QDateTime>
#include <QList>
#include <QString>

#include "remotecontrolmessages.pb.h"
#include "synceditqueue.pb.h"

// What a paired remote keeps, as it last reported, with the changes to it
// waiting in Clementine and the ones it didn't apply: what the Devices tab's
// Synced music dialog shows. With --media-sync.
struct RemoteSyncedMusic {
  QString device_id;
  // Whether it has reported what it keeps. If not, |state| is empty.
  bool reported = false;
  cpb::remote::RequestReportSyncState state;
  QDateTime reported_at;
  // Waiting to be sent, in the order they were made.
  QList<cpb::remote::SyncEdit> pending;
  // Answered without being applied, newest last.
  QList<cpb::remote::NotAppliedSyncEdit> not_applied;
};

#endif  // NETWORKREMOTE_SYNC_REMOTESYNCEDMUSIC_H_
