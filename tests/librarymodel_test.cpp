/* This file is part of Clementine.
   Copyright 2010, David Sansome <me@davidsansome.com>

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

#include "library/librarymodel.h"

#include <QPixmap>
#include <QPixmapCache>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QThread>
#include <QtDebug>
#include <atomic>
#include <memory>

#include "core/database.h"
#include "gtest/gtest.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "library/librarysyncsource.h"
#include "networkremote/sync/syncsourceid.h"
#include "test_utils.h"

namespace {

class LibraryModelTest : public ::testing::Test {
 protected:
  void SetUp() {
    database_.reset(new MemoryDatabase(nullptr));
    backend_.reset(new LibraryBackend);
    backend_->Init(database_.get(), Library::kSongsTable, Library::kDirsTable,
                   Library::kSubdirsTable, Library::kFtsTable);
    model_.reset(new LibraryModel(backend_, nullptr));

    added_dir_ = false;

    model_sorted_.reset(new QSortFilterProxyModel);
    model_sorted_->setSourceModel(model_.get());
    model_sorted_->setSortRole(LibraryModel::Role_SortText);
    model_sorted_->setDynamicSortFilter(true);
    model_sorted_->sort(0);
  }

  Song AddSong(Song song) {
    song.set_directory_id(1);
    if (song.mtime() == -1) song.set_mtime(1);
    if (song.ctime() == -1) song.set_ctime(1);
    if (song.url().isEmpty()) song.set_url(QUrl("file:///tmp/foo"));
    if (song.filesize() == -1) song.set_filesize(1);

    if (!added_dir_) {
      backend_->AddDirectory("/tmp");
      added_dir_ = true;
    }

    backend_->AddOrUpdateSongs(SongList() << song);
    return song;
  }

  Song AddSong(const QString& title, const QString& artist,
               const QString& album, int length) {
    Song song;
    song.Init(title, artist, album, length);
    return AddSong(song);
  }

  // The child of |parent| shown as |text|, fetching its children.
  QModelIndex Child(const QModelIndex& parent, const QString& text) {
    model_->fetchMore(parent);
    for (int i = 0; i < model_->rowCount(parent); ++i) {
      const QModelIndex index = model_->index(i, 0, parent);
      if (index.data().toString() == text) {
        model_->fetchMore(index);
        return index;
      }
    }
    return QModelIndex();
  }

  std::unique_ptr<Database> database_;
  std::shared_ptr<LibraryBackend> backend_;
  std::unique_ptr<LibraryModel> model_;
  std::unique_ptr<QSortFilterProxyModel> model_sorted_;

  bool added_dir_;
};

TEST_F(LibraryModelTest, Initialisation) {
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));
}

TEST_F(LibraryModelTest, WithInitialArtists) {
  AddSong("Title", "Artist 1", "Album", 123);
  AddSong("Title", "Artist 2", "Album", 123);
  AddSong("Title", "Foo", "Album", 123);
  model_->Init(false);

  ASSERT_EQ(5, model_sorted_->rowCount(QModelIndex()));
  EXPECT_EQ("A", model_sorted_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ("Artist 1",
            model_sorted_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ("Artist 2",
            model_sorted_->index(2, 0, QModelIndex()).data().toString());
  EXPECT_EQ("F", model_sorted_->index(3, 0, QModelIndex()).data().toString());
  EXPECT_EQ("Foo", model_sorted_->index(4, 0, QModelIndex()).data().toString());
}

TEST_F(LibraryModelTest, CompilationAlbums) {
  Song song;
  song.Init("Title", "Artist", "Album", 123);
  song.set_compilation(true);

  AddSong(song);
  model_->Init(false);
  model_->fetchMore(model_->index(0, 0));

  ASSERT_EQ(1, model_->rowCount(QModelIndex()));

  QModelIndex va_index = model_->index(0, 0, QModelIndex());
  EXPECT_EQ("Various artists", va_index.data().toString());
  EXPECT_TRUE(model_->hasChildren(va_index));
  ASSERT_EQ(model_->rowCount(va_index), 1);

  QModelIndex album_index = model_->index(0, 0, va_index);
  EXPECT_EQ(model_->data(album_index).toString(), "Album");
  EXPECT_TRUE(model_->hasChildren(album_index));
}

TEST_F(LibraryModelTest, NumericHeaders) {
  AddSong("Title", "1artist", "Album", 123);
  AddSong("Title", "2artist", "Album", 123);
  AddSong("Title", "0artist", "Album", 123);
  AddSong("Title", "zartist", "Album", 123);
  model_->Init(false);

  ASSERT_EQ(6, model_sorted_->rowCount(QModelIndex()));
  EXPECT_EQ("0-9", model_sorted_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ("0artist",
            model_sorted_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ("1artist",
            model_sorted_->index(2, 0, QModelIndex()).data().toString());
  EXPECT_EQ("2artist",
            model_sorted_->index(3, 0, QModelIndex()).data().toString());
  EXPECT_EQ("Z", model_sorted_->index(4, 0, QModelIndex()).data().toString());
  EXPECT_EQ("zartist",
            model_sorted_->index(5, 0, QModelIndex()).data().toString());
}

TEST_F(LibraryModelTest, MixedCaseHeaders) {
  AddSong("Title", "Artist", "Album", 123);
  AddSong("Title", "artist", "Album", 123);
  model_->Init(false);

  ASSERT_EQ(3, model_sorted_->rowCount(QModelIndex()));
  EXPECT_EQ("A", model_sorted_->index(0, 0, QModelIndex()).data().toString());
  EXPECT_EQ("Artist",
            model_sorted_->index(1, 0, QModelIndex()).data().toString());
  EXPECT_EQ("artist",
            model_sorted_->index(2, 0, QModelIndex()).data().toString());
}

TEST_F(LibraryModelTest, SortTextKeepsLettersInAnyScript) {
  EXPECT_EQ("érik satie", LibraryModel::SortText("Érik Satie"));
  EXPECT_EQ("björk", LibraryModel::SortText("Björk"));
  EXPECT_EQ("кино", LibraryModel::SortText("Кино"));
  EXPECT_EQ("椎名林檎", LibraryModel::SortText("椎名林檎"));
  // Combining marks are kept with the letters they're on.
  EXPECT_EQ("e\u0301rik", LibraryModel::SortText("E\u0301rik"));
  // Punctuation in any script isn't.
  EXPECT_EQ("acdc_ été", LibraryModel::SortText("AC/DC_ «Été…»!"));
}

TEST_F(LibraryModelTest, SortTextTrimsSpacesLeftByPunctuation) {
  EXPECT_EQ("and the mysterians",
            LibraryModel::SortTextForArtist("? and the Mysterians"));
  EXPECT_EQ("band, the", LibraryModel::SortTextForArtist("! The Band"));
  EXPECT_EQ("beatles, the", LibraryModel::SortTextForArtist("The - Beatles"));
  EXPECT_EQ("the", LibraryModel::SortTextForArtist("The !"));
  EXPECT_EQ("unknown", LibraryModel::SortTextForArtist("( Unknown )"));
  EXPECT_EQ("", LibraryModel::SortTextForArtist("!!!"));
  // The space at the start keeps those with no name at the top.
  EXPECT_EQ(" unknown", LibraryModel::SortTextForArtist(""));
  // Spaces inside a name aren't changed.
  EXPECT_EQ("simon  garfunkel",
            LibraryModel::SortTextForArtist("Simon & Garfunkel"));
}

TEST_F(LibraryModelTest, AccentedAndCyrillicArtists) {
  const QString precomposed = "Érik Satie";
  const QString decomposed = "E\u0301tienne";
  for (const QString& artist :
       QStringList({"Кино", "Zebra", decomposed, "Fugazi", "Björk", precomposed,
                    "Eagles", "Blur", "Bzz"})) {
    AddSong("Title", artist, "Album", 123);
  }
  model_->Init(false);

  QStringList rows;
  for (int i = 0; i < model_sorted_->rowCount(); ++i) {
    rows << model_sorted_->index(i, 0).data().toString();
  }
  EXPECT_EQ(
      QStringList({"B", "Björk", "Blur", "Bzz", "E", "Eagles", decomposed,
                   precomposed, "F", "Fugazi", "Z", "Zebra", "К", "Кино"}),
      rows);
}

TEST_F(LibraryModelTest, PunctuationArtistsHaveNoDivider) {
  Song song = AddSong("Title", "!!!", "Album", 123);
  song.set_id(1);
  model_->Init(false);
  ASSERT_EQ(1, model_->rowCount(QModelIndex()));

  const QModelIndex artist = Child(QModelIndex(), "!!!");
  ASSERT_TRUE(artist.isValid());
  ASSERT_TRUE(Child(artist, "Album").isValid());
  backend_->DeleteSongs(SongList() << song);
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));
}

TEST_F(LibraryModelTest, DividersOfLettersWithSeveralParts) {
  // Two accents on one letter, and a letter that's a surrogate pair in UTF-16.
  Song accents = AddSong("Title", "\u1ebe", "Album", 123);
  accents.set_id(1);
  Song surrogates = AddSong("Title", "\U00020000", "Album", 123);
  surrogates.set_id(2);
  model_->Init(false);

  ASSERT_EQ(4, model_->rowCount(QModelIndex()));
  EXPECT_TRUE(Child(QModelIndex(), "E").isValid());
  int surrogate_rows = 0;
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    if (model_->index(i, 0).data().toString() == "\U00020000") ++surrogate_rows;
  }
  EXPECT_EQ(2, surrogate_rows);  // The divider and the artist.

  // The dividers go when their only artists do.
  for (int i = 0; i < model_->rowCount(QModelIndex()); ++i) {
    const QModelIndex artist = model_->index(i, 0);
    model_->fetchMore(artist);
    if (model_->rowCount(artist) > 0) {
      model_->fetchMore(model_->index(0, 0, artist));
    }
  }
  backend_->DeleteSongs(SongList() << accents << surrogates);
  EXPECT_EQ(0, model_->rowCount(QModelIndex()));
}

TEST_F(LibraryModelTest, LetterlikeSymbolsShareTheLettersDivider) {
  AddSong("Title", "\u211d", "Album", 123);
  AddSong("Title", "Ride", "Album", 123);
  model_->Init(false);
  EXPECT_EQ(3, model_->rowCount(QModelIndex()));
  EXPECT_TRUE(Child(QModelIndex(), "R").isValid());
}

TEST_F(LibraryModelTest, UnknownArtists) {
  AddSong("Title", "", "Album", 123);
  model_->Init(false);
  model_->fetchMore(model_->index(0, 0));

  ASSERT_EQ(1, model_->rowCount(QModelIndex()));
  QModelIndex unknown_index = model_->index(0, 0, QModelIndex());
  EXPECT_EQ("Unknown", unknown_index.data().toString());

  ASSERT_EQ(1, model_->rowCount(unknown_index));
  EXPECT_EQ("Album", model_->index(0, 0, unknown_index).data().toString());
}

TEST_F(LibraryModelTest, UnknownAlbums) {
  AddSong("Title", "Artist", "", 123);
  AddSong("Title", "Artist", "Album", 123);
  model_->Init(false);
  model_->fetchMore(model_->index(0, 0));

  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  ASSERT_EQ(2, model_->rowCount(artist_index));

  QModelIndex unknown_album_index = model_->index(0, 0, artist_index);
  QModelIndex real_album_index = model_->index(1, 0, artist_index);

  EXPECT_EQ("Unknown", unknown_album_index.data().toString());
  EXPECT_EQ("Album", real_album_index.data().toString());
}

TEST_F(LibraryModelTest, VariousArtistSongs) {
  SongList songs;
  for (int i = 0; i < 4; ++i) {
    QString n = QString::number(i + 1);
    Song song;
    song.Init("Title " + n, "Artist " + n, "Album", 0);
    songs << song;
  }

  // Different ways of putting songs in "Various Artist".  Make sure they all
  // work
  songs[0].set_sampler(true);
  songs[1].set_compilation(true);
  songs[2].set_forced_compilation_on(true);
  songs[3].set_sampler(true);
  songs[3].set_artist("Various Artists");

  for (int i = 0; i < 4; ++i) AddSong(songs[i]);
  model_->Init(false);

  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  model_->fetchMore(artist_index);
  ASSERT_EQ(1, model_->rowCount(artist_index));

  QModelIndex album_index = model_->index(0, 0, artist_index);
  model_->fetchMore(album_index);
  ASSERT_EQ(4, model_->rowCount(album_index));

  EXPECT_EQ("Artist 1 - Title 1",
            model_->index(0, 0, album_index).data().toString());
  EXPECT_EQ("Artist 2 - Title 2",
            model_->index(1, 0, album_index).data().toString());
  EXPECT_EQ("Artist 3 - Title 3",
            model_->index(2, 0, album_index).data().toString());
  EXPECT_EQ("Title 4", model_->index(3, 0, album_index).data().toString());
}

TEST_F(LibraryModelTest, RemoveSongsLazyLoaded) {
  Song one = AddSong("Title 1", "Artist", "Album", 123);
  one.set_id(1);
  Song two = AddSong("Title 2", "Artist", "Album", 123);
  two.set_id(2);
  AddSong("Title 3", "Artist", "Album", 123);
  model_->Init(false);

  // Lazy load the items
  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  model_->fetchMore(artist_index);
  ASSERT_EQ(1, model_->rowCount(artist_index));
  QModelIndex album_index = model_->index(0, 0, artist_index);
  model_->fetchMore(album_index);
  ASSERT_EQ(3, model_->rowCount(album_index));

  // Remove the first two songs
  QSignalSpy spy_preremove(model_.get(),
                           SIGNAL(rowsAboutToBeRemoved(QModelIndex, int, int)));
  QSignalSpy spy_remove(model_.get(),
                        SIGNAL(rowsRemoved(QModelIndex, int, int)));
  QSignalSpy spy_reset(model_.get(), SIGNAL(modelReset()));

  backend_->DeleteSongs(SongList() << one << two);

  ASSERT_EQ(2, spy_preremove.count());
  ASSERT_EQ(2, spy_remove.count());
  ASSERT_EQ(0, spy_reset.count());

  artist_index = model_->index(0, 0, QModelIndex());
  ASSERT_EQ(1, model_->rowCount(artist_index));
  album_index = model_->index(0, 0, artist_index);
  ASSERT_EQ(1, model_->rowCount(album_index));
  EXPECT_EQ("Title 3", model_->index(0, 0, album_index).data().toString());
}

TEST_F(LibraryModelTest, RemoveSongsNotLazyLoaded) {
  Song one = AddSong("Title 1", "Artist", "Album", 123);
  one.set_id(1);
  Song two = AddSong("Title 2", "Artist", "Album", 123);
  two.set_id(2);
  model_->Init(false);

  // Remove the first two songs
  QSignalSpy spy_preremove(model_.get(),
                           SIGNAL(rowsAboutToBeRemoved(QModelIndex, int, int)));
  QSignalSpy spy_remove(model_.get(),
                        SIGNAL(rowsRemoved(QModelIndex, int, int)));
  QSignalSpy spy_reset(model_.get(), SIGNAL(modelReset()));

  backend_->DeleteSongs(SongList() << one << two);

  ASSERT_EQ(0, spy_preremove.count());
  ASSERT_EQ(0, spy_remove.count());
  ASSERT_EQ(1, spy_reset.count());
}

TEST_F(LibraryModelTest, RemoveEmptyAlbums) {
  Song one = AddSong("Title 1", "Artist", "Album 1", 123);
  one.set_id(1);
  Song two = AddSong("Title 2", "Artist", "Album 2", 123);
  two.set_id(2);
  Song three = AddSong("Title 3", "Artist", "Album 2", 123);
  three.set_id(3);
  model_->Init(false);

  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  model_->fetchMore(artist_index);
  ASSERT_EQ(2, model_->rowCount(artist_index));

  // Remove one song from each album
  backend_->DeleteSongs(SongList() << one << two);

  // Check the model
  artist_index = model_->index(0, 0, QModelIndex());
  model_->fetchMore(artist_index);
  ASSERT_EQ(1, model_->rowCount(artist_index));
  QModelIndex album_index = model_->index(0, 0, artist_index);
  model_->fetchMore(album_index);
  EXPECT_EQ("Album 2", album_index.data().toString());

  ASSERT_EQ(1, model_->rowCount(album_index));
  EXPECT_EQ("Title 3", model_->index(0, 0, album_index).data().toString());
}

TEST_F(LibraryModelTest, RemoveEmptyArtists) {
  Song one = AddSong("Title", "Artist", "Album", 123);
  one.set_id(1);
  model_->Init(false);

  // Lazy load the items
  QModelIndex artist_index = model_->index(0, 0, QModelIndex());
  model_->fetchMore(artist_index);
  ASSERT_EQ(1, model_->rowCount(artist_index));
  QModelIndex album_index = model_->index(0, 0, artist_index);
  model_->fetchMore(album_index);
  ASSERT_EQ(1, model_->rowCount(album_index));

  // The artist header is there too right?
  ASSERT_EQ(2, model_->rowCount(QModelIndex()));

  // Remove the song
  backend_->DeleteSongs(SongList() << one);

  // Everything should be gone - even the artist header
  ASSERT_EQ(0, model_->rowCount(QModelIndex()));
}

}  // namespace

TEST_F(LibraryModelTest, ALaterResetReplacesOnesStillRunning) {
  AddSong("Title", "Artist", "Album", 123);
  QSignalSpy reset(model_.get(), &LibraryModel::modelReset);

  // The queries run one at a time, in order, so once the last one's reset has
  // happened the others have finished too.
  model_->SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Artist));
  model_->SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Genre));
  model_->Init(false);
  EXPECT_EQ(1, reset.count());
  model_->SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Album));
  ASSERT_TRUE(reset.wait());
  EXPECT_EQ(2, reset.count());
}

// Counts the queries it runs.
class CountingBackend : public LibraryBackend {
 public:
  bool ExecQuery(LibraryQuery* q) override {
    ++queries;
    return LibraryBackend::ExecQuery(q);
  }

  std::atomic<int> queries = 0;
};

TEST_F(LibraryModelTest, AReplacedResetDoesNotQuery) {
  auto backend = std::make_shared<CountingBackend>();
  backend->Init(database_.get(), Library::kSongsTable, Library::kDirsTable,
                Library::kSubdirsTable, Library::kFtsTable);
  LibraryModel model(backend, nullptr);
  QSignalSpy reset(&model, &LibraryModel::modelReset);
  {
    // Nothing can query until all three have been asked for.
    QMutexLocker l(database_->Mutex());
    model.SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Genre));
    model.SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Composer));
    model.SetGroupBy(LibraryModel::Grouping(LibraryModel::GroupBy_Album));
  }
  ASSERT_TRUE(reset.wait());
  EXPECT_EQ(1, reset.count());
  EXPECT_EQ(1, backend->queries);
}

// Fills |model|, grouped by |grouping|. SetGroupBy queries on another thread,
// which has an empty MemoryDatabase of its own, so this waits for that to
// finish before querying again from this one.
void InitGroupedBy(LibraryModel* model,
                   const LibraryModel::Grouping& grouping) {
  QSignalSpy reset(model, &LibraryModel::modelReset);
  model->SetGroupBy(grouping);
  ASSERT_TRUE(reset.wait());
  model->Init(false);
}

// The source ids LibrarySyncSources gives for |index|.
QStringList SourceIds(const LibraryModel& model, const QModelIndex& index) {
  QStringList ret;
  for (const cpb::remote::SyncSource& source :
       LibrarySyncSources(model, index)) {
    ret << QString::fromStdString(source.source_id());
  }
  ret.sort();
  return ret;
}

TEST_F(LibraryModelTest, AlbumArtistsAreSyncedAsTheirAlbums) {
  Song song;
  song.Init("One", "Guest", "First", 123);
  song.set_albumartist("Band");
  song.set_url(QUrl("file:///tmp/1"));
  AddSong(song);
  song.Init("Two", "Band", "Second", 123);
  song.set_url(QUrl("file:///tmp/2"));
  AddSong(song);
  model_->Init(false);

  const QModelIndex artist = Child(QModelIndex(), "Band");
  ASSERT_TRUE(artist.isValid());
  EXPECT_EQ(
      QStringList({"library/album/Band/First", "library/album/Band/Second"}),
      SourceIds(*model_, artist));

  const QModelIndex album = Child(artist, "First");
  ASSERT_TRUE(album.isValid());
  const QList<cpb::remote::SyncSource> sources =
      LibrarySyncSources(*model_, album);
  ASSERT_EQ(1, sources.size());
  EXPECT_EQ("library/album/Band/First", sources[0].source_id());
  EXPECT_EQ("First", sources[0].title());
  EXPECT_EQ(cpb::remote::SYNC_SOURCE_KIND_ALBUM, sources[0].kind());

  const QModelIndex track = model_->index(0, 0, album);
  const SongList songs = model_->GetChildSongs(track);
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(QStringList(SyncSourceId::ForSong(songs[0].id()).ToString()),
            SourceIds(*model_, track));
}

TEST_F(LibraryModelTest, ArtistsAreSyncedByName) {
  AddSong("Title", "Pixies", "Doolittle", 123);
  InitGroupedBy(model_.get(),
                LibraryModel::Grouping(LibraryModel::GroupBy_Artist,
                                       LibraryModel::GroupBy_Album));
  EXPECT_EQ(QStringList("library/artist/Pixies"),
            SourceIds(*model_, Child(QModelIndex(), "Pixies")));
}

TEST_F(LibraryModelTest, AnAlbumNameSharedByArtistsIsEachAlbum) {
  Song song;
  song.Init("One", "Queen", "Greatest Hits", 123);
  song.set_url(QUrl("file:///tmp/1"));
  AddSong(song);
  song.Init("Two", "ABBA", "Greatest Hits", 123);
  song.set_url(QUrl("file:///tmp/2"));
  AddSong(song);
  InitGroupedBy(model_.get(),
                LibraryModel::Grouping(LibraryModel::GroupBy_Album));
  EXPECT_EQ(QStringList({"library/album/ABBA/Greatest%20Hits",
                         "library/album/Queen/Greatest%20Hits"}),
            SourceIds(*model_, Child(QModelIndex(), "Greatest Hits")));
}

TEST_F(LibraryModelTest, VariousArtistsAndDividersCantBeSynced) {
  Song song;
  song.Init("Title", "Artist", "Album", 123);
  song.set_compilation(true);
  AddSong(song);
  AddSong("Title", "Band", "Album", 123);
  model_->Init(false);

  const QModelIndex various = Child(QModelIndex(), "Various artists");
  ASSERT_TRUE(various.isValid());
  EXPECT_TRUE(LibrarySyncSources(*model_, various).isEmpty());

  const QModelIndex divider = Child(QModelIndex(), "B");
  ASSERT_TRUE(divider.isValid());
  EXPECT_TRUE(LibrarySyncSources(*model_, divider).isEmpty());
  EXPECT_TRUE(LibrarySyncSources(*model_, QModelIndex()).isEmpty());
}

TEST_F(LibraryModelTest, OnlyLibrarySongsWithAFileOfTheirOwnAreSynced) {
  const auto song = [](int id, const QString& title) {
    Song ret;
    ret.Init(title, "Pixies", "Doolittle", 123);
    ret.set_id(id);
    ret.set_url(QUrl("file:///tmp/" + title));
    return ret;
  };
  Song missing = song(2, "Missing");
  missing.set_unavailable(true);
  Song cue_track = song(3, "Track of a CUE sheet");
  cue_track.set_cue_path("/tmp/album.cue");

  const QList<cpb::remote::SyncSource> sources =
      SongSyncSources({song(1, "Debaser"), missing, cue_track,
                       song(-1, "Not in the library"), song(4, "Tame")});
  ASSERT_EQ(2, sources.size());
  EXPECT_EQ("library/song/1", sources[0].source_id());
  EXPECT_EQ("Debaser", sources[0].title());
  EXPECT_EQ(cpb::remote::SYNC_SOURCE_KIND_SONG, sources[0].kind());
  EXPECT_EQ("library/song/4", sources[1].source_id());

  // A service's song isn't a library song, whatever its id.
  Song plex = song(5, "Hey");
  plex.set_url(QUrl("plex://server/library/metadata/5"));
  EXPECT_TRUE(SongSyncSources({plex}).isEmpty());
}

TEST_F(LibraryModelTest, ServicesSongsAreSyncedFromTheirLibrary) {
  Song song;
  song.Init("Debaser", "Pixies", "Doolittle", 123);
  song.set_url(QUrl("plex://server/library/metadata/1"));
  AddSong(song);
  model_->Init(false);

  const QModelIndex artist = Child(QModelIndex(), "Pixies");
  ASSERT_TRUE(artist.isValid());
  const QModelIndex album = Child(artist, "Doolittle");
  ASSERT_TRUE(album.isValid());
  const QList<cpb::remote::SyncSource> albums =
      ServiceSyncSources(*model_, album, "Plex");
  ASSERT_EQ(1, albums.size());
  EXPECT_EQ("browse/Plex/library%2Falbum%2FPixies%2FDoolittle",
            albums[0].source_id());
  EXPECT_EQ("Doolittle", albums[0].title());
  EXPECT_EQ(cpb::remote::SYNC_SOURCE_KIND_ALBUM, albums[0].kind());

  // A song by its URL, which stays the same when the service reloads.
  const QList<cpb::remote::SyncSource> songs =
      ServiceSyncSources(*model_, model_->index(0, 0, album), "Plex");
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(
      SyncSourceId::ForInternetNode("Plex", "plex://server/library/metadata/1")
          .ToString()
          .toStdString(),
      songs[0].source_id());
  EXPECT_EQ(cpb::remote::SYNC_SOURCE_KIND_SONG, songs[0].kind());

  EXPECT_TRUE(ServiceSyncSources(*model_, album, "").isEmpty());
  EXPECT_TRUE(ServiceSyncSources(*model_, QModelIndex(), "Plex").isEmpty());
}

TEST_F(LibraryModelTest,
       RefreshMissingAlbumArtMatchesAlbumAndYearAlbumGroupings) {
  Song s1;
  s1.Init("Debaser", "Pixies", "Doolittle", 123);
  s1.set_year(1989);
  s1.set_url(QUrl("file:///tmp/debaser"));
  AddSong(s1);

  Song s2;
  s2.Init("Bone Machine", "Pixies", "Surfer Rosa", 123);
  s2.set_year(1988);
  s2.set_url(QUrl("file:///tmp/bonemachine"));
  AddSong(s2);

  for (const LibraryModel::GroupBy album_group :
       {LibraryModel::GroupBy_Album, LibraryModel::GroupBy_YearAlbum}) {
    QPixmapCache::clear();
    model_->set_pretty_covers(true, /*reset=*/false);
    InitGroupedBy(
        model_.get(),
        LibraryModel::Grouping(LibraryModel::GroupBy_AlbumArtist, album_group));

    const QModelIndex artist = Child(QModelIndex(), "Pixies");
    ASSERT_TRUE(artist.isValid());
    model_->fetchMore(artist);

    const QString doolittle_label =
        album_group == LibraryModel::GroupBy_YearAlbum ? "1989 - Doolittle"
                                                       : "Doolittle";
    const QString surfer_label = album_group == LibraryModel::GroupBy_YearAlbum
                                     ? "1988 - Surfer Rosa"
                                     : "Surfer Rosa";
    const QModelIndex doolittle = Child(artist, doolittle_label);
    const QModelIndex surfer = Child(artist, surfer_label);
    ASSERT_TRUE(doolittle.isValid());
    ASSERT_TRUE(surfer.isValid());

    const QPixmap no_cover =
        model_->data(doolittle, Qt::DecorationRole).value<QPixmap>();
    ASSERT_FALSE(no_cover.isNull());

    const QString doolittle_key = "libraryart:Pixies/" + doolittle_label;
    const QString surfer_key = "libraryart:Pixies/" + surfer_label;
    QPixmapCache::insert(doolittle_key, no_cover);
    QPixmapCache::insert(surfer_key, no_cover);

    QSignalSpy changed(model_.get(), &QAbstractItemModel::dataChanged);
    model_->RefreshMissingAlbumArt(QSet<QString>{"Doolittle"});

    ASSERT_EQ(1, changed.size());
    EXPECT_EQ(doolittle, changed[0][0].toModelIndex());
    QPixmap lookup;
    EXPECT_FALSE(QPixmapCache::find(doolittle_key, &lookup));
    EXPECT_TRUE(QPixmapCache::find(surfer_key, &lookup));

    // A real (non-placeholder) cover must not be evicted.
    QPixmap real_cover(16, 16);
    real_cover.fill(Qt::red);
    QPixmapCache::insert(doolittle_key, real_cover);
    changed.clear();
    model_->RefreshMissingAlbumArt(QSet<QString>{"Doolittle"});
    EXPECT_EQ(0, changed.size());
    EXPECT_TRUE(QPixmapCache::find(doolittle_key, &lookup));
  }
}
