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

#include "networkremote/push/synceditwaker.h"

#include "networkremote/push/pushsender.h"
#include "networkremote/sync/synceditqueue.h"

SyncEditWaker::SyncEditWaker(const SyncEditQueue* edits, PushSender* sender)
    : edits_(edits), sender_(sender) {}

void SyncEditWaker::ServerStarted(const QStringList& paired) {
  running_ = true;
  for (const QString& device_id : paired) Wake(device_id);
}

void SyncEditWaker::ServerStopped() {
  running_ = false;
  sender_->CancelAll();
}

void SyncEditWaker::SetConnected(const QSet<QString>& device_ids) {
  const QSet<QString> disconnected = connected_ - device_ids;
  connected_ = device_ids;
  for (const QString& device_id : device_ids) sender_->Cancel(device_id);
  for (const QString& device_id : disconnected) Wake(device_id);
}

void SyncEditWaker::EditQueued(const QString& device_id) { Wake(device_id); }

void SyncEditWaker::EditCancelled(const QString& device_id) {
  if (!IsWaiting(device_id)) sender_->Cancel(device_id);
}

void SyncEditWaker::EditsAnswered(const QString& device_id) {
  if (!IsWaiting(device_id)) sender_->Answered(device_id);
}

void SyncEditWaker::Forgotten(const QString& device_id) {
  sender_->Answered(device_id);
}

bool SyncEditWaker::IsWaiting(const QString& device_id) const {
  return !edits_->Pending(device_id).isEmpty();
}

void SyncEditWaker::Wake(const QString& device_id) {
  if (!running_ || connected_.contains(device_id) || !IsWaiting(device_id)) {
    return;
  }
  sender_->Wake(device_id, cpb::remote::PUSH_REASON_SYNC_EDITS);
}
