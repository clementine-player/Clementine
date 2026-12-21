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

#include "remotedevicelister.h"

#include <QMutexLocker>
#include <QUrl>

#include "remotecontrolmessages.pb.h"

namespace {

const char kUniqueIdPrefix[] = "remote/";
const char kUrlScheme[] = "clementine-remote";

}  // namespace

RemoteDeviceLister::RemoteDeviceLister(
    std::function<void()> request, std::function<void(const QString&)> forget)
    : request_function_(request), forget_function_(forget) {}

QString RemoteDeviceLister::UniqueId(const QString& device_id) {
  return kUniqueIdPrefix + device_id;
}

QString RemoteDeviceLister::DeviceId(const QString& unique_id) {
  if (!unique_id.startsWith(kUniqueIdPrefix)) return QString();
  return unique_id.mid(int(sizeof(kUniqueIdPrefix)) - 1);
}

void RemoteDeviceLister::Init() { request_function_(); }

void RemoteDeviceLister::Update(const PairedRemoteList& paired) {
  QMap<QString, PairedRemote> remotes;
  for (const PairedRemote& remote : paired) {
    remotes.insert(UniqueId(remote.device_id), remote);
  }

  QStringList added;
  QStringList removed;
  QStringList changed;
  {
    QMutexLocker l(&mutex_);
    for (auto it = remotes_.constBegin(); it != remotes_.constEnd(); ++it) {
      if (!remotes.contains(it.key())) removed << it.key();
    }
    for (auto it = remotes.constBegin(); it != remotes.constEnd(); ++it) {
      if (!remotes_.contains(it.key())) {
        added << it.key();
      } else if (remotes_.value(it.key()) != it.value()) {
        changed << it.key();
      }
    }
    remotes_ = remotes;
  }

  for (const QString& id : removed) emit DeviceRemoved(id);
  for (const QString& id : added) emit DeviceAdded(id);
  for (const QString& id : changed) emit DeviceChanged(id);
}

bool RemoteDeviceLister::Find(const QString& id, PairedRemote* remote) {
  QMutexLocker l(&mutex_);
  auto it = remotes_.constFind(id);
  if (it == remotes_.constEnd()) return false;
  *remote = it.value();
  return true;
}

QStringList RemoteDeviceLister::DeviceUniqueIDs() {
  QMutexLocker l(&mutex_);
  return remotes_.keys();
}

QVariantList RemoteDeviceLister::DeviceIcons(const QString& id) {
  return QVariantList() << "phone";
}

QString RemoteDeviceLister::DeviceManufacturer(const QString& id) {
  return QString();
}

QString RemoteDeviceLister::DeviceModel(const QString& id) {
  PairedRemote remote;
  if (!Find(id, &remote)) return QString();
  switch (remote.platform) {
    case cpb::remote::CLIENT_PLATFORM_ANDROID:
      return "Android";
    case cpb::remote::CLIENT_PLATFORM_IOS:
      return "iOS";
    default:
      return QString();
  }
}

quint64 RemoteDeviceLister::DeviceCapacity(const QString& id) { return 0; }

quint64 RemoteDeviceLister::DeviceFreeSpace(const QString& id) {
  PairedRemote remote;
  if (!Find(id, &remote) || remote.free_bytes < 0) return 0;
  return remote.free_bytes;
}

QVariantMap RemoteDeviceLister::DeviceHardwareInfo(const QString& id) {
  return QVariantMap();
}

QString RemoteDeviceLister::DeviceStatus(const QString& id) {
  PairedRemote remote;
  if (!Find(id, &remote)) return QString();
  QString status = ConnectionStatus(remote);
  if (remote.waiting_edits > 0) {
    status += " · " +
              // TRANSLATORS: Under a paired phone's name in the Devices tab,
              // after whether it's connected. %Ln is how many changes to the
              // music it keeps are waiting for it to make.
              tr("%Ln changes waiting", "", remote.waiting_edits);
  }
  return status;
}

QString RemoteDeviceLister::ConnectionStatus(const PairedRemote& remote) {
  if (remote.songs < 0) {
    return remote.connected
               // TRANSLATORS: Under a paired phone's name in the Devices tab,
               // while it's connected to Clementine.
               ? tr("Connected")
               // TRANSLATORS: Under a paired phone's name in the Devices tab,
               // while it isn't connected to Clementine.
               : tr("Not connected");
  }
  return remote.connected
             // TRANSLATORS: Under a paired phone's name in the Devices tab,
             // while it's connected to Clementine. %Ln is how many songs it
             // keeps from Clementine to play offline.
             ? tr("Connected · %Ln songs", "", remote.songs)
             // TRANSLATORS: Under a paired phone's name in the Devices tab,
             // while it isn't connected to Clementine. %Ln is how many songs
             // it keeps from Clementine to play offline, as it last said.
             : tr("Not connected · %Ln songs", "", remote.songs);
}

QString RemoteDeviceLister::MakeFriendlyName(const QString& id) {
  PairedRemote remote;
  if (!Find(id, &remote)) return QString();
  return remote.name;
}

QList<QUrl> RemoteDeviceLister::MakeDeviceUrls(const QString& id) {
  QUrl url;
  url.setScheme(kUrlScheme);
  url.setPath(DeviceId(id));
  return QList<QUrl>() << url;
}

bool RemoteDeviceLister::IsConnected(const QString& id) {
  PairedRemote remote;
  return Find(id, &remote) && remote.connected;
}

void RemoteDeviceLister::Forget(const QString& id) {
  const QString device_id = DeviceId(id);
  if (!device_id.isEmpty()) forget_function_(device_id);
}
