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

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>

namespace {

const QDateTime kReportedAt =
    QDateTime::fromString("2026-12-20T15:00:00Z", Qt::ISODate);

cpb::remote::RequestReportSyncState State(int songs, qint64 song_bytes) {
  cpb::remote::RequestReportSyncState state;
  cpb::remote::SyncRuleState* rule = state.add_rules();
  rule->set_rule_id("rule_3f2c9a1e-0000-4000-8000-000000000001");
  rule->set_revision(1);
  rule->set_source_id("library/album/Radiohead/OK Computer");
  rule->set_title("OK Computer");
  rule->set_kind(cpb::remote::SYNC_SOURCE_KIND_ALBUM);
  rule->set_refresh(cpb::remote::SYNC_REFRESH_NEVER);
  for (int i = 0; i < songs; ++i) {
    const std::string key = "library/" + std::to_string(i + 1);
    rule->add_item_keys(key);
    cpb::remote::SyncItemState* item = state.add_items();
    item->set_item_key(key);
    item->set_version("1");
    item->set_size_bytes(song_bytes);
    item->set_hold(cpb::remote::SYNC_ITEM_HOLD_RULES);
  }
  return state;
}

class SyncStateStoreTest : public ::testing::Test {
 protected:
  QTemporaryDir dir_;
};

TEST_F(SyncStateStoreTest, KeepsTheLastReport) {
  SyncStateStore store(dir_.path());
  ASSERT_TRUE(store.Put("abc", State(3, 100), kReportedAt));
  ASSERT_TRUE(store.Put("abc", State(2, 100), kReportedAt));

  cpb::remote::RequestReportSyncState state;
  ASSERT_TRUE(store.Get("abc", &state));
  EXPECT_EQ(2, state.items_size());
  EXPECT_EQ("OK Computer", state.rules(0).title());
}

TEST_F(SyncStateStoreTest, SummarizesTheReport) {
  SyncStateStore store(dir_.path());
  cpb::remote::RequestReportSyncState state = State(3, 100);
  state.mutable_storage()->set_free_bytes(5000);
  ASSERT_TRUE(store.Put("abc", state, kReportedAt));

  SyncStateStore::Summary summary;
  ASSERT_TRUE(store.GetSummary("abc", &summary));
  EXPECT_EQ(3, summary.songs);
  EXPECT_EQ(1, summary.rules);
  // Without used_bytes, the songs' sizes.
  EXPECT_EQ(300, summary.used_bytes);
  EXPECT_EQ(5000, summary.free_bytes);
  EXPECT_EQ(kReportedAt, summary.reported_at);

  state.mutable_storage()->set_used_bytes(450);
  state.mutable_storage()->clear_free_bytes();
  ASSERT_TRUE(store.Put("abc", state, kReportedAt));
  ASSERT_TRUE(store.GetSummary("abc", &summary));
  EXPECT_EQ(450, summary.used_bytes);
  EXPECT_EQ(-1, summary.free_bytes);
}

TEST_F(SyncStateStoreTest, ReportsOutliveTheStore) {
  ASSERT_TRUE(
      SyncStateStore(dir_.path()).Put("abc", State(3, 100), kReportedAt));

  SyncStateStore store(dir_.path());
  SyncStateStore::Summary summary;
  ASSERT_TRUE(store.GetSummary("abc", &summary));
  EXPECT_EQ(3, summary.songs);
  EXPECT_EQ(kReportedAt, summary.reported_at);
}

TEST_F(SyncStateStoreTest, NoReportNoState) {
  SyncStateStore store(dir_.path());
  SyncStateStore::Summary summary;
  EXPECT_FALSE(store.GetSummary("abc", &summary));
}

TEST_F(SyncStateStoreTest, OnlyDeviceIdsNameFiles) {
  SyncStateStore store(dir_.path());
  EXPECT_FALSE(store.Put("../abc", State(1, 100), kReportedAt));
  EXPECT_FALSE(store.Put("", State(1, 100), kReportedAt));
}

TEST_F(SyncStateStoreTest, ForgottenRemotesLoseTheirState) {
  SyncStateStore store(dir_.path());
  ASSERT_TRUE(store.Put("a", State(1, 100), kReportedAt));
  ASSERT_TRUE(store.Put("b", State(1, 100), kReportedAt));
  ASSERT_TRUE(store.Put("c", State(1, 100), kReportedAt));

  store.Remove("a");
  store.RemoveAllExcept({"b"});

  SyncStateStore::Summary summary;
  EXPECT_FALSE(store.GetSummary("a", &summary));
  EXPECT_TRUE(store.GetSummary("b", &summary));
  EXPECT_FALSE(store.GetSummary("c", &summary));
  EXPECT_FALSE(SyncStateStore(dir_.path()).GetSummary("c", &summary));
}

TEST_F(SyncStateStoreTest, ACorruptFileIsNoState) {
  {
    QFile file(dir_.path() + "/abc.syncstate");
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("not a sync state");
  }
  SyncStateStore store(dir_.path());
  SyncStateStore::Summary summary;
  EXPECT_FALSE(store.GetSummary("abc", &summary));
}

}  // namespace
