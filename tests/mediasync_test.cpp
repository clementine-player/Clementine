/* This file is part of Clementine.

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

#include "networkremote/sync/mediasync.h"

#include <gst/gst.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include "core/database.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/timeconstants.h"
#include "core/urlhandler.h"
#include "gtest/gtest.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "library/librarymodel.h"
#include "networkremote/networkremote.h"
#include "networkremote/outgoingdatacreator.h"
#include "networkremote/streaming/mediahttpserver.h"
#include "networkremote/sync/serverid.h"
#include "networkremote/sync/syncconverter.h"
#include "networkremote/sync/syncresolver.h"
#include "networkremote/sync/syncsong.h"
#include "networkremote/sync/syncsourceid.h"
#include "smartplaylists/querygenerator.h"
#include "test_utils.h"

// For gtest's messages.
std::ostream& operator<<(std::ostream& stream, SyncSourceId::Kind kind) {
  return stream << static_cast<int>(kind);
}
std::ostream& operator<<(std::ostream& stream, const SyncSourceId& id) {
  return stream << id.ToString().toStdString();
}
std::ostream& operator<<(std::ostream& stream,
                         UrlHandler::Downloadability downloadability) {
  return stream << static_cast<int>(downloadability);
}
std::ostream& operator<<(std::ostream& stream, SyncResolver::State state) {
  return stream << static_cast<int>(state);
}
std::ostream& operator<<(std::ostream& stream, const QByteArray& bytes) {
  return stream << bytes.toStdString();
}

namespace {

using Downloadability = UrlHandler::Downloadability;
using Kind = SyncSourceId::Kind;

class FakeUrlHandler : public UrlHandler {
 public:
  explicit FakeUrlHandler(Downloadability downloadability)
      : downloadability_(downloadability) {}

  QString scheme() const { return "fake"; }
  LoadResult StartLoading(const QUrl& url) {
    return LoadResult(url, LoadResult::NoMoreTracks);
  }
  Downloadability downloadability(const Song&) const {
    return downloadability_;
  }

 private:
  Downloadability downloadability_;
};

Song MakeSong(const QUrl& url, qint64 length_nanosec) {
  Song song;
  song.Init("Title", "Artist", "Album", length_nanosec);
  song.set_url(url);
  song.set_filetype(Song::Type_Mpeg);
  return song;
}

constexpr qint64 kThreeMinutesNanosec = 3 * 60 * kNsecPerSec;

TEST(SyncSourceIdTest, WritesEachKind) {
  EXPECT_EQ("library/song/42", SyncSourceId::ForSong(42).ToString());
  EXPECT_EQ("library/album/Pixies/Doolittle",
            SyncSourceId::ForAlbum("Pixies", "Doolittle").ToString());
  EXPECT_EQ("library/artist/Pixies",
            SyncSourceId::ForArtist("Pixies").ToString());
  EXPECT_EQ("playlist/7", SyncSourceId::ForPlaylist(7).ToString());
  EXPECT_EQ("smart/songs/0b6e",
            SyncSourceId::ForSmartPlaylist("songs", "0b6e").ToString());
  EXPECT_EQ("browse/Plex/1234",
            SyncSourceId::ForInternetNode("Plex", "1234").ToString());
}

TEST(SyncSourceIdTest, EncodesSlashesAndSpaces) {
  const SyncSourceId id = SyncSourceId::ForAlbum("AC/DC", "Back in Black");
  EXPECT_EQ("library/album/AC%2FDC/Back%20in%20Black", id.ToString());

  const SyncSourceId parsed = SyncSourceId::Parse(id.ToString());
  EXPECT_EQ(Kind::Album, parsed.kind());
  EXPECT_EQ(QStringList({"AC/DC", "Back in Black"}), parsed.parts());
}

TEST(SyncSourceIdTest, RoundTrips) {
  const QList<SyncSourceId> ids = {
      SyncSourceId::ForSong(0),
      SyncSourceId::ForAlbum("Sigur Rós", "( )"),
      SyncSourceId::ForArtist("Björk"),
      SyncSourceId::ForPlaylist(12),
      SyncSourceId::ForSmartPlaylist("subsonic_songs",
                                     "4f1c2d6e-8a0b-4c8e-9b7a-2e3f5d6c7b8a"),
      SyncSourceId::ForInternetNode("Google Drive", "1a2B_3c-4D"),
  };
  for (const SyncSourceId& id : ids) {
    ASSERT_TRUE(id.is_valid()) << id.ToString().toStdString();
    EXPECT_EQ(id, SyncSourceId::Parse(id.ToString()))
        << id.ToString().toStdString();
  }
}

TEST(SyncSourceIdTest, ParsesNumericIds) {
  const SyncSourceId song = SyncSourceId::Parse("library/song/42");
  EXPECT_EQ(Kind::Song, song.kind());
  EXPECT_EQ(42, song.id());

  const SyncSourceId playlist = SyncSourceId::Parse("playlist/3");
  EXPECT_EQ(Kind::Playlist, playlist.kind());
  EXPECT_EQ(3, playlist.id());
}

TEST(SyncSourceIdTest, RejectsMalformedIds) {
  for (const char* source_id : {
           "",
           "library",
           "library/song",
           "library/song/",
           "library/song/abc",
           "library/song/-1",
           "library/song/042",
           "library/song/4/2",
           "library/album/Pixies",
           "library/album/Pixies/",
           "library/album//Doolittle",
           "library/album/Pixies/Doolittle/extra",
           "library/genre/Rock",
           "playlist/one",
           "smart/songs",
           "browse/Plex",
           "file:///music/song.mp3",
       }) {
    EXPECT_FALSE(SyncSourceId::Parse(source_id).is_valid()) << source_id;
  }
}

TEST(SyncSourceIdTest, RejectsEmptyParts) {
  EXPECT_FALSE(SyncSourceId::ForSong(-1).is_valid());
  EXPECT_FALSE(SyncSourceId::ForAlbum("", "Doolittle").is_valid());
  EXPECT_FALSE(SyncSourceId::ForAlbum("Pixies", "").is_valid());
  EXPECT_FALSE(SyncSourceId::ForArtist("").is_valid());
  EXPECT_FALSE(SyncSourceId::ForPlaylist(-1).is_valid());
  EXPECT_FALSE(SyncSourceId::ForSmartPlaylist("songs", "").is_valid());
  EXPECT_FALSE(SyncSourceId::ForInternetNode("", "1234").is_valid());
  EXPECT_TRUE(SyncSourceId().ToString().isEmpty());
}

TEST(SyncSongTest, LocalFilesAreDownloadable) {
  Song song = MakeSong(QUrl("file:///music/a.mp3"), kThreeMinutesNanosec);
  EXPECT_EQ(Downloadability::Downloadable,
            SyncSong::Downloadability(song, nullptr));

  // A local file whose length isn't known yet is still a file.
  song.set_length_nanosec(-1);
  EXPECT_EQ(Downloadability::Downloadable,
            SyncSong::Downloadability(song, nullptr));
}

TEST(SyncSongTest, ServiceSongsWithALengthAreDownloadable) {
  const Song song =
      MakeSong(QUrl("plex://server/library/1"), kThreeMinutesNanosec);
  const FakeUrlHandler handler(Downloadability::Downloadable);
  EXPECT_EQ(Downloadability::Downloadable,
            SyncSong::Downloadability(song, &handler));
  EXPECT_EQ(Downloadability::Downloadable,
            SyncSong::Downloadability(song, nullptr));
}

TEST(SyncSongTest, StreamsAreNotDownloadable) {
  Song stream =
      MakeSong(QUrl("http://radio.example/stream"), kThreeMinutesNanosec);
  stream.set_filetype(Song::Type_Stream);
  EXPECT_EQ(Downloadability::NotDownloadable,
            SyncSong::Downloadability(stream, nullptr));

  // No length, and not a file: something that plays forever.
  const Song endless = MakeSong(QUrl("http://radio.example/stream"), -1);
  EXPECT_EQ(Downloadability::NotDownloadable,
            SyncSong::Downloadability(endless, nullptr));
}

TEST(SyncSongTest, HandlersCanRefuse) {
  const Song song = MakeSong(QUrl("fake://station/1"), kThreeMinutesNanosec);
  const FakeUrlHandler handler(Downloadability::NotDownloadable);
  EXPECT_EQ(Downloadability::NotDownloadable,
            SyncSong::Downloadability(song, &handler));
}

TEST(SyncSongTest, RemotesAreToldOnTheWire) {
  const Song song = MakeSong(QUrl("fake://song"), kThreeMinutesNanosec);
  const FakeUrlHandler refuses(Downloadability::NotDownloadable);
  EXPECT_EQ(cpb::remote::DOWNLOADABILITY_DOWNLOADABLE,
            OutgoingDataCreator::DownloadabilityOf(song, nullptr));
  EXPECT_EQ(cpb::remote::DOWNLOADABILITY_NOT_DOWNLOADABLE,
            OutgoingDataCreator::DownloadabilityOf(song, &refuses));
}

TEST(SyncSongTest, ItemKeys) {
  Song library = MakeSong(QUrl("file:///music/a.mp3"), kThreeMinutesNanosec);
  library.set_id(17);
  EXPECT_EQ("library/17", SyncSong::ItemKey(library));

  const Song plex =
      MakeSong(QUrl("plex://server/library/1"), kThreeMinutesNanosec);
  EXPECT_EQ("url/plex%3A%2F%2Fserver%2Flibrary%2F1", SyncSong::ItemKey(plex));

  // A service that keeps its own library gives its songs ids in its own
  // table, which could be a library song's.
  Song own_table = plex;
  own_table.set_id(17);
  EXPECT_EQ("url/plex%3A%2F%2Fserver%2Flibrary%2F1",
            SyncSong::ItemKey(own_table));

  EXPECT_TRUE(SyncSong::ItemKey(Song()).isEmpty());
}

TEST(SyncSongTest, FileTypeFromTheFileName) {
  Song song = MakeSong(QUrl("plex://server/library/1"), kThreeMinutesNanosec);
  EXPECT_EQ(Song::Type_Mpeg, SyncSong::FileType(song));

  // Services often don't say.
  song.set_filetype(Song::Type_Unknown);
  EXPECT_EQ(Song::Type_Unknown, SyncSong::FileType(song));
  song.set_basefilename("01 Debaser.FLAC");
  EXPECT_EQ(Song::Type_Flac, SyncSong::FileType(song));

  // Or the URL has one.
  Song url = MakeSong(QUrl("https://example.com/files/a.opus?token=x"),
                      kThreeMinutesNanosec);
  url.set_filetype(Song::Type_Unknown);
  EXPECT_EQ(Song::Type_OggOpus, SyncSong::FileType(url));
}

// Answers StartLoading with |result|'s media URL, at once or later.
class LoadingUrlHandler : public UrlHandler {
 public:
  QString scheme() const override { return "fake"; }
  LoadResult StartLoading(const QUrl& url) override {
    ++loads_;
    if (async_) return LoadResult(url, LoadResult::WillLoadAsynchronously);
    return Result(url);
  }
  LoadResult Result(const QUrl& url) const {
    LoadResult result(url, LoadResult::TrackAvailable,
                      QUrl("https://service.example/file.flac"));
    result.auth_header_ = "Bearer secret";
    return result;
  }

  bool async_ = false;
  int loads_ = 0;
};

// What a resolver says for |song|, once the events it posted have run.
RelaySource Resolve(const RelayResolver& resolver, const Song& song) {
  RelaySource found;
  bool done = false;
  resolver(song, [&](const RelaySource& source) {
    found = source;
    done = true;
  });
  QCoreApplication::processEvents();
  EXPECT_TRUE(done);
  return found;
}

TEST(SyncSongTest, ResolvesWithTheSongsHandler) {
  QObject context;
  LoadingUrlHandler handler;
  const RelayResolver resolver =
      SyncSong::Resolver(&context, [&](const QUrl& url) -> UrlHandler* {
        return url.scheme() == "fake" ? &handler : nullptr;
      });

  const RelaySource source =
      Resolve(resolver, MakeSong(QUrl("fake://1"), kThreeMinutesNanosec));
  EXPECT_EQ(QUrl("https://service.example/file.flac"), source.url);
  EXPECT_EQ("Bearer secret", source.authorization);
  EXPECT_EQ(1, handler.loads_);

  // Without one, the song is where its URL says.
  const QUrl plain("https://example.com/a.mp3");
  EXPECT_EQ(plain,
            Resolve(resolver, MakeSong(plain, kThreeMinutesNanosec)).url);
}

TEST(SyncSongTest, ResolvesWhenTheHandlerAnswersLater) {
  QObject context;
  LoadingUrlHandler handler;
  handler.async_ = true;
  const RelayResolver resolver = SyncSong::Resolver(
      &context, [&](const QUrl&) -> UrlHandler* { return &handler; });

  bool done = false;
  RelaySource found;
  resolver(MakeSong(QUrl("fake://1"), kThreeMinutesNanosec),
           [&](const RelaySource& source) {
             found = source;
             done = true;
           });
  QCoreApplication::processEvents();
  EXPECT_FALSE(done);

  // Another song's answer isn't this one's.
  emit handler.AsyncLoadComplete(handler.Result(QUrl("fake://2")));
  EXPECT_FALSE(done);
  emit handler.AsyncLoadComplete(handler.Result(QUrl("fake://1")));
  EXPECT_TRUE(done);
  EXPECT_EQ(QUrl("https://service.example/file.flac"), found.url);

  // And only once.
  done = false;
  emit handler.AsyncLoadComplete(handler.Result(QUrl("fake://1")));
  EXPECT_FALSE(done);
}

TEST(SyncSongTest, ResolvesNothingForAHandlerThatFails) {
  QObject context;
  FakeUrlHandler handler(Downloadability::Downloadable);
  const RelayResolver resolver = SyncSong::Resolver(
      &context, [&](const QUrl&) -> UrlHandler* { return &handler; });
  EXPECT_FALSE(
      Resolve(resolver, MakeSong(QUrl("fake://1"), kThreeMinutesNanosec))
          .url.isValid());
}

TEST(SyncSongTest, ItemVersionChangesWithTheFileAndPreset) {
  Song song = MakeSong(QUrl("file:///music/a.mp3"), kThreeMinutesNanosec);
  song.set_mtime(1700000000);
  song.set_filesize(4000000);
  const QString original = SyncSong::ItemVersion(song);
  EXPECT_EQ("1700000000-4000000", original);

  const QString converted = SyncSong::ItemVersion(song, "opus-160");
  EXPECT_NE(original, converted);
  EXPECT_EQ(converted, SyncSong::ItemVersion(song, "opus-160"));

  song.set_mtime(1700000001);
  EXPECT_NE(original, SyncSong::ItemVersion(song));
}

class ServerIdTest : public ::testing::Test {
 protected:
  void SetUp() override {
    QCoreApplication::setOrganizationName("ClementineTests");
    QCoreApplication::setApplicationName("mediasync_test");
    Clear();
  }
  void TearDown() override { Clear(); }

  void Clear() {
    QSettings s;
    s.beginGroup(NetworkRemote::kSettingsGroup);
    s.remove("server_id");
  }
};

TEST_F(ServerIdTest, IsAStableUuid) {
  const QString id = NetworkRemoteServerId();
  EXPECT_FALSE(QUuid::fromString(id).isNull()) << id.toStdString();
  EXPECT_EQ(id, NetworkRemoteServerId());
}

TEST_F(ServerIdTest, IsNewOnceCleared) {
  const QString first = NetworkRemoteServerId();
  Clear();
  EXPECT_NE(first, NetworkRemoteServerId());
}

class SyncResolverTest : public ::testing::Test {
 protected:
  void SetUp() override {
    database_.reset(new MemoryDatabase(nullptr));
    library_.reset(new LibraryBackend);
    library_->Init(database_.get(), Library::kSongsTable, Library::kDirsTable,
                   Library::kSubdirsTable, Library::kFtsTable);
    library_->AddDirectory("/music");

    // Two Pixies albums, given out of order, and a song by someone else.
    Add("Tame", "Pixies", "Doolittle", 1989, 1, 3);
    Add("Debaser", "Pixies", "Doolittle", 1989, 1, 1);
    Add("Bone Machine", "Pixies", "Surfer Rosa", 1988, 1, 1);
    Add("Wave of Mutilation", "Pixies", "Doolittle", 1989, 1, 7);
    Add("Clair de lune", "Claude Debussy", "Suite bergamasque", 1905, 1, 3);

    playlists_.songs = [this](int id, SongList* songs) {
      if (id != 7) return false;
      *songs = playlist_;
      return true;
    };
  }

  void Add(const QString& title, const QString& artist, const QString& album,
           int year, int disc, int track) {
    Song song;
    song.Init(title, artist, album, kThreeMinutesNanosec);
    song.set_year(year);
    song.set_disc(disc);
    song.set_track(track);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile("/music/" + title + ".flac"));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1000);
    song.set_filetype(Song::Type_Flac);
    library_->AddOrUpdateSongs(SongList() << song);
  }

  SyncResolver::Result Resolve(const SyncSourceId& source) {
    return SyncResolver(library_.get(), playlists_, smart_playlists_)
        .Resolve(source);
  }

  // A smart playlist of the Pixies' songs, by title, as "smart/library/0b6e".
  void AddSmartPlaylist() {
    smart_playlists_.generator = [this](const QString& backend,
                                        const QString& uuid) {
      if (backend != "library" || uuid != "0b6e") {
        return smart_playlists::GeneratorPtr();
      }
      smart_playlists::GeneratorPtr generator(
          new smart_playlists::QueryGenerator(
              "Pixies",
              smart_playlists::Search(
                  smart_playlists::Search::Type_And,
                  {smart_playlists::SearchTerm(
                      smart_playlists::SearchTerm::Field_Artist,
                      smart_playlists::SearchTerm::Op_Equals, "Pixies")},
                  smart_playlists::Search::Sort_FieldAsc,
                  smart_playlists::SearchTerm::Field_Title)));
      generator->set_library(library_.get());
      return generator;
    };
  }

  static QStringList Titles(const SyncResolver::Result& result) {
    QStringList titles;
    for (const Song& song : result.songs) titles << song.title();
    return titles;
  }

  Song Find(const QString& title) {
    for (const Song& song : library_->GetAllSongs()) {
      if (song.title() == title) return song;
    }
    ADD_FAILURE() << "no song called " << title.toStdString();
    return Song();
  }

  std::unique_ptr<Database> database_;
  std::unique_ptr<LibraryBackend> library_;
  SyncResolver::Playlists playlists_;
  SyncResolver::SmartPlaylists smart_playlists_;
  SongList playlist_;
};

TEST_F(SyncResolverTest, FindsASong) {
  const Song debaser = Find("Debaser");
  const SyncResolver::Result result =
      Resolve(SyncSourceId::ForSong(debaser.id()));
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ(QStringList{"Debaser"}, Titles(result));
  EXPECT_TRUE(result.songs[0].is_library_song());
}

TEST_F(SyncResolverTest, FindsAnAlbumInOrder) {
  const SyncResolver::Result result =
      Resolve(SyncSourceId::ForAlbum("Pixies", "Doolittle"));
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ((QStringList{"Debaser", "Tame", "Wave of Mutilation"}),
            Titles(result));
}

TEST_F(SyncResolverTest, FindsAnArtistsAlbumsInOrder) {
  const SyncResolver::Result result =
      Resolve(SyncSourceId::ForArtist("Pixies"));
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ(
      (QStringList{"Bone Machine", "Debaser", "Tame", "Wave of Mutilation"}),
      Titles(result));
}

TEST_F(SyncResolverTest, GroupsByAlbumArtist) {
  Song cover = Find("Clair de lune");
  cover.set_artist("Isao Tomita");
  cover.set_albumartist("Claude Debussy");
  cover.set_album("Snowflakes Are Dancing");
  library_->AddOrUpdateSongs(SongList() << cover);

  EXPECT_EQ(QStringList{"Clair de lune"},
            Titles(Resolve(SyncSourceId::ForAlbum("Claude Debussy",
                                                  "Snowflakes Are Dancing"))));
  // But an artist is the songs' own.
  EXPECT_EQ(QStringList{"Clair de lune"},
            Titles(Resolve(SyncSourceId::ForArtist("Isao Tomita"))));
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForArtist("Claude Debussy")).state);
}

TEST_F(SyncResolverTest, GoneSourcesAreGone) {
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForSong(999)).state);
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForAlbum("Pixies", "Trompe le Monde")).state);
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForArtist("Breeders")).state);
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForPlaylist(8)).state);
  EXPECT_EQ(SyncResolver::State::Gone, Resolve(SyncSourceId()).state);
}

TEST_F(SyncResolverTest, UnavailableSongsAreLeftOut) {
  const Song tame = Find("Tame");
  library_->MarkSongsUnavailable(SongList() << tame);

  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForSong(tame.id())).state);
  EXPECT_EQ((QStringList{"Debaser", "Wave of Mutilation"}),
            Titles(Resolve(SyncSourceId::ForAlbum("Pixies", "Doolittle"))));
}

TEST_F(SyncResolverTest, FindsAPlaylistInItsOrder) {
  playlist_ << Find("Tame") << Find("Clair de lune") << Find("Debaser");
  const SyncResolver::Result result = Resolve(SyncSourceId::ForPlaylist(7));
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ((QStringList{"Tame", "Clair de lune", "Debaser"}), Titles(result));

  // An empty playlist is still there.
  playlist_.clear();
  EXPECT_EQ(SyncResolver::State::Ready,
            Resolve(SyncSourceId::ForPlaylist(7)).state);
}

TEST_F(SyncResolverTest, MakesASmartPlaylist) {
  AddSmartPlaylist();
  const SyncResolver::Result result =
      Resolve(SyncSourceId::ForSmartPlaylist("library", "0b6e"));
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ(
      (QStringList{"Bone Machine", "Debaser", "Tame", "Wave of Mutilation"}),
      Titles(result));

  // Made again each time, so it has what's in the library now.
  Add("Gouge Away", "Pixies", "Doolittle", 1989, 1, 15);
  EXPECT_EQ((QStringList{"Bone Machine", "Debaser", "Gouge Away", "Tame",
                         "Wave of Mutilation"}),
            Titles(Resolve(SyncSourceId::ForSmartPlaylist("library", "0b6e"))));
}

TEST_F(SyncResolverTest, DeletedSmartPlaylistsAreGone) {
  AddSmartPlaylist();
  EXPECT_EQ(SyncResolver::State::Gone,
            Resolve(SyncSourceId::ForSmartPlaylist("library", "9f1c")).state);
}

TEST_F(SyncResolverTest, OtherSourcesAreNotSupportedYet) {
  // Without smart playlists, as in tests that don't give them.
  EXPECT_EQ(SyncResolver::State::Unsupported,
            Resolve(SyncSourceId::ForSmartPlaylist("library", "0b6e")).state);
  EXPECT_EQ(SyncResolver::State::Unsupported,
            Resolve(SyncSourceId::ForInternetNode("plex", "42")).state);
}

// A service, such as Plex, that keeps a library of its own.
class ServiceSyncResolverTest : public SyncResolverTest {
 protected:
  void SetUp() override {
    SyncResolverTest::SetUp();
    service_database_.reset(new MemoryDatabase(nullptr));
    service_.reset(new LibraryBackend);
    // As services keep theirs: no directories.
    service_->Init(service_database_.get(), Library::kSongsTable, QString(),
                   QString(), Library::kFtsTable);
    services_.library = [this](const QString& name) -> LibraryBackend* {
      return name == "Plex" ? service_.get() : nullptr;
    };
  }

  void AddToService(const QString& title, int track) {
    Song song;
    song.Init(title, "Pixies", "Doolittle", kThreeMinutesNanosec);
    song.set_track(track);
    song.set_directory_id(0);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1000);
    song.set_url(QUrl("plex://server/library/metadata/" + title));
    song.set_basefilename(title + ".flac");
    service_->AddOrUpdateSongs(SongList() << song);
  }

  SyncResolver::Result ResolveOnService(const QString& service,
                                        const QString& key) {
    return SyncResolver(library_.get(), playlists_, smart_playlists_, services_)
        .Resolve(SyncSourceId::ForInternetNode(service, key));
  }

  std::unique_ptr<Database> service_database_;
  std::unique_ptr<LibraryBackend> service_;
  SyncResolver::Services services_;
};

TEST_F(ServiceSyncResolverTest, FindsAnAlbumOnTheService) {
  AddToService("Hey", 2);
  AddToService("Gouge Away", 3);
  AddToService("Monkey Gone to Heaven", 1);
  const SyncResolver::Result result = ResolveOnService(
      "Plex", SyncSourceId::ForAlbum("Pixies", "Doolittle").ToString());
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  // Its songs, not the library's album of the same name.
  EXPECT_EQ((QStringList{"Monkey Gone to Heaven", "Hey", "Gouge Away"}),
            Titles(result));

  EXPECT_EQ(
      3, ResolveOnService("Plex", SyncSourceId::ForArtist("Pixies").ToString())
             .songs.size());
}

TEST_F(ServiceSyncResolverTest, FindsASongByItsUrl) {
  AddToService("Hey", 2);
  const SyncResolver::Result result =
      ResolveOnService("Plex", "plex://server/library/metadata/Hey");
  EXPECT_EQ(SyncResolver::State::Ready, result.state);
  EXPECT_EQ(QStringList{"Hey"}, Titles(result));

  EXPECT_EQ(
      SyncResolver::State::Gone,
      ResolveOnService("Plex", "plex://server/library/metadata/Tame").state);
  EXPECT_EQ(
      SyncResolver::State::Gone,
      ResolveOnService("Plex",
                       SyncSourceId::ForAlbum("Pixies", "Bossanova").ToString())
          .state);
}

TEST_F(ServiceSyncResolverTest, NothingIsGoneFromAServiceWithNoLibrary) {
  // Not set up, or not loaded yet: the remote keeps what it has.
  EXPECT_EQ(
      SyncResolver::State::ServiceUnavailable,
      ResolveOnService("Plex", "plex://server/library/metadata/Hey").state);

  // And a service that keeps no library, or other keys, can't be synced.
  AddToService("Hey", 2);
  EXPECT_EQ(
      SyncResolver::State::Unsupported,
      ResolveOnService("Jamendo", "plex://server/library/metadata/Hey").state);
  EXPECT_EQ(SyncResolver::State::Unsupported,
            ResolveOnService("Plex", "42").state);
  EXPECT_EQ(
      SyncResolver::State::Unsupported,
      ResolveOnService("Plex", SyncSourceId::ForSong(1).ToString()).state);
}

TEST(SmartPlaylistUuidTest, IsTheSameForTheSameSmartPlaylist) {
  const QString uuid = LibraryModel::UuidFor("Query", "data", {});
  EXPECT_FALSE(QUuid::fromString(uuid).isNull());
  // So a default smart playlist is the same source on every Clementine.
  EXPECT_EQ(uuid, LibraryModel::UuidFor("Query", "data", {}));
  EXPECT_NE(uuid, LibraryModel::UuidFor("Query", "other data", {}));
  // But a copy of one gets its own.
  const QString copy = LibraryModel::UuidFor("Query", "data", {uuid});
  EXPECT_FALSE(QUuid::fromString(copy).isNull());
  EXPECT_NE(uuid, copy);
}

class MediaSyncTest : public SyncResolverTest {
 protected:
  void SetUp() override {
    SyncResolverTest::SetUp();
    MediaSync::Hooks hooks;
    hooks.playlists = playlists_;
    hooks.downloads_allowed = [this]() { return downloads_allowed_; };
    hooks.sources = [this]() { return sources_; };
    sync_.reset(new MediaSync(library_.get(), hooks, items_));
    sent_.reset(
        new QSignalSpy(sync_.get(), SIGNAL(SendToClient(int, QByteArray))));
  }

  cpb::remote::ResponseSyncManifest Manifest(const SyncSourceId& source,
                                             int client = 1,
                                             const QStringList& formats = {
                                                 "audio/flac"}) {
    cpb::remote::Message msg;
    msg.set_type(cpb::remote::REQUEST_SYNC_MANIFEST);
    cpb::remote::RequestSyncManifest* req = msg.mutable_request_sync_manifest();
    req->set_source_id(source.ToString().toStdString());
    for (const QString& format : formats) {
      req->add_supported_formats()->set_mime_type(format.toStdString());
    }
    req->set_limit_items(limit_items_);
    req->set_limit_bytes(limit_bytes_);
    return Send(msg, client);
  }

  cpb::remote::ResponseSyncManifest Send(const cpb::remote::Message& msg,
                                         int client = 1) {
    const std::string data = msg.SerializeAsString();
    sync_->HandleMessage(client, peer_, QByteArray(data.data(), data.size()));
    cpb::remote::Message reply;
    EXPECT_FALSE(sent_->isEmpty());
    if (sent_->isEmpty()) return reply.response_sync_manifest();
    EXPECT_EQ(client, sent_->last()[0].toInt());
    const QByteArray out = sent_->last()[1].toByteArray();
    reply.ParseFromArray(out.constData(), out.size());
    EXPECT_EQ(cpb::remote::SYNC_MANIFEST, reply.type());
    return reply.response_sync_manifest();
  }

  // Finds the item a manifest's URL stands for.
  bool Fetch(const std::string& url, StreamItem* item, QHostAddress* peer) {
    const QStringList parts = QString::fromStdString(url).split('/');
    if (parts.size() != 4 || parts[1] != "d") return false;
    return items_->Find(parts[2].toLatin1(), parts[3].toInt(), item, peer);
  }

  std::shared_ptr<StreamItemTable> items_ = std::make_shared<StreamItemTable>();
  std::unique_ptr<MediaSync> sync_;
  std::unique_ptr<QSignalSpy> sent_;
  QString peer_ = "10.0.0.2";
  bool downloads_allowed_ = true;
  QList<cpb::remote::SyncSource> sources_;
  int limit_items_ = 0;
  qint64 limit_bytes_ = 0;
};

TEST_F(MediaSyncTest, ListsAnAlbumsSongsToDownload) {
  const SyncSourceId source = SyncSourceId::ForAlbum("Pixies", "Doolittle");
  const cpb::remote::ResponseSyncManifest manifest = Manifest(source);
  EXPECT_EQ(source.ToString().toStdString(), manifest.source_id());
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_READY, manifest.state());
  EXPECT_EQ(0, manifest.skipped());
  ASSERT_EQ(3, manifest.items_size());

  const cpb::remote::SyncItem& debaser = manifest.items(0);
  const Song song = Find("Debaser");
  EXPECT_EQ(SyncSong::ItemKey(song).toStdString(), debaser.item_key());
  EXPECT_EQ(SyncSong::ItemVersion(song).toStdString(), debaser.version());
  EXPECT_EQ("Debaser", debaser.song().title());
  EXPECT_EQ(cpb::remote::DOWNLOADABILITY_DOWNLOADABLE,
            debaser.song().downloadable());
  EXPECT_EQ("audio/flac", debaser.mime_type());
  EXPECT_EQ(1000, debaser.size_bytes());
  EXPECT_EQ(cpb::remote::SYNC_DELIVERY_ORIGINAL, debaser.delivery());

  StreamItem item;
  QHostAddress peer;
  ASSERT_TRUE(Fetch(debaser.url(), &item, &peer));
  EXPECT_EQ(StreamPlan::Direct, item.plan.mode);
  EXPECT_EQ(QUrl::fromLocalFile("/music/Debaser.flac"), item.req.MediaUrl());
  EXPECT_EQ(QHostAddress("10.0.0.2"), peer);
}

TEST_F(MediaSyncTest, SkipsWhatTheRemoteCantPlay) {
  // Without a converter, only files the remote plays as they are.
  const cpb::remote::ResponseSyncManifest manifest = Manifest(
      SyncSourceId::ForAlbum("Pixies", "Doolittle"), 1, {"audio/mpeg"});
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_READY, manifest.state());
  EXPECT_EQ(0, manifest.items_size());
  EXPECT_EQ(3, manifest.skipped());
}

TEST_F(MediaSyncTest, SkipsWhatCantBeDownloaded) {
  Song stream;
  stream.Init("Groove Salad", "SomaFM", "", -1);
  stream.set_url(QUrl("http://ice.somafm.com/groovesalad"));
  stream.set_filetype(Song::Type_Stream);
  playlist_ << Find("Tame") << stream;

  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForPlaylist(7));
  ASSERT_EQ(1, manifest.items_size());
  EXPECT_EQ("Tame", manifest.items(0).song().title());
  EXPECT_EQ(1, manifest.skipped());
}

TEST_F(MediaSyncTest, ListsSongsOnServices) {
  // A Plex song, as Plex keeps them: an id in its own table, and no filetype.
  Song plex;
  plex.Init("Hey", "Pixies", "Doolittle", kThreeMinutesNanosec);
  plex.set_id(Find("Tame").id());
  plex.set_url(QUrl("plex://server/library/metadata/1"));
  plex.set_basefilename("Hey.flac");
  plex.set_filesize(2000);
  playlist_ << Find("Tame") << plex;

  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForPlaylist(7));
  EXPECT_EQ(0, manifest.skipped());
  ASSERT_EQ(2, manifest.items_size());
  const cpb::remote::SyncItem& hey = manifest.items(1);
  EXPECT_EQ(SyncSong::ItemKey(plex).toStdString(), hey.item_key());
  EXPECT_NE(manifest.items(0).item_key(), hey.item_key());
  EXPECT_NE(manifest.items(0).url(), hey.url());
  EXPECT_EQ("audio/flac", hey.mime_type());
  EXPECT_EQ(2000, hey.size_bytes());

  StreamItem item;
  QHostAddress peer;
  ASSERT_TRUE(Fetch(hey.url(), &item, &peer));
  EXPECT_EQ(StreamPlan::Relay, item.plan.mode);
  EXPECT_EQ(plex.url(), item.song.url());

  // But not one the remote can't play as it is.
  EXPECT_EQ(
      2, Manifest(SyncSourceId::ForPlaylist(7), 1, {"audio/mpeg"}).skipped());
}

TEST_F(MediaSyncTest, StopsAtTheLimits) {
  limit_items_ = 2;
  EXPECT_EQ(2, Manifest(SyncSourceId::ForArtist("Pixies")).items_size());

  limit_items_ = 0;
  limit_bytes_ = 2500;
  EXPECT_EQ(2, Manifest(SyncSourceId::ForArtist("Pixies")).items_size());
}

TEST_F(MediaSyncTest, ASongInTwoManifestsHasOneUrl) {
  const std::string album =
      Manifest(SyncSourceId::ForAlbum("Pixies", "Doolittle")).items(0).url();
  const std::string song =
      Manifest(SyncSourceId::ForSong(Find("Debaser").id())).items(0).url();
  EXPECT_EQ(album, song);

  // And the first manifest's songs can still be fetched.
  StreamItem item;
  QHostAddress peer;
  EXPECT_TRUE(Fetch(
      Manifest(SyncSourceId::ForAlbum("Pixies", "Doolittle")).items(2).url(),
      &item, &peer));
}

TEST_F(MediaSyncTest, EachRemoteHasItsOwnUrls) {
  const SyncSourceId source = SyncSourceId::ForSong(Find("Debaser").id());
  const std::string first = Manifest(source, 1).items(0).url();
  const std::string second = Manifest(source, 2).items(0).url();
  EXPECT_NE(first, second);

  // Until it goes.
  sync_->ClientDisconnected(1);
  StreamItem item;
  QHostAddress peer;
  EXPECT_FALSE(Fetch(first, &item, &peer));
  EXPECT_TRUE(Fetch(second, &item, &peer));
}

TEST_F(MediaSyncTest, SaysWhenASourceIsGone) {
  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForAlbum("Pixies", "Trompe le Monde"));
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_GONE, manifest.state());
  EXPECT_EQ(0, manifest.items_size());
}

TEST_F(MediaSyncTest, KeepsRulesItCantSyncYet) {
  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForInternetNode("plex", "42"));
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_NEEDS_SETUP, manifest.state());
  EXPECT_FALSE(manifest.message().empty());
}

TEST_F(MediaSyncTest, KeepsRulesForAServiceThatIsntThere) {
  MediaSync::Hooks hooks;
  hooks.services.library = [this](const QString&) { return library_.get(); };
  library_->DeleteAll();
  sync_.reset(new MediaSync(library_.get(), hooks, items_));
  sent_.reset(
      new QSignalSpy(sync_.get(), SIGNAL(SendToClient(int, QByteArray))));

  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForInternetNode(
          "Plex", SyncSourceId::ForAlbum("Pixies", "Doolittle").ToString()));
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_NEEDS_SETUP, manifest.state());
  EXPECT_FALSE(manifest.message().empty());
}

TEST_F(MediaSyncTest, ListsWhatCanBeKept) {
  cpb::remote::SyncSource source;
  source.set_source_id("smart/library/0b6e");
  source.set_title("Newest tracks");
  source.set_kind(cpb::remote::SYNC_SOURCE_KIND_SMART_PLAYLIST);
  sources_ << source;

  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_SYNC_SOURCES);
  const std::string data = msg.SerializeAsString();
  sync_->HandleMessage(1, peer_, QByteArray(data.data(), data.size()));
  ASSERT_EQ(1, sent_->size());
  const QByteArray out = sent_->last()[1].toByteArray();
  cpb::remote::Message reply;
  ASSERT_TRUE(reply.ParseFromArray(out.constData(), out.size()));
  EXPECT_EQ(cpb::remote::SYNC_SOURCES, reply.type());
  ASSERT_EQ(1, reply.response_sync_sources().sources_size());
  EXPECT_EQ("smart/library/0b6e",
            reply.response_sync_sources().sources(0).source_id());
  EXPECT_EQ("Newest tracks", reply.response_sync_sources().sources(0).title());
}

TEST_F(MediaSyncTest, NeedsDownloadsAllowed) {
  downloads_allowed_ = false;
  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForAlbum("Pixies", "Doolittle"));
  EXPECT_EQ(cpb::remote::SYNC_MANIFEST_STATE_NEEDS_SETUP, manifest.state());
  EXPECT_FALSE(manifest.message().empty());
  EXPECT_EQ(0, manifest.items_size());
}

// A small PNG, for covers.
QByteArray Png(Qt::GlobalColor color) {
  QImage image(4, 4, QImage::Format_RGB32);
  image.fill(color);
  QByteArray data;
  QBuffer buffer(&data);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "PNG");
  return data;
}

QString Sha256(const QByteArray& data) {
  return QString::fromLatin1(
      QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

TEST_F(MediaSyncTest, SendsEachCoverOnceByItsContents) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QByteArray red = Png(Qt::red);
  const QString folder_cover = dir.filePath("cover.png");
  QFile file(folder_cover);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(red);
  file.close();

  // Two songs with the album's cover, one whose cover is in its file, and one
  // whose cover was taken away.
  Song debaser = Find("Debaser");
  debaser.set_art_automatic(folder_cover);
  Song tame = Find("Tame");
  tame.set_art_manual(folder_cover);
  Song wave = Find("Wave of Mutilation");
  wave.set_art_automatic(Song::kEmbeddedCover);
  library_->AddOrUpdateSongs(SongList() << debaser << tame << wave);

  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForAlbum("Pixies", "Doolittle"));
  ASSERT_EQ(3, manifest.items_size());
  const cpb::remote::SyncItem& first = manifest.items(0);
  const cpb::remote::SyncItem& second = manifest.items(1);
  ASSERT_TRUE(first.has_art());
  ASSERT_TRUE(second.has_art());
  EXPECT_EQ(Sha256(red).toStdString(), first.art().key());
  EXPECT_EQ(first.art().key(), second.art().key());
  EXPECT_FALSE(manifest.items(2).has_art());

  // The cover is the remote's to fetch, beside the song.
  const QStringList cover =
      QString::fromStdString(first.art().url()).split('/');
  const QStringList song = QString::fromStdString(first.url()).split('/');
  ASSERT_EQ(4, cover.size());
  EXPECT_EQ("a", cover[1]);
  EXPECT_EQ(song[2], cover[2]);
  StreamItem item;
  QHostAddress peer;
  ASSERT_TRUE(
      items_->Find(cover[2].toLatin1(), cover[3].toInt(), &item, &peer));
  EXPECT_EQ(folder_cover, item.cover_file);
}

TEST_F(MediaSyncTest, ACoverThatChangesHasANewKey) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QString path = dir.filePath("cover.png");
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(Png(Qt::red));
  file.close();

  Song debaser = Find("Debaser");
  debaser.set_art_automatic(path);
  library_->AddOrUpdateSongs(SongList() << debaser);
  const SyncSourceId source = SyncSourceId::ForSong(debaser.id());
  EXPECT_EQ(Sha256(Png(Qt::red)).toStdString(),
            Manifest(source).items(0).art().key());

  // Bigger, so it's seen as changed however coarse the file times are.
  const QByteArray blue = Png(Qt::blue) + QByteArray(100, '\0');
  ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  file.write(blue);
  file.close();
  EXPECT_EQ(Sha256(blue).toStdString(), Manifest(source).items(0).art().key());

  // And one that's gone has none.
  ASSERT_TRUE(QFile::remove(path));
  EXPECT_FALSE(Manifest(source).items(0).has_art());
}

// A remote downloading a song it was given in a manifest, over HTTP.
class SyncDownloadTest : public MediaSyncTest {
 protected:
  void SetUp() override {
    MediaSyncTest::SetUp();
    peer_ = "127.0.0.1";

    ASSERT_TRUE(dir_.isValid());
    const QString path = dir_.filePath("Debaser.flac");
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(kContents);
    file.close();

    cover_ = Png(Qt::red);
    QFile cover(dir_.filePath("cover.png"));
    ASSERT_TRUE(cover.open(QIODevice::WriteOnly));
    cover.write(cover_);
    cover.close();

    Song song = Find("Debaser");
    song.set_url(QUrl::fromLocalFile(path));
    song.set_filesize(kContents.size());
    song.set_art_automatic(cover.fileName());
    library_->AddOrUpdateSongs(SongList() << song);

    http_.SetSyncItems(sync_->items());
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* socket = server_.nextPendingConnection()) {
        http_.HandleConnection(socket, paired_);
      }
    });

    item_ = Manifest(SyncSourceId::ForSong(song.id())).items(0);
  }

  // The whole response: head and body.
  QByteArray Get(const std::string& path, const QByteArray& headers = "",
                 const QByteArray& version = "HTTP/1.1") {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server_.serverPort());
    EXPECT_TRUE(socket.waitForConnected(2000));
    socket.write("GET " + QByteArray::fromStdString(path) + " " + version +
                 "\r\nHost: localhost\r\n" + headers + "\r\n");
    QByteArray response;
    EXPECT_TRUE(QTest::qWaitFor(
        [&]() {
          response += socket.readAll();
          return socket.state() == QAbstractSocket::UnconnectedState;
        },
        5000));
    return response + socket.readAll();
  }

  static QByteArray Body(const QByteArray& response) {
    return response.mid(response.indexOf("\r\n\r\n") + 4);
  }

  QByteArray ETag() const {
    return '"' +
           QByteArray::fromStdString(item_.item_key() + ':' + item_.version()) +
           '"';
  }

  static const QByteArray kContents;
  QByteArray cover_;
  QTemporaryDir dir_;
  MediaHttpServer http_{std::make_shared<StreamItemTable>()};
  QTcpServer server_;
  // Whether connections come as TLS from a paired remote.
  bool paired_ = true;
  cpb::remote::SyncItem item_;
};

const QByteArray SyncDownloadTest::kContents = "fLaC and then the song";

TEST_F(SyncDownloadTest, OnlyOverHttp11) {
  EXPECT_TRUE(Get(item_.url(), "", "HTTP/1.0").startsWith("HTTP/1.1 505 "));
  EXPECT_TRUE(
      Get(item_.art().url(), "", "HTTP/1.0").startsWith("HTTP/1.1 505 "));
}

TEST_F(SyncDownloadTest, DownloadsTheOriginalFile) {
  EXPECT_EQ(kContents.size(), item_.size_bytes());
  const QByteArray response = Get(item_.url());
  EXPECT_TRUE(response.startsWith("HTTP/1.1 200 OK\r\n")) << response.data();
  EXPECT_TRUE(response.contains("Content-Type: audio/flac\r\n"));
  EXPECT_TRUE(response.contains("ETag: " + ETag() + "\r\n")) << response.data();
  EXPECT_EQ(kContents, Body(response));
}

TEST_F(SyncDownloadTest, ResumesFromTheSameFile) {
  const QByteArray resumed =
      Get(item_.url(), "Range: bytes=5-\r\nIf-Range: " + ETag() + "\r\n");
  EXPECT_TRUE(resumed.startsWith("HTTP/1.1 206")) << resumed.data();
  EXPECT_EQ(kContents.mid(5), Body(resumed));

  // A file that's changed since starts over.
  const QByteArray changed =
      Get(item_.url(), "Range: bytes=5-\r\nIf-Range: \"library/1:0-0\"\r\n");
  EXPECT_TRUE(changed.startsWith("HTTP/1.1 200 OK")) << changed.data();
  EXPECT_EQ(kContents, Body(changed));
}

TEST_F(SyncDownloadTest, OnlyWhatWasOfferedCanBeDownloaded) {
  const QStringList parts = QString::fromStdString(item_.url()).split('/');
  const std::string token = parts[2].toStdString();
  const std::string id = parts[3].toStdString();
  // Another item, another token, or as a renderer's URL.
  EXPECT_TRUE(Get("/d/" + token + "/99").startsWith("HTTP/1.1 404"));
  EXPECT_TRUE(Get("/d/0123456789abcdef/" + id).startsWith("HTTP/1.1 404"));
  EXPECT_TRUE(Get("/s/" + token + "/" + id).startsWith("HTTP/1.1 404"));

  // Nor once the remote has gone.
  sync_->ClientDisconnected(1);
  EXPECT_TRUE(Get(item_.url()).startsWith("HTTP/1.1 404"));
}

TEST_F(SyncDownloadTest, OnlyTheRemoteItWasGivenToCanDownload) {
  peer_ = "10.0.0.9";
  const cpb::remote::SyncItem elsewhere =
      Manifest(SyncSourceId::ForSong(Find("Debaser").id()), 2).items(0);
  EXPECT_TRUE(Get(elsewhere.url()).startsWith("HTTP/1.1 403"));
}

TEST_F(SyncDownloadTest, OnlyPairedRemotesCanDownload) {
  paired_ = false;
  EXPECT_TRUE(Get(item_.url()).startsWith("HTTP/1.1 403"));
  ASSERT_TRUE(item_.has_art());
  EXPECT_TRUE(Get(item_.art().url()).startsWith("HTTP/1.1 403"));

  paired_ = true;
  const QByteArray response = Get(item_.url());
  EXPECT_TRUE(response.startsWith("HTTP/1.1 200 OK\r\n")) << response.data();
  EXPECT_EQ(kContents, Body(response));
}

TEST_F(SyncDownloadTest, DownloadsTheCover) {
  ASSERT_TRUE(item_.has_art());
  const QByteArray response = Get(item_.art().url());
  EXPECT_TRUE(response.startsWith("HTTP/1.1 200 OK\r\n")) << response.data();
  EXPECT_TRUE(response.contains("Content-Type: image/png\r\n"));
  EXPECT_EQ(cover_, Body(response));
}

TEST_F(SyncDownloadTest, OnlyTheRemoteItWasGivenToCanDownloadTheCover) {
  peer_ = "10.0.0.9";
  const cpb::remote::SyncItem elsewhere =
      Manifest(SyncSourceId::ForSong(Find("Debaser").id()), 2).items(0);
  ASSERT_TRUE(elsewhere.has_art());
  EXPECT_TRUE(Get(elsewhere.art().url()).startsWith("HTTP/1.1 403"));

  // Nor once the remote has gone.
  sync_->ClientDisconnected(1);
  EXPECT_TRUE(Get(item_.art().url()).startsWith("HTTP/1.1 404"));
}

// A remote downloading a song that's on a service, which Clementine fetches
// from the service as it sends it.
class SyncRelayTest : public MediaSyncTest {
 protected:
  void SetUp() override {
    MediaSyncTest::SetUp();
    peer_ = "127.0.0.1";

    // The service: answers each request as |answer_| says.
    ASSERT_TRUE(service_.listen(QHostAddress::LocalHost));
    QObject::connect(&service_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* socket = service_.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, [this, socket]() {
          request_ += socket->readAll();
          if (!request_.contains("\r\n\r\n")) return;
          socket->write(answer_(request_));
          socket->disconnectFromHost();
        });
      }
    });

    http_.SetSyncItems(sync_->items());
    http_.SetRelayResolver(
        [this](const Song& song, std::function<void(const RelaySource&)> done) {
          resolved_ << song.url();
          RelaySource source;
          if (service_url_.isValid()) {
            source.url = service_url_;
            source.authorization = "Bearer secret";
          }
          done(source);
        });
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* socket = server_.nextPendingConnection()) {
        http_.HandleConnection(socket, true);
      }
    });

    service_url_ = QUrl(QString("http://127.0.0.1:%1/library/parts/1/file.flac")
                            .arg(service_.serverPort()));
    Song plex;
    plex.Init("Hey", "Pixies", "Doolittle", kThreeMinutesNanosec);
    plex.set_url(QUrl("plex://server/library/metadata/1"));
    plex.set_basefilename("Hey.flac");
    plex.set_filesize(kContents.size());
    playlist_ << plex;
    item_ = Manifest(SyncSourceId::ForPlaylist(7)).items(0);
  }

  // The whole response: head and body.
  QByteArray Get(const QByteArray& headers = "",
                 const QByteArray& method = "GET") {
    request_.clear();
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server_.serverPort());
    EXPECT_TRUE(socket.waitForConnected(2000));
    socket.write(method + " " + QByteArray::fromStdString(item_.url()) +
                 " HTTP/1.1\r\nHost: localhost\r\n" + headers + "\r\n");
    QByteArray response;
    EXPECT_TRUE(QTest::qWaitFor(
        [&]() {
          response += socket.readAll();
          return socket.state() == QAbstractSocket::UnconnectedState;
        },
        5000));
    return response + socket.readAll();
  }

  static QByteArray Body(const QByteArray& response) {
    return response.mid(response.indexOf("\r\n\r\n") + 4);
  }

  // What the service sends: the file, or the part a Range asks for.
  static QByteArray File(const QByteArray& request) {
    if (request.contains("Range: bytes=5-")) {
      return "HTTP/1.1 206 Partial Content\r\n"
             "Content-Range: bytes 5-21/22\r\n"
             "Content-Length: 17\r\n\r\n" +
             kContents.mid(5);
    }
    return "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
           "Content-Length: 22\r\n\r\n" +
           kContents;
  }

  static const QByteArray kContents;
  QTcpServer service_;
  std::function<QByteArray(const QByteArray&)> answer_ = &File;
  QByteArray request_;
  QUrl service_url_;
  QList<QUrl> resolved_;
  MediaHttpServer http_{std::make_shared<StreamItemTable>()};
  QTcpServer server_;
  cpb::remote::SyncItem item_;
};

const QByteArray SyncRelayTest::kContents = "fLaC and then the song";

TEST_F(SyncRelayTest, FetchesTheSongFromTheService) {
  const QByteArray response = Get();
  EXPECT_TRUE(response.startsWith("HTTP/1.1 200 OK\r\n")) << response;
  EXPECT_TRUE(response.contains("Content-Type: audio/flac\r\n")) << response;
  EXPECT_TRUE(response.contains("Content-Length: 22\r\n")) << response;
  EXPECT_TRUE(response.contains("ETag: \"")) << response;
  EXPECT_EQ(kContents, Body(response));

  // Where the song's URL said, as the service wants it asked.
  EXPECT_EQ(QList<QUrl>{QUrl("plex://server/library/metadata/1")}, resolved_);
  EXPECT_TRUE(request_.startsWith("GET /library/parts/1/file.flac HTTP/1.1"))
      << request_;
  EXPECT_TRUE(request_.contains("Authorization: Bearer secret\r\n"))
      << request_;
}

TEST_F(SyncRelayTest, Resumes) {
  const QByteArray etag = QByteArray::fromStdString(
      '"' + item_.item_key() + ':' + item_.version() + '"');
  const QByteArray resumed =
      Get("Range: bytes=5-\r\nIf-Range: " + etag + "\r\n");
  EXPECT_TRUE(resumed.startsWith("HTTP/1.1 206 Partial Content\r\n"))
      << resumed;
  EXPECT_TRUE(resumed.contains("Content-Range: bytes 5-21/22\r\n")) << resumed;
  EXPECT_EQ(kContents.mid(5), Body(resumed));
  EXPECT_FALSE(request_.contains("If-Range")) << request_;

  // A song that's changed since starts over.
  const QByteArray changed =
      Get("Range: bytes=5-\r\nIf-Range: \"url/x:0-0\"\r\n");
  EXPECT_TRUE(changed.startsWith("HTTP/1.1 200 OK\r\n")) << changed;
  EXPECT_FALSE(request_.contains("Range:")) << request_;
  EXPECT_EQ(kContents, Body(changed));
}

TEST_F(SyncRelayTest, AnswersAHeadWithoutTheSong) {
  const QByteArray head = Get("", "HEAD");
  EXPECT_TRUE(head.startsWith("HTTP/1.1 200 OK\r\n")) << head;
  EXPECT_TRUE(head.endsWith("\r\n\r\n")) << head;
  EXPECT_TRUE(request_.startsWith("HEAD ")) << request_;
}

TEST_F(SyncRelayTest, SaysWhenTheServiceFails) {
  answer_ = [](const QByteArray&) -> QByteArray {
    return "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
  };
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 502"));

  answer_ = [](const QByteArray&) -> QByteArray {
    return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
  };
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 404"));
}

TEST_F(SyncRelayTest, ASongCutShortIsntWhole) {
  answer_ = [](const QByteArray&) -> QByteArray {
    return "HTTP/1.1 200 OK\r\nContent-Length: 22\r\n\r\n" + kContents.left(8);
  };
  // The connection is cut, so the remote can't take the part for the whole.
  const QByteArray response = Get();
  EXPECT_FALSE(response.endsWith(kContents)) << response;
  EXPECT_LT(Body(response).size(), kContents.size());
}

TEST_F(SyncRelayTest, SaysWhenTheSongCantBeFound) {
  service_url_ = QUrl();
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 502"));

  // Nor anything but the web.
  service_url_ = QUrl::fromLocalFile("/etc/passwd");
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 502"));
}

// A FLAC song, for planning.
Song FlacSong() {
  Song song;
  song.Init("Debaser", "Pixies", "Doolittle", kThreeMinutesNanosec);
  song.set_url(QUrl::fromLocalFile("/music/Debaser.flac"));
  song.set_filetype(Song::Type_Flac);
  song.set_bitrate(900);
  return song;
}

RendererCaps Caps(const QStringList& mime_types) {
  RendererCaps caps;
  for (const QString& mime_type : mime_types) {
    RendererCaps::Format format;
    format.mime_type = mime_type;
    caps.formats << format;
  }
  return caps;
}

const char kOpus[] = "audio/ogg; codecs=opus";

SyncSettings Encodable() {
  SyncSettings settings;
  settings.encodable_mime_types = QStringList{kOpus, "audio/mpeg"};
  return settings;
}

TEST(SyncPlanTest, SendsWhatTheRemotePlaysAsItIs) {
  const StreamPlan plan = StreamPlanner::PlanDownload(
      FlacSong(), Song::Type_Flac, Caps({"audio/flac", kOpus}), Encodable());
  EXPECT_EQ(StreamPlan::Direct, plan.mode);
  EXPECT_EQ("audio/flac", plan.mime_type);
}

TEST(SyncPlanTest, ConvertsWhatTheRemoteCantPlay) {
  const StreamPlan plan = StreamPlanner::PlanDownload(
      FlacSong(), Song::Type_Flac, Caps({"audio/mpeg"}), Encodable());
  EXPECT_EQ(StreamPlan::Convert, plan.mode);
  EXPECT_EQ("audio/mpeg", plan.mime_type);
  EXPECT_EQ("mp3", plan.extension);
  EXPECT_EQ("audio/x-raw", plan.decode_caps);
  EXPECT_TRUE(plan.tail.contains("lamemp3enc")) << plan.tail.toStdString();
}

TEST(SyncPlanTest, SkipsWhatCantBeConverted) {
  // Without a converter.
  EXPECT_EQ(StreamPlan::Unplayable,
            StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac,
                                        Caps({"audio/mpeg"}), SyncSettings())
                .mode);

  // Nor to something whose encoder isn't installed.
  SyncSettings opus_only;
  opus_only.encodable_mime_types = QStringList{kOpus};
  EXPECT_EQ(StreamPlan::Unplayable,
            StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac,
                                        Caps({"audio/mpeg"}), opus_only)
                .mode);
}

TEST(SyncPlanTest, ConvertsToWhatTheRemotePrefers) {
  SyncSettings settings = Encodable();
  EXPECT_EQ(kOpus,
            StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac,
                                        Caps({"audio/mpeg", kOpus}), settings)
                .mime_type);

  settings.preferred_mime_type = "audio/mpeg";
  EXPECT_EQ("audio/mpeg",
            StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac,
                                        Caps({"audio/mpeg", kOpus}), settings)
                .mime_type);
}

TEST(SyncPlanTest, ConvertsWhenTheRemoteAsks) {
  const RendererCaps caps = Caps({"audio/flac", kOpus});

  SyncSettings lossless = Encodable();
  lossless.convert_lossless = true;
  EXPECT_EQ(
      StreamPlan::Convert,
      StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac, caps, lossless)
          .mode);

  SyncSettings always = Encodable();
  always.always_convert = true;
  EXPECT_EQ(StreamPlan::Convert, StreamPlanner::PlanDownload(
                                     FlacSong(), Song::Type_Flac, caps, always)
                                     .mode);

  SyncSettings save_space = Encodable();
  save_space.save_space = true;
  save_space.max_bitrate_kbps = 96;
  const StreamPlan smaller = StreamPlanner::PlanDownload(
      FlacSong(), Song::Type_Flac, caps, save_space);
  EXPECT_EQ(StreamPlan::Convert, smaller.mode);
  EXPECT_EQ(96, smaller.bitrate_kbps);
  // A song under the bitrate is sent as it is.
  save_space.max_bitrate_kbps = 1000;
  EXPECT_EQ(
      StreamPlan::Direct,
      StreamPlanner::PlanDownload(FlacSong(), Song::Type_Flac, caps, save_space)
          .mode);
}

TEST(SyncPlanTest, ConvertsATrackCutFromALargerFile) {
  Song song = FlacSong();
  song.set_cue_path("/music/Doolittle.cue");
  song.set_beginning_nanosec(kNsecPerSec);
  song.set_end_nanosec(2 * kNsecPerSec);
  const StreamPlan plan = StreamPlanner::PlanDownload(
      song, Song::Type_Flac, Caps({"audio/flac", kOpus}), Encodable());
  EXPECT_EQ(StreamPlan::Convert, plan.mode);
  EXPECT_EQ(kNsecPerSec, plan.beginning_nanosec);
  EXPECT_EQ(2 * kNsecPerSec, plan.end_nanosec);
}

TEST(SyncPlanTest, TakesTheSettingsARemoteSent) {
  cpb::remote::RequestSyncManifest req;
  req.set_quality(cpb::remote::SYNC_QUALITY_ALWAYS_CONVERT);
  req.set_lossless(cpb::remote::SYNC_LOSSLESS_CONVERT);
  req.set_max_bitrate_kbps(64);
  req.set_preferred_mime_type("audio/mpeg");
  const SyncSettings settings =
      SyncSettings::FromSyncManifest(req, QStringList{kOpus});
  EXPECT_EQ(QStringList{kOpus}, settings.encodable_mime_types);
  EXPECT_TRUE(settings.always_convert);
  EXPECT_FALSE(settings.save_space);
  EXPECT_TRUE(settings.convert_lossless);
  EXPECT_EQ(64, settings.max_bitrate_kbps);
  EXPECT_EQ("audio/mpeg", settings.preferred_mime_type);
}

TEST_F(MediaSyncTest, ListsSongsToConvert) {
  QList<StreamItem> prepared;
  MediaSync::Hooks hooks;
  hooks.playlists = playlists_;
  hooks.downloads_allowed = []() { return true; };
  hooks.conversions.mime_types = QStringList{kOpus};
  hooks.conversions.prepare = [&prepared](const QList<StreamItem>& items) {
    prepared = items;
    // The second is converted already.
    return QList<qint64>{0, 4321, 0};
  };
  sync_.reset(new MediaSync(library_.get(), hooks, items_));
  sent_.reset(
      new QSignalSpy(sync_.get(), SIGNAL(SendToClient(int, QByteArray))));

  const cpb::remote::ResponseSyncManifest manifest =
      Manifest(SyncSourceId::ForAlbum("Pixies", "Doolittle"), 1, {kOpus});
  EXPECT_EQ(0, manifest.skipped());
  ASSERT_EQ(3, manifest.items_size());
  ASSERT_EQ(3, prepared.size());

  const cpb::remote::SyncItem& debaser = manifest.items(0);
  EXPECT_EQ(cpb::remote::SYNC_DELIVERY_CONVERTED, debaser.delivery());
  EXPECT_EQ(kOpus, debaser.mime_type());
  EXPECT_EQ(0, debaser.size_bytes());
  EXPECT_EQ(4321, manifest.items(1).size_bytes());
  // Kept apart from the original.
  const Song song = Find("Debaser");
  EXPECT_NE(SyncSong::ItemVersion(song).toStdString(), debaser.version());

  StreamItem item;
  QHostAddress peer;
  ASSERT_TRUE(Fetch(debaser.url(), &item, &peer));
  EXPECT_EQ(StreamPlan::Convert, item.plan.mode);
  EXPECT_EQ(item.etag, prepared[0].etag);
  EXPECT_EQ("Debaser", prepared[0].song.title());
}

// Writes |seconds| of a tone as a WAV file.
void WriteWav(const QString& path, int seconds) {
  const int rate = 8000;
  const int samples = rate * seconds;
  QByteArray data;
  for (int i = 0; i < samples; ++i) {
    const qint16 sample = qint16((i % 40 < 20) ? 8000 : -8000);
    data.append(char(sample & 0xff));
    data.append(char((sample >> 8) & 0xff));
  }
  auto u32 = [](quint32 v) {
    return QByteArray(1, char(v & 0xff)) + char((v >> 8) & 0xff) +
           char((v >> 16) & 0xff) + char((v >> 24) & 0xff);
  };
  auto u16 = [](quint16 v) {
    return QByteArray(1, char(v & 0xff)) + char((v >> 8) & 0xff);
  };
  QByteArray wav = "RIFF" + u32(36 + data.size()) + "WAVEfmt " + u32(16) +
                   u16(1) + u16(1) + u32(rate) + u32(rate * 2) + u16(2) +
                   u16(16) + "data" + u32(data.size()) + data;
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(wav);
}

class SyncConverterTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { gst_init(nullptr, nullptr); }

  void SetUp() override {
    if (!SyncConverter::EncodableMimeTypes().contains(kOpus)) {
      GTEST_SKIP() << "No Opus encoder";
    }
    ASSERT_TRUE(music_.isValid());
    ASSERT_TRUE(cache_.isValid());
    Reset(SyncConverter::kDefaultMaxCacheBytes);
  }

  void Reset(qint64 max_cache_bytes) {
    converter_.reset(new SyncConverter(cache_.path(), &tasks_, RelayResolver(),
                                       max_cache_bytes, 1));
  }

  // A song the remote can't play as it is, of |seconds|.
  StreamItem Item(const QString& name, int seconds = 1) {
    const QString path = music_.filePath(name + ".wav");
    if (!QFile::exists(path)) WriteWav(path, seconds);
    Song song;
    song.Init(name, "Pixies", "Doolittle", seconds * kNsecPerSec);
    song.set_url(QUrl::fromLocalFile(path));
    song.set_filetype(Song::Type_Wav);

    StreamItem item;
    item.song = song;
    item.req = MediaPlaybackRequest(song.url());
    item.etag = "\"url/" + name.toUtf8() + ":1\"";
    item.plan = StreamPlanner::PlanDownload(
        song, Song::Type_Wav, Caps({kOpus}),
        SyncSettings::FromSyncManifest(cpb::remote::RequestSyncManifest(),
                                       SyncConverter::EncodableMimeTypes()));
    EXPECT_EQ(StreamPlan::Convert, item.plan.mode);
    return item;
  }

  // Converts |item|, and gives the path it's converted to, or empty.
  QString Convert(const StreamItem& item) {
    bool done = false;
    QString path;
    converter_->Convert(item, [&](const QString& converted) {
      done = true;
      path = converted;
    });
    EXPECT_TRUE(QTest::qWaitFor([&]() { return done; }, 10000));
    return path;
  }

  // Waits for everything queued to be converted.
  void WaitForAll() {
    EXPECT_TRUE(
        QTest::qWaitFor([&]() { return tasks_.GetTasks().isEmpty(); }, 10000));
  }

  static QByteArray Contents(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QByteArray();
    return file.readAll();
  }

  QTemporaryDir music_;
  QTemporaryDir cache_;
  TaskManager tasks_;
  std::unique_ptr<SyncConverter> converter_;
};

TEST_F(SyncConverterTest, ConvertsASong) {
  const StreamItem item = Item("Debaser");
  EXPECT_EQ(QList<qint64>{0}, converter_->Prepare({item}));

  bool done = false;
  QString path;
  converter_->Convert(item, [&](const QString& converted) {
    done = true;
    path = converted;
  });
  // Shown in the task manager while it works.
  ASSERT_EQ(1, tasks_.GetTasks().size());
  EXPECT_EQ("Converting songs for remotes", tasks_.GetTasks()[0].name);
  EXPECT_EQ(1, tasks_.GetTasks()[0].progress_max);

  ASSERT_TRUE(QTest::qWaitFor([&]() { return done; }, 10000));
  EXPECT_EQ(converter_->PathFor(item), path);
  EXPECT_TRUE(Contents(path).startsWith("OggS"));
  EXPECT_TRUE(tasks_.GetTasks().isEmpty());
  EXPECT_EQ(QList<qint64>{QFileInfo(path).size()}, converter_->Prepare({item}));
  // Nothing half-written is left.
  EXPECT_EQ(QStringList{QFileInfo(path).fileName()},
            QDir(cache_.path()).entryList(QDir::Files));
}

TEST_F(SyncConverterTest, AConvertedSongIsReadyAtOnce) {
  const StreamItem item = Item("Debaser");
  const QString path = Convert(item);
  ASSERT_FALSE(path.isEmpty());

  // Even after a restart.
  Reset(SyncConverter::kDefaultMaxCacheBytes);
  QString again;
  converter_->Convert(item,
                      [&](const QString& converted) { again = converted; });
  EXPECT_EQ(path, again);
  EXPECT_TRUE(tasks_.GetTasks().isEmpty());
}

TEST_F(SyncConverterTest, ConvertsTheNextSongsAhead) {
  const QList<StreamItem> items = {Item("Debaser"), Item("Tame"),
                                   Item("Wave of Mutilation"), Item("Hey")};
  converter_->Prepare(items);
  ASSERT_FALSE(Convert(items[0]).isEmpty());
  WaitForAll();

  ASSERT_EQ(2, SyncConverter::kConvertAhead);
  EXPECT_TRUE(QFile::exists(converter_->PathFor(items[1])));
  EXPECT_TRUE(QFile::exists(converter_->PathFor(items[2])));
  EXPECT_FALSE(QFile::exists(converter_->PathFor(items[3])));
}

TEST_F(SyncConverterTest, SaysWhenASongCantBeConverted) {
  StreamItem item = Item("Debaser");
  QFile file(item.req.MediaUrl().toLocalFile());
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write("not a song");
  file.close();

  EXPECT_TRUE(Convert(item).isEmpty());
  EXPECT_TRUE(QDir(cache_.path()).entryList(QDir::Files).isEmpty());
  EXPECT_TRUE(tasks_.GetTasks().isEmpty());
}

TEST_F(SyncConverterTest, ConvertsATrackCutFromALargerFile) {
  const StreamItem whole = Item("Doolittle", 3);
  StreamItem track = whole;
  track.etag = "\"library/7:1\"";
  track.plan.beginning_nanosec = kNsecPerSec;
  track.plan.end_nanosec = 2 * kNsecPerSec;

  const QString whole_path = Convert(whole);
  const QString track_path = Convert(track);
  ASSERT_FALSE(whole_path.isEmpty());
  ASSERT_FALSE(track_path.isEmpty());
  EXPECT_NE(whole_path, track_path);
  EXPECT_TRUE(Contents(track_path).startsWith("OggS"));
  // A third of the song, give or take the headers.
  EXPECT_LT(QFileInfo(track_path).size(), QFileInfo(whole_path).size() / 2);
}

TEST_F(SyncConverterTest, KeepsTheCacheUnderItsLimit) {
  Reset(1);
  const StreamItem first = Item("Debaser");
  const StreamItem second = Item("Tame");
  const QString first_path = Convert(first);
  ASSERT_FALSE(first_path.isEmpty());
  EXPECT_TRUE(QFile::exists(first_path));

  // The one used longest ago goes, but not the one just converted.
  const QString second_path = Convert(second);
  ASSERT_FALSE(second_path.isEmpty());
  EXPECT_FALSE(QFile::exists(first_path));
  EXPECT_TRUE(QFile::exists(second_path));
}

TEST_F(SyncConverterTest, AnswersFromAnyThread) {
  const StreamItem item = Item("Debaser");
  const ConversionWaiter waiter = converter_->Waiter();
  QString path;
  bool done = false;
  std::unique_ptr<QThread> thread(QThread::create([&]() {
    waiter(item, [&](const QString& converted) {
      path = converted;
      done = true;
    });
  }));
  thread->start();
  thread->wait();
  ASSERT_TRUE(QTest::qWaitFor([&]() { return done; }, 10000));
  EXPECT_EQ(converter_->PathFor(item), path);

  // Once it's gone, nothing answers.
  converter_.reset();
  bool answered = false;
  waiter(item, [&](const QString&) { answered = true; });
  QCoreApplication::processEvents();
  EXPECT_FALSE(answered);
}

class SyncConvertDownloadTest : public SyncConverterTest {
 protected:
  void SetUp() override {
    SyncConverterTest::SetUp();
    if (IsSkipped()) return;
    item_ = Item("Debaser");
    item_.id = 1;
    items_->Set(kToken, QHostAddress::LocalHost, {item_});

    http_.SetSyncItems(items_);
    http_.SetConversionWaiter(converter_->Waiter());
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* socket = server_.nextPendingConnection()) {
        http_.HandleConnection(socket, true);
      }
    });
  }

  QByteArray Get(const QByteArray& headers = "") {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server_.serverPort());
    EXPECT_TRUE(socket.waitForConnected(2000));
    socket.write("GET /d/" + kToken + "/1 HTTP/1.1\r\nHost: localhost\r\n" +
                 headers + "\r\n");
    QByteArray response;
    EXPECT_TRUE(QTest::qWaitFor(
        [&]() {
          response += socket.readAll();
          return socket.state() == QAbstractSocket::UnconnectedState;
        },
        10000));
    return response + socket.readAll();
  }

  static QByteArray Body(const QByteArray& response) {
    return response.mid(response.indexOf("\r\n\r\n") + 4);
  }

  static const QByteArray kToken;
  StreamItem item_;
  std::shared_ptr<StreamItemTable> items_ = std::make_shared<StreamItemTable>();
  MediaHttpServer http_{std::make_shared<StreamItemTable>()};
  QTcpServer server_;
};

const QByteArray SyncConvertDownloadTest::kToken =
    "0123456789abcdef0123456789abcdef";

TEST_F(SyncConvertDownloadTest, DownloadsTheConvertedSong) {
  const QByteArray response = Get();
  ASSERT_TRUE(response.startsWith("HTTP/1.1 200 OK\r\n")) << response.data();
  EXPECT_TRUE(response.contains("Content-Type: audio/ogg; codecs=opus\r\n"));
  const QString path = converter_->PathFor(item_);
  EXPECT_TRUE(response.contains(
      "ETag: " + ConvertResponder::FileETag(item_, path) + "\r\n"))
      << response.data();
  EXPECT_EQ(Contents(path), Body(response));
}

TEST_F(SyncConvertDownloadTest, ResumesTheSameConversion) {
  ASSERT_TRUE(Get().startsWith("HTTP/1.1 200"));
  const QString path = converter_->PathFor(item_);
  const QByteArray etag = ConvertResponder::FileETag(item_, path);

  const QByteArray resumed =
      Get("Range: bytes=5-\r\nIf-Range: " + etag + "\r\n");
  EXPECT_TRUE(resumed.startsWith("HTTP/1.1 206")) << resumed.data();
  EXPECT_EQ(Contents(path).mid(5), Body(resumed));

  // Another conversion of it, such as the original's ETag, starts over.
  const QByteArray other =
      Get("Range: bytes=5-\r\nIf-Range: " + item_.etag + "\r\n");
  EXPECT_TRUE(other.startsWith("HTTP/1.1 200 OK")) << other.data();
  EXPECT_EQ(Contents(path), Body(other));
}

TEST_F(SyncConvertDownloadTest, SaysWhenTheSongCantBeConverted) {
  QFile file(item_.req.MediaUrl().toLocalFile());
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write("not a song");
  file.close();
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 500"));
}

TEST_F(SyncConvertDownloadTest, NotFoundWithoutAConverter) {
  http_.SetConversionWaiter(ConversionWaiter());
  EXPECT_TRUE(Get().startsWith("HTTP/1.1 404"));
}

}  // namespace
