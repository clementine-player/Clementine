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

#include "devices/syncedmusicdialog.h"

#include <gtest/gtest.h>

#include "remotecontrolmessages.pb.h"
#include "synceditqueue.pb.h"

namespace {

cpb::remote::SyncRuleState* AddRule(cpb::remote::RequestReportSyncState* state,
                                    const std::string& id,
                                    const std::string& title,
                                    std::initializer_list<std::string> keys) {
  cpb::remote::SyncRuleState* rule = state->add_rules();
  rule->set_rule_id(id);
  rule->set_revision(3);
  rule->set_title(title);
  rule->set_kind(cpb::remote::SYNC_SOURCE_KIND_ALBUM);
  rule->set_refresh(cpb::remote::SYNC_REFRESH_NEVER);
  for (const std::string& key : keys) rule->add_item_keys(key);
  return rule;
}

void AddItem(cpb::remote::RequestReportSyncState* state, const std::string& key,
             qint64 size) {
  cpb::remote::SyncItemState* item = state->add_items();
  item->set_item_key(key);
  item->set_size_bytes(size);
}

cpb::remote::SyncEdit Edit(const std::string& edit_id,
                           cpb::remote::SyncEditKind kind,
                           const std::string& rule_id = "") {
  cpb::remote::SyncEdit edit;
  edit.set_edit_id(edit_id);
  edit.set_kind(kind);
  if (!rule_id.empty()) edit.set_rule_id(rule_id);
  return edit;
}

class SyncedMusicRowsTest : public ::testing::Test {
 protected:
  SyncedMusicRowsTest() {
    kept_.device_id = "AAAA";
    kept_.reported = true;
    AddRule(&kept_.state, "rule_a", "OK Computer", {"library/1", "library/2"});
    AddRule(&kept_.state, "rule_b", "Kid A", {"library/2", "library/3"})
        ->set_last_synced_msec(1700000000000);
    AddItem(&kept_.state, "library/1", 100);
    AddItem(&kept_.state, "library/2", 20);
    AddItem(&kept_.state, "library/3", 3);
  }

  RemoteSyncedMusic kept_;
};

TEST_F(SyncedMusicRowsTest, RulesComeInTheRemotesOrder) {
  const QList<SyncedMusicRow> rows = SyncedMusicRows(kept_);
  ASSERT_EQ(2, rows.size());

  EXPECT_EQ("rule_a", rows[0].rule_id);
  EXPECT_EQ("OK Computer", rows[0].title);
  EXPECT_EQ(3, rows[0].revision);
  EXPECT_EQ(2, rows[0].songs);
  EXPECT_EQ(120, rows[0].bytes);
  EXPECT_FALSE(rows[0].last_synced.isValid());
  EXPECT_EQ(SyncedMusicRow::Change::kNone, rows[0].change);

  EXPECT_EQ("rule_b", rows[1].rule_id);
  EXPECT_EQ(23, rows[1].bytes);
  EXPECT_EQ(1700000000000, rows[1].last_synced.toMSecsSinceEpoch());
}

TEST_F(SyncedMusicRowsTest, WaitingChangesMarkTheirRules) {
  kept_.pending << Edit("edit_1", cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE,
                        "rule_b");
  cpb::remote::SyncEdit change =
      Edit("edit_2", cpb::remote::SYNC_EDIT_KIND_CHANGE_RULE, "rule_a");
  change.mutable_rule()->set_refresh(cpb::remote::SYNC_REFRESH_ON_CONNECT);
  change.mutable_rule()->set_limit_items(5);
  kept_.pending << change;

  const QList<SyncedMusicRow> rows = SyncedMusicRows(kept_);
  ASSERT_EQ(2, rows.size());
  EXPECT_EQ(SyncedMusicRow::Change::kChanging, rows[0].change);
  EXPECT_EQ("edit_2", rows[0].edit_id);
  EXPECT_EQ(cpb::remote::SYNC_REFRESH_ON_CONNECT, rows[0].settings.refresh());
  EXPECT_EQ(5, rows[0].settings.limit_items());
  EXPECT_EQ(SyncedMusicRow::Change::kRemoving, rows[1].change);
  EXPECT_EQ("edit_1", rows[1].edit_id);
}

TEST_F(SyncedMusicRowsTest, RulesBeingAddedComeLast) {
  cpb::remote::SyncEdit add =
      Edit("edit_3", cpb::remote::SYNC_EDIT_KIND_ADD_RULE);
  add.mutable_rule()->set_title("Amnesiac");
  add.mutable_rule()->set_kind(cpb::remote::SYNC_SOURCE_KIND_ALBUM);
  kept_.pending << add;

  const QList<SyncedMusicRow> rows = SyncedMusicRows(kept_);
  ASSERT_EQ(3, rows.size());
  EXPECT_EQ("Amnesiac", rows[2].title);
  EXPECT_TRUE(rows[2].rule_id.isEmpty());
  EXPECT_EQ(-1, rows[2].songs);
  EXPECT_EQ(SyncedMusicRow::Change::kAdding, rows[2].change);
  EXPECT_EQ("edit_3", rows[2].edit_id);
}

TEST_F(SyncedMusicRowsTest, ChangesToRulesItNoLongerHasAreLeftOut) {
  kept_.pending << Edit("edit_1", cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE,
                        "rule_gone");
  const QList<SyncedMusicRow> rows = SyncedMusicRows(kept_);
  ASSERT_EQ(2, rows.size());
  EXPECT_EQ(SyncedMusicRow::Change::kNone, rows[0].change);
  EXPECT_EQ(SyncedMusicRow::Change::kNone, rows[1].change);
}

TEST_F(SyncedMusicRowsTest, NotAppliedChangesNameTheRule) {
  cpb::remote::NotAppliedSyncEdit not_applied;
  *not_applied.mutable_edit() =
      Edit("edit_1", cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE, "rule_b");
  not_applied.set_outcome(cpb::remote::SYNC_EDIT_OUTCOME_CHANGED_ON_CLIENT);
  EXPECT_EQ(
      "Kid A was changed on the device first, so your change wasn't made.",
      NotAppliedText(not_applied, kept_.state));

  not_applied.mutable_edit()->set_rule_id("rule_gone");
  not_applied.set_outcome(cpb::remote::SYNC_EDIT_OUTCOME_RULE_GONE);
  EXPECT_EQ("The device didn't make one of your changes.",
            NotAppliedText(not_applied, kept_.state));

  not_applied.mutable_edit()->mutable_rule()->set_title("Amnesiac");
  EXPECT_EQ(
      "Amnesiac is no longer kept on the device, so your change wasn't made.",
      NotAppliedText(not_applied, kept_.state));
}

TEST_F(SyncedMusicRowsTest, OnlyRemotesThatSayTheyTakeChangesCanBeEdited) {
  EXPECT_FALSE(TakesSyncEdits(kept_));
  kept_.state.add_features(cpb::remote::CLIENT_SYNC_FEATURE_EDITS);
  EXPECT_TRUE(TakesSyncEdits(kept_));
}

}  // namespace
