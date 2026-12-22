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

#include "networkremote/sync/syncstatestore.h"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>

#include "core/logging.h"
#include "core/utilities.h"

namespace {

const char kExtension[] = ".syncstate";
// Written first, so that a later Clementine can change the format.
const qint32 kFormatVersion = 1;

}  // namespace

SyncStateStore::SyncStateStore(const QString& dir)
    : dir_(dir), thread_(QThread::currentThread()) {
  QDir().mkpath(dir_);
}

void SyncStateStore::CheckThread() const {
  Q_ASSERT(QThread::currentThread() == thread_);
}

QString SyncStateStore::DefaultDir() {
  return Utilities::GetConfigPath(Utilities::Path_Root) + "/remote-sync-state";
}

QString SyncStateStore::PathFor(const QString& device_id) const {
  // Device ids are unpadded base64url, so they're safe as file names.
  static const QRegularExpression kDeviceId("^[A-Za-z0-9_-]+$");
  if (!kDeviceId.match(device_id).hasMatch()) return QString();
  return dir_ + "/" + device_id + kExtension;
}

SyncStateStore::Summary SyncStateStore::Summarize(
    const cpb::remote::RequestReportSyncState& state,
    const QDateTime& reported_at) {
  Summary summary;
  summary.songs = state.items_size();
  summary.rules = state.rules_size();
  if (state.storage().has_used_bytes()) {
    summary.used_bytes = state.storage().used_bytes();
  } else {
    for (const cpb::remote::SyncItemState& item : state.items()) {
      summary.used_bytes += item.size_bytes();
    }
  }
  if (state.storage().has_free_bytes()) {
    summary.free_bytes = state.storage().free_bytes();
  }
  summary.reported_at = reported_at;
  for (const int feature : state.features()) {
    if (feature == cpb::remote::CLIENT_SYNC_FEATURE_EDITS) {
      summary.takes_edits = true;
    }
  }
  return summary;
}

bool SyncStateStore::Put(const QString& device_id,
                         const cpb::remote::RequestReportSyncState& state,
                         const QDateTime& reported_at) {
  CheckThread();
  const QString path = PathFor(device_id);
  if (path.isEmpty()) return false;

  const std::string data = state.SerializeAsString();
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    qLog(Error) << "Couldn't save a remote's sync state to" << path;
    return false;
  }
  QDataStream s(&file);
  s << kFormatVersion << reported_at.toMSecsSinceEpoch()
    << QByteArray(data.data(), int(data.size()));
  if (s.status() != QDataStream::Ok || !file.commit()) {
    qLog(Error) << "Couldn't save a remote's sync state to" << path;
    return false;
  }
  summaries_[device_id] = Summarize(state, reported_at);
  return true;
}

bool SyncStateStore::Get(const QString& device_id,
                         cpb::remote::RequestReportSyncState* state) const {
  CheckThread();
  const QString path = PathFor(device_id);
  if (path.isEmpty()) return false;

  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return false;
  QDataStream s(&file);
  qint32 version = 0;
  qint64 reported_msec = 0;
  QByteArray data;
  s >> version;
  if (version != kFormatVersion) return false;
  s >> reported_msec >> data;
  if (s.status() != QDataStream::Ok ||
      !state->ParseFromArray(data.constData(), data.size())) {
    return false;
  }
  summaries_[device_id] =
      Summarize(*state, QDateTime::fromMSecsSinceEpoch(reported_msec, Qt::UTC));
  return true;
}

bool SyncStateStore::GetSummary(const QString& device_id,
                                Summary* summary) const {
  CheckThread();
  auto it = summaries_.constFind(device_id);
  if (it != summaries_.constEnd()) {
    *summary = it.value();
    return true;
  }
  cpb::remote::RequestReportSyncState state;
  if (!Get(device_id, &state)) return false;
  *summary = summaries_.value(device_id);
  return true;
}

void SyncStateStore::Remove(const QString& device_id) {
  CheckThread();
  const QString path = PathFor(device_id);
  if (path.isEmpty()) return;
  QFile::remove(path);
  summaries_.remove(device_id);
}

void SyncStateStore::RemoveAllExcept(const QStringList& device_ids) {
  CheckThread();
  const QStringList files = QDir(dir_).entryList(
      QStringList() << QString("*") + kExtension, QDir::Files);
  for (const QString& name : files) {
    const QString device_id = name.left(name.size() - int(strlen(kExtension)));
    if (device_ids.contains(device_id)) continue;
    QFile::remove(dir_ + "/" + name);
    summaries_.remove(device_id);
  }
}
