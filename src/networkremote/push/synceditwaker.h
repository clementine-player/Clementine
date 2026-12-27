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

#ifndef NETWORKREMOTE_PUSH_SYNCEDITWAKER_H_
#define NETWORKREMOTE_PUSH_SYNCEDITWAKER_H_

#include <QSet>
#include <QString>
#include <QStringList>

class PushSender;
class SyncEditQueue;

// Decides when NetworkRemote pushes to a paired remote: while changes to its
// rules wait for it, it isn't connected, and there's a server for it to
// connect to. NetworkRemote says what happens, and this tells the PushSender.
class SyncEditWaker {
 public:
  // Both must outlive this.
  SyncEditWaker(const SyncEditQueue* edits, PushSender* sender);

  // Changes may have been waiting for |paired| since before Clementine last
  // quit.
  void ServerStarted(const QStringList& paired);
  void ServerStopped();
  // The remotes that are connected now. One that's gone without answering the
  // changes it was sent, such as when it went out of range, is woken again.
  void SetConnected(const QSet<QString>& device_ids);

  // A change was made for |device_id|, and is in the queue.
  void EditQueued(const QString& device_id);
  // One was taken back, and has left it.
  void EditCancelled(const QString& device_id);
  // |device_id| answered some, and they've left it.
  void EditsAnswered(const QString& device_id);
  // |device_id| isn't paired any more.
  void Forgotten(const QString& device_id);

 private:
  bool IsWaiting(const QString& device_id) const;
  void Wake(const QString& device_id);

  const SyncEditQueue* edits_;
  PushSender* sender_;
  bool running_ = false;
  QSet<QString> connected_;
};

#endif  // NETWORKREMOTE_PUSH_SYNCEDITWAKER_H_
