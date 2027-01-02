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

#include "networkremote/pairing/remotepairing.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSignalSpy>
#include <QSslSocket>
#include <QTemporaryDir>
#include <QTest>
#include <algorithm>
#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "gtest/gtest.h"
#include "networkremote/pairing/pairinglink.h"
#include "networkremote/pairing/remotekeys.h"
#include "networkremote/pairing/remotetls.h"
#include "networkremote/push/pushnudge.h"
#include "networkremote/remoteclient.h"
#include "remotecontrolmessages.pb.h"

#ifdef HAVE_OPENSSL_TEST_CLIENT
#include <openssl/bio.h>
#include <openssl/ssl.h>
#endif

using remotekeys::Identity;
using remotekeys::KeyKind;

namespace {

QByteArray FromHex(const char* hex) { return QByteArray::fromHex(hex); }

Identity Pairing() { return remotekeys::ParseIdentity("p1"); }
Identity Link() { return remotekeys::ParseIdentity("l1"); }

const QHostAddress kPeer("192.168.1.20");
const QHostAddress kOtherPeer("192.168.1.21");

// A device identity for |secret|, as a client sends one.
Identity DeviceOf(const QByteArray& secret) {
  return remotekeys::ParseIdentity(remotekeys::NewDeviceIdentity(secret));
}

// The key for |identity|, which KeyFor fills in.
QByteArray KeyFor(RemotePairing* pairing, Identity identity) {
  return pairing->KeyFor(&identity);
}

// Whose |identity| is, as KeyFor finds it.
Identity Found(RemotePairing* pairing, Identity identity) {
  pairing->KeyFor(&identity);
  return identity;
}

const char kServerId[] = "0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13";

// The vectors below were computed separately, in Python, from the definitions
// in docs/remote-protocol.md.

TEST(RemoteKeysTest, HkdfMatchesRfc5869TestCase3) {
  EXPECT_EQ(remotekeys::Hkdf(QByteArray(), QByteArray(22, '\x0b'), 42),
            FromHex("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c"
                    "738d2d9d201395faa4b61a96c8"));
}

TEST(RemoteKeysTest, PairingKeyComesFromTheCanonicalCode) {
  EXPECT_EQ(
      remotekeys::PairingKey("mango-dime-prong-bok-canon-stung-clash-panda"),
      FromHex("58d76f908c6238941c5f455faea49fc3eea0eaa85818d53c05e29effa8"
              "5418d8"));
}

// A device secret of bytes 0 to 31, and a nonce of bytes 32 to 47.
QByteArray Bytes(int from, int count) {
  QByteArray bytes;
  for (int i = 0; i < count; ++i) bytes.append(char(from + i));
  return bytes;
}

TEST(RemoteKeysTest, DeviceKeysComeFromTheSecret) {
  const QByteArray secret = Bytes(0, 32);
  EXPECT_EQ(remotekeys::DevicePsk(secret),
            FromHex("da170f72d5f6d4e691601317a2d5ccdc0fbf014fc1c285690e5602ea15"
                    "97b238"));
  EXPECT_EQ(remotekeys::IdentityKey(secret),
            FromHex("c6eeb6899162a061234a4705de119d6e145107acc48d93998c4bcc6e9d"
                    "b3d46e"));
  EXPECT_EQ(
      remotekeys::IdentityTag(remotekeys::IdentityKey(secret), Bytes(32, 16)),
      FromHex("b316a4e132280fe62da7feb27ce96967"));

  const Identity identity = remotekeys::ParseIdentity(
      "d1:ICEiIyQlJicoKSorLC0uLw.sxak4TIoD-Ytp_6yfOlpZw");
  EXPECT_EQ(KeyKind::Device, identity.kind);
  EXPECT_EQ(Bytes(32, 16), identity.nonce);
  EXPECT_TRUE(remotekeys::IdentityMatches(identity, secret));
  EXPECT_FALSE(remotekeys::IdentityMatches(identity, Bytes(1, 32)));
}

// The example in docs/remote-protocol.md, which was worked out with Python's
// cryptography package.
TEST(PushNudgeTest, SealsAsDocumented) {
  const QByteArray key = remotekeys::PushKey(Bytes(0, 32));
  EXPECT_EQ(
      FromHex(
          "17a9699cce139a386243938d8c2e2d4bd78bfa1c5c42f13c36a7af4fe4922c61"),
      key);

  cpb::remote::PushNudge nudge;
  nudge.set_count(1);
  nudge.set_reason(cpb::remote::PUSH_REASON_SYNC_EDITS);
  const QByteArray sealed = pushnudge::Seal(key, Bytes(32, 12), nudge);
  EXPECT_EQ(FromHex("202122232425262728292a2b4008b910e8bd3d542a0f12e474b72db9e4"
                    "cd57f53c85219e269faf"),
            sealed);

  cpb::remote::PushNudge opened;
  ASSERT_TRUE(pushnudge::Open(key, sealed, &opened));
  EXPECT_EQ(1, opened.count());
  EXPECT_EQ(cpb::remote::PUSH_REASON_SYNC_EDITS, opened.reason());
}

TEST(PushNudgeTest, OnlyTheRightKeyOpensIt) {
  const QByteArray key = remotekeys::PushKey(Bytes(0, 32));
  cpb::remote::PushNudge nudge;
  nudge.set_count(1);
  const QByteArray sealed = pushnudge::Seal(key, nudge);
  EXPECT_NE(sealed, pushnudge::Seal(key, nudge));

  cpb::remote::PushNudge opened;
  EXPECT_TRUE(pushnudge::Open(key, sealed, &opened));
  EXPECT_FALSE(
      pushnudge::Open(remotekeys::PushKey(Bytes(1, 32)), sealed, &opened));
  QByteArray changed = sealed;
  changed[pushnudge::kNonceSize] = char(changed[pushnudge::kNonceSize] ^ 1);
  EXPECT_FALSE(pushnudge::Open(key, changed, &opened));
  EXPECT_FALSE(pushnudge::Open(key, sealed.left(8), &opened));
  EXPECT_FALSE(pushnudge::Open(key, sealed.left(20), &opened));
}

TEST(RemoteKeysTest, LinkKeyComesFromTheLinkSecret) {
  EXPECT_EQ(remotekeys::LinkKey(Bytes(0, 32)),
            FromHex("2a4a5e0c7234badf52c149b9287b69d5dab6b355416cf278e3220325ae"
                    "edc21f"));
  EXPECT_EQ("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
            remotekeys::ToBase64Url(Bytes(0, 32)));
}

TEST(RemoteKeysTest, ZeroconfTagComesFromTheServerId) {
  EXPECT_EQ("7tMkv-aeCxp20LT8", remotekeys::ZeroconfTag(kServerId));
}

TEST(RemoteKeysTest, EachConnectionHasItsOwnIdentity) {
  const QByteArray secret = remotekeys::NewDeviceSecret();
  EXPECT_EQ(remotekeys::kKeySize, secret.size());
  const QByteArray first = remotekeys::NewDeviceIdentity(secret);
  const QByteArray second = remotekeys::NewDeviceIdentity(secret);
  EXPECT_NE(first, second);
  EXPECT_TRUE(
      remotekeys::IdentityMatches(remotekeys::ParseIdentity(first), secret));
  EXPECT_TRUE(
      remotekeys::IdentityMatches(remotekeys::ParseIdentity(second), secret));
}

TEST(RemoteKeysTest, WordsAreTheShortListWithoutYoYo) {
  const QStringList& words = remotekeys::PairingWords();
  ASSERT_EQ(1295, words.size());
  EXPECT_EQ("acid", words.first());
  EXPECT_EQ("zoom", words.last());
  for (const QString& word : words) {
    EXPECT_FALSE(word.contains('-')) << word.toStdString();
    EXPECT_GE(word.size(), 3);
    EXPECT_LE(word.size(), 5);
  }
}

TEST(RemoteKeysTest, TypedCodesBecomeCanonical) {
  const QString canonical = "mango-dime-prong-bok-canon-stung-clash-panda";
  EXPECT_EQ(canonical, remotekeys::CanonicalPairingCode(canonical));
  EXPECT_EQ(canonical,
            remotekeys::CanonicalPairingCode(
                "  Mango dime PRONG bok\ncanon - stung clash panda "));
  // Seven words, nine words, and a word that isn't in the list.
  EXPECT_EQ("", remotekeys::CanonicalPairingCode(
                    "mango dime prong bok canon stung clash"));
  EXPECT_EQ("", remotekeys::CanonicalPairingCode(canonical + " acid"));
  EXPECT_EQ("", remotekeys::CanonicalPairingCode(
                    "mango dime prong bok canon stung clash pandas"));
  // Anything but an ASCII letter separates words, and only ASCII letters are
  // lower-cased: a dotted capital I isn't "i".
  EXPECT_EQ(canonical, remotekeys::CanonicalPairingCode(
                           "mango1dime.prong_bok\u00a0canon\u2014stung,clash "
                           "panda"));
  EXPECT_EQ("", remotekeys::CanonicalPairingCode(
                    QString::fromUtf8("mango dime prong bok canon stung clash "
                                      "pand\u0130")));
  EXPECT_EQ("", remotekeys::CanonicalPairingCode(
                    QString::fromUtf8("m\u00e1ngo dime prong bok canon stung "
                                      "clash panda")));
}

TEST(RemoteKeysTest, NewCodesAreCanonical) {
  const QString code = remotekeys::NewPairingCode();
  EXPECT_EQ(remotekeys::kPairingCodeWords, code.split('-').size());
  EXPECT_EQ(code, remotekeys::CanonicalPairingCode(code));
}

TEST(RemoteKeysTest, ParsesIdentities) {
  EXPECT_EQ(22, remotekeys::NewDeviceId().size());
  EXPECT_EQ(KeyKind::Device,
            remotekeys::ParseIdentity(
                remotekeys::NewDeviceIdentity(remotekeys::NewDeviceSecret()))
                .kind);
  EXPECT_EQ(KeyKind::Pairing, remotekeys::ParseIdentity("p1").kind);
  EXPECT_EQ(KeyKind::Link, remotekeys::ParseIdentity("l1").kind);

  const char kGood[] = "d1:ICEiIyQlJicoKSorLC0uLw.sxak4TIoD-Ytp_6yfOlpZw";
  ASSERT_EQ(KeyKind::Device, remotekeys::ParseIdentity(kGood).kind);
  for (const char* bad :
       {// Short or long parts, a missing dot, or padding.
        "d1:ICEiIyQlJicoKSorLC0uL.sxak4TIoD-Ytp_6yfOlpZw",
        "d1:ICEiIyQlJicoKSorLC0uLw.sxak4TIoD-Ytp_6yfOlpZwA",
        "d1:ICEiIyQlJicoKSorLC0uLwsxak4TIoD-Ytp_6yfOlpZw",
        "d1:ICEiIyQlJicoKSorLC0uLw==.sxak4TIoD-Ytp_6yfOlpZw",
        // Not base64url, or base64url that isn't canonical: the last
        // character's spare bits are set.
        "d1:ICEiIyQlJicoKSorLC0u/w.sxak4TIoD-Ytp_6yfOlpZw",
        "d1:ICEiIyQlJicoKSorLC0uLx.sxak4TIoD-Ytp_6yfOlpZw",
        // Another kind, or none.
        "d2:ICEiIyQlJicoKSorLC0uLw.sxak4TIoD-Ytp_6yfOlpZw",
        "m1:0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13", "d1:", "p2", ""}) {
    EXPECT_EQ(KeyKind::Unknown, remotekeys::ParseIdentity(bad).kind) << bad;
  }
}

TEST(PairingLinkTest, HostsPutLikelyAddressesFirst) {
  QHostAddress zoned("2001:db8::7");
  zoned.setScopeId("eth0");
  const QList<QHostAddress> addresses = {
      QHostAddress("203.0.113.5"),     QHostAddress("fd00::20"),
      QHostAddress::LocalHost,         QHostAddress("169.254.3.4"),
      QHostAddress("fe80::1"),         QHostAddress("::ffff:192.168.1.20"),
      QHostAddress(QHostAddress::Any), zoned,
      QHostAddress("100.101.102.103"), QHostAddress("192.168.1.20"),
  };
  EXPECT_EQ(QStringList({"192.168.1.20", "100.101.102.103", "203.0.113.5",
                         "fd00::20", "zem.local"}),
            pairinglink::Hosts(addresses, "zem"));
  // Only kMaxAddresses addresses, and a name that's already .local stays.
  EXPECT_EQ(
      QStringList(
          {"10.0.0.1", "10.0.0.2", "10.0.0.3", "10.0.0.4", "zem.local"}),
      pairinglink::Hosts({QHostAddress("10.0.0.1"), QHostAddress("10.0.0.2"),
                          QHostAddress("10.0.0.3"), QHostAddress("10.0.0.4"),
                          QHostAddress("10.0.0.5")},
                         "zem.local"));
  EXPECT_EQ(QStringList({"2001:db8::7"}), pairinglink::Hosts({zoned}, ""));
}

TEST(PairingLinkTest, HostsDontDependOnTheOrderGiven) {
  const QList<QHostAddress> addresses = {
      QHostAddress("fd7a:115c:a1e0::2"), QHostAddress("192.168.86.31"),
      QHostAddress("100.80.182.49"),     QHostAddress("fd7a:115c:a1e0::1"),
      QHostAddress("10.0.0.2"),
  };
  const QStringList expected = {"10.0.0.2", "192.168.86.31", "100.80.182.49",
                                "fd7a:115c:a1e0::1", "zem.local"};
  QList<QHostAddress> reversed = addresses;
  std::reverse(reversed.begin(), reversed.end());
  EXPECT_EQ(expected, pairinglink::Hosts(addresses, "zem"));
  EXPECT_EQ(expected, pairinglink::Hosts(reversed, "zem"));
}

TEST(PairingLinkTest, LinkCarriesEveryHostAndTheSecret) {
  QByteArray secret;
  for (int i = 0; i < 32; ++i) secret.append(char(i));
  EXPECT_EQ(
      "clementine-remote://pair?v=1&host=192.168.1.20&host=fd00::20"
      "&host=zem.local&port=5500&id=0b5c2f3e-7a41-4d8e-9c1f-2a6b8d4e0f13"
      "&secret=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
      pairinglink::Link({"192.168.1.20", "fd00::20", "zem.local"}, 5500,
                        kServerId, secret));
}

TEST(PairingLinkTest, QrCodesHaveAQuietZone) {
  const QImage image = pairinglink::QrCode(
      pairinglink::Link({"192.168.1.20", "zem.local"}, 5500, kServerId,
                        remotekeys::NewLinkSecret()),
      3);
  ASSERT_FALSE(image.isNull());
  EXPECT_EQ(image.width(), image.height());
  EXPECT_EQ(0, image.width() % 3);
  // White around the edge, and black at the finder pattern's corner.
  EXPECT_EQ(qRgb(255, 255, 255), image.pixel(0, 0));
  EXPECT_EQ(qRgb(255, 255, 255), image.pixel(4 * 3 - 1, 4 * 3 - 1));
  EXPECT_EQ(qRgb(0, 0, 0), image.pixel(4 * 3, 4 * 3));
}

TEST(PairingLinkTest, TextTooLongForAQrCodeGivesNoImage) {
  // Version 40 at medium error correction holds 2331 bytes.
  EXPECT_FALSE(pairinglink::QrCode(QString(2331, 'a'), 1).isNull());
  EXPECT_TRUE(pairinglink::QrCode(QString(2332, 'a'), 1).isNull());
}

class RemotePairingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    // QSettings reports an error for every write without one.
    QCoreApplication::setOrganizationName("ClementineTests");
    // Settings in an INI file in |dir_| rather than, on Windows, the
    // registry, which setPath() doesn't move.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       dir_.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_.path());
    now_ = QDateTime(QDate(2026, 12, 18), QTime(12, 0), Qt::UTC);
  }

  std::unique_ptr<RemotePairing> Make(const QString& server_id = kServerId) {
    return std::make_unique<RemotePairing>(kGroup, server_id,
                                           [this]() { return now_; });
  }

  static const char* kGroup;

  QTemporaryDir dir_;
  QDateTime now_;
};

