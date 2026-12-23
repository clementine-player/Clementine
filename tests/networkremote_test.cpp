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

#include "networkremote/networkremote.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <memory>

#include "core/database.h"
#include "core/song.h"
#include "core/timeconstants.h"
#include "gtest/gtest.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "networkremote/authattemptlimiter.h"
#include "networkremote/outgoingdatacreator.h"
#include "networkremote/remoteclient.h"
#include "networkremote/remotefiles.h"
#include "networkremote/remotesongloader.h"
#include "test_utils.h"

using Listening = NetworkRemote::Listening;

TEST(NetworkRemoteTest, AllAddressesListensOnTheWildcards) {
  const QList<QHostAddress> addresses = NetworkRemote::ListenAddresses(
      true, QStringList() << "192.168.1.0/24",
      QList<QHostAddress>() << QHostAddress("192.168.1.5"));

  // The chosen networks are ignored when listening on everything.
  ASSERT_EQ(2, addresses.size());
  EXPECT_EQ(QHostAddress(QHostAddress::Any), addresses[0]);
  EXPECT_EQ(QHostAddress(QHostAddress::AnyIPv6), addresses[1]);
}

TEST(NetworkRemoteTest, OnlyPairedDevicesRefusesTheRemoteProtocolInTheClear) {
  EXPECT_FALSE(
      NetworkRemote::TakesInTheClear(ProtocolSniffer::Remote, true, true));
  // Without the setting, or without encryption to pair over, it's taken.
  EXPECT_TRUE(
      NetworkRemote::TakesInTheClear(ProtocolSniffer::Remote, true, false));
  EXPECT_TRUE(
      NetworkRemote::TakesInTheClear(ProtocolSniffer::Remote, false, true));
}

TEST(NetworkRemoteTest, OnlyPairedDevicesStillServesSpeakersOverHttp) {
  // Speakers can't do TLS, so their media stays on plain HTTP.
  EXPECT_TRUE(
      NetworkRemote::TakesInTheClear(ProtocolSniffer::Http, true, true));
  // TLS goes on to its handshake.
  EXPECT_TRUE(NetworkRemote::TakesInTheClear(ProtocolSniffer::Tls, true, true));
}

TEST(NetworkRemoteTest, TlsThatNamedNoKeyIsRefused) {
  // A handshake that ran none of our PSK callback, such as a resumed
  // session, names no key, and mustn't pass as a connection in the clear.
  const remotekeys::Identity none;
  ASSERT_EQ(remotekeys::KeyKind::Unknown, none.kind);
  EXPECT_FALSE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Remote, none));
  EXPECT_FALSE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Http, none));
}

TEST(NetworkRemoteTest, TlsWithAKeyTakesTheRemoteAndDevicesMedia) {
  remotekeys::Identity device;
  device.kind = remotekeys::KeyKind::Device;
  EXPECT_TRUE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Remote, device));
  EXPECT_TRUE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Http, device));
  EXPECT_FALSE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Tls, device));

  // A removed device is told so over the remote protocol, but gets no media.
  remotekeys::Identity removed = device;
  removed.removed = true;
  EXPECT_TRUE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Remote, removed));
  EXPECT_FALSE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Http, removed));

  // A pairing code pairs, and fetches nothing.
  remotekeys::Identity pairing;
  pairing.kind = remotekeys::KeyKind::Pairing;
  EXPECT_TRUE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Remote, pairing));
  EXPECT_FALSE(NetworkRemote::TakesDecrypted(ProtocolSniffer::Http, pairing));
}

TEST(NetworkRemoteTest, ListensOnPresentAddressesInChosenNetworks) {
  const QList<QHostAddress> present =
      QList<QHostAddress>()
      << QHostAddress("100.65.55.75") << QHostAddress("192.168.86.178")
      << QHostAddress("10.0.0.4") << QHostAddress("fd7a:115c:a1e0::f535:374b");
  const QList<QHostAddress> addresses = NetworkRemote::ListenAddresses(
      false,
      QStringList() << "192.168.86.0/24" << "fd7a:115c:a1e0::/48"
                    << "100.64.0.0/10",
      present);

  // In the order they're present.
  ASSERT_EQ(3, addresses.size());
  EXPECT_EQ(QHostAddress("100.65.55.75"), addresses[0]);
  EXPECT_EQ(QHostAddress("192.168.86.178"), addresses[1]);
  EXPECT_EQ(QHostAddress("fd7a:115c:a1e0::f535:374b"), addresses[2]);
}

TEST(NetworkRemoteTest, NewLeaseOnAChosenNetworkIsListenedOn) {
  const QStringList networks = QStringList() << "192.168.1.0/24";
  EXPECT_EQ(QList<QHostAddress>() << QHostAddress("192.168.1.23"),
            NetworkRemote::ListenAddresses(
                false, networks,
                QList<QHostAddress>() << QHostAddress("192.168.1.23")));
  EXPECT_EQ(QList<QHostAddress>() << QHostAddress("192.168.1.57"),
            NetworkRemote::ListenAddresses(
                false, networks,
                QList<QHostAddress>() << QHostAddress("192.168.1.57")));
}

