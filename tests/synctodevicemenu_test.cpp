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

#include "devices/synctodevicemenu.h"

#include <gtest/gtest.h>

#include <QStringList>

namespace {

PairedRemote Remote(const QString& device_id, const QString& name,
                    bool takes_sync_edits) {
  PairedRemote remote;
  remote.device_id = device_id;
  remote.name = name;
  remote.takes_sync_edits = takes_sync_edits;
  return remote;
}

cpb::remote::SyncSource Playlist(int id, const std::string& title) {
  cpb::remote::SyncSource source;
  source.set_source_id("playlist/" + std::to_string(id));
  source.set_title(title);
  source.set_kind(cpb::remote::SYNC_SOURCE_KIND_PLAYLIST);
  return source;
}

class SyncToDeviceMenuTest : public ::testing::Test {
 protected:
  SyncToDeviceMenuTest()
      : menu_([this](const QString& device_id,
                     const cpb::remote::SyncEdit& edit) {
          devices_ << device_id;
          edits_ << edit;
        }) {}

  QStringList devices_;
  QList<cpb::remote::SyncEdit> edits_;
  SyncToDeviceMenu menu_;
};

TEST_F(SyncToDeviceMenuTest, ListsTheRemotesThatTakeChanges) {
  menu_.SetRemotes({Remote("a", "Pixel 9", true),
                    Remote("b", "Old phone", false),
                    Remote("c", "iPhone 17", true)});
  menu_.Prepare(true, []() { return QList<cpb::remote::SyncSource>(); });

  EXPECT_TRUE(menu_.HasDevices());
  EXPECT_TRUE(menu_.menuAction()->isVisible());
  ASSERT_EQ(2, menu_.actions().size());
  EXPECT_EQ("Pixel 9", menu_.actions()[0]->text());
  EXPECT_EQ("iPhone 17", menu_.actions()[1]->text());
}

TEST_F(SyncToDeviceMenuTest, IsHiddenWithNothingToSyncOrNowhereToSyncTo) {
  const auto sources = []() { return QList<cpb::remote::SyncSource>(); };
  EXPECT_FALSE(menu_.menuAction()->isVisible());

  menu_.SetRemotes({Remote("b", "Old phone", false)});
  menu_.Prepare(true, sources);
  EXPECT_FALSE(menu_.HasDevices());
  EXPECT_FALSE(menu_.menuAction()->isVisible());

  menu_.SetRemotes({Remote("a", "Pixel 9", true)});
  menu_.Prepare(true, sources);
  EXPECT_TRUE(menu_.menuAction()->isVisible());
  menu_.Prepare(false, sources);
  EXPECT_FALSE(menu_.menuAction()->isVisible());
}

TEST_F(SyncToDeviceMenuTest, CanBeDisabledWithNothingToSync) {
  const auto sources = []() { return QList<cpb::remote::SyncSource>(); };
  const auto disabled = SyncToDeviceMenu::NothingToSync::Disabled;

  // Still hidden with nowhere to sync to.
  menu_.SetRemotes({Remote("b", "Old phone", false)});
  menu_.Prepare(false, sources, disabled);
  EXPECT_FALSE(menu_.menuAction()->isVisible());

  menu_.SetRemotes({Remote("a", "Pixel 9", true)});
  menu_.Prepare(false, sources, disabled);
  EXPECT_TRUE(menu_.menuAction()->isVisible());
  EXPECT_FALSE(menu_.menuAction()->isEnabled());

  menu_.Prepare(true, sources, disabled);
  EXPECT_TRUE(menu_.menuAction()->isVisible());
  EXPECT_TRUE(menu_.menuAction()->isEnabled());
}

TEST_F(SyncToDeviceMenuTest, ChoosingARemoteAddsEachSourceOnce) {
  menu_.SetRemotes(
      {Remote("a", "Pixel 9", true), Remote("c", "iPhone 17", true)});
  menu_.Prepare(true, []() {
    return QList<cpb::remote::SyncSource>({Playlist(1, "Road trip"),
                                           Playlist(2, "Party"),
                                           Playlist(1, "Road trip")});
  });
  menu_.actions()[1]->trigger();

  EXPECT_EQ(QStringList({"c", "c"}), devices_);
  ASSERT_EQ(2, edits_.size());
  EXPECT_EQ(cpb::remote::SYNC_EDIT_KIND_ADD_RULE, edits_[0].kind());
  EXPECT_EQ("playlist/1", edits_[0].rule().source_id());
  EXPECT_EQ("Road trip", edits_[0].rule().title());
  EXPECT_EQ(cpb::remote::SYNC_SOURCE_KIND_PLAYLIST, edits_[0].rule().kind());
  EXPECT_FALSE(edits_[0].rule().has_refresh());
  EXPECT_EQ("playlist/2", edits_[1].rule().source_id());
}

}  // namespace