TEST_F(RemotePairingTest, PairingWithTheCodeGivesADeviceSecret) {
  auto pairing = Make();
  const QString code = pairing->PairingOffer().code;
  EXPECT_EQ(remotekeys::PairingKey(code), KeyFor(pairing.get(), Pairing()));

  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  EXPECT_EQ(remotekeys::kKeySize, paired.secret.size());
  EXPECT_EQ("Pixel 9", paired.name);

  const Identity device = Found(pairing.get(), DeviceOf(paired.secret));
  EXPECT_EQ(paired.device_id, device.id);
  EXPECT_FALSE(device.new_secret);
  EXPECT_EQ(remotekeys::DevicePsk(paired.secret),
            KeyFor(pairing.get(), DeviceOf(paired.secret)));

  // The code is used up: there's nothing to pair with until a new one is
  // shown, and that one is different.
  EXPECT_TRUE(KeyFor(pairing.get(), Pairing()).isEmpty());
  RemotePairing::Client again;
  EXPECT_FALSE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &again));
  EXPECT_NE(code, pairing->PairingOffer().code);
}

TEST_F(RemotePairingTest, OnlyThePairingIdentityPairs) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  EXPECT_FALSE(pairing->Pair(DeviceOf(remotekeys::NewDeviceSecret()), "Pixel",
                             1, QString(), &paired));
  EXPECT_FALSE(pairing->Pair(Identity(), "Pixel", 1, QString(), &paired));
  EXPECT_TRUE(pairing->Clients().isEmpty());
}