TEST(NetworkRemoteTest, SingleAddressNetworkListensOnlyThere) {
  const QList<QHostAddress> addresses = NetworkRemote::ListenAddresses(
      false, QStringList() << "192.168.1.23/32",
      QList<QHostAddress>()
          << QHostAddress("192.168.1.57") << QHostAddress("192.168.1.23"));

  ASSERT_EQ(1, addresses.size());
  EXPECT_EQ(QHostAddress("192.168.1.23"), addresses[0]);
}

TEST(NetworkRemoteTest, SkipsNetworksThatDontParse) {
  const QList<QHostAddress> addresses = NetworkRemote::ListenAddresses(
      false, QStringList() << "1000.65.55.0/24" << "10.0.0.0/8" << "",
      QList<QHostAddress>() << QHostAddress("10.0.0.1"));

  ASSERT_EQ(1, addresses.size());
  EXPECT_EQ(QHostAddress("10.0.0.1"), addresses[0]);
}

TEST(NetworkRemoteTest, NothingChosenListensNowhere) {
  EXPECT_TRUE(NetworkRemote::ListenAddresses(false, QStringList(),
                                             QList<QHostAddress>()
                                                 << QHostAddress("10.0.0.1"))
                  .isEmpty());
}

TEST(NetworkRemoteTest, NetworkOfMasksTheHostPart) {
  EXPECT_EQ("192.168.1.0/24",
            NetworkRemote::NetworkOf(QHostAddress("192.168.1.57"), 24));
  EXPECT_EQ("100.64.0.0/10",
            NetworkRemote::NetworkOf(QHostAddress("100.101.7.12"), 10));
  EXPECT_EQ("10.1.2.3/32",
            NetworkRemote::NetworkOf(QHostAddress("10.1.2.3"), 32));
  EXPECT_EQ("fd7a:115c:a1e0::/48",
            NetworkRemote::NetworkOf(
                QHostAddress("fd7a:115c:a1e0:ab12:4843:cd96:6258:b240"), 48));
  EXPECT_EQ("fd00:0:0:10::/62",
            NetworkRemote::NetworkOf(QHostAddress("fd00:0:0:13::1"), 62));
}

TEST(NetworkRemoteTest, ParseNetworkTakesNetworksAndAddresses) {
  EXPECT_EQ("192.168.1.0/24", NetworkRemote::ParseNetwork(" 192.168.1.0/24 "));
  // The host part is dropped.
  EXPECT_EQ("192.168.1.0/24", NetworkRemote::ParseNetwork("192.168.1.57/24"));
  EXPECT_EQ("192.168.1.23/32", NetworkRemote::ParseNetwork("192.168.1.23"));
  EXPECT_EQ("fd00::8/128", NetworkRemote::ParseNetwork("fd00::8"));
  EXPECT_EQ("", NetworkRemote::ParseNetwork("192.168.1.0/33"));
  EXPECT_EQ("", NetworkRemote::ParseNetwork("home"));
  EXPECT_EQ("", NetworkRemote::ParseNetwork(""));
}

TEST(NetworkRemoteTest, SavedAddressesBecomeTheirNetworks) {
  QNetworkAddressEntry wifi;
  wifi.setIp(QHostAddress("192.168.1.23"));
  wifi.setPrefixLength(24);
  QNetworkAddressEntry other;
  other.setIp(QHostAddress("192.168.1.24"));
  other.setPrefixLength(24);

  // Two addresses on one network give it once, and an address that isn't
  // present, such as a VPN's while it's down, stays just that address.
  EXPECT_EQ(QStringList() << "192.168.1.0/24" << "100.65.55.75/32",
            NetworkRemote::NetworksOfAddresses(
                QStringList() << "192.168.1.23" << "192.168.1.24"
                              << "100.65.55.75" << "nonsense",
                QList<QNetworkAddressEntry>() << wifi << other));
}

TEST(NetworkRemoteTest, LocalhostIsPrivate) {
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("127.0.0.1")));
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("::1")));
  // How an IPv4 client appears on a dual-stack socket.
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("::ffff:127.0.0.1")));
}

TEST(NetworkRemoteTest, PrivateAndPublicAddresses) {
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("192.168.1.10")));
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("::ffff:10.0.0.2")));
  EXPECT_FALSE(NetworkRemote::IpIsPrivate(QHostAddress("8.8.8.8")));
  EXPECT_FALSE(NetworkRemote::IpIsPrivate(QHostAddress("::ffff:8.8.8.8")));
}

class AuthAttemptLimiterTest : public ::testing::Test {
 protected:
  AuthAttemptLimiterTest()
      : now_(0), limiter_([this]() { return now_; }), guesser_("203.0.113.7") {}

