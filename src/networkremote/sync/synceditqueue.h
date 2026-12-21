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

#ifndef NETWORKREMOTE_SYNC_SYNCEDITQUEUE_H_
#define NETWORKREMOTE_SYNC_SYNCEDITQUEUE_H_

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

#include "remotecontrolmessages.pb.h"
#include "synceditqueue.pb.h"

class QThread;

// Changes to paired remotes' sync rules made in Clementine, waiting for each
// remote to take them, and the ones a remote answered without applying, to
// show. One file per remote, by its device id, beside the SyncStateStore's:
// a serialized SyncEditQueueFile.
// Not thread-safe: use it only from the thread that made it, which Debug
// builds check. The network remote uses it from its own thread.
class SyncEditQueue {
 public:
  // The most not-applied edits kept for each remote, newest last.
  static const int kMaxNotApplied;

  // Keeps the files in |dir|, which is made if it isn't there.
  explicit SyncEditQueue(const QString& dir);

  // Queues |edit| for |device_id|, giving it a new edit_id, which it
  // returns. Empty if it couldn't be saved.
  QString Add(const QString& device_id, cpb::remote::SyncEdit edit);

  // The edits waiting for |device_id|, in the order they were made.
  QList<cpb::remote::SyncEdit> Pending(const QString& device_id) const;

  // Takes the edits |results| answers off |device_id|'s queue, keeping the
  // ones that weren't applied for NotAppliedEdits(). Results for edits not
  // in the queue are ignored. Returns whether anything changed.
  bool TakeResults(const QString& device_id,
                   const cpb::remote::RequestReportSyncEditsResult& results);

  // Takes |edit_id| off |device_id|'s queue without sending it, as Undo
  // does. Returns whether it was there.
  bool Cancel(const QString& device_id, const QString& edit_id);

  QList<cpb::remote::NotAppliedSyncEdit> NotAppliedEdits(
      const QString& device_id) const;
  void ClearNotApplied(const QString& device_id);

  // Forgets |device_id|'s edits.
  void Remove(const QString& device_id);
  // Forgets the edits of every remote but |device_ids|.
  void RemoveAllExcept(const QStringList& device_ids);

 private:
  // The file for |device_id|, or empty if it isn't a device id.
  QString PathFor(const QString& device_id) const;
  // |device_id|'s edits, read from its file the first time.
  const cpb::remote::SyncEditQueueFile& Load(const QString& device_id) const;
  bool Save(const QString& device_id,
            const cpb::remote::SyncEditQueueFile& edits);

  // Asserts that the caller is on |thread_|.
  void CheckThread() const;

  const QString dir_;
  QThread* const thread_;

  // Read so far, by device id.
  mutable QHash<QString, cpb::remote::SyncEditQueueFile> edits_;
};

#endif  // NETWORKREMOTE_SYNC_SYNCEDITQUEUE_H_