TEST_F(RemotePairingTest, NamesLoseControlAndDirectionCharacters) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(
      Pairing(), QString::fromUtf8("  John\u202e's\n\u200bPixel\x07 "), 1,
      QString(), &paired));
  EXPECT_EQ("John'sPixel", paired.name);

  pairing->PairingOffer();
  ASSERT_TRUE(
      pairing->Pair(Pairing(), QString(300, 'a'), 1, QString(), &paired));
  EXPECT_EQ(100, paired.name.size());
}

TEST_F(RemotePairingTest, PairingAgainCanReplaceTheOldRecord) {
  auto pairing = Make();
  RemotePairing::Client old_record, other, replacement;
  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &old_record));
  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &other));

  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, old_record.device_id,
                            &replacement));
  EXPECT_NE(old_record.device_id, replacement.device_id);
  EXPECT_TRUE(KeyFor(pairing.get(), DeviceOf(old_record.secret)).isEmpty());
  EXPECT_FALSE(KeyFor(pairing.get(), DeviceOf(other.secret)).isEmpty());
  EXPECT_EQ(2, pairing->Clients().size());

  // An id that isn't paired replaces nothing.
  pairing->PairingOffer();
  RemotePairing::Client another;
  ASSERT_TRUE(
      pairing->Pair(Pairing(), "iPad", 2, remotekeys::NewDeviceId(), &another));
  EXPECT_EQ(3, pairing->Clients().size());
}

TEST_F(RemotePairingTest, ReKeyingKeepsTheOldSecretUntilTheNewOneIsUsed) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  QByteArray new_secret;
  ASSERT_TRUE(pairing->Rekey(paired.device_id, &new_secret));
  EXPECT_EQ(remotekeys::kKeySize, new_secret.size());
  EXPECT_NE(paired.secret, new_secret);

  // Until the client has used the new secret, both work: PAIRED might not
  // have reached it.
  const Identity old_identity = Found(pairing.get(), DeviceOf(paired.secret));
  EXPECT_EQ(paired.device_id, old_identity.id);
  EXPECT_FALSE(old_identity.new_secret);
  pairing->HandshakeSucceeded(old_identity);
  const Identity new_identity = Found(pairing.get(), DeviceOf(new_secret));
  EXPECT_EQ(paired.device_id, new_identity.id);
  EXPECT_TRUE(new_identity.new_secret);
  EXPECT_EQ(remotekeys::DevicePsk(new_secret),
            KeyFor(pairing.get(), DeviceOf(new_secret)));

  // The first handshake with the new one retires the old one, and that's
  // saved.
  pairing->HandshakeSucceeded(new_identity);
  EXPECT_TRUE(KeyFor(pairing.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_FALSE(Found(pairing.get(), DeviceOf(new_secret)).new_secret);

  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  ASSERT_EQ(1, loaded->Clients().size());
  EXPECT_EQ(new_secret, loaded->Clients()[0].secret);
  EXPECT_TRUE(loaded->Clients()[0].new_secret.isEmpty());
  EXPECT_TRUE(KeyFor(loaded.get(), DeviceOf(paired.secret)).isEmpty());
}

TEST_F(RemotePairingTest, PushesAreCountedAndGoWhereTheClientSaid) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &paired));

  RemotePairing::Push push;
  EXPECT_FALSE(pairing->NextPush(paired.device_id, &push));
  const QByteArray token = Bytes(100, 32);
  ASSERT_TRUE(pairing->SetPushRegistration(
      paired.device_id, {cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, token}));
  ASSERT_TRUE(pairing->NextPush(paired.device_id, &push));
  EXPECT_EQ(cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, push.to.service);
  EXPECT_EQ(token, push.to.token);
  EXPECT_EQ(remotekeys::PushKey(paired.secret), push.key);
  EXPECT_EQ(1, push.count);

  // The count carries on after a restart, and after the token changes.
  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_EQ(token, push.to.token);
  EXPECT_EQ(2, push.count);
  ASSERT_TRUE(loaded->SetPushRegistration(paired.device_id, {}));
  EXPECT_FALSE(loaded->NextPush(paired.device_id, &push));
  ASSERT_TRUE(loaded->SetPushRegistration(
      paired.device_id, {cpb::remote::PUSH_SERVICE_APNS_SANDBOX, token}));
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_EQ(cpb::remote::PUSH_SERVICE_APNS_SANDBOX, push.to.service);
  EXPECT_EQ(3, push.count);

  // A client that's re-keying is sure to have only the old secret.
  QByteArray new_secret;
  ASSERT_TRUE(loaded->Rekey(paired.device_id, &new_secret));
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_EQ(remotekeys::PushKey(paired.secret), push.key);
  loaded->HandshakeSucceeded(Found(loaded.get(), DeviceOf(new_secret)));
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_EQ(remotekeys::PushKey(new_secret), push.key);
}