  void FailFreely(const QHostAddress& address) {
    for (int i = 0; i < AuthAttemptLimiter::kFreeFailures; ++i) {
      ASSERT_EQ(0, limiter_.LockedOutFor(address));
      EXPECT_EQ(0, limiter_.RecordFailure(address));
    }
  }

  qint64 now_;
  AuthAttemptLimiter limiter_;
  const QHostAddress guesser_;
};

TEST_F(AuthAttemptLimiterTest, AFewWrongCodesAreFree) {
  FailFreely(guesser_);
  EXPECT_EQ(0, limiter_.LockedOutFor(guesser_));
}

TEST_F(AuthAttemptLimiterTest, LockoutDoublesUpToTheMaximum) {
  FailFreely(guesser_);

  qint64 expected = AuthAttemptLimiter::kFirstLockoutMsec;
  for (int i = 0; i < 20; ++i) {
    ASSERT_EQ(0, limiter_.LockedOutFor(guesser_));
    EXPECT_EQ(expected, limiter_.RecordFailure(guesser_));

    now_ += expected - 1;
    EXPECT_EQ(1, limiter_.LockedOutFor(guesser_));
    now_ += 1;

    expected = std::min(expected * 2, AuthAttemptLimiter::kMaxLockoutMsec);
  }
}

TEST_F(AuthAttemptLimiterTest, GuessingAllTheCodesTakesYears) {
  // As fast as the limit allows.
  qint64 guesses = 0;
  while (now_ < 365LL * 24 * 60 * 60 * 1000) {
    now_ += limiter_.RecordFailure(guesser_);
    ++guesses;
  }
  // Half of the 100000 codes, the average needed, would take over five years.
  EXPECT_LT(guesses, 10000);
}

TEST_F(AuthAttemptLimiterTest, OtherAddressesAreUnaffected) {
  FailFreely(guesser_);
  limiter_.RecordFailure(guesser_);
  EXPECT_LT(0, limiter_.LockedOutFor(guesser_));
  EXPECT_EQ(0, limiter_.LockedOutFor(QHostAddress("203.0.113.8")));
}

TEST_F(AuthAttemptLimiterTest, ARightCodeForgetsTheAddress) {
  FailFreely(guesser_);
  limiter_.RecordSuccess(guesser_);
  EXPECT_EQ(0, limiter_.address_count());
  FailFreely(guesser_);
}

TEST_F(AuthAttemptLimiterTest, ADayWithoutWrongCodesForgetsTheAddress) {
  FailFreely(guesser_);
  limiter_.RecordFailure(guesser_);

  now_ += AuthAttemptLimiter::kForgetAfterMsec - 1;
  EXPECT_EQ(AuthAttemptLimiter::kFirstLockoutMsec * 2,
            limiter_.RecordFailure(guesser_));

  now_ += AuthAttemptLimiter::kForgetAfterMsec;
  FailFreely(guesser_);
}

TEST_F(AuthAttemptLimiterTest, IPv4IsTheSameOnADualStackSocket) {
  FailFreely(QHostAddress("::ffff:203.0.113.7"));
  limiter_.RecordFailure(guesser_);
  EXPECT_LT(0, limiter_.LockedOutFor(QHostAddress("::ffff:203.0.113.7")));
}

TEST_F(AuthAttemptLimiterTest, IPv6IsCountedBySlash64) {
  FailFreely(QHostAddress("2001:db8:1:2::1"));
  limiter_.RecordFailure(QHostAddress("2001:db8:1:2:aaaa::9"));
  EXPECT_LT(0, limiter_.LockedOutFor(QHostAddress("2001:db8:1:2:ffff::1")));
  EXPECT_EQ(0, limiter_.LockedOutFor(QHostAddress("2001:db8:1:3::1")));
}

TEST_F(AuthAttemptLimiterTest, KeepsABoundedNumberOfAddresses) {
  for (int i = 0; i < AuthAttemptLimiter::kMaxAddresses * 2; ++i) {
    now_ += 1;
    limiter_.RecordFailure(QHostAddress(quint32(0x0a000000 + i)));
  }
  EXPECT_EQ(AuthAttemptLimiter::kMaxAddresses, limiter_.address_count());

  // The latest is still counted: its sixth wrong code locks it out.
  const QHostAddress latest(
      quint32(0x0a000000 + AuthAttemptLimiter::kMaxAddresses * 2 - 1));
  for (int i = 1; i < AuthAttemptLimiter::kFreeFailures; ++i) {
    limiter_.RecordFailure(latest);
  }
  EXPECT_EQ(AuthAttemptLimiter::kFirstLockoutMsec,
            limiter_.RecordFailure(latest));
}

