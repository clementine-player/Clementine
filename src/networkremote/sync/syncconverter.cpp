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

#include "syncconverter.h"

#include <gst/gst.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QTimer>
#include <algorithm>

#include "core/closure.h"
#include "core/logging.h"
#include "core/taskmanager.h"

namespace {

const int kPollMsec = 50;
const char* kPartSuffix = ".part";

}  // namespace

const qint64 SyncConverter::kDefaultMaxCacheBytes = 2LL * 1024 * 1024 * 1024;
const int SyncConverter::kConvertAhead = 2;

// Converts one song into a file: fetched from where the resolver says if
// it's on a service, then
//
//   uridecodebin(caps = plan.decode_caps) ! <plan.tail> ! filesink
//
// writing to a .part file that's renamed once it's whole.
class SyncConverter::Job : public QObject {
 public:
  Job(const StreamItem& item, const QString& path,
      const RelayResolver& resolver, std::function<void(bool ok)> finished,
      QObject* parent)
      : QObject(parent),
        item_(item),
        path_(path),
        finished_(std::move(finished)),
        timer_(new QTimer(this)) {
    connect(timer_, &QTimer::timeout, this, &Job::Poll);
    const QUrl url = item.req.MediaUrl();
    if (url.isLocalFile() || !resolver) {
      RelaySource source;
      source.url = url;
      Start(source);
    } else {
      resolver(item.song, found_.Callback());
    }
  }

  ~Job() {
    if (pipeline_) {
      gst_element_set_state(pipeline_, GST_STATE_NULL);
      gst_object_unref(pipeline_);
    }
  }

 private:
  void Start(const RelaySource& source) {
    if (!source.url.isValid()) {
      qLog(Warning) << "Couldn't find a song to convert for a remote";
      Finish(false);
      return;
    }
    authorization_ = source.authorization;

    const QString description =
        QString(
            "uridecodebin name=decode caps=\"%1\" ! %2 ! filesink name=sink")
            .arg(item_.plan.decode_caps, item_.plan.tail);
    qLog(Debug) << "Converting" << source.url << "with" << description;

    GError* error = nullptr;
    pipeline_ = gst_parse_launch(description.toUtf8().constData(), &error);
    if (error) {
      qLog(Warning) << "Couldn't build a pipeline to convert a song:"
                    << error->message;
      g_error_free(error);
      if (pipeline_) {
        gst_object_unref(pipeline_);
        pipeline_ = nullptr;
      }
      Finish(false);
      return;
    }

    GstElement* decode = gst_bin_get_by_name(GST_BIN(pipeline_), "decode");
    g_object_set(decode, "uri", source.url.toEncoded().constData(), nullptr);
    g_signal_connect(decode, "source-setup", G_CALLBACK(SourceSetup), this);
    gst_object_unref(decode);

    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "sink");
    g_object_set(sink, "location",
                 QFile::encodeName(path_ + kPartSuffix).constData(), nullptr);
    gst_object_unref(sink);