TEST_F(RemotePairingTest, PushesCountOnFromTheLastTheClientTook) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &paired));
  ASSERT_TRUE(pairing->SetPushRegistration(
      paired.device_id, {cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, "token"}));
  pairing->RaisePushCount(paired.device_id, 40);
  // Never back.
  pairing->RaisePushCount(paired.device_id, 3);

  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  RemotePairing::Push push;
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_EQ(41, push.count);
}

TEST_F(RemotePairingTest, WebPushSubscriptionsAndTheirKeyAreKept) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  const RemotePairing::PushRegistration registration{
      cpb::remote::PUSH_SERVICE_WEB_PUSH,
      "https://push.example.com/1",
      Bytes(0, 65),
      Bytes(65, 16),
      cpb::remote::PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM,
      cpb::remote::PUSH_SIGNATURE_ALGORITHM_ES256};
  ASSERT_TRUE(pairing->SetPushRegistration(paired.device_id, registration));
  const QByteArray key = pairing->WebPushEs256Key(paired.device_id);
  EXPECT_EQ(32, key.size());
  EXPECT_EQ(key, pairing->WebPushEs256Key(paired.device_id));
  // Another phone's is different.
  pairing->PairingOffer();
  RemotePairing::Client other;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 8", 1, QString(), &other));
  EXPECT_EQ(32, pairing->WebPushEs256Key(other.device_id).size());
  EXPECT_NE(key, pairing->WebPushEs256Key(other.device_id));
  EXPECT_TRUE(pairing->WebPushEs256Key("unknown").isEmpty());

  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  EXPECT_EQ(key, loaded->WebPushEs256Key(paired.device_id));
  RemotePairing::Push push;
  ASSERT_TRUE(loaded->NextPush(paired.device_id, &push));
  EXPECT_TRUE(registration == push.to);
  EXPECT_EQ(key, push.web_push_es256_key);
  ASSERT_TRUE(loaded->Forget(paired.device_id));
  EXPECT_TRUE(loaded->WebPushEs256Key(paired.device_id).isEmpty());
}

TEST_F(RemotePairingTest, RemovedClientsAreNotPushedTo) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &paired));
  const RemotePairing::PushRegistration registration{
      cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, Bytes(0, 32)};
  ASSERT_TRUE(pairing->SetPushRegistration(paired.device_id, registration));
  ASSERT_TRUE(pairing->Forget(paired.device_id));

  RemotePairing::Push push;
  EXPECT_FALSE(pairing->NextPush(paired.device_id, &push));
  EXPECT_FALSE(pairing->SetPushRegistration(paired.device_id, registration));
  EXPECT_FALSE(pairing->NextPush("unknown", &push));
}

TEST_F(RemotePairingTest, AnInterruptedReKeyIsKept) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  QByteArray new_secret;
  ASSERT_TRUE(pairing->Rekey(paired.device_id, &new_secret));

  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  EXPECT_FALSE(KeyFor(loaded.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_TRUE(Found(loaded.get(), DeviceOf(new_secret)).new_secret);

  // Re-keying again replaces the secret that was never used.
  QByteArray newer_secret;
  ASSERT_TRUE(loaded->Rekey(paired.device_id, &newer_secret));
  EXPECT_TRUE(KeyFor(loaded.get(), DeviceOf(new_secret)).isEmpty());
  EXPECT_FALSE(KeyFor(loaded.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_FALSE(KeyFor(loaded.get(), DeviceOf(newer_secret)).isEmpty());

  QByteArray unused;
  EXPECT_FALSE(loaded->Rekey(remotekeys::NewDeviceId(), &unused));
}

TEST_F(RemotePairingTest, PairedClientsAreKeptInSettingsOnlyTheUserCanRead) {
  RemotePairing::Client paired;
  {
    auto pairing = Make();
    pairing->PairingOffer();
    ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &paired));
  }
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  EXPECT_EQ(QFileDevice::ReadOwner | QFileDevice::WriteOwner,
            QFileInfo(QSettings().fileName()).permissions() &
                (QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                 QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                 QFileDevice::ReadOther | QFileDevice::WriteOther));
#endif

  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  const QList<RemotePairing::Client> clients = loaded->Clients();
  ASSERT_EQ(1, clients.size());
  EXPECT_EQ(paired.device_id, clients[0].device_id);
  EXPECT_EQ(paired.secret, clients[0].secret);
  EXPECT_EQ("iPhone", clients[0].name);
  EXPECT_EQ(2, clients[0].platform);
  EXPECT_EQ(now_, clients[0].paired_at);
}

TEST_F(RemotePairingTest, ResettingTheSettingsUnpairsEveryPhone) {
  RemotePairing::Client paired;
  {
    auto pairing = Make();
    pairing->PairingOffer();
    ASSERT_TRUE(pairing->Pair(Pairing(), "iPhone", 2, QString(), &paired));
  }
  QSettings().clear();

  auto loaded = Make("a-new-server-id");
  ASSERT_TRUE(loaded->Load());
  EXPECT_TRUE(loaded->Clients().isEmpty());
  EXPECT_TRUE(KeyFor(loaded.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_EQ("a-new-server-id", loaded->server_id());
}

TEST_F(RemotePairingTest, PairingsFromALaterVersionAreNotRead) {
  {
    QSettings s;
    s.beginGroup(kGroup);
    s.setValue("version", 2);
  }
  EXPECT_FALSE(Make()->Load());
}

TEST_F(RemotePairingTest, RemovedClientsAreKeptForAYearToBeTold) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  EXPECT_TRUE(pairing->Forget(paired.device_id));
  EXPECT_FALSE(pairing->Forget(paired.device_id));
  EXPECT_TRUE(pairing->Clients().isEmpty());

  // Its handshake still works, so that it can be told it was removed.
  const Identity removed = Found(pairing.get(), DeviceOf(paired.secret));
  EXPECT_EQ(paired.device_id, removed.id);
  EXPECT_TRUE(removed.removed);
  QByteArray new_secret;
  EXPECT_FALSE(pairing->Rekey(paired.device_id, &new_secret));

  now_ = now_.addDays(RemotePairing::kRemovedRecordLifetimeDays - 1);
  {
    auto loaded = Make();
    ASSERT_TRUE(loaded->Load());
    EXPECT_TRUE(loaded->Clients().isEmpty());
    EXPECT_TRUE(Found(loaded.get(), DeviceOf(paired.secret)).removed);
  }

  // After a year it's gone.
  now_ = now_.addDays(1);
  auto loaded = Make();
  ASSERT_TRUE(loaded->Load());
  EXPECT_TRUE(KeyFor(loaded.get(), DeviceOf(paired.secret)).isEmpty());
}

TEST_F(RemotePairingTest, PairingAgainDropsARemovedRecord) {
  auto pairing = Make();
  pairing->PairingOffer();
  RemotePairing::Client paired, again;
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  ASSERT_TRUE(pairing->Forget(paired.device_id));
  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, paired.device_id, &again));
  EXPECT_TRUE(KeyFor(pairing.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_FALSE(Found(pairing.get(), DeviceOf(again.secret)).removed);
}

TEST_F(RemotePairingTest, ACodeLastsTenMinutes) {
  auto pairing = Make();
  const QString code = pairing->PairingOffer().code;
  now_ = now_.addSecs(RemotePairing::kPairingCodeLifetimeSecs - 1);
  EXPECT_FALSE(KeyFor(pairing.get(), Pairing()).isEmpty());
  EXPECT_EQ(code, pairing->PairingOffer().code);
  now_ = now_.addSecs(1);
  EXPECT_TRUE(KeyFor(pairing.get(), Pairing()).isEmpty());
  EXPECT_NE(code, pairing->PairingOffer().code);
}

TEST_F(RemotePairingTest, TheLinkSecretPairsToo) {
  auto pairing = Make();
  const RemotePairing::Offer offer = pairing->PairingOffer();
  EXPECT_EQ(remotekeys::kKeySize, offer.link_secret.size());
  EXPECT_EQ(remotekeys::LinkKey(offer.link_secret),
            KeyFor(pairing.get(), Link()));

  RemotePairing::Client paired;
  ASSERT_TRUE(pairing->Pair(Link(), "Pixel 9", 1, QString(), &paired));
  // Either one uses both up.
  EXPECT_TRUE(KeyFor(pairing.get(), Link()).isEmpty());
  EXPECT_TRUE(KeyFor(pairing.get(), Pairing()).isEmpty());
  const RemotePairing::Offer next = pairing->PairingOffer();
  EXPECT_NE(offer.code, next.code);
  EXPECT_NE(offer.link_secret, next.link_secret);
}

TEST_F(RemotePairingTest, WrongCodesMakeThatAddressWait) {
  auto pairing = Make();
  const QString code = pairing->PairingOffer().code;
  for (int i = 0; i < RemotePairing::kPairingFailuresAllowed; ++i) {
    EXPECT_TRUE(pairing->PairingAllowedFrom(kPeer));
    pairing->PairingHandshakeFailed(kPeer);
    now_ = now_.addSecs(1);
  }
  EXPECT_FALSE(pairing->PairingAllowedFrom(kPeer));
  // Refused handshakes while it waits don't make the wait longer.
  pairing->PairingHandshakeFailed(kPeer);
  // Other addresses can still pair, and the code still stands.
  EXPECT_TRUE(pairing->PairingAllowedFrom(kOtherPeer));
  EXPECT_EQ(code, pairing->PairingOffer().code);

  // A minute after the first failure, one more guess is allowed.
  now_ = now_.addSecs(RemotePairing::kPairingFailureWindowSecs -
                      RemotePairing::kPairingFailuresAllowed - 1);
  EXPECT_FALSE(pairing->PairingAllowedFrom(kPeer));
  now_ = now_.addSecs(1);
  EXPECT_TRUE(pairing->PairingAllowedFrom(kPeer));
  pairing->PairingHandshakeFailed(kPeer);
  EXPECT_FALSE(pairing->PairingAllowedFrom(kPeer));
}

TEST_F(RemotePairingTest, NoCodeIsTakenUntilOneIsShown) {
  auto pairing = Make();
  EXPECT_TRUE(KeyFor(pairing.get(), Pairing()).isEmpty());
}

TEST_F(RemotePairingTest, ClientsAreListedNewestFirst) {
  auto pairing = Make();
  RemotePairing::Client first, second;
  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "First", 1, QString(), &first));
  now_ = now_.addSecs(60);
  pairing->PairingOffer();
  ASSERT_TRUE(pairing->Pair(Pairing(), "Second", 2, QString(), &second));
  const QList<RemotePairing::Client> clients = pairing->Clients();
  ASSERT_EQ(2, clients.size());
  EXPECT_EQ("Second", clients[0].name);
  EXPECT_EQ("First", clients[1].name);
}