TEST(NetworkRemoteTest, LinkLocalIsPrivate) {
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("169.254.0.7")));
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("::ffff:169.254.0.7")));
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("fe80::1")));
  EXPECT_TRUE(NetworkRemote::IpIsPrivate(QHostAddress("fd7a:115c:a1e0::1")));
}

TEST(NetworkRemoteTest, TailnetClientIsLocalOnAChosenTailnetAddress) {
  const QHostAddress local("100.65.55.75");
  EXPECT_TRUE(NetworkRemote::IsLocalClient(QHostAddress("100.101.2.3"), local,
                                           Listening::OnChosenAddress));
  // Not when listening on everything.
  EXPECT_FALSE(NetworkRemote::IsLocalClient(QHostAddress("100.101.2.3"), local,
                                            Listening::OnAllAddresses));
  // The internet stays out.
  EXPECT_FALSE(NetworkRemote::IsLocalClient(QHostAddress("8.8.8.8"), local,
                                            Listening::OnChosenAddress));
}

TEST(NetworkRemoteTest, TailnetClientIsntLocalOnALanAddress) {
  EXPECT_FALSE(NetworkRemote::IsLocalClient(QHostAddress("100.101.2.3"),
                                            QHostAddress("192.168.86.178"),
                                            Listening::OnChosenAddress));
}

TEST(NetworkRemoteTest, InternetIsntLocalOnAChosenLanAddress) {
  // A machine in a router's DMZ gets the internet on its LAN address.
  EXPECT_FALSE(NetworkRemote::IsLocalClient(QHostAddress("8.8.8.8"),
                                            QHostAddress("192.168.86.178"),
                                            Listening::OnChosenAddress));
  EXPECT_TRUE(NetworkRemote::IsLocalClient(QHostAddress("192.168.86.20"),
                                           QHostAddress("192.168.86.178"),
                                           Listening::OnChosenAddress));
}

TEST(NetworkRemoteTest, LocalClientsCanReachNonPublicAddresses) {
  EXPECT_TRUE(
      NetworkRemote::LocalClientsCanReach(QHostAddress("100.65.55.75")));
  EXPECT_TRUE(
      NetworkRemote::LocalClientsCanReach(QHostAddress("192.168.86.178")));
  EXPECT_TRUE(NetworkRemote::LocalClientsCanReach(
      QHostAddress("fd7a:115c:a1e0::f535:374b")));
  EXPECT_FALSE(
      NetworkRemote::LocalClientsCanReach(QHostAddress("203.0.113.5")));
}

TEST(NetworkRemoteTest, NamesThisComputerAfterItsHostUnlessTold) {
  EXPECT_EQ(QHostInfo::localHostName(), NetworkRemote::RemoteName());

  NetworkRemote::SetRemoteName("  Living room ");
  EXPECT_EQ("Living room", NetworkRemote::RemoteName());

  NetworkRemote::SetRemoteName("");
  EXPECT_EQ(QHostInfo::localHostName(), NetworkRemote::RemoteName());
}

TEST(NetworkRemoteTest, DisconnectMessageIsFramedLikeTheRemote) {
  const QByteArray framed =
      NetworkRemote::DisconnectMessage(cpb::remote::Not_Local_Network);

  QDataStream s(framed);
  qint32 length = 0;
  s >> length;
  ASSERT_EQ(framed.size() - 4, length);

  cpb::remote::Message msg;
  ASSERT_TRUE(msg.ParseFromArray(framed.constData() + 4, length));
  EXPECT_EQ(cpb::remote::DISCONNECT, msg.type());
  EXPECT_EQ(cpb::remote::Not_Local_Network,
            msg.response_disconnect().reason_disconnect());
  EXPECT_TRUE(msg.has_version());
}

// Restarting the remote, as saving its settings does, deletes the servers
// before the clients they accepted.
TEST(NetworkRemoteTest, ClientOutlivesTheServerThatAcceptedIt) {
  std::unique_ptr<QTcpServer> server = std::make_unique<QTcpServer>();
  ASSERT_TRUE(server->listen(QHostAddress::LocalHost));

  QTcpSocket remote;
  remote.connectToHost(QHostAddress::LocalHost, server->serverPort());
  ASSERT_TRUE(server->waitForNewConnection(5000));
  QTcpSocket* socket = server->nextPendingConnection();
  ASSERT_NE(nullptr, socket);

  RemoteClient* client = new RemoteClient(nullptr, socket, nullptr);
  server.reset();

  EXPECT_EQ(QAbstractSocket::ConnectedState, client->State());
  delete client;
}

