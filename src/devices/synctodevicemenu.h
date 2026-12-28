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

#ifndef DEVICES_SYNCTODEVICEMENU_H_
#define DEVICES_SYNCTODEVICEMENU_H_

#include <QList>
#include <QMenu>
#include <functional>

#include "networkremote/pairing/pairedremote.h"
#include "remotecontrolmessages.pb.h"

class NetworkRemote;

// "Sync to device", a submenu for the right-click menus of things a paired
// remote can keep to play offline. It lists the paired remotes that take
// changes to what they keep, and choosing one queues a sync rule for each
// source. With --media-sync.
class SyncToDeviceMenu : public QMenu {
  Q_OBJECT

 public:
  using Sources = std::function<QList<cpb::remote::SyncSource>()>;
  using QueueEdit = std::function<void(const QString& device_id,
                                       const cpb::remote::SyncEdit& edit)>;

  // How the submenu shows that nothing selected can be synced.
  enum class NothingToSync { Hidden, Disabled };

  // Follows |remote|'s paired remotes, and queues the edits with it.
  explicit SyncToDeviceMenu(NetworkRemote* remote, QWidget* parent = nullptr);
  explicit SyncToDeviceMenu(QueueEdit queue_edit, QWidget* parent = nullptr);

  // Call before the menu it's in opens. |syncable| is whether anything
  // selected can be synced, and |sources| finds what, once a remote is chosen.
  // The submenu is hidden if there's nowhere to sync to, and as
  // |nothing_to_sync| says if there's nothing to.
  void Prepare(bool syncable, Sources sources,
               NothingToSync nothing_to_sync = NothingToSync::Hidden);

  // Whether any paired remote takes changes.
  bool HasDevices() const;

 public slots:
  void SetRemotes(const PairedRemoteList& remotes);

 private:
  void SyncTo(const QString& device_id);

  const QueueEdit queue_edit_;
  PairedRemoteList remotes_;
  Sources sources_;
};

#endif  // DEVICES_SYNCTODEVICEMENU_H_
