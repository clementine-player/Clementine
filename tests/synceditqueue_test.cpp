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

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

namespace {

const char kRuleId[] = "rule_3f2c9a1e-0000-4000-8000-000000000001";

cpb::remote::SyncEdit RemoveRule() {
  cpb::remote::SyncEdit edit;
  edit.set_kind(cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE);
  edit.set_rule_id(kRuleId);
  edit.set_base_revision(2);
  return edit;
}

cpb::remote::SyncEdit AddAlbum(const std::string& title) {
  cpb::remote::SyncEdit edit;
  edit.set_kind(cpb::remote::SYNC_EDIT_KIND_ADD_RULE);
  cpb::remote::SyncRuleState* rule = edit.mutable_rule();
  rule->set_source_id("library/album/Radiohead/" + title);
  rule->set_title(title);
  rule->set_kind(cpb::remote::SYNC_SOURCE_KIND_ALBUM);
  return edit;
}

cpb::remote::RequestReportSyncEditsResult Result(
    const QString& edit_id, cpb::remote::SyncEditOutcome outcome) {
  cpb::remote::RequestReportSyncEditsResult results;
  cpb::remote::SyncEditResult* result = results.add_results();
  result->set_edit_id(edit_id.toStdString());
  result->set_outcome(outcome);
  return results;
}

class SyncEditQueueTest : public ::testing::Test {
 protected:
  QTemporaryDir dir_;
};

TEST_F(SyncEditQueueTest, GivesEditsPrefixedIds) {
  SyncEditQueue queue(dir_.path());
  const QString id = queue.Add("abc", RemoveRule());
  EXPECT_TRUE(id.startsWith("edit_"));
  EXPECT_EQ(QString("edit_").size() + 36, id.size());
  EXPECT_NE(id, queue.Add("abc", RemoveRule()));
}

TEST_F(SyncEditQueueTest, KeepsEditsInOrder) {
  SyncEditQueue queue(dir_.path());
  queue.Add("abc", AddAlbum("OK Computer"));
  queue.Add("abc", AddAlbum("Kid A"));
  queue.Add("def", RemoveRule());

  const QList<cpb::remote::SyncEdit> pending = queue.Pending("abc");
  ASSERT_EQ(2, pending.size());
  EXPECT_EQ("OK Computer", pending[0].rule().title());
  EXPECT_EQ("Kid A", pending[1].rule().title());
  EXPECT_EQ(1, queue.Pending("def").size());
}

TEST_F(SyncEditQueueTest, KeepsEditsAcrossRestarts) {
  QString id;
  {
    SyncEditQueue queue(dir_.path());
    id = queue.Add("abc", RemoveRule());
    queue.Add("abc", AddAlbum("Kid A"));
    queue.TakeResults(
        "abc", Result(id, cpb::remote::SYNC_EDIT_OUTCOME_CHANGED_ON_CLIENT));
  }
  SyncEditQueue queue(dir_.path());
  ASSERT_EQ(1, queue.Pending("abc").size());
  EXPECT_EQ("Kid A", queue.Pending("abc")[0].rule().title());
  const QList<cpb::remote::NotAppliedSyncEdit> not_applied =
      queue.NotAppliedEdits("abc");
  ASSERT_EQ(1, not_applied.size());
  EXPECT_EQ(id.toStdString(), not_applied[0].edit().edit_id());
  EXPECT_EQ(kRuleId, not_applied[0].edit().rule_id());
  EXPECT_EQ(cpb::remote::SYNC_EDIT_OUTCOME_CHANGED_ON_CLIENT,
            not_applied[0].outcome());
}

TEST_F(SyncEditQueueTest, AppliedEditsLeaveNothingBehind) {
  SyncEditQueue queue(dir_.path());
  const QString id = queue.Add("abc", RemoveRule());
  ASSERT_TRUE(QFile::exists(dir_.filePath("abc.syncedits")));

  EXPECT_TRUE(queue.TakeResults(
      "abc", Result(id, cpb::remote::SYNC_EDIT_OUTCOME_APPLIED)));
  EXPECT_TRUE(queue.Pending("abc").isEmpty());
  EXPECT_TRUE(queue.NotAppliedEdits("abc").isEmpty());
  EXPECT_FALSE(QFile::exists(dir_.filePath("abc.syncedits")));
}

TEST_F(SyncEditQueueTest, IgnoresResultsForOtherEdits) {
  SyncEditQueue queue(dir_.path());
  queue.Add("abc", RemoveRule());
  EXPECT_FALSE(queue.TakeResults(
      "abc", Result("edit_unknown", cpb::remote::SYNC_EDIT_OUTCOME_APPLIED)));
  EXPECT_EQ(1, queue.Pending("abc").size());
  // An answer again for an edit already taken changes nothing.
  const QString id = queue.Pending("abc")[0].edit_id().c_str();
  EXPECT_TRUE(queue.TakeResults(
      "abc", Result(id, cpb::remote::SYNC_EDIT_OUTCOME_REFUSED)));
  EXPECT_FALSE(queue.TakeResults(
      "abc", Result(id, cpb::remote::SYNC_EDIT_OUTCOME_REFUSED)));
  EXPECT_EQ(1, queue.NotAppliedEdits("abc").size());
}

TEST_F(SyncEditQueueTest, CancelsEdits) {
  SyncEditQueue queue(dir_.path());
  const QString first = queue.Add("abc", AddAlbum("OK Computer"));
  queue.Add("abc", AddAlbum("Kid A"));
  EXPECT_TRUE(queue.Cancel("abc", first));
  EXPECT_FALSE(queue.Cancel("abc", first));
  ASSERT_EQ(1, queue.Pending("abc").size());
  EXPECT_EQ("Kid A", queue.Pending("abc")[0].rule().title());
}

TEST_F(SyncEditQueueTest, KeepsTheNewestNotAppliedEdits) {
  SyncEditQueue queue(dir_.path());
  cpb::remote::RequestReportSyncEditsResult results;
  for (int i = 0; i < SyncEditQueue::kMaxNotApplied + 5; ++i) {
    const QString id = queue.Add("abc", AddAlbum("Album " + std::to_string(i)));
    cpb::remote::SyncEditResult* result = results.add_results();
    result->set_edit_id(id.toStdString());
    result->set_outcome(cpb::remote::SYNC_EDIT_OUTCOME_ALREADY_KEPT);
  }
  EXPECT_TRUE(queue.TakeResults("abc", results));

  const QList<cpb::remote::NotAppliedSyncEdit> not_applied =
      queue.NotAppliedEdits("abc");
  ASSERT_EQ(SyncEditQueue::kMaxNotApplied, not_applied.size());
  EXPECT_EQ("Album 5", not_applied.first().edit().rule().title());
  EXPECT_EQ("Album 24", not_applied.last().edit().rule().title());

  queue.ClearNotApplied("abc");
  EXPECT_TRUE(queue.NotAppliedEdits("abc").isEmpty());
  EXPECT_FALSE(QFile::exists(dir_.filePath("abc.syncedits")));
}

TEST_F(SyncEditQueueTest, RemovesDevices) {
  SyncEditQueue queue(dir_.path());
  queue.Add("abc", RemoveRule());
  queue.Add("def", RemoveRule());
  queue.Add("ghi", RemoveRule());

  queue.Remove("abc");
  EXPECT_TRUE(queue.Pending("abc").isEmpty());
  EXPECT_FALSE(QFile::exists(dir_.filePath("abc.syncedits")));

  queue.RemoveAllExcept(QStringList() << "ghi");
  EXPECT_TRUE(queue.Pending("def").isEmpty());
  EXPECT_FALSE(QFile::exists(dir_.filePath("def.syncedits")));
  EXPECT_EQ(1, queue.Pending("ghi").size());
}

TEST_F(SyncEditQueueTest, RefusesNamesThatArentDeviceIds) {
  SyncEditQueue queue(dir_.path());
  EXPECT_TRUE(queue.Add("../abc", RemoveRule()).isEmpty());
  EXPECT_TRUE(queue.Pending("../abc").isEmpty());
  EXPECT_TRUE(QDir(dir_.path()).entryList(QDir::Files).isEmpty());
}

TEST_F(SyncEditQueueTest, ACorruptFileCountsAsNoEdits) {
  QFile file(dir_.filePath("abc.syncedits"));
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write("\xff\xff\xff not a proto");
  file.close();

  SyncEditQueue queue(dir_.path());
  EXPECT_TRUE(queue.Pending("abc").isEmpty());
  EXPECT_FALSE(queue.Add("abc", RemoveRule()).isEmpty());
  EXPECT_EQ(1, queue.Pending("abc").size());
}

}  // namespace