// A client's side of TLS 1.3 with a pre-shared key, as a phone does it.
#ifdef HAVE_OPENSSL_TEST_CLIENT
// A TLS 1.3 client with an external PSK, as the phones are. Qt's own client
// can't be one: in TLS 1.3 it only offers PSKs for resumption.
class PskClient {
 public:
  // |groups| are the key exchange groups it offers, in OpenSSL's syntax.
  PskClient(const QByteArray& identity, const QByteArray& key,
            const char* groups = "X25519")
      : identity_(identity), key_(key), groups_(groups) {}

  ~PskClient() {
    if (resume_) SSL_SESSION_free(resume_);
    if (ssl_) SSL_free(ssl_);
    if (ctx_) SSL_CTX_free(ctx_);
  }

  // Connects and handshakes, offering the external PSK, or with
  // ResumingFrom(), only the session it was given.
  bool Connect(quint16 port) {
    return OnWorker([this, port]() { return Handshake(port); });
  }

  // Reads one byte the server sent after the handshake, taking in the
  // session tickets sent before it.
  bool ReadByte() {
    return OnWorker([this]() {
      char byte = 0;
      return SSL_read(ssl_, &byte, 1) == 1;
    });
  }

  // Offers |other|'s last session instead of the external PSK.
  void ResumingFrom(const PskClient& other) {
    if (other.ssl_) resume_ = SSL_get1_session(other.ssl_);
  }

  int protocol_version() const { return ssl_ ? SSL_version(ssl_) : 0; }
  int tickets() const { return tickets_; }

  // The key exchange group the handshake used, as OpenSSL names it.
  QString group() const {
    if (!ssl_) return QString();
    const char* name = SSL_group_to_name(ssl_, SSL_get_negotiated_group(ssl_));
    return name ? QString::fromLatin1(name) : QString();
  }

  // Whether the server sent a TLS alert: how a phone tells a refused key from
  // a connection that dropped.
  bool received_alert() const { return received_alert_; }

 private:
  static void OnMessage(int write_p, int, int content_type, const void*, size_t,
                        SSL* ssl, void*) {
    if (write_p || content_type != SSL3_RT_ALERT) return;
    static_cast<PskClient*>(SSL_get_app_data(ssl))->received_alert_ = true;
  }

  static int UseSession(SSL* ssl, const EVP_MD* md, const unsigned char** id,
                        size_t* id_length, SSL_SESSION** session) {
    PskClient* self = static_cast<PskClient*>(SSL_get_app_data(ssl));
    // TLS_CHACHA20_POLY1305_SHA256: the hash the PSK is bound to.
    const unsigned char kChaCha20Poly1305Sha256[] = {0x13, 0x03};
    const SSL_CIPHER* cipher = SSL_CIPHER_find(ssl, kChaCha20Poly1305Sha256);
    if (!cipher || (md && md != SSL_CIPHER_get_handshake_digest(cipher))) {
      *session = nullptr;
      return 1;
    }
    SSL_SESSION* s = SSL_SESSION_new();
    SSL_SESSION_set1_master_key(
        s, reinterpret_cast<const unsigned char*>(self->key_.constData()),
        self->key_.size());
    SSL_SESSION_set_cipher(s, cipher);
    SSL_SESSION_set_protocol_version(s, TLS1_3_VERSION);
    *session = s;
    *id = reinterpret_cast<const unsigned char*>(self->identity_.constData());
    *id_length = self->identity_.size();
    return 1;
  }

  // Runs |work| on a worker thread, running this thread's event loop, where
  // the server is, until it has finished or failed.
  bool OnWorker(std::function<bool()> work) {
    std::atomic<bool> done(false);
    bool result = false;
    std::thread worker([&]() {
      result = work();
      done = true;
    });
    QDeadlineTimer deadline(10000);
    while (!done && !deadline.hasExpired()) QTest::qWait(10);
    worker.join();
    return result;
  }

  static int NewSession(SSL* ssl, SSL_SESSION*) {
    ++static_cast<PskClient*>(SSL_get_app_data(ssl))->tickets_;
    return 0;  // Not kept: SSL_get1_session() has the session.
  }