    // Tracks cut from a larger file (cue sheets) need a prerolled pipeline
    // to seek to their start, and stop at their end marker.
    waiting_to_seek_ =
        item_.plan.beginning_nanosec > 0 || item_.plan.end_nanosec > 0;
    gst_element_set_state(
        pipeline_, waiting_to_seek_ ? GST_STATE_PAUSED : GST_STATE_PLAYING);
    timer_->start(kPollMsec);
  }

  static void SourceSetup(GstElement*, GstElement* source, gpointer self) {
    Job* job = reinterpret_cast<Job*>(self);
    if (job->authorization_.isEmpty()) return;
    if (!g_object_class_find_property(G_OBJECT_GET_CLASS(source),
                                      "extra-headers")) {
      return;
    }
    GstStructure* headers = gst_structure_new_empty("headers");
    gst_structure_set(headers, "Authorization", G_TYPE_STRING,
                      job->authorization_.constData(), nullptr);
    g_object_set(source, "extra-headers", headers, nullptr);
    gst_structure_free(headers);
  }

  void Poll() {
    GstBus* bus = gst_element_get_bus(pipeline_);
    int result = 0;  // 1: whole, -1: failed
    while (result == 0) {
      GstMessage* msg = gst_bus_pop(bus);
      if (!msg) break;
      switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_ERROR: {
          GError* error = nullptr;
          gst_message_parse_error(msg, &error, nullptr);
          qLog(Warning) << "Couldn't convert" << item_.req.MediaUrl()
                        << "for a remote:" << error->message;
          g_error_free(error);
          result = -1;
          break;
        }
        case GST_MESSAGE_EOS:
          result = 1;
          break;
        case GST_MESSAGE_ASYNC_DONE:
          if (waiting_to_seek_) Seek();
          break;
        default:
          break;
      }
      gst_message_unref(msg);
    }
    gst_object_unref(bus);
    if (result != 0) Finish(result > 0);
  }

  void Seek() {
    waiting_to_seek_ = false;
    const qint64 end = item_.plan.end_nanosec;
    if (!gst_element_seek(
            pipeline_, 1.0, GST_FORMAT_TIME,
            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
            GST_SEEK_TYPE_SET, item_.plan.beginning_nanosec,
            end > 0 ? GST_SEEK_TYPE_SET : GST_SEEK_TYPE_NONE,
            end > 0 ? end : -1)) {
      qLog(Warning) << "Couldn't seek to a track to convert it";
    }
    gst_element_set_state(pipeline_, GST_STATE_PLAYING);
  }

  void Finish(bool ok) {
    timer_->stop();
    if (pipeline_) {
      // Closes the file.
      gst_element_set_state(pipeline_, GST_STATE_NULL);
      gst_object_unref(pipeline_);
      pipeline_ = nullptr;
    }
    const QString part = path_ + kPartSuffix;
    if (ok) {
      QFile::remove(path_);
      ok = QFile::rename(part, path_);
    }
    if (!ok) QFile::remove(part);
    // Called once: this is deleted after.
    std::function<void(bool)> finished = std::move(finished_);
    finished_ = nullptr;
    if (finished) finished(ok);
  }

  StreamItem item_;
  const QString path_;
  std::function<void(bool ok)> finished_;
  QTimer* timer_;
  QByteArray authorization_;
  GstElement* pipeline_ = nullptr;
  bool waiting_to_seek_ = false;
  // Where the resolver says the song is, dropped if this has gone by then.
  ReplySlot<RelaySource> found_{this, &Job::Start};
};

SyncConverter::SyncConverter(const QString& dir, TaskManager* tasks,
                             const RelayResolver& resolver,
                             qint64 max_cache_bytes, int max_jobs,
                             QObject* parent)
    : QObject(parent),
      dir_(dir),
      tasks_(tasks),
      resolver_(resolver),
      max_cache_bytes_(max_cache_bytes),
      max_jobs_(max_jobs > 0 ? max_jobs
                             : qMax(1, QThread::idealThreadCount() / 2)) {
  QDir().mkpath(dir_);
  // What was converted before is kept, but not what was cut short.
  for (const QFileInfo& info : QDir(dir_).entryInfoList(QDir::Files)) {
    if (info.fileName().endsWith(kPartSuffix)) {
      QFile::remove(info.filePath());
    } else {
      last_used_[info.filePath()] = info.lastModified().toMSecsSinceEpoch();
    }
  }
}

SyncConverter::~SyncConverter() {
  // The jobs go with this, as its children.
  if (tasks_ && task_id_ != -1) tasks_->SetTaskFinished(task_id_);
}

QStringList SyncConverter::EncodableMimeTypes() {
  QStringList ret;
  for (const StreamPlanner::EncodeFormat& format :
       StreamPlanner::EncodeFormats()) {
    bool installed = true;
    for (const QString& element : format.elements) {
      GstElementFactory* factory =
          gst_element_factory_find(element.toUtf8().constData());
      if (!factory) {
        installed = false;
        break;
      }
      gst_object_unref(factory);
    }
    if (installed) ret << format.mime_type;
  }
  return ret;
}

QString SyncConverter::PathFor(const StreamItem& item) const {
  const QByteArray key = item.etag + '\n' + item.plan.mime_type.toUtf8() +
                         '\n' + item.plan.tail.toUtf8() + '\n' +
                         QByteArray::number(item.plan.beginning_nanosec) + '-' +
                         QByteArray::number(item.plan.end_nanosec);
  const QByteArray hash =
      QCryptographicHash::hash(key, QCryptographicHash::Sha1);
  return dir_ + '/' + QString::fromLatin1(hash.toHex()) + '.' +
         item.plan.extension;
}

