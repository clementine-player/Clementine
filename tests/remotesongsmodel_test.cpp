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

#include "devices/remotesongsmodel.h"

#include <gtest/gtest.h>

#include <QAbstractItemModelTester>
#include <QMimeData>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <memory>

#include "core/mergedproxymodel.h"
#include "core/timeconstants.h"
#include "library/librarymodel.h"
#include "networkremote/sync/syncsong.h"
#include "playlist/songmimedata.h"
#include "test_utils.h"

namespace {

Song LibrarySong(int id, const QString& title, const QString& artist,
                 const QString& album, int track) {
  Song song;
  song.Init(title, artist, album, 180 * kNsecPerSec);
  song.set_id(id);
  song.set_track(track);
  song.set_url(QUrl::fromLocalFile("/music/" + QString::number(id) + ".ogg"));
  return song;
}

class RemoteSongsModelTest : public ::testing::Test {
 protected:
  RemoteSongsModelTest()
      : model_(nullptr, nullptr),
        tester_(&model_,
                QAbstractItemModelTester::FailureReportingMode::Fatal) {
    // As the Devices tab has it.
    sorted_.setSourceModel(&model_);
    sorted_.setSortRole(LibraryModel::Role_SortText);
    sorted_.setDynamicSortFilter(true);
    sorted_.sort(0);
    devices_.appendRow(new QStandardItem("Pixel 9"));
    merged_.setSourceModel(&devices_);
    merged_.AddSubModel(devices_.index(0, 0), &sorted_);

    library_
        << LibrarySong(1, "Menuet", "Claude Debussy", "Suite bergamasque", 2)
        << LibrarySong(2, "Prélude", "Claude Debussy", "Suite bergamasque", 1)
        << LibrarySong(3, "Aria", "Johann Sebastian Bach",
                       "Goldberg Variations", 1)
        << LibrarySong(4, "Arabesque No. 1", "Claude Debussy", "Arabesques", 1);
  }

  cpb::remote::SyncItemState* Keep(
      const std::string& item_key,
      cpb::remote::SyncItemHold hold = cpb::remote::SYNC_ITEM_HOLD_RULES) {
    cpb::remote::SyncItemState* item = music_.state.add_items();
    item->set_item_key(item_key);
    item->set_hold(hold);
    return item;
  }

  void AddRule(const std::string& rule_id, const std::string& title,
               const std::vector<std::string>& item_keys) {
    cpb::remote::SyncRuleState* rule = music_.state.add_rules();
    rule->set_rule_id(rule_id);
    rule->set_title(title);
    for (const std::string& item_key : item_keys) rule->add_item_keys(item_key);
  }

  void Show() {
    model_.SetMusic(music_);
    model_.Show(library_);
  }

  // What's shown under the device, a line for each row, indented.
  QStringList Shown(const QModelIndex& parent, const QString& indent = "") {
    QStringList ret;
    for (int i = 0; i < merged_.rowCount(parent); ++i) {
      const QModelIndex index = merged_.index(i, 0, parent);
      ret << indent + index.data().toString();
      ret << Shown(index, indent + "  ");
    }
    return ret;
  }
  QStringList Shown() { return Shown(merged_.index(0, 0, QModelIndex())); }

  // The row shown as |text|.
  QModelIndex Find(const QString& text) {
    const QModelIndexList found =
        model_.match(model_.index(0, 0), Qt::DisplayRole, text, 1,
                     Qt::MatchExactly | Qt::MatchRecursive);
    return found.isEmpty() ? QModelIndex() : found[0];
  }