  bool Handshake(quint16 port) {
    ctx_ = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION);
    SSL_CTX_set_ciphersuites(ctx_, "TLS_CHACHA20_POLY1305_SHA256");
    if (SSL_CTX_set1_groups_list(ctx_, groups_) != 1) return false;
    SSL_CTX_set_session_cache_mode(ctx_, SSL_SESS_CACHE_CLIENT);
    SSL_CTX_sess_set_new_cb(ctx_, &PskClient::NewSession);
    ssl_ = SSL_new(ctx_);
    SSL_set_app_data(ssl_, this);
    if (resume_) {
      SSL_set_session(ssl_, resume_);
    } else {
      SSL_set_psk_use_session_callback(ssl_, &PskClient::UseSession);
    }
    SSL_set_msg_callback(ssl_, &PskClient::OnMessage);
    const std::string address = "127.0.0.1:" + std::to_string(port);
    BIO* bio = BIO_new_connect(address.c_str());
    if (BIO_do_connect(bio) <= 0) {
      BIO_free(bio);
      return false;
    }
    SSL_set_bio(ssl_, bio, bio);
    return SSL_connect(ssl_) == 1;
  }

  const QByteArray identity_;
  const QByteArray key_;
  const char* groups_;
  SSL_SESSION* resume_ = nullptr;
  std::atomic<int> tickets_{0};
  SSL_CTX* ctx_ = nullptr;
  SSL* ssl_ = nullptr;
  std::atomic<bool> received_alert_{false};
};

const char* RemotePairingTest::kGroup = "RemotePairingTest";

class RemoteTlsTest : public RemotePairingTest {
 protected:
  void SetUp() override {
    RemotePairingTest::SetUp();
    if (!remotetls::Available()) GTEST_SKIP() << "No TLS 1.3 with PSK";
    pairing_ = Make();
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this]() {
      while (QTcpSocket* socket = server_.nextPendingConnection()) {
        QSslSocket* ssl = qobject_cast<QSslSocket*>(socket);
        // As NetworkRemote does: peek at the first byte, then start TLS.
        QObject::connect(ssl, &QSslSocket::readyRead, ssl, [this, ssl]() {
          if (ssl->isEncrypted() || ssl->property("started").toBool()) return;
          char first = 0;
          if (ssl->peek(&first, 1) != 1) return;
          first_bytes_ << first;
          ssl->setProperty("started", true);
          QObject::connect(ssl, &QSslSocket::encrypted, ssl, [this, ssl]() {
            ssl->setProperty("accepted", true);
            accepted_ << remotetls::Identity(ssl);
            // Something for a client to read, after any session tickets.
            ssl->write("x", 1);
          });
          // Only failed handshakes: a client that handshook may still close
          // without saying goodbye.
          QObject::connect(ssl, &QSslSocket::errorOccurred, ssl, [this, ssl]() {
            if (ssl->property("accepted").toBool() ||
                ssl->property("failed").toBool()) {
              return;
            }
            ssl->setProperty("failed", true);
            ++failures_;
          });
          remotetls::StartServerHandshake(ssl, pairing_.get());
        });
      }
    });
  }

  // Runs the event loop until |done|, for at most 10 seconds.
  void WaitFor(std::function<bool()> done) {
    QDeadlineTimer deadline(10000);
    while (!done() && !deadline.hasExpired()) QTest::qWait(10);
  }

  std::unique_ptr<RemotePairing> pairing_;
  remotetls::SslTcpServer server_;
  QList<char> first_bytes_;
  QList<Identity> accepted_;
  int failures_ = 0;
};

TEST_F(RemoteTlsTest, ADeviceConnectsWithItsKey) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   remotekeys::DevicePsk(paired.secret));
  ASSERT_TRUE(client.Connect(server_.serverPort()));
  WaitFor([this]() { return !accepted_.isEmpty(); });
  ASSERT_EQ(1, accepted_.size());
  EXPECT_EQ(KeyKind::Device, accepted_[0].kind);
  EXPECT_EQ(paired.device_id, accepted_[0].id);
  ASSERT_EQ(1, first_bytes_.size());
  EXPECT_EQ(0x16, first_bytes_[0]);
  EXPECT_EQ(TLS1_3_VERSION, client.protocol_version());
}

// Whether both this client's OpenSSL and Qt's have X25519MLKEM768, which
// OpenSSL has from 3.5.
bool HaveMlKem() {
  return OpenSSL_version_num() >= 0x30500000L &&
         QSslSocket::sslLibraryVersionNumber() >= 0x30500000L;
}

TEST_F(RemoteTlsTest, TheHybridGroupIsPreferred) {
  if (!HaveMlKem()) GTEST_SKIP() << "OpenSSL before 3.5 has no X25519MLKEM768";
  EXPECT_EQ("X25519MLKEM768:X25519", remotetls::Groups());
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  // As the phones do, with both key shares.
  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   remotekeys::DevicePsk(paired.secret),
                   "X25519MLKEM768:X25519");
  ASSERT_TRUE(client.Connect(server_.serverPort()));
  EXPECT_EQ("X25519MLKEM768", client.group());
}

TEST_F(RemoteTlsTest, X25519IsTakenFromAClientWithoutTheHybridGroup) {
  // An OpenSSL without the hybrid group is found out, and gets x25519 alone.
  if (QSslSocket::sslLibraryVersionNumber() < 0x30500000L) {
    EXPECT_EQ("X25519", remotetls::Groups());
  }
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   remotekeys::DevicePsk(paired.secret), "X25519");
  ASSERT_TRUE(client.Connect(server_.serverPort()));
  EXPECT_EQ(0, client.group().compare("x25519", Qt::CaseInsensitive))
      << client.group().toStdString();
}

TEST_F(RemoteTlsTest, OtherGroupsFailTheHandshake) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   remotekeys::DevicePsk(paired.secret),
                   "P-256:P-384:P-521:X448:ffdhe2048");
  EXPECT_FALSE(client.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 1; });
  EXPECT_EQ(1, failures_);
  EXPECT_TRUE(accepted_.isEmpty());
}

TEST_F(RemoteTlsTest, AWrongKeyFailsTheHandshake) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  // The identity is right, but the key isn't the one it names.
  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   QByteArray(remotekeys::kKeySize, 'x'));
  EXPECT_FALSE(client.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 1; });
  EXPECT_EQ(1, failures_);
  EXPECT_TRUE(accepted_.isEmpty());
  // Told so, rather than left to find the connection closed.
  EXPECT_TRUE(client.received_alert());
}

TEST_F(RemoteTlsTest, AnUnknownDeviceFailsTheHandshake) {
  const QByteArray secret = remotekeys::NewDeviceSecret();
  PskClient client(remotekeys::NewDeviceIdentity(secret),
                   remotekeys::DevicePsk(secret));
  EXPECT_FALSE(client.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 1; });
  EXPECT_EQ(1, failures_);
  EXPECT_TRUE(accepted_.isEmpty());
  // Told so, rather than left to find the connection closed.
  EXPECT_TRUE(client.received_alert());
}

