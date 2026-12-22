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

#ifndef NETWORKREMOTE_SYNC_SYNCSTATESTORE_H_
#define NETWORKREMOTE_SYNC_SYNCSTATESTORE_H_

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QStringList>

class QThread;

#include "remotecontrolmessages.pb.h"

// The last REPORT_SYNC_STATE each paired remote sent: what it keeps, so that
// Clementine can show it while the remote isn't connected. One file per
// remote, by its device id, in a folder of Clementine's own. Not thread-safe:
// use it only from the thread that made it, which Debug builds check. The
// network remote uses it from its own thread.
class SyncStateStore {
 public:
  // In brief, as the Devices tab shows it.
  struct Summary {
    int songs = 0;
    int rules = 0;
    qint64 used_bytes = 0;
    // -1 if the remote didn't say.
    qint64 free_bytes = -1;
    // When it was reported.
    QDateTime reported_at;
    // Whether it takes changes to its rules made here.
    bool takes_edits = false;
  };

  // Keeps the files in |dir|, which is made if it isn't there.
  explicit SyncStateStore(const QString& dir);

  // The folder in Clementine's config folder that the network remote uses.
  static QString DefaultDir();

  // Replaces |device_id|'s state with |state|, as it was reported at
  // |reported_at|. Returns false if it couldn't be saved.
  bool Put(const QString& device_id,
           const cpb::remote::RequestReportSyncState& state,
           const QDateTime& reported_at = QDateTime::currentDateTimeUtc());

  // Whether |device_id| has reported a state, and if so what it was.
  bool Get(const QString& device_id,
           cpb::remote::RequestReportSyncState* state) const;
  bool GetSummary(const QString& device_id, Summary* summary) const;

  // Forgets |device_id|'s state.
  void Remove(const QString& device_id);
  // Forgets every state but those of |device_ids|.
  void RemoveAllExcept(const QStringList& device_ids);

  static Summary Summarize(const cpb::remote::RequestReportSyncState& state,
                           const QDateTime& reported_at);

 private:
  // The file for |device_id|, or empty if it isn't a device id.
  QString PathFor(const QString& device_id) const;

  // Asserts that the caller is on |thread_|.
  void CheckThread() const;

  const QString dir_;
  QThread* const thread_;

  // Summaries read so far, by device id.
  mutable QHash<QString, Summary> summaries_;
};

#endif  // NETWORKREMOTE_SYNC_SYNCSTATESTORE_H_
