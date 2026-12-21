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

#include "devices/remotedevicelister.h"

#include <gtest/gtest.h>

#include <QLocale>
#include <QSignalSpy>

#include "remotecontrolmessages.pb.h"

namespace {

PairedRemote Remote(const QString& device_id, const QString& name,
                    bool connected = false) {
  PairedRemote remote;
  remote.device_id = device_id;
  remote.name = name;
  remote.platform = cpb::remote::CLIENT_PLATFORM_ANDROID;
  remote.connected = connected;
  return remote;
}

class RemoteDeviceListerTest : public ::testing::Test {
 protected:
  RemoteDeviceListerTest()
      : lister_([]() {},
                [this](const QString& device_id) { forgotten_ << device_id; }),
        added_(&lister_, &DeviceLister::DeviceAdded),
        removed_(&lister_, &DeviceLister::DeviceRemoved),
        changed_(&lister_, &DeviceLister::DeviceChanged) {}

  PairedRemoteList remotes_;
  QStringList forgotten_;
  RemoteDeviceLister lister_;
  QSignalSpy added_;
  QSignalSpy removed_;
  QSignalSpy changed_;
};

TEST_F(RemoteDeviceListerTest, UniqueIdsNameTheDevice) {
  const QString id = RemoteDeviceLister::UniqueId("abc");
  EXPECT_EQ("abc", RemoteDeviceLister::DeviceId(id));
  EXPECT_EQ(QString(), RemoteDeviceLister::DeviceId("/dev/sdb1"));
}

TEST_F(RemoteDeviceListerTest, ListsPairedRemotes) {
  remotes_ << Remote("a", "Pixel 9", true) << Remote("b", "iPhone 17");
  lister_.Update(remotes_);

  ASSERT_EQ(2, added_.count());
  const QString a = RemoteDeviceLister::UniqueId("a");
  const QString b = RemoteDeviceLister::UniqueId("b");
  EXPECT_EQ(QStringList({a, b}), lister_.DeviceUniqueIDs());
  EXPECT_EQ("Pixel 9", lister_.MakeFriendlyName(a));
  EXPECT_EQ("Android", lister_.DeviceModel(a));
  EXPECT_TRUE(lister_.IsConnected(a));
  EXPECT_FALSE(lister_.IsConnected(b));
  EXPECT_EQ("Connected", lister_.DeviceStatus(a));
  EXPECT_EQ("Not connected", lister_.DeviceStatus(b));
}

TEST_F(RemoteDeviceListerTest, ReportedSongsShowUnderTheName) {
  PairedRemote remote = Remote("a", "Pixel 9", true);
  remote.songs = 1284;
  remote.free_bytes = 5000;
  remotes_ << remote;
  lister_.Update(remotes_);

  const QString a = RemoteDeviceLister::UniqueId("a");
  EXPECT_EQ(QString("Connected · %1 songs").arg(QLocale().toString(1284)),
            lister_.DeviceStatus(a));
  EXPECT_EQ(5000u, lister_.DeviceFreeSpace(a));

  remotes_[0].connected = false;
  remotes_[0].free_bytes = -1;
  lister_.Update(remotes_);
  EXPECT_EQ(QString("Not connected · %1 songs").arg(QLocale().toString(1284)),
            lister_.DeviceStatus(a));
  EXPECT_EQ(0u, lister_.DeviceFreeSpace(a));
}

TEST_F(RemoteDeviceListerTest, WaitingChangesShowUnderTheName) {
  PairedRemote remote = Remote("a", "Pixel 9");
  remote.songs = 12;
  remote.waiting_edits = 2;
  remotes_ << remote;
  lister_.Update(remotes_);

  EXPECT_EQ("Not connected · 12 songs · 2 changes waiting",
            lister_.DeviceStatus(RemoteDeviceLister::UniqueId("a")));
}

TEST_F(RemoteDeviceListerTest, ANewReportChangesTheDevice) {
  remotes_ << Remote("a", "Pixel 9", true);
  lister_.Update(remotes_);

  remotes_[0].songs = 3;
  lister_.Update(remotes_);
  EXPECT_EQ(1, changed_.count());
}

TEST_F(RemoteDeviceListerTest, RemotesCantBeOpened) {
  remotes_ << Remote("a", "Pixel 9", true);
  lister_.Update(remotes_);
  const QString a = RemoteDeviceLister::UniqueId("a");
  EXPECT_FALSE(lister_.CanConnect(a));
  EXPECT_FALSE(lister_.AskForScan(a));
}

TEST_F(RemoteDeviceListerTest, ConnectingChangesTheDevice) {
  remotes_ << Remote("a", "Pixel 9");
  lister_.Update(remotes_);
  added_.clear();

  remotes_[0].connected = true;
  lister_.Update(remotes_);
  EXPECT_EQ(0, added_.count());
  EXPECT_EQ(0, removed_.count());
  ASSERT_EQ(1, changed_.count());
  EXPECT_EQ(RemoteDeviceLister::UniqueId("a"), changed_[0][0].toString());
  EXPECT_TRUE(lister_.IsConnected(RemoteDeviceLister::UniqueId("a")));
}

TEST_F(RemoteDeviceListerTest, NothingChangedEmitsNothing) {
  remotes_ << Remote("a", "Pixel 9");
  lister_.Update(remotes_);
  added_.clear();

  lister_.Update(remotes_);
  EXPECT_EQ(0, added_.count());
  EXPECT_EQ(0, removed_.count());
  EXPECT_EQ(0, changed_.count());
}

TEST_F(RemoteDeviceListerTest, UnpairedRemotesAreRemoved) {
  remotes_ << Remote("a", "Pixel 9") << Remote("b", "iPhone 17");
  lister_.Update(remotes_);

  remotes_.removeFirst();
  lister_.Update(remotes_);
  ASSERT_EQ(1, removed_.count());
  EXPECT_EQ(RemoteDeviceLister::UniqueId("a"), removed_[0][0].toString());
  EXPECT_EQ(QStringList({RemoteDeviceLister::UniqueId("b")}),
            lister_.DeviceUniqueIDs());
  EXPECT_EQ(QString(),
            lister_.MakeFriendlyName(RemoteDeviceLister::UniqueId("a")));
}

TEST_F(RemoteDeviceListerTest, ForgettingUnpairsByDeviceId) {
  remotes_ << Remote("a", "Pixel 9");
  lister_.Update(remotes_);

  lister_.Forget(RemoteDeviceLister::UniqueId("a"));
  EXPECT_EQ(QStringList({"a"}), forgotten_);

  // Not a remote's.
  lister_.Forget("/dev/sdb1");
  EXPECT_EQ(QStringList({"a"}), forgotten_);
}

}  // namespace
