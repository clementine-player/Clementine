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

#include "networkremote/sync/synceditqueue.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUuid>
#include <cstring>

#include "core/logging.h"

namespace {

const char kExtension[] = ".syncedits";
const char kEditIdPrefix[] = "edit_";

}  // namespace

const int SyncEditQueue::kMaxNotApplied = 20;

SyncEditQueue::SyncEditQueue(const QString& dir)
    : dir_(dir), thread_(QThread::currentThread()) {
  QDir().mkpath(dir_);
}

void SyncEditQueue::CheckThread() const {
  Q_ASSERT(QThread::currentThread() == thread_);
}

QString SyncEditQueue::PathFor(const QString& device_id) const {
  // Device ids are unpadded base64url, so they're safe as file names.
  static const QRegularExpression kDeviceId("^[A-Za-z0-9_-]+$");
  if (!kDeviceId.match(device_id).hasMatch()) return QString();
  return dir_ + "/" + device_id + kExtension;
}

const cpb::remote::SyncEditQueueFile& SyncEditQueue::Load(
    const QString& device_id) const {
  auto it = edits_.find(device_id);
  if (it != edits_.end()) return it.value();

  cpb::remote::SyncEditQueueFile edits;
  QFile file(PathFor(device_id));
  if (!PathFor(device_id).isEmpty() && file.open(QIODevice::ReadOnly)) {
    const QByteArray data = file.readAll();
    if (!edits.ParseFromArray(data.constData(), data.size())) {
      qLog(Warning) << "Couldn't read a remote's queued sync changes from"
                    << file.fileName();
      edits.Clear();
    }
  }
  return edits_.insert(device_id, edits).value();
}

bool SyncEditQueue::Save(const QString& device_id,
                         const cpb::remote::SyncEditQueueFile& edits) {
  const QString path = PathFor(device_id);
  if (path.isEmpty()) return false;
  if (edits.pending_size() == 0 && edits.not_applied_size() == 0) {
    QFile::remove(path);
    edits_[device_id] = edits;
    return true;
  }

  const std::string data = edits.SerializeAsString();
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) ||
      file.write(data.data(), qint64(data.size())) != qint64(data.size()) ||
      !file.commit()) {
    qLog(Error) << "Couldn't save a remote's queued sync changes to" << path;
    return false;
  }
  edits_[device_id] = edits;
  return true;
}

QString SyncEditQueue::Add(const QString& device_id,
                           cpb::remote::SyncEdit edit) {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return QString();
  const QString edit_id =
      kEditIdPrefix + QUuid::createUuid().toString(QUuid::WithoutBraces);
  edit.set_edit_id(edit_id.toStdString());
  cpb::remote::SyncEditQueueFile edits = Load(device_id);
  *edits.add_pending() = edit;
  if (!Save(device_id, edits)) return QString();
  return edit_id;
}

QList<cpb::remote::SyncEdit> SyncEditQueue::Pending(
    const QString& device_id) const {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return {};
  const cpb::remote::SyncEditQueueFile& edits = Load(device_id);
  return QList<cpb::remote::SyncEdit>(edits.pending().begin(),
                                      edits.pending().end());
}

bool SyncEditQueue::TakeResults(
    const QString& device_id,
    const cpb::remote::RequestReportSyncEditsResult& results) {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return false;
  cpb::remote::SyncEditQueueFile edits = Load(device_id);
  bool changed = false;
  for (const cpb::remote::SyncEditResult& result : results.results()) {
    for (int i = 0; i < edits.pending_size(); ++i) {
      if (edits.pending(i).edit_id() != result.edit_id()) continue;
      if (result.outcome() != cpb::remote::SYNC_EDIT_OUTCOME_APPLIED) {
        cpb::remote::NotAppliedSyncEdit* entry = edits.add_not_applied();
        *entry->mutable_edit() = edits.pending(i);
        entry->set_outcome(result.outcome());
      }
      edits.mutable_pending()->erase(edits.mutable_pending()->begin() + i);
      changed = true;
      break;
    }
  }
  const int excess = edits.not_applied_size() - kMaxNotApplied;
  if (excess > 0) {
    edits.mutable_not_applied()->DeleteSubrange(0, excess);
  }
  return changed && Save(device_id, edits);
}

bool SyncEditQueue::Cancel(const QString& device_id, const QString& edit_id) {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return false;
  cpb::remote::SyncEditQueueFile edits = Load(device_id);
  for (int i = 0; i < edits.pending_size(); ++i) {
    if (QString::fromStdString(edits.pending(i).edit_id()) == edit_id) {
      edits.mutable_pending()->erase(edits.mutable_pending()->begin() + i);
      return Save(device_id, edits);
    }
  }
  return false;
}

QList<cpb::remote::NotAppliedSyncEdit> SyncEditQueue::NotAppliedEdits(
    const QString& device_id) const {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return {};
  const cpb::remote::SyncEditQueueFile& edits = Load(device_id);
  return QList<cpb::remote::NotAppliedSyncEdit>(edits.not_applied().begin(),
                                                edits.not_applied().end());
}

void SyncEditQueue::ClearNotApplied(const QString& device_id) {
  CheckThread();
  if (PathFor(device_id).isEmpty()) return;
  cpb::remote::SyncEditQueueFile edits = Load(device_id);
  if (edits.not_applied_size() == 0) return;
  edits.clear_not_applied();
  Save(device_id, edits);
}

void SyncEditQueue::Remove(const QString& device_id) {
  CheckThread();
  const QString path = PathFor(device_id);
  if (path.isEmpty()) return;
  QFile::remove(path);
  edits_.remove(device_id);
}

void SyncEditQueue::RemoveAllExcept(const QStringList& device_ids) {
  CheckThread();
  const QStringList files = QDir(dir_).entryList(
      QStringList() << QString("*") + kExtension, QDir::Files);
  for (const QString& name : files) {
    const QString device_id = name.left(name.size() - int(strlen(kExtension)));
    if (device_ids.contains(device_id)) continue;
    QFile::remove(dir_ + "/" + name);
    edits_.remove(device_id);
  }
}