TEST_F(RemoteTlsTest, TheShownCodePairsAndWrongOnesCount) {
  const RemotePairing::Offer offer = pairing_->PairingOffer();
  {
    PskClient wrong("p1", remotekeys::PairingKey(remotekeys::NewPairingCode()));
    EXPECT_FALSE(wrong.Connect(server_.serverPort()));
    WaitFor([this]() { return failures_ == 1; });
  }
  PskClient right("p1", remotekeys::PairingKey(offer.code));
  ASSERT_TRUE(right.Connect(server_.serverPort()));
  WaitFor([this]() { return accepted_.size() == 1; });
  PskClient link("l1", remotekeys::LinkKey(offer.link_secret));
  ASSERT_TRUE(link.Connect(server_.serverPort()));
  WaitFor([this]() { return accepted_.size() == 2; });
  ASSERT_EQ(2, accepted_.size());
  EXPECT_EQ(KeyKind::Pairing, accepted_[0].kind);
  EXPECT_EQ(KeyKind::Link, accepted_[1].kind);

  // The wrong code counted against the client's address.
  const QHostAddress local(QHostAddress::LocalHost);
  for (int i = 0; i < RemotePairing::kPairingFailuresAllowed - 2; ++i) {
    pairing_->PairingHandshakeFailed(local);
  }
  EXPECT_TRUE(pairing_->PairingAllowedFrom(local));
  pairing_->PairingHandshakeFailed(local);
  EXPECT_FALSE(pairing_->PairingAllowedFrom(local));

  // Now even the right code fails from there.
  PskClient waiting("p1", remotekeys::PairingKey(offer.code));
  EXPECT_FALSE(waiting.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 2; });
  EXPECT_EQ(2, failures_);
}

TEST_F(RemoteTlsTest, ARemovedDeviceStillHandshakes) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  ASSERT_TRUE(pairing_->Forget(paired.device_id));

  PskClient client(remotekeys::NewDeviceIdentity(paired.secret),
                   remotekeys::DevicePsk(paired.secret));
  ASSERT_TRUE(client.Connect(server_.serverPort()));
  WaitFor([this]() { return !accepted_.isEmpty(); });
  ASSERT_EQ(1, accepted_.size());
  EXPECT_EQ(paired.device_id, accepted_[0].id);
  EXPECT_TRUE(accepted_[0].removed);
}

TEST_F(RemoteTlsTest, AReKeyFinishesAtTheFirstHandshakeWithTheNewSecret) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  QByteArray new_secret;
  ASSERT_TRUE(pairing_->Rekey(paired.device_id, &new_secret));

  {
    PskClient old_client(remotekeys::NewDeviceIdentity(paired.secret),
                         remotekeys::DevicePsk(paired.secret));
    ASSERT_TRUE(old_client.Connect(server_.serverPort()));
    WaitFor([this]() { return accepted_.size() == 1; });
  }
  {
    PskClient new_client(remotekeys::NewDeviceIdentity(new_secret),
                         remotekeys::DevicePsk(new_secret));
    ASSERT_TRUE(new_client.Connect(server_.serverPort()));
    WaitFor([this]() { return accepted_.size() == 2; });
  }
  ASSERT_EQ(2, accepted_.size());
  EXPECT_EQ(paired.device_id, accepted_[0].id);
  EXPECT_FALSE(accepted_[0].new_secret);
  EXPECT_EQ(paired.device_id, accepted_[1].id);
  EXPECT_TRUE(accepted_[1].new_secret);

  // The server retired the old secret when the new one connected.
  PskClient old_again(remotekeys::NewDeviceIdentity(paired.secret),
                      remotekeys::DevicePsk(paired.secret));
  EXPECT_FALSE(old_again.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 1; });
  EXPECT_EQ(1, failures_);
  EXPECT_EQ(new_secret, pairing_->Clients()[0].secret);
}

TEST_F(RemoteTlsTest, AResumedSessionIsRefused) {
  pairing_->PairingOffer();
  RemotePairing::Client paired;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));

  PskClient first(remotekeys::NewDeviceIdentity(paired.secret),
                  remotekeys::DevicePsk(paired.secret));
  ASSERT_TRUE(first.Connect(server_.serverPort()));
  // Tickets come straight after the handshake, before the server's byte.
  // OpenSSL sends them although tickets are off (see ServerConfiguration()).
  ASSERT_TRUE(first.ReadByte());
  WaitFor([this]() { return accepted_.size() == 1; });
  SCOPED_TRACE(QString("%1 tickets").arg(first.tickets()).toStdString());

  // A client that offers only the first connection's session, as a removed
  // device could, without the key, gets nowhere.
  PskClient again("", "");
  again.ResumingFrom(first);
  EXPECT_FALSE(again.Connect(server_.serverPort()));
  WaitFor([this]() { return failures_ == 1; });
  EXPECT_EQ(1, failures_);
  EXPECT_EQ(1, accepted_.size());
}

#endif  // HAVE_OPENSSL_TEST_CLIENT

// Frames |msg| as the remote protocol does.
QByteArray Framed(const cpb::remote::Message& msg) {
  const std::string data = msg.SerializeAsString();
  QByteArray framed;
  QDataStream s(&framed, QIODevice::WriteOnly);
  s << qint32(data.size());
  s.writeRawData(data.data(), int(data.size()));
  return framed;
}

// Reads one framed message from |socket|, waiting up to 10 seconds.
bool ReadMessage(QTcpSocket* socket, cpb::remote::Message* msg) {
  QDeadlineTimer deadline(10000);
  while (socket->bytesAvailable() < 4 && !deadline.hasExpired()) {
    socket->waitForReadyRead(100);
  }
  if (socket->bytesAvailable() < 4) return false;
  QDataStream s(socket);
  qint32 length = 0;
  s >> length;
  while (socket->bytesAvailable() < length && !deadline.hasExpired()) {
    socket->waitForReadyRead(100);
  }
  return msg->ParseFromString(socket->read(length).toStdString());
}

class RemoteClientPairingTest : public RemotePairingTest {
 protected:
  void SetUp() override {
    RemotePairingTest::SetUp();
    pairing_ = Make();
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
    remote_.connectToHost(QHostAddress::LocalHost, server_.serverPort());
    ASSERT_TRUE(server_.waitForNewConnection(10000));
    ASSERT_TRUE(remote_.waitForConnected(10000));
  }

  // A RemoteClient on the server's end, as if it had connected with |link|.
  RemoteClient* Accept(const Identity& link) {
    QTcpSocket* socket = server_.nextPendingConnection();
    client_.reset(
        new RemoteClient(nullptr, socket, nullptr, link, pairing_.get()));
    return client_.get();
  }

  // Sends |msg|, and returns the message that comes back.
  cpb::remote::Message Exchange(const cpb::remote::Message& msg) {
    remote_.write(Framed(msg));
    remote_.flush();
    cpb::remote::Message reply;
    QDeadlineTimer deadline(10000);
    while (remote_.bytesAvailable() == 0 && !deadline.hasExpired()) {
      QTest::qWait(10);
    }
    EXPECT_TRUE(ReadMessage(&remote_, &reply));
    return reply;
  }

  std::unique_ptr<RemotePairing> pairing_;
  QTcpServer server_;
  QTcpSocket remote_;
  std::unique_ptr<RemoteClient> client_;
};

cpb::remote::Message PairRequest() {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_PAIR);
  msg.mutable_request_pair()->set_client_name("Pixel 9");
  msg.mutable_request_pair()->set_platform(
      cpb::remote::CLIENT_PLATFORM_ANDROID);
  return msg;
}