  RemoteSyncedMusic music_;
  SongList library_;
  RemoteSongsModel model_;
  QAbstractItemModelTester tester_;
  QSortFilterProxyModel sorted_;
  QStandardItemModel devices_;
  MergedProxyModel merged_;
};

TEST_F(RemoteSongsModelTest, ListsSongsByArtistAndAlbum) {
  Keep("library/1");
  Keep("library/2");
  Keep("library/3");
  Keep("library/4");
  Show();

  EXPECT_EQ(QStringList({"Claude Debussy", "  Arabesques",
                         "    Arabesque No. 1", "  Suite bergamasque",
                         "    Prélude", "    Menuet", "Johann Sebastian Bach",
                         "  Goldberg Variations", "    Aria"}),
            Shown());
}

TEST_F(RemoteSongsModelTest, CountsSongsNoLongerInTheLibrary) {
  Keep("library/3");
  Keep("library/50");
  Show();
  EXPECT_EQ(QStringList({"Johann Sebastian Bach", "  Goldberg Variations",
                         "    Aria", "1 song no longer in your library"}),
            Shown());
  EXPECT_TRUE(
      model_.Songs({Find("1 song no longer in your library")}).isEmpty());

  Keep("library/51");
  Show();
  EXPECT_EQ("2 songs no longer in your library", Shown().last());

  music_.state.clear_items();
  Show();
  EXPECT_TRUE(Shown().isEmpty());
}

TEST_F(RemoteSongsModelTest, NamesSongsFromElsewhereAsTheRemoteDoes) {
  Song episode;
  episode.set_url(QUrl("https://example.com/a%20b.mp3?x=1&y=%26"));
  const QString item_key = SyncSong::ItemKey(episode);
  cpb::remote::SyncItemState* item = Keep(item_key.toStdString());
  item->mutable_song()->set_title("Episode 1");
  item->mutable_song()->set_artist("A podcast");
  item->mutable_song()->set_length(60);
  Show();

  EXPECT_EQ(QStringList({"A podcast", "  Unknown", "    Episode 1"}), Shown());
  const SongList songs = model_.Songs({Find("Episode 1")});
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(episode.url(), songs[0].url());
  EXPECT_EQ(60 * kNsecPerSec, songs[0].length_nanosec());
}

TEST_F(RemoteSongsModelTest, KeepsTheRowsThatStay) {
  Keep("library/1");
  Keep("library/3");
  Show();
  const QPersistentModelIndex debussy(
      merged_.index(0, 0, merged_.index(0, 0, QModelIndex())));
  ASSERT_EQ("Claude Debussy", debussy.data().toString());

  // Bach goes, and Debussy gets another song.
  music_.state.clear_items();
  Keep("library/1");
  Keep("library/2");
  Show();
  EXPECT_TRUE(debussy.isValid());
  EXPECT_EQ("Claude Debussy", debussy.data().toString());
  EXPECT_EQ(QStringList({"Claude Debussy", "  Suite bergamasque", "    Prélude",
                         "    Menuet"}),
            Shown());

  // Reporting the same again changes nothing.
  QSignalSpy inserted(&model_, &QAbstractItemModel::rowsInserted);
  QSignalSpy removed(&model_, &QAbstractItemModel::rowsRemoved);
  Show();
  EXPECT_EQ(0, inserted.count());
  EXPECT_EQ(0, removed.count());
}

TEST_F(RemoteSongsModelTest, MovesASongWhoseTagsChanged) {
  Keep("library/3");
  Show();
  library_[2].set_artist("Glenn Gould");
  Show();
  EXPECT_EQ(QStringList({"Glenn Gould", "  Goldberg Variations", "    Aria"}),
            Shown());
}

TEST_F(RemoteSongsModelTest, SaysWhyItKeepsSongs) {
  Keep("library/1");
  Keep("library/2", cpb::remote::SYNC_ITEM_HOLD_PINNED);
  Keep("library/3");
  AddRule("rule_a", "Suite bergamasque", {"library/1", "library/2"});
  AddRule("rule_b", "Slow evenings", {"library/1"});
  AddRule("rule_c", "Goldberg Variations", {"library/3"});
  Show();

  RemoteSongsModel::Reasons reasons = model_.ReasonsFor({Find("Menuet")});
  ASSERT_EQ(2, reasons.rules.size());
  EXPECT_EQ("rule_a", reasons.rules[0].id);
  EXPECT_EQ("Suite bergamasque", reasons.rules[0].title);
  EXPECT_EQ("rule_b", reasons.rules[1].id);
  EXPECT_FALSE(reasons.downloaded_there);

  // All of the artist's songs.
  reasons = model_.ReasonsFor({Find("Claude Debussy")});
  EXPECT_EQ(2, reasons.rules.size());
  EXPECT_TRUE(reasons.downloaded_there);
}

TEST_F(RemoteSongsModelTest, PlaysSongsInTheOrderShown) {
  Keep("library/1");
  Keep("library/2");
  Keep("library/4");
  Show();

  // An album and a song that's in it, as when both are selected.
  const std::unique_ptr<QMimeData> data(
      sorted_.mimeData({sorted_.mapFromSource(Find("Claude Debussy")),
                        sorted_.mapFromSource(Find("Menuet"))}));
  const SongMimeData* songs = qobject_cast<const SongMimeData*>(data.get());
  ASSERT_TRUE(songs);
  ASSERT_EQ(3, songs->songs.size());
  EXPECT_EQ("Arabesque No. 1", songs->songs[0].title());
  EXPECT_EQ("Prélude", songs->songs[1].title());
  EXPECT_EQ("Menuet", songs->songs[2].title());
  EXPECT_EQ(3, songs->urls().size());
}

}  // namespace
