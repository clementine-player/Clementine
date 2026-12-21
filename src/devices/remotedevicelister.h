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

#ifndef DEVICES_REMOTEDEVICELISTER_H_
#define DEVICES_REMOTEDEVICELISTER_H_

#include <QMap>
#include <QMutex>
#include <functional>

#include "devicelister.h"
#include "networkremote/pairing/pairedremote.h"

// Lists the phones and other remotes paired with this Clementine, connected
// or not, so that the Devices tab shows them. With --media-sync. They can't be
// opened like other devices: a remote keeps music by its own sync rules, not
// by having files copied to it.
class RemoteDeviceLister : public DeviceLister {
  Q_OBJECT

 public:
  // |request| asks for the paired remotes, which come to Update(), and
  // |forget| unpairs one by its device id.
  RemoteDeviceLister(std::function<void()> request,
                     std::function<void(const QString&)> forget);

  // The unique id the Devices tab knows a remote by, and the remote's device
  // id from one. Empty if |unique_id| isn't a remote's.
  static QString UniqueId(const QString& device_id);
  static QString DeviceId(const QString& unique_id);

  QStringList DeviceUniqueIDs() override;
  QVariantList DeviceIcons(const QString& id) override;
  QString DeviceManufacturer(const QString& id) override;
  QString DeviceModel(const QString& id) override;
  quint64 DeviceCapacity(const QString& id) override;
  quint64 DeviceFreeSpace(const QString& id) override;
  QVariantMap DeviceHardwareInfo(const QString& id) override;
  bool AskForScan(const QString& id) const override { return false; }
  bool CanConnect(const QString& id) override { return false; }
  QString DeviceStatus(const QString& id) override;

  QString MakeFriendlyName(const QString& id) override;
  QList<QUrl> MakeDeviceUrls(const QString& id) override;

  void UnmountDevice(const QString& id) override {}

  // Whether the remote is connected now.
  bool IsConnected(const QString& id);

  // Unpairs the remote, which disconnects it if it's connected.
  void Forget(const QString& id);

 public slots:
  // Takes the paired remotes as they are now, and emits DeviceAdded,
  // DeviceRemoved and DeviceChanged for the differences.
  void Update(const PairedRemoteList& paired);
  void UpdateDeviceFreeSpace(const QString& id) override {}

 protected:
  void Init() override;

 private:
  bool Find(const QString& id, PairedRemote* remote);
  // Whether |remote| is connected, and how many songs it keeps.
  static QString ConnectionStatus(const PairedRemote& remote);

  const std::function<void()> request_function_;
  const std::function<void(const QString&)> forget_function_;

  // The Devices tab reads the lister from the GUI thread.
  QMutex mutex_;
  // By unique id.
  QMap<QString, PairedRemote> remotes_;
};

#endif  // DEVICES_REMOTEDEVICELISTER_H_