TEST_F(RemoteClientPairingTest, PairingRepliesWithTheDeviceKey) {
  pairing_->PairingOffer();
  RemoteClient* client = Accept(Pairing());
  EXPECT_FALSE(client->is_authenticated());
  QSignalSpy paired(client, &RemoteClient::Paired);

  const cpb::remote::Message reply = Exchange(PairRequest());
  ASSERT_EQ(cpb::remote::PAIRED, reply.type());
  EXPECT_EQ(1, paired.count());
  const QList<RemotePairing::Client> clients = pairing_->Clients();
  ASSERT_EQ(1, clients.size());
  EXPECT_EQ("Pixel 9", clients[0].name);
  EXPECT_EQ(cpb::remote::CLIENT_PLATFORM_ANDROID, clients[0].platform);
  EXPECT_EQ(clients[0].device_id.toStdString(),
            reply.response_paired().device_id());
  EXPECT_EQ(clients[0].secret.toStdString(),
            reply.response_paired().device_secret());
  EXPECT_EQ(kServerId, reply.response_paired().server_id());

  EXPECT_TRUE(client->is_authenticated());
  EXPECT_EQ(clients[0].device_id, client->device_id());
}

TEST_F(RemoteClientPairingTest, AnythingButPairingIsRefused) {
  pairing_->PairingOffer();
  Accept(Pairing());
  cpb::remote::Message connect;
  connect.set_type(cpb::remote::CONNECT);
  const cpb::remote::Message reply = Exchange(connect);
  ASSERT_EQ(cpb::remote::DISCONNECT, reply.type());
  EXPECT_EQ(cpb::remote::Pairing_Refused,
            reply.response_disconnect().reason_disconnect());
  EXPECT_TRUE(pairing_->Clients().isEmpty());
}

TEST_F(RemoteClientPairingTest, AnExpiredCodeIsRefused) {
  pairing_->PairingOffer();
  Accept(Pairing());
  now_ = now_.addSecs(RemotePairing::kPairingCodeLifetimeSecs);
  const cpb::remote::Message reply = Exchange(PairRequest());
  ASSERT_EQ(cpb::remote::DISCONNECT, reply.type());
  EXPECT_EQ(cpb::remote::Pairing_Refused,
            reply.response_disconnect().reason_disconnect());
}

TEST_F(RemoteClientPairingTest, PairingCanReplaceTheOldRecord) {
  pairing_->PairingOffer();
  RemotePairing::Client old_record;
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &old_record));
  pairing_->PairingOffer();
  Accept(Pairing());

  cpb::remote::Message request = PairRequest();
  request.mutable_request_pair()->set_replaces_device_id(
      old_record.device_id.toStdString());
  const cpb::remote::Message reply = Exchange(request);
  ASSERT_EQ(cpb::remote::PAIRED, reply.type());
  const QList<RemotePairing::Client> clients = pairing_->Clients();
  ASSERT_EQ(1, clients.size());
  EXPECT_NE(old_record.device_id, clients[0].device_id);
}

// A paired client's identity, as RemoteTls finds it.
Identity PairedLink(RemotePairing* pairing, RemotePairing::Client* paired) {
  pairing->PairingOffer();
  EXPECT_TRUE(pairing->Pair(Pairing(), "Pixel 9", 1, QString(), paired));
  return Found(pairing, DeviceOf(paired->secret));
}

TEST_F(RemoteClientPairingTest, ADeviceIdentityNeedsNoAuthCode) {
  RemotePairing::Client paired;
  const Identity device = PairedLink(pairing_.get(), &paired);
  RemoteClient* client = Accept(device);
  EXPECT_TRUE(client->is_authenticated());
  EXPECT_EQ(paired.device_id, client->device_id());
}

TEST_F(RemoteClientPairingTest, ARemovedDeviceIsToldSo) {
  RemotePairing::Client paired;
  pairing_->PairingOffer();
  ASSERT_TRUE(pairing_->Pair(Pairing(), "Pixel 9", 1, QString(), &paired));
  ASSERT_TRUE(pairing_->Forget(paired.device_id));
  RemoteClient* client = Accept(Found(pairing_.get(), DeviceOf(paired.secret)));
  EXPECT_FALSE(client->is_authenticated());

  cpb::remote::Message connect;
  connect.set_type(cpb::remote::CONNECT);
  const cpb::remote::Message reply = Exchange(connect);
  ASSERT_EQ(cpb::remote::DISCONNECT, reply.type());
  EXPECT_EQ(cpb::remote::Device_Forgotten,
            reply.response_disconnect().reason_disconnect());
}

TEST_F(RemoteClientPairingTest, TheLinkPairs) {
  pairing_->PairingOffer();
  Accept(Link());
  const cpb::remote::Message reply = Exchange(PairRequest());
  ASSERT_EQ(cpb::remote::PAIRED, reply.type());
  EXPECT_EQ(1, pairing_->Clients().size());
}

TEST_F(RemoteClientPairingTest, PairingOverADeviceIdentityReKeys) {
  RemotePairing::Client paired;
  Accept(PairedLink(pairing_.get(), &paired));

  const cpb::remote::Message reply = Exchange(PairRequest());
  ASSERT_EQ(cpb::remote::PAIRED, reply.type());
  EXPECT_EQ(paired.device_id.toStdString(),
            reply.response_paired().device_id());
  EXPECT_EQ(kServerId, reply.response_paired().server_id());
  const QByteArray new_secret =
      QByteArray::fromStdString(reply.response_paired().device_secret());
  EXPECT_NE(paired.secret, new_secret);
  EXPECT_TRUE(Found(pairing_.get(), DeviceOf(new_secret)).new_secret);
  EXPECT_FALSE(KeyFor(pairing_.get(), DeviceOf(paired.secret)).isEmpty());
  EXPECT_EQ(1, pairing_->Clients().size());
}

TEST_F(RemoteClientPairingTest, PairingInTheClearIsRefused) {
  pairing_->PairingOffer();
  Accept(Identity());
  const cpb::remote::Message reply = Exchange(PairRequest());
  ASSERT_EQ(cpb::remote::DISCONNECT, reply.type());
  EXPECT_EQ(cpb::remote::Pairing_Refused,
            reply.response_disconnect().reason_disconnect());
  EXPECT_TRUE(pairing_->Clients().isEmpty());
}

TEST_F(RemoteClientPairingTest, MediaSyncInTheClearIsRefused) {
  for (const cpb::remote::MsgType type :
       {cpb::remote::REQUEST_SYNC_SOURCES, cpb::remote::REQUEST_SYNC_MANIFEST,
        cpb::remote::REPORT_PLAYS, cpb::remote::REPORT_SYNC_STATE,
        cpb::remote::REPORT_SYNC_EDITS_RESULT,
        cpb::remote::REPORT_PUSH_REGISTRATION}) {
    SCOPED_TRACE(type);
    Accept(Identity());
    cpb::remote::Message msg;
    msg.set_type(type);
    const cpb::remote::Message reply = Exchange(msg);
    ASSERT_EQ(cpb::remote::DISCONNECT, reply.type());
    EXPECT_EQ(cpb::remote::Not_Authenticated,
              reply.response_disconnect().reason_disconnect());

    // Reconnect for the next one.
    remote_.abort();
    remote_.connectToHost(QHostAddress::LocalHost, server_.serverPort());
    ASSERT_TRUE(server_.waitForNewConnection(10000));
    ASSERT_TRUE(remote_.waitForConnected(10000));
  }
}

TEST_F(RemoteClientPairingTest, InTheClearConnectAuthenticates) {
  // With no auth code set, CONNECT is all it takes, but it does take it.
  RemoteClient* client = Accept(Identity());
  EXPECT_FALSE(client->is_authenticated());
  cpb::remote::Message connect;
  connect.set_type(cpb::remote::CONNECT);
  remote_.write(Framed(connect));
  remote_.flush();
  QDeadlineTimer deadline(10000);
  while (!client->is_authenticated() && !deadline.hasExpired()) {
    QTest::qWait(10);
  }
  EXPECT_TRUE(client->is_authenticated());
}

}  // namespace
