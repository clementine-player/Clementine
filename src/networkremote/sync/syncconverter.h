/* This file is part of Clementine.
   Copyright 2027, John Maguire <john.maguire@gmail.com>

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

#ifndef NETWORKREMOTE_SYNC_SYNCCONVERTER_H_
#define NETWORKREMOTE_SYNC_SYNCCONVERTER_H_

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

#include "core/replyslot.h"
#include "networkremote/streaming/convertresponder.h"
#include "networkremote/streaming/relayresponder.h"
#include "networkremote/streaming/streamitemtable.h"

class TaskManager;

// Converts songs for remotes that sync, when they can't play the file as it
// is (StreamPlan::Convert), into a cache of files that MediaHttpServer sends
// from. A song is converted when a remote asks for it, along with the next
// few songs of its manifest, so most are ready by the time the remote gets
// to them. Shown in the task manager while it works. Lives on the main
// thread.
class SyncConverter : public QObject {
  Q_OBJECT

 public:
  // How much the cache may hold. The songs used longest ago go first.
  static const qint64 kDefaultMaxCacheBytes;
  // How many songs after the one asked for are converted ahead.
  static const int kConvertAhead;

  // Converts into |dir|. Songs on Internet services are fetched from where
  // |resolver| says. |max_jobs| 0: half the processors.
  SyncConverter(const QString& dir, TaskManager* tasks,
                const RelayResolver& resolver,
                qint64 max_cache_bytes = kDefaultMaxCacheBytes,
                int max_jobs = 0, QObject* parent = nullptr);
  ~SyncConverter();

  // What songs can be converted to here, best first: those of
  // StreamPlanner::EncodeFormats() whose encoders are installed.
  static QStringList EncodableMimeTypes();

  // Notes a manifest's songs to convert, in its order, to convert ahead.
  // Returns each one's converted size, or 0 if it's not converted yet.
  QList<qint64> Prepare(const QList<StreamItem>& items);

  // Converts |item| before anything else waiting, if it isn't already, and
  // the songs after it in its manifest. Calls |done| with the converted
  // file's path, or an empty path if it couldn't be converted.
  void Convert(const StreamItem& item,
               const std::function<void(const QString& path)>& done);

  // Calls Convert() from any thread. Once this has gone, calls do nothing.
  ConversionWaiter Waiter() const;

  // Where |item| is converted to.
  QString PathFor(const StreamItem& item) const;

 private:
  class Job;
  struct Request {
    StreamItem item;
    std::function<void(const QString& path)> done;
  };

  void Requested(const Request& request);
  // Queues |item|, at the front if |first|, unless it's converted, queued
  // or converting.
  void Queue(const StreamItem& item, bool first);
  void StartJobs();
  void JobFinished(const QString& path, bool ok);
  // Removes the songs used longest ago until the cache fits, keeping |keep|.
  void Trim(const QString& keep);
  void UpdateTask();

  const QString dir_;
  TaskManager* tasks_;
  RelayResolver resolver_;
  const qint64 max_cache_bytes_;
  const int max_jobs_;

  // Prepared songs, and the path of the one after each in its manifest, by
  // path.
  QHash<QString, StreamItem> prepared_;
  QHash<QString, QString> next_;
  // Paths waiting to be converted, in order, and their songs.
  QStringList queue_;
  QHash<QString, StreamItem> queued_;
  QHash<QString, Job*> running_;
  QHash<QString, QList<std::function<void(const QString&)>>> waiting_;
  // When each file in the cache was last asked for, in msec since the epoch.
  QHash<QString, qint64> last_used_;

  int task_id_ = -1;
  int task_done_ = 0;

  ReplySlot<Request> requests_{this, &SyncConverter::Requested};
};

#endif  // NETWORKREMOTE_SYNC_SYNCCONVERTER_H_
