/* This file is part of Clementine.
   Copyright 2026, Clementine Developers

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

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QHostAddress>
#include <QImage>
#include <QMetaType>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <functional>
#include <memory>

#include "core/application.h"
#include "core/database.h"
#include "core/song.h"
#include "core/timeconstants.h"
#include "gtest/gtest.h"
#include "internet/remoteclementine/remoteclementineconnection.h"
#include "internet/remoteclementine/remoteclementinediscovery.h"
#include "internet/remoteclementine/remoteclementineparser.h"
#include "internet/remoteclementine/remoteclementineproxy.h"
#include "internet/remoteclementine/tlspsksocket.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "networkremote/outgoingdatacreator.h"
#include "networkremote/pairing/pairinglink.h"
#include "networkremote/pairing/remotekeys.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/pairing/remotetls.h"
#include "networkremote/protocolsniffer.h"
#include "networkremote/remoteclient.h"
#include "networkremote/streaming/mediahttpserver.h"
#include "networkremote/streaming/streamitemtable.h"
#include "networkremote/sync/mediasync.h"
#include "networkremote/sync/syncsourceid.h"
#include "remotecontrolmessages.pb.h"
#include "test_utils.h"

namespace {

const char kServerId[] = "0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13";
const char kOtherServerId[] = "11111111-2222-3333-4444-555555555555";
constexpr qint64 kThreeMinutesNanosec = 3 * 60 * kNsecPerSec;

QByteArray SequentialBytes(int from, int count) {
  QByteArray bytes;
  bytes.reserve(count);
  for (int i = 0; i < count; ++i) {
    bytes.append(static_cast<char>((from + i) & 0xff));
  }
  return bytes;
}

QByteArray MakePng(Qt::GlobalColor color) {
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(color);
  QByteArray data;
  QBuffer buffer(&data);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "PNG");
  return data;
}

bool HaveMlKem() {
  return OpenSSL_version_num() >= 0x30500000L &&
         QSslSocket::sslLibraryVersionNumber() >= 0x30500000L;
}

void WaitFor(const std::function<bool()>& done, int timeout_msec = 10000) {
  QDeadlineTimer deadline(timeout_msec);
  while (!done() && !deadline.hasExpired()) {
    QTest::qWait(10);
  }
}

Song MakeLibrarySong(const QString& title, const QString& artist,
                     const QString& album, const QUrl& url,
                     Song::FileType filetype = Song::Type_Flac,
                     qint64 filesize = 1024) {
  Song song;
  song.Init(title, artist, album, kThreeMinutesNanosec);
  song.set_directory_id(1);
  song.set_url(url);
  song.set_mtime(1700000000);
  song.set_ctime(1700000000);
  song.set_filesize(filesize);
  song.set_filetype(filetype);
  song.set_year(2020);
  song.set_track(1);
  song.set_disc(1);
  return song;
}

// ============================================================================
// 1. pairinglink::ParseLink
// ============================================================================

TEST(PairingLinkParseTest, ParsesClementineRemoteAndHttpsLinks) {
  const QByteArray secret = SequentialBytes(0, 32);
  const QString generated = pairinglink::Link(
      {"192.168.1.20", "fd00::20", "zem.local"}, 5500, kServerId, secret);

  pairinglink::ParsedLink parsed;
  ASSERT_TRUE(pairinglink::ParseLink(generated, &parsed));
  EXPECT_EQ((QStringList{"192.168.1.20", "fd00::20", "zem.local"}),
            parsed.hosts);
  EXPECT_EQ(5500, parsed.port);
  EXPECT_EQ(QString::fromLatin1(kServerId), parsed.server_id);
  EXPECT_EQ(secret, parsed.link_secret);

  // https:// equivalent with unknown query params that must be ignored.
  const QString https_link =
      QStringLiteral(
          "  https://clementine.example/pair?v=1"
          "&host=10.0.0.5&host=2001%3Adb8%3A%3A1&host=livingroom.local"
          "&port=5511&id=%1&secret=%2&future_param=ignored&x=42  ")
          .arg(kServerId)
          .arg(QString::fromLatin1(remotekeys::ToBase64Url(secret)));
  pairinglink::ParsedLink https_parsed;
  ASSERT_TRUE(pairinglink::ParseLink(https_link, &https_parsed));
  EXPECT_EQ((QStringList{"10.0.0.5", "2001:db8::1", "livingroom.local"}),
            https_parsed.hosts);
  EXPECT_EQ(5511, https_parsed.port);
  EXPECT_EQ(QString::fromLatin1(kServerId), https_parsed.server_id);
  EXPECT_EQ(secret, https_parsed.link_secret);
}

TEST(PairingLinkParseTest, RejectsInvalidLinksWithoutModifyingOutput) {
  const QByteArray secret = SequentialBytes(0, 32);
  const QString b64_secret =
      QString::fromLatin1(remotekeys::ToBase64Url(secret));
  ASSERT_EQ(43, b64_secret.size());

  const QStringList bad_links = {
      // Empty / garbage / unsupported schemes.
      "",
      "not a link",
      "http://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" + b64_secret,
      "ftp://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" + b64_secret,
      "clementine-remote://other?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret,
      // Missing or unsupported version.
      "clementine-remote://pair?host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret,
      "clementine-remote://pair?v=2&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret,
      // Missing or empty host.
      "clementine-remote://pair?v=1&port=5500&id=abc&secret=" + b64_secret,
      "clementine-remote://pair?v=1&host=&port=5500&id=abc&secret=" +
          b64_secret,
      // Invalid port.
      "clementine-remote://pair?v=1&host=10.0.0.1&id=abc&secret=" + b64_secret,
      "clementine-remote://pair?v=1&host=10.0.0.1&port=0&id=abc&secret=" +
          b64_secret,
      "clementine-remote://pair?v=1&host=10.0.0.1&port=65536&id=abc&secret=" +
          b64_secret,
      "clementine-remote://pair?v=1&host=10.0.0.1&port=abc&id=abc&secret=" +
          b64_secret,
      // Missing / empty id.
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&secret=" +
          b64_secret,
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=&secret=" +
          b64_secret,
      // Invalid secrets: missing, short, long, padded, standard base64 chars,
      // non-canonical spare bits in the 43rd char.
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc",
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret.left(42),
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret + "A",
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret + "=",
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret.left(42) + "+",
      "clementine-remote://pair?v=1&host=10.0.0.1&port=5500&id=abc&secret=" +
          b64_secret.left(42) + "9",  // '9' has non-zero low bits for 32 bytes.
  };

  for (const QString& bad : bad_links) {
    pairinglink::ParsedLink out;
    out.hosts = {"sentinel"};
    out.port = 1234;
    out.server_id = "keep";
    out.link_secret = QByteArray("keep");

    EXPECT_FALSE(pairinglink::ParseLink(bad, &out)) << bad.toStdString();
    EXPECT_EQ(QStringList{"sentinel"}, out.hosts) << bad.toStdString();
    EXPECT_EQ(1234, out.port) << bad.toStdString();
    EXPECT_EQ("keep", out.server_id) << bad.toStdString();
    EXPECT_EQ(QByteArray("keep"), out.link_secret) << bad.toStdString();
  }

  EXPECT_FALSE(pairinglink::ParseLink(
      pairinglink::Link({"10.0.0.1"}, 5500, kServerId, secret), nullptr));
}

// ============================================================================
// 2. RemoteClementineParser
// ============================================================================

TEST(RemoteClementineParserTest, TrackAndCoverArtUrlsRoundTrip) {
  const QString remote_url =
      QString::fromUtf8("file:///music/Björk/Track #1?v=2&part=a%20b.flac");
  const QString source_id =
      SyncSourceId::ForAlbum("AC/DC", "Back in Black?").ToString();

  const QUrl track_url = RemoteClementineParser::MakeTrackUrl(
      kServerId, remote_url, source_id, 42);
  ASSERT_TRUE(track_url.isValid());
  EXPECT_EQ(QString::fromLatin1(RemoteClementineParser::kScheme),
            track_url.scheme());

  // Survives serialization to string (as stored in SQLite).
  const QUrl reloaded(track_url.toString());
  EXPECT_EQ(QString::fromLatin1(kServerId),
            RemoteClementineParser::ServerIdFromUrl(reloaded));
  EXPECT_EQ(remote_url, RemoteClementineParser::RemoteUrlFromUrl(reloaded));
  EXPECT_EQ(source_id, RemoteClementineParser::SyncSourceIdFromUrl(reloaded));
  EXPECT_EQ(42, RemoteClementineParser::RemoteSongIdFromUrl(reloaded));

  // Wrong scheme returns empty / -1.
  const QUrl wrong("http://example.com/track?url=a&source=b&id=7");
  EXPECT_TRUE(RemoteClementineParser::ServerIdFromUrl(wrong).isEmpty());
  EXPECT_TRUE(RemoteClementineParser::RemoteUrlFromUrl(wrong).isEmpty());
  EXPECT_TRUE(RemoteClementineParser::SyncSourceIdFromUrl(wrong).isEmpty());
  EXPECT_EQ(-1, RemoteClementineParser::RemoteSongIdFromUrl(wrong));

  // Cover art URL round-trip.
  const QString cover_url =
      RemoteClementineParser::MakeCoverArtUrl(kServerId, remote_url, source_id);
  ASSERT_FALSE(cover_url.isEmpty());
  EXPECT_TRUE(cover_url.startsWith("clementine-art://"));

  QString parsed_server;
  QString parsed_remote;
  QString parsed_source;
  ASSERT_TRUE(RemoteClementineParser::ParseCoverArtUrl(
      cover_url, &parsed_server, &parsed_remote, &parsed_source));
  EXPECT_EQ(QString::fromLatin1(kServerId), parsed_server);
  EXPECT_EQ(remote_url, parsed_remote);
  EXPECT_EQ(source_id, parsed_source);

  EXPECT_FALSE(RemoteClementineParser::ParseCoverArtUrl(
      "https://example.com/cover.jpg", &parsed_server, &parsed_remote,
      &parsed_source));
  EXPECT_FALSE(RemoteClementineParser::ParseCoverArtUrl(
      "clementine-art://server/wrong?url=file:///a.mp3", &parsed_server,
      &parsed_remote, &parsed_source));

  // Mixed-case / non-hostname server_id round-trips losslessly via the server
  // query parameter.
  const QString mixed_server_id = "Server_ID+Mixed/Case";
  const QUrl mixed_track = RemoteClementineParser::MakeTrackUrl(
      mixed_server_id, remote_url, source_id, 7);
  EXPECT_EQ(mixed_server_id, RemoteClementineParser::ServerIdFromUrl(
                                 QUrl(mixed_track.toString())));
  const QString mixed_cover = RemoteClementineParser::MakeCoverArtUrl(
      mixed_server_id, remote_url, source_id);
  ASSERT_TRUE(RemoteClementineParser::ParseCoverArtUrl(
      mixed_cover, &parsed_server, &parsed_remote, &parsed_source));
  EXPECT_EQ(mixed_server_id, parsed_server);
}

TEST(RemoteClementineParserTest, SyncSourceIdForSongSelection) {
  EXPECT_EQ(SyncSourceId::ForAlbum("Album Artist", "Album").ToString(),
            RemoteClementineParser::SyncSourceIdForSong("Album Artist", "Album",
                                                        "Track Artist", 10));
  EXPECT_EQ(SyncSourceId::ForAlbum("Track Artist", "Album").ToString(),
            RemoteClementineParser::SyncSourceIdForSong("", "Album",
                                                        "Track Artist", 10));
  EXPECT_EQ(
      SyncSourceId::ForSong(10).ToString(),
      RemoteClementineParser::SyncSourceIdForSong("", "", "Track Artist", 10));
  EXPECT_EQ(SyncSourceId::ForSong(10).ToString(),
            RemoteClementineParser::SyncSourceIdForSong("", "", "", 10));
  EXPECT_EQ(
      SyncSourceId::ForArtist("Track Artist").ToString(),
      RemoteClementineParser::SyncSourceIdForSong("", "", "Track Artist", -1));
  EXPECT_TRUE(
      RemoteClementineParser::SyncSourceIdForSong("", "", "", 0).isEmpty());
}

TEST(RemoteClementineParserTest, ImportsSqliteWithRowidGapsAndFiltering) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  const QString db_path = dir.filePath("exported.db");

  int id_kept_auto_art = -1;
  int id_kept_manual_art = -1;
  int id_kept_untagged = -1;
  {
    Database db(nullptr, nullptr, db_path);
    LibraryBackend backend;
    backend.Init(&db, Library::kSongsTable, Library::kDirsTable,
                 Library::kSubdirsTable, Library::kFtsTable);
    backend.AddDirectory("/music");

    Song s1 = MakeLibrarySong("Debaser", "Pixies", "Doolittle",
                              QUrl::fromLocalFile("/music/debaser.flac"));
    s1.set_art_automatic("/music/folder.jpg");

    Song s2_deleted = MakeLibrarySong("Deleted", "Pixies", "Doolittle",
                                      QUrl::fromLocalFile("/music/del.flac"));

    Song s3_unavail = MakeLibrarySong("Gone", "Pixies", "Doolittle",
                                      QUrl::fromLocalFile("/music/gone.flac"));

    Song s4_manual = MakeLibrarySong("Tame", "Pixies", "Doolittle",
                                     QUrl::fromLocalFile("/music/tame.flac"));
    s4_manual.set_art_manual("/remote/secret/cover.png");

    Song s5_stream = MakeLibrarySong("Radio", "SomaFM", "",
                                     QUrl("http://ice.somafm.com/groove"),
                                     Song::Type_Stream);

    Song s6_untagged = MakeLibrarySong(
        "Raw Recording", "", "", QUrl::fromLocalFile("/music/untagged.mp3"),
        Song::Type_Mpeg);
    s6_untagged.set_art_manual(Song::kManuallyUnsetCover);

    backend.AddOrUpdateSongs(SongList()
                             << s1 << s2_deleted << s3_unavail << s4_manual
                             << s5_stream << s6_untagged);

    for (const Song& s : backend.GetAllSongs()) {
      if (s.title() == "Debaser") id_kept_auto_art = s.id();
      if (s.title() == "Deleted") backend.DeleteSongs(SongList() << s);
      if (s.title() == "Gone") backend.MarkSongsUnavailable(SongList() << s);
      if (s.title() == "Tame") id_kept_manual_art = s.id();
      if (s.title() == "Raw Recording") id_kept_untagged = s.id();
    }
  }
  for (const QString& name : QSqlDatabase::connectionNames()) {
    QSqlDatabase::removeDatabase(name);
  }

  ASSERT_GT(id_kept_auto_art, 0);
  ASSERT_GT(id_kept_manual_art,
            id_kept_auto_art + 1);  // Gap after delete/unavail.
  ASSERT_GT(id_kept_untagged, id_kept_manual_art);

  SongList imported;
  QString error;
  ASSERT_TRUE(RemoteClementineParser::ImportSongsFromSqlite(db_path, kServerId,
                                                            &imported, &error))
      << error.toStdString();

  // Unavailable song and non-file:// stream are excluded.
  ASSERT_EQ(3, imported.size());

  QMap<QString, Song> by_title;
  for (const Song& s : imported) {
    by_title.insert(s.title(), s);
    EXPECT_EQ(-1, s.id());
    EXPECT_EQ(0, s.directory_id());
    // art_manual must ALWAYS be cleared so local Clementine never probes
    // remote filesystem paths.
    EXPECT_TRUE(s.art_manual().isEmpty()) << s.title().toStdString();
  }

  ASSERT_TRUE(by_title.contains("Debaser"));
  const Song& debaser = by_title["Debaser"];
  EXPECT_EQ(id_kept_auto_art,
            RemoteClementineParser::RemoteSongIdFromUrl(debaser.url()));
  EXPECT_EQ("file:///music/debaser.flac",
            RemoteClementineParser::RemoteUrlFromUrl(debaser.url()));
  EXPECT_EQ(SyncSourceId::ForAlbum("Pixies", "Doolittle").ToString(),
            RemoteClementineParser::SyncSourceIdFromUrl(debaser.url()));
  EXPECT_TRUE(debaser.art_automatic().startsWith("clementine-art://"));

  ASSERT_TRUE(by_title.contains("Tame"));
  const Song& tame = by_title["Tame"];
  EXPECT_EQ(id_kept_manual_art,
            RemoteClementineParser::RemoteSongIdFromUrl(tame.url()));
  EXPECT_TRUE(tame.art_automatic().startsWith("clementine-art://"));
  EXPECT_TRUE(tame.art_manual().isEmpty());

  ASSERT_TRUE(by_title.contains("Raw Recording"));
  const Song& untagged = by_title["Raw Recording"];
  EXPECT_EQ(id_kept_untagged,
            RemoteClementineParser::RemoteSongIdFromUrl(untagged.url()));
  EXPECT_EQ(SyncSourceId::ForSong(id_kept_untagged).ToString(),
            RemoteClementineParser::SyncSourceIdFromUrl(untagged.url()));
  // kManuallyUnsetCover means no cover art.
  EXPECT_TRUE(untagged.art_automatic().isEmpty());
}

// ============================================================================
// 3. RemoteClementineDiscovery (TXT parsing & self-SID filtering)
// ============================================================================

class FakeRemoteClementineDiscovery : public RemoteClementineDiscovery {
 public:
  void Start() override {}

  using RemoteClementineDiscovery::ServiceAdded;
  using RemoteClementineDiscovery::ServiceRemoved;
  using RemoteClementineDiscovery::ServiceResolved;
};

TEST(RemoteClementineDiscoveryTest, ParsesWireAndStringTxtRecords) {
  QByteArray wire;
  auto append_entry = [&wire](const QByteArray& entry) {
    wire.append(static_cast<char>(entry.size()));
    wire.append(entry);
  };
  append_entry("sid=7tMkv-aeCxp20LT8");
  append_entry("");  // zero-length entry ignored
  append_entry("SID=duplicate_ignored");
  append_entry("note=a=b=c");
  append_entry("noequals");

  const QMap<QString, QString> parsed =
      RemoteClementineDiscovery::ParseTxtRecords(wire);
  EXPECT_EQ("7tMkv-aeCxp20LT8", parsed.value("sid"));
  EXPECT_EQ("a=b=c", parsed.value("note"));
  EXPECT_FALSE(parsed.contains("noequals"));

  // Truncated trailing entry is dropped safely.
  QByteArray truncated("\x06sid=ab\x10short", 13);
  const QMap<QString, QString> trunc_parsed =
      RemoteClementineDiscovery::ParseTxtRecords(truncated);
  EXPECT_EQ("ab", trunc_parsed.value("sid"));
  EXPECT_EQ(1, trunc_parsed.size());
}

TEST(RemoteClementineDiscoveryTest, FiltersSelfSidAndDeduplicatesInterfaces) {
  FakeRemoteClementineDiscovery discovery;
  const QString own_sid =
      QString::fromLatin1(remotekeys::ZeroconfTag(kServerId));
  const QString other_sid =
      QString::fromLatin1(remotekeys::ZeroconfTag(kOtherServerId));
  discovery.SetOwnSidForTesting(own_sid);

  QSignalSpy changed(&discovery, &RemoteClementineDiscovery::ServersChanged);

  // Own advertisement is ignored.
  DiscoveredClementine self_server;
  self_server.service_key = "en0/self";
  self_server.name = "This Mac";
  self_server.host = "192.168.1.10";
  self_server.port = 5500;
  self_server.sid = own_sid;
  discovery.ServiceAdded(self_server.service_key);
  discovery.ServiceResolved(self_server.service_key, self_server);
  EXPECT_TRUE(discovery.Servers().isEmpty());
  EXPECT_EQ(0, changed.count());

  // Peer advertised on two interfaces deduplicates by sid.
  DiscoveredClementine peer_v4;
  peer_v4.service_key = "en0/peer";
  peer_v4.name = "Living Room";
  peer_v4.host = "192.168.1.20";
  peer_v4.port = 5500;
  peer_v4.sid = other_sid;

  DiscoveredClementine peer_v6 = peer_v4;
  peer_v6.service_key = "en1/peer";
  peer_v6.host = "fd00::20";

  discovery.ServiceAdded(peer_v4.service_key);
  discovery.ServiceResolved(peer_v4.service_key, peer_v4);
  discovery.ServiceAdded(peer_v6.service_key);
  discovery.ServiceResolved(peer_v6.service_key, peer_v6);

  ASSERT_EQ(1, discovery.Servers().size());
  EXPECT_EQ("Living Room", discovery.Servers()[0].name);
  EXPECT_EQ("192.168.1.20", discovery.Servers()[0].host);
  EXPECT_EQ(other_sid, discovery.Servers()[0].sid);

  // Removing one interface keeps the peer via the surviving interface.
  discovery.ServiceRemoved(peer_v4.service_key);
  ASSERT_EQ(1, discovery.Servers().size());
  EXPECT_EQ("fd00::20", discovery.Servers()[0].host);

  // Removing the last interface removes the peer.
  discovery.ServiceRemoved(peer_v6.service_key);
  EXPECT_TRUE(discovery.Servers().isEmpty());
}

// ============================================================================
// 4. TlsPskSocket end-to-end against real remotetls::SslTcpServer +
//    RemotePairing
// ============================================================================

class TlsPskSocketTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    QCoreApplication::setOrganizationName("ClementineTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       dir_.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());

    if (!remotetls::Available()) {
      GTEST_SKIP() << "TLS 1.3 with PSK not available";
    }

    now_ = QDateTime(QDate(2026, 12, 23), QTime(12, 0), Qt::UTC);
    pairing_ = std::make_unique<RemotePairing>("TlsPskSocketTest", kServerId,
                                               [this]() { return now_; });

    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* raw = server_.nextPendingConnection()) {
        QSslSocket* ssl = qobject_cast<QSslSocket*>(raw);
        ASSERT_NE(nullptr, ssl);
        QObject::connect(ssl, &QSslSocket::readyRead, ssl, [this, ssl]() {
          if (!ssl->isEncrypted()) {
            if (ssl->property("tls_started").toBool()) return;
            char first = 0;
            if (ssl->peek(&first, 1) != 1) return;
            ssl->setProperty("tls_started", true);
            QObject::connect(ssl, &QSslSocket::encrypted, ssl, [this, ssl]() {
              accepted_ << remotetls::Identity(ssl);
            });
            remotetls::StartServerHandshake(ssl, pairing_.get());
            return;
          }
          // Echo decrypted payload back to verify bidirectional I/O.
          const QByteArray payload = ssl->readAll();
          if (!payload.isEmpty()) {
            ssl->write(payload);
            ssl->flush();
          }
        });
      }
    });
  }

  QTemporaryDir dir_;
  QDateTime now_;
  std::unique_ptr<RemotePairing> pairing_;
  remotetls::SslTcpServer server_;
  QList<remotekeys::Identity> accepted_;
};

TEST_F(TlsPskSocketTest, HandshakesWithP1L1AndD1AndTransfersPayload) {
  const RemotePairing::Offer offer = pairing_->PairingOffer();

  // 1) Pairing code identity (p1)
  {
    TlsPskSocket sock;
    QSignalSpy encrypted(&sock, &TlsPskSocket::Encrypted);
    QSignalSpy error(&sock, &TlsPskSocket::ErrorOccurred);
    sock.ConnectToHost("127.0.0.1", server_.serverPort(), "p1",
                       remotekeys::PairingKey(offer.code));
    WaitFor([&]() { return encrypted.count() > 0 || error.count() > 0; });
    ASSERT_EQ(1, encrypted.count());
    EXPECT_EQ(0, error.count());
    EXPECT_TRUE(sock.IsEncrypted());
    const QString group = encrypted[0][0].toString();
    if (HaveMlKem()) {
      EXPECT_EQ("X25519MLKEM768", group);
    } else {
      EXPECT_EQ(0, group.compare("X25519", Qt::CaseInsensitive))
          << group.toStdString();
    }
    EXPECT_EQ(group, sock.negotiated_group());
    WaitFor([&]() { return accepted_.size() >= 1; });
    ASSERT_EQ(1, accepted_.size());
    EXPECT_EQ(remotekeys::KeyKind::Pairing, accepted_[0].kind);
    sock.Close();
  }

  // 2) Link secret identity (l1)
  {
    TlsPskSocket sock;
    QSignalSpy encrypted(&sock, &TlsPskSocket::Encrypted);
    sock.ConnectToHost("127.0.0.1", server_.serverPort(), "l1",
                       remotekeys::LinkKey(offer.link_secret));
    WaitFor([&]() { return encrypted.count() > 0; });
    ASSERT_EQ(1, encrypted.count());
    WaitFor([&]() { return accepted_.size() >= 2; });
    ASSERT_EQ(2, accepted_.size());
    EXPECT_EQ(remotekeys::KeyKind::Link, accepted_[1].kind);
    sock.Close();
  }

  // 3) Device identity (d1:) + bidirectional multi-KiB payload echo
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(remotekeys::ParseIdentity("p1"), "TestDesktop", 0,
                             QString(), &paired));
  {
    TlsPskSocket sock;
    QSignalSpy encrypted(&sock, &TlsPskSocket::Encrypted);
    QByteArray echoed;
    QObject::connect(&sock, &TlsPskSocket::ReadyRead,
                     [&]() { echoed.append(sock.ReadAll()); });

    sock.ConnectToHost("127.0.0.1", server_.serverPort(),
                       remotekeys::NewDeviceIdentity(paired.secret),
                       remotekeys::DevicePsk(paired.secret));
    WaitFor([&]() { return encrypted.count() > 0; });
    ASSERT_EQ(1, encrypted.count());

    const QByteArray payload = SequentialBytes(7, 32768);
    EXPECT_EQ(payload.size(), sock.Write(payload));
    WaitFor([&]() { return echoed.size() >= payload.size(); });
    EXPECT_EQ(payload, echoed);

    WaitFor([&]() { return accepted_.size() >= 3; });
    ASSERT_EQ(3, accepted_.size());
    EXPECT_EQ(remotekeys::KeyKind::Device, accepted_[2].kind);
    EXPECT_EQ(paired.device_id, accepted_[2].id);
    sock.Close();
  }
}

TEST_F(TlsPskSocketTest,
       WrongKeyReportsHandshakeRejectedAndClosedPortConnectFailed) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(remotekeys::ParseIdentity("p1"), "Desktop", 0,
                             QString(), &paired));

  // Wrong PSK for valid device identity -> HandshakeRejected.
  {
    TlsPskSocket sock;
    TlsPskSocket::Error got_error = TlsPskSocket::Error::Disconnected;
    bool got_signal = false;
    QObject::connect(&sock, &TlsPskSocket::ErrorOccurred,
                     [&](TlsPskSocket::Error err, const QString&) {
                       got_error = err;
                       got_signal = true;
                     });
    sock.ConnectToHost("127.0.0.1", server_.serverPort(),
                       remotekeys::NewDeviceIdentity(paired.secret),
                       QByteArray(remotekeys::kKeySize, 'z'));
    WaitFor([&]() { return got_signal; });
    ASSERT_TRUE(got_signal);
    EXPECT_EQ(TlsPskSocket::Error::HandshakeRejected, got_error);
    EXPECT_FALSE(sock.IsEncrypted());
  }

  // Unreachable port -> ConnectFailed.
  quint16 closed_port = 0;
  {
    QTcpServer temp;
    ASSERT_TRUE(temp.listen(QHostAddress::LocalHost));
    closed_port = temp.serverPort();
  }
  {
    TlsPskSocket sock;
    TlsPskSocket::Error got_error = TlsPskSocket::Error::Disconnected;
    bool got_signal = false;
    QObject::connect(&sock, &TlsPskSocket::ErrorOccurred,
                     [&](TlsPskSocket::Error err, const QString&) {
                       got_error = err;
                       got_signal = true;
                     });
    sock.ConnectToHost("127.0.0.1", closed_port, "p1",
                       QByteArray(remotekeys::kKeySize, 'a'), 3000);
    WaitFor([&]() { return got_signal; });
    ASSERT_TRUE(got_signal);
    EXPECT_EQ(TlsPskSocket::Error::ConnectFailed, got_error);
  }
}

TEST_F(TlsPskSocketTest, RejectsCertificateOnlyTls13ServerWithoutPsk) {
  // Build an ephemeral self-signed Ed25519 certificate in memory for a rogue
  // TLS 1.3 server that ignores PSK and tries certificate authentication.
  EVP_PKEY_CTX* kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
  ASSERT_NE(nullptr, kctx);
  auto free_kctx = qScopeGuard([&]() { EVP_PKEY_CTX_free(kctx); });
  ASSERT_EQ(1, EVP_PKEY_keygen_init(kctx));
  EVP_PKEY* pkey = nullptr;
  ASSERT_EQ(1, EVP_PKEY_keygen(kctx, &pkey));
  auto free_pkey = qScopeGuard([&]() { EVP_PKEY_free(pkey); });

  X509* cert = X509_new();
  ASSERT_NE(nullptr, cert);
  auto free_cert = qScopeGuard([&]() { X509_free(cert); });
  ASSERT_EQ(1, X509_set_version(cert, 2));
  ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
  X509_gmtime_adj(X509_get_notBefore(cert), -60);
  X509_gmtime_adj(X509_get_notAfter(cert), 3600);
  ASSERT_EQ(1, X509_set_pubkey(cert, pkey));
  X509_NAME* name = X509_NAME_new();
  ASSERT_NE(nullptr, name);
  auto free_name = qScopeGuard([&]() { X509_NAME_free(name); });
  ASSERT_EQ(
      1, X509_NAME_add_entry_by_txt(
             name, "CN", MBSTRING_ASC,
             reinterpret_cast<const unsigned char*>("rogue.local"), -1, -1, 0));
  ASSERT_EQ(1, X509_set_subject_name(cert, name));
  ASSERT_EQ(1, X509_set_issuer_name(cert, name));
  ASSERT_GT(X509_sign(cert, pkey, nullptr), 0);

  SSL_CTX* sctx = SSL_CTX_new(TLS_server_method());
  ASSERT_NE(nullptr, sctx);
  auto free_sctx = qScopeGuard([&]() { SSL_CTX_free(sctx); });
  ASSERT_EQ(1, SSL_CTX_set_min_proto_version(sctx, TLS1_3_VERSION));
  ASSERT_EQ(1, SSL_CTX_set_max_proto_version(sctx, TLS1_3_VERSION));
  ASSERT_EQ(1, SSL_CTX_set_ciphersuites(sctx, "TLS_CHACHA20_POLY1305_SHA256"));
  if (SSL_CTX_set1_groups_list(sctx, "X25519MLKEM768:X25519") != 1) {
    ASSERT_EQ(1, SSL_CTX_set1_groups_list(sctx, "X25519"));
  }
  ASSERT_EQ(1, SSL_CTX_use_certificate(sctx, cert));
  ASSERT_EQ(1, SSL_CTX_use_PrivateKey(sctx, pkey));

  QTcpServer rogue_tcp;
  ASSERT_TRUE(rogue_tcp.listen(QHostAddress::LocalHost));

  SSL* server_ssl = nullptr;
  auto free_server_ssl = qScopeGuard([&]() {
    if (server_ssl) SSL_free(server_ssl);
  });

  QObject::connect(&rogue_tcp, &QTcpServer::newConnection, [&]() {
    QTcpSocket* accepted = rogue_tcp.nextPendingConnection();
    if (!accepted) return;
    server_ssl = SSL_new(sctx);
    ASSERT_NE(nullptr, server_ssl);
    BIO* rbio = BIO_new(BIO_s_mem());
    BIO* wbio = BIO_new(BIO_s_mem());
    BIO_set_mem_eof_return(rbio, -1);
    BIO_set_mem_eof_return(wbio, -1);
    SSL_set_bio(server_ssl, rbio, wbio);
    SSL_set_accept_state(server_ssl);

    QObject::connect(accepted, &QIODevice::readyRead, accepted,
                     [accepted, server_ssl, rbio, wbio]() {
                       const QByteArray in = accepted->readAll();
                       if (!in.isEmpty()) {
                         BIO_write(rbio, in.constData(),
                                   static_cast<int>(in.size()));
                       }
                       SSL_do_handshake(server_ssl);
                       char out[4096];
                       while (BIO_pending(wbio) > 0) {
                         const int n = BIO_read(wbio, out, sizeof(out));
                         if (n <= 0) break;
                         accepted->write(out, n);
                       }
                       accepted->flush();
                     });
  });

  TlsPskSocket sock;
  QSignalSpy encrypted(&sock, &TlsPskSocket::Encrypted);
  TlsPskSocket::Error got_error = TlsPskSocket::Error::Disconnected;
  bool got_error_signal = false;
  QObject::connect(&sock, &TlsPskSocket::ErrorOccurred,
                   [&](TlsPskSocket::Error err, const QString&) {
                     got_error = err;
                     got_error_signal = true;
                   });

  sock.ConnectToHost("127.0.0.1", rogue_tcp.serverPort(), "p1",
                     QByteArray(remotekeys::kKeySize, 'k'));
  WaitFor([&]() { return got_error_signal || encrypted.count() > 0; });

  EXPECT_EQ(0, encrypted.count());
  ASSERT_TRUE(got_error_signal);
  EXPECT_EQ(TlsPskSocket::Error::HandshakeRejected, got_error);
  EXPECT_FALSE(sock.IsEncrypted());
}

// ============================================================================
// 5 & 6. Full local Remote Clementine server harness:
//        RemotePairing + RemoteClient + OutgoingDataCreator + MediaSync +
//        MediaHttpServer over remotetls::SslTcpServer
//        Tests OutgoingDataCreator::SendLibrary, RemoteClementineConnection,
//        and RemoteClementineProxy end-to-end.
// ============================================================================

class RemoteClementineIntegrationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    QCoreApplication::setOrganizationName("ClementineTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       dir_.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());

    if (!remotetls::Available()) {
      GTEST_SKIP() << "TLS 1.3 with PSK not available";
    }

    // Isolate Application's Database inside dir_ using portable mode.
    saved_is_portable_ = Application::kIsPortable;
    saved_portable_dir_ = Application::kPortableDataDir;
    portable_dir_utf8_ = dir_.path().toUtf8();
    Application::kIsPortable = true;
    Application::kPortableDataDir = portable_dir_utf8_.constData();

    app_ = std::make_unique<Application>();
    library_ = std::make_unique<LibraryBackend>();
    library_->Init(app_->database(), Library::kSongsTable, Library::kDirsTable,
                   Library::kSubdirsTable, Library::kFtsTable);
    // Point the watched directory at an empty subdir so app_'s LibraryWatcher
    // doesn't try to tag-read our synthetic media files without tagreader
    // workers.
    const QString watched_dir = dir_.filePath("empty_watched_dir");
    ASSERT_TRUE(QDir().mkpath(watched_dir));
    library_->AddDirectory(watched_dir);

    // Write real audio & cover files so MediaHttpServer can serve them.
    audio_bytes_ = QByteArray("fLaC") + SequentialBytes(1, 4092);
    audio_path_ = dir_.filePath("debaser.flac");
    {
      QFile f(audio_path_);
      ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(audio_bytes_);
    }

    untagged_bytes_ = QByteArray("ID3") + SequentialBytes(33, 512);
    untagged_path_ = dir_.filePath("untagged.mp3");
    {
      QFile f(untagged_path_);
      ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(untagged_bytes_);
    }

    cover_bytes_ = MakePng(Qt::blue);
    cover_path_ = dir_.filePath("cover.png");
    {
      QFile f(cover_path_);
      ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(cover_bytes_);
    }

    // Populate server library with deliberate rowid gaps (deleted +
    // unavailable) to verify SendLibrary preserves exact rowids.
    Song s1 = MakeLibrarySong("Debaser", "Pixies", "Doolittle",
                              QUrl::fromLocalFile(audio_path_), Song::Type_Flac,
                              audio_bytes_.size());
    s1.set_art_automatic(cover_path_);

    Song s2_del = MakeLibrarySong(
        "Deleted Track", "Pixies", "Doolittle",
        QUrl::fromLocalFile(dir_.filePath("del.flac")), Song::Type_Flac, 100);

    Song s3_unavail =
        MakeLibrarySong("Unavailable Track", "Pixies", "Doolittle",
                        QUrl::fromLocalFile(dir_.filePath("unavail.flac")),
                        Song::Type_Flac, 100);

    Song s4_untagged = MakeLibrarySong("Untagged Track", "", "",
                                       QUrl::fromLocalFile(untagged_path_),
                                       Song::Type_Mpeg, untagged_bytes_.size());

    library_->AddOrUpdateSongs(SongList()
                               << s1 << s2_del << s3_unavail << s4_untagged);

    for (const Song& s : library_->GetAllSongs()) {
      if (s.title() == "Debaser") debaser_id_ = s.id();
      if (s.title() == "Deleted Track") library_->DeleteSongs(SongList() << s);
      if (s.title() == "Unavailable Track") {
        library_->MarkSongsUnavailable(SongList() << s);
      }
      if (s.title() == "Untagged Track") untagged_id_ = s.id();
    }
    ASSERT_GT(debaser_id_, 0);
    ASSERT_GT(untagged_id_, debaser_id_ + 2);

    now_ = QDateTime(QDate(2026, 12, 23), QTime(12, 0), Qt::UTC);
    pairing_ =
        std::make_unique<RemotePairing>("RemoteClementineIntegrationTest",
                                        kServerId, [this]() { return now_; });

    sync_items_ = std::make_shared<StreamItemTable>();
    MediaSync::Hooks hooks;
    hooks.downloads_allowed = [this]() { return downloads_allowed_; };
    media_sync_ =
        std::make_unique<MediaSync>(library_.get(), hooks, sync_items_);

    http_server_ =
        std::make_unique<MediaHttpServer>(std::make_shared<StreamItemTable>());
    http_server_->SetSyncItems(media_sync_->items());

    outgoing_ = std::make_unique<OutgoingDataCreator>(app_.get());
    outgoing_->SetAllowDownloads(true);
    outgoing_->SetSyncEnabled(true);
    outgoing_->SetClients(&clients_);

    QObject::connect(media_sync_.get(), &MediaSync::SendToClient,
                     outgoing_.get(), &OutgoingDataCreator::SendRawToClient);

    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* raw = server_.nextPendingConnection()) {
        QSslSocket* ssl = qobject_cast<QSslSocket*>(raw);
        ASSERT_NE(nullptr, ssl);
        AcceptTlsSocket(ssl);
      }
    });
  }

  void TearDown() override {
    server_.close();
    qDeleteAll(clients_);
    clients_.clear();
    outgoing_.reset();
    http_server_.reset();
    media_sync_.reset();
    pairing_.reset();
    library_.reset();
    app_.reset();
    Application::kIsPortable = saved_is_portable_;
    Application::kPortableDataDir = saved_portable_dir_;
    for (const QString& name : QSqlDatabase::connectionNames()) {
      QSqlDatabase::removeDatabase(name);
    }
  }

  void AcceptTlsSocket(QSslSocket* ssl) {
    QObject::connect(ssl, &QSslSocket::readyRead, ssl, [this, ssl]() {
      if (ssl->property("routed").toBool()) return;
      if (!ssl->isEncrypted()) {
        if (ssl->property("tls_started").toBool()) return;
        char first = 0;
        if (ssl->peek(&first, 1) != 1) return;
        ssl->setProperty("tls_started", true);
        QObject::connect(ssl, &QSslSocket::encrypted, ssl, [this, ssl]() {
          // Wait for first decrypted byte to sniff HTTP vs Remote protobuf.
          if (ssl->bytesAvailable() > 0) RouteDecrypted(ssl);
        });
        remotetls::StartServerHandshake(ssl, pairing_.get());
        return;
      }
      RouteDecrypted(ssl);
    });
  }

  void RouteDecrypted(QSslSocket* ssl) {
    if (ssl->property("routed").toBool()) return;
    char first = 0;
    if (ssl->peek(&first, 1) != 1) return;

    const remotekeys::Identity id = remotetls::Identity(ssl);
    const ProtocolSniffer::Protocol proto =
        ProtocolSniffer::Classify(static_cast<unsigned char>(first));

    ssl->setProperty("routed", true);

    if (proto == ProtocolSniffer::Http) {
      const bool paired = id.kind == remotekeys::KeyKind::Device && !id.removed;
      http_server_->HandleConnection(ssl, paired);
      return;
    }

    RemoteClient* client =
        new RemoteClient(app_.get(), ssl, nullptr, id, pairing_.get());
    clients_.append(client);

    QObject::connect(client, &RemoteClient::Parse,
                     [this, client](const cpb::remote::Message& msg) {
                       HandleClientMessage(client, msg);
                     });
    QObject::connect(client, &RemoteClient::Disconnected, [this, client]() {
      media_sync_->ClientDisconnected(client->id());
      clients_.removeAll(client);
      client->deleteLater();
    });

    // Feed bytes that already arrived during sniffing.
    QMetaObject::invokeMethod(client, "IncomingData", Qt::DirectConnection);
  }

  void HandleClientMessage(RemoteClient* client,
                           const cpb::remote::Message& msg) {
    switch (msg.type()) {
      case cpb::remote::CONNECT: {
        cpb::remote::Message info_msg;
        info_msg.set_type(cpb::remote::INFO);
        cpb::remote::ResponseClementineInfo* info =
            info_msg.mutable_response_clementine_info();
        info->set_version("Clementine Test 1.4");
        info->set_state(cpb::remote::Idle);
        info->set_allow_downloads(downloads_allowed_);
        info->set_server_id(kServerId);
        info->add_features(cpb::remote::SERVER_FEATURE_SYNC);
        client->SendData(&info_msg);
        break;
      }
      case cpb::remote::GET_LIBRARY:
        outgoing_->SendLibrary(client->id());
        break;
      case cpb::remote::REQUEST_SYNC_MANIFEST:
      case cpb::remote::REQUEST_SYNC_SOURCES: {
        const std::string data = msg.SerializeAsString();
        media_sync_->HandleMessage(
            client->id(), "127.0.0.1",
            QByteArray(data.data(), static_cast<int>(data.size())));
        break;
      }
      default:
        break;
    }
  }

  QTemporaryDir dir_;
  bool saved_is_portable_ = false;
  const char* saved_portable_dir_ = nullptr;
  QByteArray portable_dir_utf8_;
  std::unique_ptr<Application> app_;
  std::unique_ptr<LibraryBackend> library_;

  QByteArray audio_bytes_;
  QString audio_path_;
  QByteArray untagged_bytes_;
  QString untagged_path_;
  QByteArray cover_bytes_;
  QString cover_path_;
  int debaser_id_ = -1;
  int untagged_id_ = -1;

  QDateTime now_;
  std::unique_ptr<RemotePairing> pairing_;
  std::shared_ptr<StreamItemTable> sync_items_;
  std::unique_ptr<MediaSync> media_sync_;
  std::unique_ptr<MediaHttpServer> http_server_;
  std::unique_ptr<OutgoingDataCreator> outgoing_;
  QList<RemoteClient*> clients_;
  remotetls::SslTcpServer server_;
  bool downloads_allowed_ = true;
};

TEST_F(RemoteClementineIntegrationTest,
       PairsWithWordsConnectsDownloadsAndResolves) {
  const RemotePairing::Offer offer = pairing_->PairingOffer();

  RemoteClementineConnection conn;
  RemoteClementineCredentials paired_creds;
  RemoteServerCapabilities caps;
  bool paired_seen = false;
  bool connected_seen = false;
  QString pairing_error;

  QObject::connect(&conn, &RemoteClementineConnection::Paired,
                   [&](const RemoteClementineCredentials& creds) {
                     paired_creds = creds;
                     paired_seen = true;
                   });
  QObject::connect(&conn, &RemoteClementineConnection::Connected,
                   [&](const RemoteServerCapabilities& c) {
                     caps = c;
                     connected_seen = true;
                   });
  QObject::connect(&conn, &RemoteClementineConnection::PairingFailed,
                   [&](const QString& err) { pairing_error = err; });

  conn.PairWithWords("127.0.0.1", server_.serverPort(), "Test Server",
                     offer.code);
  WaitFor([&]() { return connected_seen || !pairing_error.isEmpty(); });

  ASSERT_TRUE(pairing_error.isEmpty()) << pairing_error.toStdString();
  ASSERT_TRUE(paired_seen);
  ASSERT_TRUE(connected_seen);
  EXPECT_TRUE(conn.IsConnected());
  EXPECT_EQ(QString::fromLatin1(kServerId), paired_creds.server_id);
  EXPECT_EQ(remotekeys::kKeySize, paired_creds.device_secret.size());
  EXPECT_FALSE(paired_creds.device_id.isEmpty());
  EXPECT_TRUE(caps.allow_downloads);
  EXPECT_TRUE(caps.has_sync);
  EXPECT_EQ(QString::fromLatin1(kServerId), caps.server_id);

  // Download library via secondary downloader connection and verify SHA-1 +
  // exact rowid preservation across gaps from OutgoingDataCreator::SendLibrary.
  QString downloaded_sqlite;
  QString download_error;
  int progress_events = 0;
  QObject::connect(&conn, &RemoteClementineConnection::LibraryDownloadProgress,
                   [&](int, int) { ++progress_events; });
  QObject::connect(&conn, &RemoteClementineConnection::LibraryDownloaded,
                   [&](const QString& path) { downloaded_sqlite = path; });
  QObject::connect(&conn, &RemoteClementineConnection::LibraryDownloadFailed,
                   [&](const QString& err) { download_error = err; });

  conn.FetchLibrary();
  WaitFor([&]() {
    return !downloaded_sqlite.isEmpty() || !download_error.isEmpty();
  });
  ASSERT_TRUE(download_error.isEmpty()) << download_error.toStdString();
  ASSERT_FALSE(downloaded_sqlite.isEmpty());
  auto cleanup_sqlite =
      qScopeGuard([&]() { QFile::remove(downloaded_sqlite); });
  EXPECT_GE(progress_events, 1);

  SongList imported;
  QString import_error;
  ASSERT_TRUE(RemoteClementineParser::ImportSongsFromSqlite(
      downloaded_sqlite, paired_creds.server_id, &imported, &import_error))
      << import_error.toStdString();
  ASSERT_EQ(2, imported.size());

  QMap<QString, Song> by_title;
  for (const Song& s : imported) by_title.insert(s.title(), s);
  ASSERT_TRUE(by_title.contains("Debaser"));
  ASSERT_TRUE(by_title.contains("Untagged Track"));
  EXPECT_EQ(debaser_id_, RemoteClementineParser::RemoteSongIdFromUrl(
                             by_title["Debaser"].url()));
  EXPECT_EQ(untagged_id_, RemoteClementineParser::RemoteSongIdFromUrl(
                              by_title["Untagged Track"].url()));

  // Resolve album manifest (library/album/Pixies/Doolittle).
  QString resolved_source;
  QList<ResolvedRemoteItem> resolved_items;
  QString manifest_error;
  QObject::connect(
      &conn, &RemoteClementineConnection::ManifestResolved,
      [&](const QString& src, const QList<ResolvedRemoteItem>& items) {
        resolved_source = src;
        resolved_items = items;
      });
  QObject::connect(
      &conn, &RemoteClementineConnection::ManifestFailed,
      [&](const QString&, const QString& err) { manifest_error = err; });

  const QString album_source =
      RemoteClementineParser::SyncSourceIdFromUrl(by_title["Debaser"].url());
  EXPECT_EQ("library/album/Pixies/Doolittle", album_source);
  conn.ResolveSource(album_source);
  WaitFor([&]() {
    return !resolved_source.isEmpty() || !manifest_error.isEmpty();
  });
  ASSERT_TRUE(manifest_error.isEmpty()) << manifest_error.toStdString();
  EXPECT_EQ(album_source, resolved_source);
  ASSERT_EQ(1, resolved_items.size());
  EXPECT_EQ(QUrl::fromLocalFile(audio_path_).toString(),
            resolved_items[0].remote_url);
  EXPECT_TRUE(resolved_items[0].media_path.startsWith("/d/"));
  EXPECT_TRUE(resolved_items[0].cover_path.startsWith("/a/"));
  EXPECT_EQ("audio/flac", resolved_items[0].mime_type);

  // Resolve untagged song manifest via preserved rowid (library/song/<rowid>).
  resolved_source.clear();
  resolved_items.clear();
  const QString song_source = RemoteClementineParser::SyncSourceIdFromUrl(
      by_title["Untagged Track"].url());
  EXPECT_EQ(QString("library/song/%1").arg(untagged_id_), song_source);
  conn.ResolveSource(song_source);
  WaitFor([&]() {
    return !resolved_source.isEmpty() || !manifest_error.isEmpty();
  });
  ASSERT_TRUE(manifest_error.isEmpty()) << manifest_error.toStdString();
  EXPECT_EQ(song_source, resolved_source);
  ASSERT_EQ(1, resolved_items.size());
  EXPECT_EQ(QUrl::fromLocalFile(untagged_path_).toString(),
            resolved_items[0].remote_url);
  EXPECT_TRUE(resolved_items[0].media_path.startsWith("/d/"));

  conn.Disconnect();
}

TEST_F(RemoteClementineIntegrationTest, PairsWithLinkAndVerifiesServerId) {
  // 1) Mismatched server_id in link must fail and not emit Paired.
  {
    const RemotePairing::Offer offer = pairing_->PairingOffer();
    pairinglink::ParsedLink bad_link;
    bad_link.hosts = {"127.0.0.1"};
    bad_link.port = server_.serverPort();
    bad_link.server_id = kOtherServerId;  // Server actually has kServerId.
    bad_link.link_secret = offer.link_secret;

    RemoteClementineConnection conn;
    QSignalSpy paired(&conn, &RemoteClementineConnection::Paired);
    QSignalSpy failed(&conn, &RemoteClementineConnection::PairingFailed);
    conn.PairWithLink(bad_link, "Wrong Server");
    WaitFor([&]() { return paired.count() > 0 || failed.count() > 0; });
    EXPECT_EQ(0, paired.count());
    EXPECT_EQ(1, failed.count());
  }

  // 2) Valid link with unreachable first host falls back to 127.0.0.1 and
  //    succeeds.
  {
    const RemotePairing::Offer offer = pairing_->PairingOffer();
    pairinglink::ParsedLink good_link;
    good_link.hosts = {"invalid.host.invalid", "127.0.0.1"};
    good_link.port = server_.serverPort();
    good_link.server_id = kServerId;
    good_link.link_secret = offer.link_secret;

    RemoteClementineConnection conn;
    QSignalSpy paired(&conn, &RemoteClementineConnection::Paired);
    QSignalSpy connected(&conn, &RemoteClementineConnection::Connected);
    QSignalSpy failed(&conn, &RemoteClementineConnection::PairingFailed);
    conn.PairWithLink(good_link, "Good Server");
    WaitFor([&]() { return connected.count() > 0 || failed.count() > 0; });
    ASSERT_EQ(0, failed.count());
    ASSERT_EQ(1, paired.count());
    ASSERT_EQ(1, connected.count());
    EXPECT_EQ("127.0.0.1", conn.credentials().host);
    conn.Disconnect();
  }
}

TEST_F(RemoteClementineIntegrationTest, HandlesDeviceForgotten) {
  const RemotePairing::Offer offer = pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(remotekeys::ParseIdentity("p1"), "OldClient", 0,
                             QString(), &paired));
  ASSERT_TRUE(pairing_->Forget(paired.device_id));

  RemoteClementineCredentials creds;
  creds.server_id = kServerId;
  creds.server_name = "Test";
  creds.host = "127.0.0.1";
  creds.port = server_.serverPort();
  creds.device_id = paired.device_id;
  creds.device_secret = paired.secret;
  creds.key_exchange_group = "X25519MLKEM768";

  RemoteClementineConnection conn;
  QSignalSpy forgotten(&conn, &RemoteClementineConnection::DeviceForgotten);
  QSignalSpy connected(&conn, &RemoteClementineConnection::Connected);
  conn.Connect(creds);
  WaitFor([&]() { return forgotten.count() > 0 || connected.count() > 0; });

  EXPECT_EQ(1, forgotten.count());
  EXPECT_EQ(0, connected.count());
  EXPECT_TRUE(conn.credentials().device_secret.isEmpty());
  EXPECT_FALSE(conn.IsConnected());
}

TEST_F(RemoteClementineIntegrationTest, RekeysWhenUpgradingToHybridGroup) {
  if (!HaveMlKem()) {
    GTEST_SKIP() << "OpenSSL < 3.5 has no X25519MLKEM768";
  }

  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(remotekeys::ParseIdentity("p1"), "Upgrader", 0,
                             QString(), &paired));

  RemoteClementineCredentials creds;
  creds.server_id = kServerId;
  creds.server_name = "Test";
  creds.host = "127.0.0.1";
  creds.port = server_.serverPort();
  creds.device_id = paired.device_id;
  creds.device_secret = paired.secret;
  creds.key_exchange_group = "X25519";  // Older group -> must trigger re-key.

  RemoteClementineConnection conn;
  RemoteClementineCredentials updated_creds;
  bool updated = false;
  bool connected = false;
  QObject::connect(&conn, &RemoteClementineConnection::CredentialsUpdated,
                   [&](const RemoteClementineCredentials& c) {
                     updated_creds = c;
                     updated = true;
                   });
  QObject::connect(&conn, &RemoteClementineConnection::Connected,
                   [&](const RemoteServerCapabilities&) { connected = true; });

  conn.Connect(creds);
  WaitFor([&]() { return connected; });

  ASSERT_TRUE(updated);
  ASSERT_TRUE(connected);
  EXPECT_EQ(paired.device_id, updated_creds.device_id);
  EXPECT_NE(paired.secret, updated_creds.device_secret);
  EXPECT_EQ(remotekeys::kKeySize, updated_creds.device_secret.size());
  EXPECT_EQ("X25519MLKEM768", updated_creds.key_exchange_group);
  conn.Disconnect();

  // Reconnecting with the new secret succeeds and retires the old secret.
  bool reconnected = false;
  QObject::connect(
      &conn, &RemoteClementineConnection::Connected,
      [&](const RemoteServerCapabilities&) { reconnected = true; });
  conn.Connect(updated_creds);
  WaitFor([&]() { return reconnected; });
  ASSERT_TRUE(reconnected);
  remotekeys::Identity old_id =
      remotekeys::ParseIdentity(remotekeys::NewDeviceIdentity(paired.secret));
  EXPECT_TRUE(pairing_->KeyFor(&old_id).isEmpty());
  conn.Disconnect();
}

// Helper for HTTP requests to the local RemoteClementineProxy.
QByteArray HttpRequest(quint16 port, const QByteArray& raw_request) {
  QTcpSocket socket;
  socket.connectToHost(QHostAddress::LocalHost, port);
  EXPECT_TRUE(socket.waitForConnected(2000));
  socket.write(raw_request);
  socket.flush();
  QByteArray response;
  WaitFor(
      [&]() {
        response.append(socket.readAll());
        return socket.state() == QAbstractSocket::UnconnectedState;
      },
      5000);
  response.append(socket.readAll());
  return response;
}

QByteArray HttpBody(const QByteArray& response) {
  const int sep = response.indexOf("\r\n\r\n");
  return sep >= 0 ? response.mid(sep + 4) : QByteArray();
}

TEST_F(RemoteClementineIntegrationTest,
       ProxyStreamsRangeAndCoverAndRejectsUnauthorized) {
  // Pair a device and resolve a manifest so MediaHttpServer authorizes /d/ &
  // /a/.
  const RemotePairing::Offer offer = pairing_->PairingOffer();
  RemoteClementineConnection conn;
  bool connected = false;
  QObject::connect(&conn, &RemoteClementineConnection::Connected,
                   [&](const RemoteServerCapabilities&) { connected = true; });
  conn.PairWithWords("127.0.0.1", server_.serverPort(), "ProxyServer",
                     offer.code);
  WaitFor([&]() { return connected; });
  ASSERT_TRUE(connected);

  QList<ResolvedRemoteItem> items;
  QObject::connect(
      &conn, &RemoteClementineConnection::ManifestResolved,
      [&](const QString&, const QList<ResolvedRemoteItem>& resolved) {
        items = resolved;
      });
  conn.ResolveSource(SyncSourceId::ForSong(debaser_id_).ToString());
  WaitFor([&]() { return !items.isEmpty(); });
  ASSERT_EQ(1, items.size());
  const QString media_path = items[0].media_path;
  const QString cover_path = items[0].cover_path;
  ASSERT_TRUE(media_path.startsWith("/d/"));
  ASSERT_TRUE(cover_path.startsWith("/a/"));

  RemoteClementineProxy proxy;
  ASSERT_TRUE(proxy.Start());
  EXPECT_TRUE(proxy.IsRunning());
  EXPECT_GT(proxy.port(), 0);

  proxy.SetUpstream("127.0.0.1", server_.serverPort(),
                    conn.credentials().device_secret);
  proxy.AllowPath(media_path);
  proxy.AllowPath(cover_path);

  const QUrl media_url = proxy.UrlForPath(media_path);
  const QUrl cover_url = proxy.UrlForPath(cover_path);
  ASSERT_TRUE(media_url.isValid());
  ASSERT_TRUE(cover_url.isValid());
  EXPECT_EQ("127.0.0.1", media_url.host());
  EXPECT_EQ(proxy.port(), media_url.port());

  // 1) Full /d/ fetch.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + media_url.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 200 OK\r\n"))
        << resp.left(120).data();
    EXPECT_EQ(audio_bytes_, HttpBody(resp));
  }

  // 2) HTTP Range: bytes=100-199 -> 206 Partial Content with exact 100 bytes.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + media_url.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nRange: bytes=100-199\r\n"
            "Connection: close\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 206")) << resp.left(120).data();
    EXPECT_EQ(audio_bytes_.mid(100, 100), HttpBody(resp));
  }

  // 3) Cover /a/ fetch.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + cover_url.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 200 OK\r\n"))
        << resp.left(120).data();
    EXPECT_EQ(cover_bytes_, HttpBody(resp));
  }

  // 4) Wrong session nonce -> 403/404.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET /wrong-nonce" + media_path.toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 403") ||
                resp.startsWith("HTTP/1.1 404"))
        << resp.left(120).data();
  }

  // 5) Valid nonce, non-allowlisted path -> 403/404.
  {
    const QUrl disallowed = proxy.UrlForPath("/d/fake/999");
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + disallowed.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 403") ||
                resp.startsWith("HTTP/1.1 404"))
        << resp.left(120).data();
  }

  proxy.Stop();
  EXPECT_FALSE(proxy.IsRunning());
  conn.Disconnect();
}

TEST_F(RemoteClementineIntegrationTest,
       ProxyStripsKeepAliveAndRejectsMalformedHeaders) {
  const RemotePairing::Offer offer = pairing_->PairingOffer();
  RemoteClementineConnection conn;
  bool connected = false;
  QObject::connect(&conn, &RemoteClementineConnection::Connected,
                   [&](const RemoteServerCapabilities&) { connected = true; });
  conn.PairWithWords("127.0.0.1", server_.serverPort(), "ProxyHeaderServer",
                     offer.code);
  WaitFor([&]() { return connected; });
  ASSERT_TRUE(connected);

  QList<ResolvedRemoteItem> items;
  QObject::connect(
      &conn, &RemoteClementineConnection::ManifestResolved,
      [&](const QString&, const QList<ResolvedRemoteItem>& resolved) {
        items = resolved;
      });
  conn.ResolveSource(SyncSourceId::ForSong(debaser_id_).ToString());
  WaitFor([&]() { return !items.isEmpty(); });
  ASSERT_EQ(1, items.size());
  const QString media_path = items[0].media_path;

  RemoteClementineProxy proxy;
  ASSERT_TRUE(proxy.Start());
  proxy.SetUpstream("127.0.0.1", server_.serverPort(),
                    conn.credentials().device_secret);
  proxy.AllowPath(media_path);
  const QUrl media_url = proxy.UrlForPath(media_path);
  ASSERT_TRUE(media_url.isValid());

  // 1) Connection: keep-alive is stripped and replaced with Connection: close
  //    so the request completes cleanly without hanging.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + media_url.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n"
            "Keep-Alive: timeout=60\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 200 OK\r\n"))
        << resp.left(120).data();
    EXPECT_EQ(audio_bytes_, HttpBody(resp));
  }

  // 2) Bare LF in header block -> 400 Bad Request.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(), "GET " + media_url.path().toLatin1() +
                          " HTTP/1.1\r\nHost: 127.0.0.1\nX-Smuggle: 1\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 400")) << resp.left(120).data();
  }

  // 3) Obsolete line folding (obs-fold) -> 400 Bad Request.
  {
    const QByteArray resp = HttpRequest(
        proxy.port(),
        "GET " + media_url.path().toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\n folded-header: val\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 400")) << resp.left(120).data();
  }

  // 4) HTTP/1.0 -> 505 HTTP Version Not Supported.
  {
    const QByteArray resp =
        HttpRequest(proxy.port(), "GET " + media_url.path().toLatin1() +
                                      " HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n");
    EXPECT_TRUE(resp.startsWith("HTTP/1.1 505")) << resp.left(120).data();
  }

  proxy.Stop();
  conn.Disconnect();
}

}  // namespace
