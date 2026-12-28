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

#include "synctodevicemenu.h"

#include <QSet>
#include <algorithm>
#include <utility>

#include "core/closure.h"
#include "networkremote/networkremote.h"
#include "ui/iconloader.h"

SyncToDeviceMenu::SyncToDeviceMenu(NetworkRemote* remote, QWidget* parent)
    : SyncToDeviceMenu(
          [remote](const QString& device_id,
                   const cpb::remote::SyncEdit& edit) {
            remote->QueueSyncEdit(device_id, edit);
          },
          parent) {
  // Queued: the network remote has its own thread.
  connect(remote, &NetworkRemote::PairedRemotesChanged, this,
          &SyncToDeviceMenu::SetRemotes);
  PostTo(remote, &NetworkRemote::SendPairedRemotes);
}

SyncToDeviceMenu::SyncToDeviceMenu(QueueEdit queue_edit, QWidget* parent)
    // TRANSLATORS: In right-click menus: a submenu of the paired phones, to
    // have one keep the selected music to play offline.
    : QMenu(tr("Sync to device"), parent), queue_edit_(std::move(queue_edit)) {
  setIcon(IconLoader::Load("phone", IconLoader::Base));
  menuAction()->setVisible(false);
}

bool SyncToDeviceMenu::HasDevices() const {
  return std::any_of(
      remotes_.begin(), remotes_.end(),
      [](const PairedRemote& remote) { return remote.takes_sync_edits; });
}

void SyncToDeviceMenu::SetRemotes(const PairedRemoteList& remotes) {
  remotes_ = remotes;
}

void SyncToDeviceMenu::Prepare(bool syncable, Sources sources,
                               NothingToSync nothing_to_sync) {
  clear();
  sources_ = std::move(sources);
  if (syncable) {
    for (const PairedRemote& remote : remotes_) {
      if (!remote.takes_sync_edits) continue;
      const QString device_id = remote.device_id;
      addAction(remote.name, this, [this, device_id]() { SyncTo(device_id); });
    }
  }
  menuAction()->setEnabled(syncable);
  menuAction()->setVisible(
      HasDevices() && (syncable || nothing_to_sync == NothingToSync::Disabled));
}

void SyncToDeviceMenu::SyncTo(const QString& device_id) {
  QSet<QString> queued;
  for (const cpb::remote::SyncSource& source : sources_()) {
    const QString source_id = QString::fromStdString(source.source_id());
    if (queued.contains(source_id)) continue;
    queued << source_id;

    // The remote chooses how it updates and how much it keeps, as when it's
    // added there.
    cpb::remote::SyncEdit edit;
    edit.set_kind(cpb::remote::SYNC_EDIT_KIND_ADD_RULE);
    edit.mutable_rule()->set_source_id(source.source_id());
    edit.mutable_rule()->set_title(source.title());
    edit.mutable_rule()->set_kind(source.kind());
    queue_edit_(device_id, edit);
  }
}