// A song that isn't valid (one whose file can't be read, say) is sent as the
// playlist shows it, with its own index rather than the first song's, 0.
TEST(NetworkRemoteTest, SongThatIsntValidIsSentAsThePlaylistShowsIt) {
  Song song;
  song.Init("Clair de lune", "Claude Debussy", "Suite bergamasque", 300);
  song.set_url(QUrl::fromLocalFile("/music/clair.ogg"));
  song.set_valid(false);

  cpb::remote::SongMetadata pb_song;
  OutgoingDataCreator::CreateSong(song, QImage(), 3, &pb_song);
  EXPECT_EQ(3, pb_song.index());
  EXPECT_TRUE(pb_song.has_id());
  EXPECT_EQ("Clair de lune", pb_song.title());
  EXPECT_EQ("Claude Debussy", pb_song.artist());
}

// The remotes take a song without an id for no song, as when none is playing.
TEST(NetworkRemoteTest, EmptySongHasNoFieldsButItsIndex) {
  cpb::remote::SongMetadata pb_song;
  OutgoingDataCreator::CreateSong(Song(), QImage(), 3, &pb_song);
  EXPECT_EQ(3, pb_song.index());
  EXPECT_FALSE(pb_song.has_id());
  EXPECT_FALSE(pb_song.has_title());
}

TEST(NetworkRemoteTest, FilesOutsideTheRootAreRefused) {
  QTemporaryDir temp;
  ASSERT_TRUE(temp.isValid());
  QDir base(temp.path());
  ASSERT_TRUE(base.mkpath("music/album"));
  QFile(base.filePath("music/album/song.mp3")).open(QIODevice::WriteOnly);
  QFile(base.filePath("secret.mp3")).open(QIODevice::WriteOnly);
  const QDir root(base.filePath("music"));
  const QDir album(root.filePath("album"));

  EXPECT_TRUE(RemoteFiles::IsWithin(root, QFileInfo(album, "song.mp3")));
  EXPECT_TRUE(
      RemoteFiles::IsWithin(root, QFileInfo(album, "../album/song.mp3")));
  EXPECT_FALSE(
      RemoteFiles::IsWithin(root, QFileInfo(album, "../../secret.mp3")));
  EXPECT_FALSE(RemoteFiles::IsWithin(
      root, QFileInfo(album, base.filePath("secret.mp3"))));
  EXPECT_FALSE(RemoteFiles::IsWithin(root, QFileInfo(album, "..")));
  EXPECT_FALSE(RemoteFiles::IsWithin(root, QFileInfo(album, "../..")));
  // A folder beside the root whose name starts with the root's.
  ASSERT_TRUE(base.mkpath("music2"));
  QFile(base.filePath("music2/song.mp3")).open(QIODevice::WriteOnly);
  EXPECT_FALSE(
      RemoteFiles::IsWithin(root, QFileInfo(album, "../../music2/song.mp3")));
}

// A client may add a file to a playlist only from the library or the Files
// tab's folder, since whatever is on a playlist can be downloaded or streamed.
TEST(NetworkRemoteTest, OnlyFilesFromTheLibraryOrTheFilesTabCanBeAdded) {
  QTemporaryDir temp;
  ASSERT_TRUE(temp.isValid());
  QDir base(temp.path());
  ASSERT_TRUE(base.mkpath("music/album"));
  const QString root = base.filePath("music");
  const QUrl in_root =
      QUrl::fromLocalFile(base.filePath("music/album/song.mp3"));
  const QUrl in_library = QUrl::fromLocalFile("/library/song.flac");
  const QUrl elsewhere = QUrl::fromLocalFile(base.filePath("secret"));

  const auto library = [&in_library](const QUrl& url) {
    return url == in_library;
  };
  const QStringList music = {"mp3", "m3u"};

  EXPECT_TRUE(RemoteFiles::MayAdd(in_root, root, music, library));
  EXPECT_TRUE(RemoteFiles::MayAdd(in_library, root, music, library));
  EXPECT_FALSE(RemoteFiles::MayAdd(elsewhere, root, music, library));
  // Out of the root by "..", which a URL keeps.
  EXPECT_FALSE(RemoteFiles::MayAdd(
      QUrl::fromLocalFile(root + "/album/../../secret"), root, music, library));
  // With the Files tab off, only the library.
  EXPECT_FALSE(RemoteFiles::MayAdd(in_root, QString(), music, library));
  EXPECT_TRUE(RemoteFiles::MayAdd(in_library, QString(), music, library));
  // A path without a scheme.
  EXPECT_FALSE(
      RemoteFiles::MayAdd(QUrl(base.filePath("secret")), root, music, library));
  // A Windows path, whose drive letter QUrl takes for the scheme.
  EXPECT_FALSE(RemoteFiles::MayAdd(QUrl("C:/secret"), root, music, library));
  // Streams aren't files on this computer.
  EXPECT_TRUE(RemoteFiles::MayAdd(QUrl("http://radio.example/stream.mp3"), root,
                                  music, library));
}