QList<qint64> SyncConverter::Prepare(const QList<StreamItem>& items) {
  // Kept only for converting ahead, so forgotten now and then rather than
  // growing for ever.
  if (prepared_.size() > 50000) {
    prepared_.clear();
    next_.clear();
  }

  QList<qint64> sizes;
  QString previous;
  for (const StreamItem& item : items) {
    const QString path = PathFor(item);
    prepared_[path] = item;
    if (!previous.isEmpty()) next_[previous] = path;
    previous = path;

    const QFileInfo info(path);
    sizes << (info.exists() ? info.size() : 0);
  }
  if (!previous.isEmpty()) next_.remove(previous);
  return sizes;
}

ConversionWaiter SyncConverter::Waiter() const {
  const std::function<void(const Request&)> request = requests_.Callback();
  return [request](const StreamItem& item,
                   std::function<void(const QString&)> done) {
    request(Request{item, std::move(done)});
  };
}

void SyncConverter::Requested(const Request& request) {
  Convert(request.item, request.done);
}

void SyncConverter::Convert(
    const StreamItem& item,
    const std::function<void(const QString& path)>& done) {
  const QString path = PathFor(item);
  last_used_[path] = QDateTime::currentMSecsSinceEpoch();

  if (QFile::exists(path) && !running_.contains(path)) {
    done(path);
  } else {
    waiting_[path] << done;
    Queue(item, true);
  }

  // The songs after it, as the remote will probably want them next.
  QString next = next_.value(path);
  for (int i = 0; i < kConvertAhead && !next.isEmpty(); ++i) {
    if (prepared_.contains(next)) Queue(prepared_[next], false);
    next = next_.value(next);
  }
  StartJobs();
}

void SyncConverter::Queue(const StreamItem& item, bool first) {
  const QString path = PathFor(item);
  if (running_.contains(path)) return;
  if (queued_.contains(path)) {
    if (first) {
      queue_.removeOne(path);
      queue_.prepend(path);
    }
    return;
  }
  if (QFile::exists(path)) return;

  queued_[path] = item;
  if (first) {
    queue_.prepend(path);
  } else {
    queue_ << path;
  }
  UpdateTask();
}

void SyncConverter::StartJobs() {
  while (running_.size() < max_jobs_ && !queue_.isEmpty()) {
    const QString path = queue_.takeFirst();
    const StreamItem item = queued_.take(path);
    running_[path] = nullptr;
    // A job that can't start finishes at once, so it's in running_ first.
    Job* job = new Job(
        item, path, resolver_,
        [this, path](bool ok) {
          PostTo(this, [this, path, ok]() { JobFinished(path, ok); });
        },
        this);
    if (running_.contains(path)) running_[path] = job;
  }
  UpdateTask();
}

void SyncConverter::JobFinished(const QString& path, bool ok) {
  Job* job = running_.take(path);
  if (job) job->deleteLater();
  ++task_done_;

  if (ok) {
    last_used_[path] = QDateTime::currentMSecsSinceEpoch();
    Trim(path);
  }
  const QString result = ok ? path : QString();
  for (const auto& done : waiting_.take(path)) done(result);

  StartJobs();
}

void SyncConverter::Trim(const QString& keep) {
  QList<QFileInfo> files;
  qint64 total = 0;
  for (const QFileInfo& info : QDir(dir_).entryInfoList(QDir::Files)) {
    if (info.fileName().endsWith(kPartSuffix)) continue;
    files << info;
    total += info.size();
  }
  if (total <= max_cache_bytes_) return;

  std::sort(files.begin(), files.end(),
            [this](const QFileInfo& a, const QFileInfo& b) {
              return last_used_.value(a.filePath()) <
                     last_used_.value(b.filePath());
            });
  for (const QFileInfo& info : files) {
    if (total <= max_cache_bytes_) break;
    if (info.filePath() == keep || running_.contains(info.filePath())) {
      continue;
    }
    if (QFile::remove(info.filePath())) {
      total -= info.size();
      last_used_.remove(info.filePath());
    }
  }
}

void SyncConverter::UpdateTask() {
  if (!tasks_) return;
  const int left = queue_.size() + running_.size();
  if (left == 0) {
    if (task_id_ != -1) tasks_->SetTaskFinished(task_id_);
    task_id_ = -1;
    task_done_ = 0;
    return;
  }
  if (task_id_ == -1) {
    task_id_ = tasks_->StartTask(tr("Converting songs for remotes"));
  }
  tasks_->SetTaskProgress(task_id_, task_done_, task_done_ + left);
}