// The Files tab's folder can hold files that aren't music, which it doesn't
// show and won't send, so they mustn't be reachable through a playlist either.
TEST(NetworkRemoteTest, OnlyMusicFilesInTheFilesTabCanBeAdded) {
  QTemporaryDir temp;
  ASSERT_TRUE(temp.isValid());
  QDir base(temp.path());
  ASSERT_TRUE(base.mkpath("music"));
  const QString root = base.filePath("music");
  const QStringList music = {"mp3", "m3u"};
  const QUrl in_library = QUrl::fromLocalFile(root + "/notes.odd");
  const auto library = [&in_library](const QUrl& url) {
    return url == in_library;
  };
  const auto file = [&root](const QString& name) {
    return QUrl::fromLocalFile(root + "/" + name);
  };

  EXPECT_TRUE(RemoteFiles::MayAdd(file("song.MP3"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayAdd(file("notes.txt"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayAdd(file("notes"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayAdd(file("mp3"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayAdd(file("notes"), root, {""}, library));
  EXPECT_FALSE(
      RemoteFiles::MayAdd(file("notes.mp3.txt"), root, music, library));
  // Whatever its name, the library's own file.
  EXPECT_TRUE(RemoteFiles::MayAdd(in_library, root, music, library));

  // A folder can be loaded, for the music in it, but isn't a song to add.
  ASSERT_TRUE(base.mkpath("music/folder"));
  ASSERT_TRUE(base.mkpath("other"));
  EXPECT_FALSE(RemoteFiles::MayAdd(file("folder"), root, music, library));
  EXPECT_TRUE(RemoteFiles::MayLoad(file("folder"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayLoad(file("../other"), root, music, library));
  EXPECT_FALSE(RemoteFiles::MayLoad(file("notes.txt"), root, music, library));
}

TEST(NetworkRemoteTest, OnlyMusicFilesOnAPlaylistAreSent) {
  const QUrl in_library = QUrl::fromLocalFile("/library/song.odd");
  const auto library = [&in_library](const QUrl& url) {
    return url == in_library;
  };
  const auto may = [&library](const QString& path) {
    return RemoteFiles::MayDownload(QUrl::fromLocalFile(path), {"xm"}, library);
  };

  EXPECT_TRUE(may("/music/song.mp3"));
  EXPECT_TRUE(may("/music/song.OPUS"));
  EXPECT_TRUE(may("/music/song.xm"));
  EXPECT_TRUE(may("/library/song.odd"));
  EXPECT_FALSE(may("/home/someone/notes.txt"));
  EXPECT_FALSE(may("/home/someone/.ssh/id_rsa"));
  EXPECT_FALSE(RemoteFiles::MayDownload(QUrl("http://radio.example/a.mp3"),
                                        {"mp3"}, library));
}

// GStreamer opens more than files and streams.
TEST(NetworkRemoteTest, OnlyStreamsAndServicesCanBeAddedByUrl) {
  const auto known = [](const QUrl& url) { return url.scheme() == "subsonic"; };
  const auto may = [&known](const QString& url) {
    return RemoteFiles::MayAdd(QUrl(url), QString(), {}, known);
  };

  for (const char* url :
       {"http://a.example/s", "https://a.example/s", "mms://a.example/s",
        "rtsp://a.example/s", "udp://239.0.0.1:1234", "cdda://1",
        "subsonic://123"}) {
    EXPECT_TRUE(may(url)) << url;
  }
  for (const char* url :
       {"v4l2:///dev/video0", "smb://a.example/share/s.mp3", "dvd://",
        "resource:///a", "data:audio/mpeg,a", "plex://123"}) {
    EXPECT_FALSE(may(url)) << url;
  }
}

// Clementine loads a cover that isn't on the web from a file, and sends the
// image to the remotes.
TEST(NetworkRemoteTest, OnlyCoversFromTheSongOrTheWebAreTakenFromAClient) {
  EXPECT_TRUE(RemoteFiles::IsSafeCover(QString()));
  EXPECT_TRUE(RemoteFiles::IsSafeCover(Song::kEmbeddedCover));
  EXPECT_TRUE(RemoteFiles::IsSafeCover(Song::kManuallyUnsetCover));
  EXPECT_TRUE(RemoteFiles::IsSafeCover("https://radio.example/logo.png"));
  EXPECT_TRUE(RemoteFiles::IsSafeCover("HTTP://radio.example/logo.png"));
  EXPECT_FALSE(RemoteFiles::IsSafeCover("/home/someone/photo.jpg"));
  EXPECT_FALSE(RemoteFiles::IsSafeCover("file:///home/someone/photo.jpg"));
  EXPECT_FALSE(RemoteFiles::IsSafeCover("C:/Users/someone/photo.jpg"));
}

// Songs that loading a client's URL gives, such as a playlist file's entries,
// checked against a library and a Files tab folder.
class RemoteSongsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_.isValid());
    // Playlists name files by their canonical paths.
    base_ = QDir(QDir(temp_.path()).canonicalPath());
    ASSERT_TRUE(base_.mkpath("library"));
    ASSERT_TRUE(base_.mkpath("files"));
    ASSERT_TRUE(base_.mkpath("elsewhere"));

    database_.reset(new MemoryDatabase(nullptr));
    library_.reset(new LibraryBackend);
    library_->Init(database_.get(), Library::kSongsTable, Library::kDirsTable,
                   Library::kSubdirsTable, Library::kFtsTable);
    library_->AddDirectory(base_.filePath("library"));
  }

  // Adds a song in the library folder to the library, with a cover beside it.
  Song AddToLibrary(const QString& name, qint64 beginning = 0) {
    const QString filename = base_.filePath("library/" + name);
    Touch(filename);
    Song song;
    song.Init(name, "Artist", "Album", beginning, beginning + kNsecPerSec * 60);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1000);
    song.set_filetype(Song::Type_Flac);
    song.set_art_automatic(
        base_.filePath(QString("library/%1-%2.jpg").arg(name).arg(beginning)));
    library_->AddOrUpdateSongs(SongList() << song);
    return song;
  }

  QUrl File(const QString& path) {
    Touch(base_.filePath(path));
    return QUrl::fromLocalFile(base_.filePath(path));
  }

  // A song as a client's playlist file would describe it.
  static Song FromPlaylist(const QUrl& url, const QString& cover) {
    Song song;
    song.set_valid(true);
    song.set_url(url);
    song.set_art_automatic(cover);
    song.set_art_manual(cover);
    return song;
  }

  bool Accept(Song* song) {
    return RemoteFiles::AcceptSong(
        library_.get(), base_.filePath("files"), {"flac", "mp3", "m3u"},
        [this](const QUrl& url) {
          return !library_->GetSongsByUrl(url).isEmpty();
        },
        song);
  }

  static void Touch(const QString& filename) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  QTemporaryDir temp_;
  QDir base_;
  std::unique_ptr<Database> database_;
  std::unique_ptr<LibraryBackend> library_;
};

TEST_F(RemoteSongsTest, ALibrarySongTakesTheLibrarysCovers) {
  const Song in_library = AddToLibrary("song.flac");
  // An XSPF can give a song any image.
  Song song = FromPlaylist(in_library.url(), "/home/someone/photo.jpg");
  EXPECT_TRUE(Accept(&song));
  EXPECT_EQ(in_library.art_automatic(), song.art_automatic());
  EXPECT_EQ(QString(), song.art_manual());
}

TEST_F(RemoteSongsTest, ASectionOfAFileTakesItsOwnCovers) {
  AddToLibrary("album.flac", 0);
  const Song second = AddToLibrary("album.flac", kNsecPerSec * 60);
  Song song = FromPlaylist(second.url(), QString());
  song.set_beginning_nanosec(kNsecPerSec * 60);
  EXPECT_TRUE(Accept(&song));
  EXPECT_EQ(second.art_automatic(), song.art_automatic());
}

TEST_F(RemoteSongsTest, AFileInTheFilesTabKeepsOnlySafeCovers) {
  Song song = FromPlaylist(File("files/song.mp3"), "/home/someone/photo.jpg");
  EXPECT_TRUE(Accept(&song));
  EXPECT_EQ(QString(), song.art_automatic());
  EXPECT_EQ(QString(), song.art_manual());

  Song from_the_web =
      FromPlaylist(File("files/other.mp3"), "https://radio.example/logo.png");
  EXPECT_TRUE(Accept(&from_the_web));
  EXPECT_EQ("https://radio.example/logo.png", from_the_web.art_automatic());
}

TEST_F(RemoteSongsTest, AFileElsewhereIsRefused) {
  AddToLibrary("song.flac");
  Song song = FromPlaylist(File("elsewhere/secret.flac"), QString());
  EXPECT_FALSE(Accept(&song));
  // Out of the Files tab's folder by "..".
  Song climbing = FromPlaylist(
      QUrl::fromLocalFile(base_.filePath("files/../elsewhere/secret.flac")),
      QString());
  EXPECT_FALSE(Accept(&climbing));
}

TEST_F(RemoteSongsTest, AStreamIsAcceptedWithoutFileCovers) {
  Song song =
      FromPlaylist(QUrl("http://radio.example/stream.mp3"), "/etc/photo.jpg");
  EXPECT_TRUE(Accept(&song));
  EXPECT_EQ(QString(), song.art_automatic());
}

TEST_F(RemoteSongsTest, APlaylistFileIsCheckedSongBySong) {
  const Song first = AddToLibrary("first.flac");
  const Song refused = AddToLibrary("refused.flac");
  const QString playlist = base_.filePath("files/mixed.m3u");
  {
    QFile file(playlist);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write((first.url().toLocalFile() + "\n" + refused.url().toLocalFile() +
                "\n" + "udp://radio.example:1234\n")
                   .toUtf8());
  }

  RemoteSongLoader loader(library_.get(), nullptr);
  const auto may_read_all = [](const QUrl&) { return true; };
  const SongList songs = loader.LoadBlocking(
      {QUrl::fromLocalFile(playlist)}, may_read_all, [&refused](Song* song) {
        if (song->url() == refused.url()) return false;
        // What accept changes is what's
        // added.
        song->set_comment("checked");
        return true;
      });

  ASSERT_EQ(2, songs.size());
  EXPECT_EQ(first.url(), songs[0].url());
  EXPECT_EQ("checked", songs[0].comment());
  EXPECT_EQ(QUrl("udp://radio.example:1234"), songs[1].url());
  EXPECT_EQ("checked", songs[1].comment());
}

// Looking at a file on a Windows network share is enough to send the user's
// credentials to it, so a playlist's entries are checked before they're read.
TEST_F(RemoteSongsTest, APlaylistsEntriesAreCheckedBeforeTheyreRead) {
  const Song first = AddToLibrary("first.flac");
  const QString playlist = base_.filePath("files/mixed.m3u");
  {
    QFile file(playlist);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write((first.url().toLocalFile() + "\n//server.example/share/a.mp3\n")
                   .toUtf8());
  }

  // There's no tag reader here, so this would crash if it read the file.
  RemoteSongLoader loader(library_.get(), nullptr);
  QList<QUrl> asked;
  const SongList songs = loader.LoadBlocking(
      {QUrl::fromLocalFile(playlist)},
      [&asked, &first](const QUrl& url) {
        asked << url;
        return url == first.url();
      },
      [this](Song* song) { return Accept(song); });

  EXPECT_EQ(
      QList<QUrl>() << first.url()
                    << QUrl::fromLocalFile("//server.example/share/a.mp3"),
      asked);
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(first.url(), songs[0].url());
}

// The library is asked for the URL it knows the file by.
TEST_F(RemoteSongsTest, APlaylistsRelativeEntriesAreFoundInTheLibrary) {
  const Song first = AddToLibrary("first.flac");
  const QString playlist = base_.filePath("files/relative.m3u");
  {
    QFile file(playlist);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("../files/.././" +
               base_.relativeFilePath(first.url().toLocalFile()).toUtf8() +
               "\n");
  }

  RemoteSongLoader loader(library_.get(), nullptr);
  const SongList songs = loader.LoadBlocking(
      {QUrl::fromLocalFile(playlist)},
      [&first](const QUrl& url) { return url == first.url(); },
      [this](Song* song) { return Accept(song); });

  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(first.url(), songs[0].url());
}

TEST_F(RemoteSongsTest, AFoldersFilesAreCheckedBeforeTheyreRead) {
  ASSERT_TRUE(base_.mkpath("files/folder/deeper"));
  const QString notes = base_.filePath("files/folder/deeper/notes.txt");
  {
    QFile file(notes);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // There's no tag reader here, so this would crash if it read the file.
  RemoteSongLoader loader(library_.get(), nullptr);
  QList<QUrl> asked;
  const SongList songs = loader.LoadBlocking(
      {QUrl::fromLocalFile(base_.filePath("files/folder"))},
      [&asked](const QUrl& url) {
        asked << url;
        return false;
      },
      [this](Song* song) { return Accept(song); });

  EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(notes), asked);
  EXPECT_TRUE(songs.isEmpty());
}

TEST(RemoteSongLoaderTest, LoadsAwayAndAnswersOnTheContextsThread) {
  // Streams need neither the library nor the player.
  RemoteSongLoader loader(nullptr, nullptr);
  QObject context;
  QList<SongList> answers;
  QList<QThread*> threads;
  const auto may_read_all = [](const QUrl&) { return true; };
  const RemoteSongLoader::Accept refuse_mms = [](Song* song) {
    return song->url().scheme() != "mms";
  };
  const RemoteSongLoader::Done done = [&](const SongList& songs) {
    answers << songs;
    threads << QThread::currentThread();
  };

  loader.Load({QUrl("udp://one.example"), QUrl("mms://two.example"),
               QUrl("udp://three.example")},
              may_read_all, refuse_mms, &context, done);
  loader.Load({QUrl("udp://four.example")}, may_read_all, refuse_mms, &context,
              done);
  EXPECT_TRUE(answers.isEmpty());

  QDeadlineTimer giving_up(5000);
  while (answers.size() < 2 && !giving_up.hasExpired()) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }

  ASSERT_EQ(2, answers.size());
  ASSERT_EQ(2, answers[0].size());
  EXPECT_EQ(QUrl("udp://one.example"), answers[0][0].url());
  EXPECT_EQ(QUrl("udp://three.example"), answers[0][1].url());
  ASSERT_EQ(1, answers[1].size());
  EXPECT_EQ(QUrl("udp://four.example"), answers[1][0].url());
  EXPECT_EQ(context.thread(), threads[0]);
  EXPECT_EQ(context.thread(), threads[1]);
}
