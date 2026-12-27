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

#include "networkremote/push/pushsender.h"

#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QSettings>
#include <QTest>
#include <memory>

#include "fake_pushrelay.h"
#include "gtest/gtest.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/push/pushnudge.h"
#include "networkremote/push/webpush.h"

namespace {

const char kSettingsGroup[] = "PushSenderTest";
const char kRelay[] = "https://relay.example.com/push";

QByteArray FromBase64(const QByteArray& text) {
  return QByteArray::fromBase64(text, QByteArray::Base64UrlEncoding);
}

const uint8_t* Data(const QByteArray& bytes) {
  return reinterpret_cast<const uint8_t*>(bytes.constData());
}

// Whether |signature|, as a JWT has it, is |public_key|'s of |message|.
bool Verifies(const QByteArray& public_key, const QByteArray& message,
              const QByteArray& signature) {
  if (signature.size() != 64) return false;
  // What comes before the key in every P-256 key's SubjectPublicKeyInfo.
  QByteArray spki = QByteArray::fromHex(
      "3059301306072a8648ce3d020106082a8648ce3d030107034200");
  spki.append(public_key);
  const uint8_t* start = Data(spki);
  EVP_PKEY* key = d2i_PUBKEY(nullptr, &start, spki.size());
  ECDSA_SIG* parts = ECDSA_SIG_new();
  ECDSA_SIG_set0(parts, BN_bin2bn(Data(signature), 32, nullptr),
                 BN_bin2bn(Data(signature) + 32, 32, nullptr));
  uint8_t* der = nullptr;
  const int der_size = i2d_ECDSA_SIG(parts, &der);
  EVP_MD_CTX* context = EVP_MD_CTX_new();
  const bool ok =
      key &&
      EVP_DigestVerifyInit(context, nullptr, EVP_sha256(), nullptr, key) == 1 &&
      EVP_DigestVerify(context, der, der_size, Data(message), message.size()) ==
          1;
  EVP_MD_CTX_free(context);
  OPENSSL_free(der);
  ECDSA_SIG_free(parts);
  EVP_PKEY_free(key);
  return ok;
}

// Undoes webpush::Encrypt() as RFC 8291 has the subscriber do, or empty if it
// can't.
QByteArray Decrypt(const QByteArray& body, const QByteArray& private_key,
                   const QByteArray& auth) {
  // Salt, record size, and the size and value of the sender's key.
  if (body.size() < 86 + 16) return QByteArray();
  const QByteArray salt = body.left(16);
  const QByteArray sender = body.mid(21, 65);
  const QByteArray sealed = body.mid(86, body.size() - 86 - 16);
  QByteArray tag = body.right(16);

  EC_GROUP* group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
  EC_POINT* point = EC_POINT_new(group);
  BIGNUM* scalar = BN_bin2bn(Data(private_key), private_key.size(), nullptr);
  BIGNUM* x = BN_new();
  QByteArray shared(32, '\0');
  EXPECT_EQ(1, EC_POINT_oct2point(group, point, Data(sender), sender.size(),
                                  nullptr));
  EXPECT_EQ(1, EC_POINT_mul(group, point, nullptr, point, scalar, nullptr));
  EXPECT_EQ(1,
            EC_POINT_get_affine_coordinates(group, point, x, nullptr, nullptr));
  BN_bn2binpad(x, reinterpret_cast<uint8_t*>(shared.data()), 32);
  BN_free(x);
  BN_free(scalar);
  EC_POINT_free(point);
  EC_GROUP_free(group);

  QByteArray info("WebPush: info\0", 14);
  info.append(webpush::PublicKey(private_key));
  info.append(sender);
  const QByteArray ikm = remotekeys::Hkdf(auth, shared, 32, info);
  const QByteArray key = remotekeys::Hkdf(
      salt, ikm, 16, QByteArray("Content-Encoding: aes128gcm\0", 28));
  const QByteArray nonce = remotekeys::Hkdf(
      salt, ikm, 12, QByteArray("Content-Encoding: nonce\0", 24));

  QByteArray plain(sealed.size(), '\0');
  int size = 0;
  EVP_CIPHER_CTX* context = EVP_CIPHER_CTX_new();
  const bool ok =
      EVP_DecryptInit_ex(context, EVP_aes_128_gcm(), nullptr, Data(key),
                         Data(nonce)) == 1 &&
      EVP_DecryptUpdate(context, reinterpret_cast<uint8_t*>(plain.data()),
                        &size, Data(sealed), sealed.size()) == 1 &&
      EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_TAG, 16, tag.data()) == 1 &&
      EVP_DecryptFinal_ex(context, nullptr, &size) == 1;
  EVP_CIPHER_CTX_free(context);
  // The last byte marks the end.
  return ok && plain.endsWith('\2') ? plain.chopped(1) : QByteArray();
}

class PushSenderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    QCoreApplication::setOrganizationName("ClementineTests");
    QSettings().remove(kSettingsGroup);
    pairing_.reset(new RemotePairing(kSettingsGroup, "server"));
    sender_.reset(new PushSender(pairing_.get(), &relay_, QUrl(kRelay),
                                 PushSender::kDelayMsec,
                                 [this]() { return now_; }));
  }

  void TearDown() override { QSettings().remove(kSettingsGroup); }

  // Pairs a phone that takes pushes at |token|.
  RemotePairing::Client Pair(const QByteArray& token) {
    pairing_->PairingOffer();
    remotekeys::Identity pairing_identity;
    pairing_identity.kind = remotekeys::KeyKind::Pairing;
    RemotePairing::Client client;
    EXPECT_TRUE(pairing_->Pair(pairing_identity, "iPhone",
                               cpb::remote::CLIENT_PLATFORM_IOS, QString(),
                               &client));
    EXPECT_TRUE(pairing_->SetPushRegistration(client.device_id, Apns(token)));
    return client;
  }

  static RemotePairing::PushRegistration Apns(const QByteArray& token) {
    return {cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, token};
  }

  void Wake(const RemotePairing::Client& client) {
    sender_->Wake(client.device_id, cpb::remote::PUSH_REASON_SYNC_EDITS);
  }

  // Lets |msec| pass, by the sender's clock.
  void Wait(qint64 msec = PushSender::kDelayMsec) {
    now_ += msec;
    sender_->SendDue();
  }

  qint64 now_ = 0;
  FakePushRelay relay_;
  std::unique_ptr<RemotePairing> pairing_;
  std::unique_ptr<PushSender> sender_;
};

TEST_F(PushSenderTest, PostsASealedNudgeToTheRelay) {
  const RemotePairing::Client client = Pair(QByteArray(32, '\xab'));
  Wake(client);
  Wait();

  ASSERT_EQ(1, relay_.posted.size());
  EXPECT_EQ(QUrl(kRelay), relay_.posted[0].request.url());
  const QJsonObject body = relay_.posted[0].body;
  EXPECT_EQ(3, body.size());
  EXPECT_EQ(QString("ab").repeated(32), body["token"].toString());
  EXPECT_TRUE(body["sandbox"].isBool());
  EXPECT_FALSE(body["sandbox"].toBool());

  const QByteArray sealed = QByteArray::fromBase64(
      body["nudge"].toString().toLatin1(), QByteArray::Base64UrlEncoding);
  cpb::remote::PushNudge nudge;
  ASSERT_TRUE(
      pushnudge::Open(remotekeys::PushKey(client.secret), sealed, &nudge));
  EXPECT_EQ(1, nudge.count());
  EXPECT_EQ(cpb::remote::PUSH_REASON_SYNC_EDITS, nudge.reason());
}

TEST_F(PushSenderTest, BuildsFromXcodeUseTheSandbox) {
  const RemotePairing::Client client = Pair("token");
  pairing_->SetPushRegistration(
      client.device_id, {cpb::remote::PUSH_SERVICE_APNS_SANDBOX, "token"});
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  EXPECT_TRUE(relay_.posted[0].body["sandbox"].toBool());
}

TEST_F(PushSenderTest, ChangesMadeTogetherSendOnePushToEach) {
  const RemotePairing::Client first = Pair("first");
  const RemotePairing::Client second = Pair("second");
  Wake(first);
  Wake(first);
  Wake(second);
  Wake(first);
  Wait();
  EXPECT_EQ(2, relay_.posted.size());

  // They took those.
  sender_->Answered(first.device_id);
  Wake(first);
  Wait(PushSender::kDelayMsec - 1);
  EXPECT_EQ(2, relay_.posted.size());
  Wake(first);
  Wait(1);
  EXPECT_EQ(3, relay_.posted.size());
}

TEST_F(PushSenderTest, SendsWhenTheDelayIsOver) {
  const RemotePairing::Client client = Pair("token");
  PushSender sender(pairing_.get(), &relay_, QUrl(kRelay), 0);
  sender.Wake(client.device_id, cpb::remote::PUSH_REASON_SYNC_EDITS);
  EXPECT_TRUE(relay_.posted.isEmpty());
  EXPECT_TRUE(QTest::qWaitFor([this]() { return !relay_.posted.isEmpty(); }));
}

TEST_F(PushSenderTest, ARemoteThatDoesNotAnswerIsPushedToLessAndLess) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  relay_.Answer(0, 200);

  qint64 wait = PushSender::kRepeatMsec;
  for (int sent = 1; sent < 10; ++sent) {
    SCOPED_TRACE(sent);
    // It connects, but goes again without answering.
    sender_->Cancel(client.device_id);
    Wake(client);
    Wait(wait - 1);
    EXPECT_EQ(sent, relay_.posted.size());
    Wait(1);
    ASSERT_EQ(sent + 1, relay_.posted.size());
    relay_.Answer(sent, 200);
    if (sent <= PushSender::kMaxRepeatDoublings) wait *= 2;
  }
}

TEST_F(PushSenderTest, ARemoteThatCannotConnectIsPushedToAgain) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());

  // It gets each push, and nothing else happens.
  qint64 wait = PushSender::kRepeatMsec;
  for (int sent = 1; sent < 10; ++sent) {
    SCOPED_TRACE(sent);
    relay_.Answer(sent - 1, 200);
    // A change made meanwhile goes with the next.
    if (sent == 2) Wake(client);
    Wait(wait - 1);
    EXPECT_EQ(sent, relay_.posted.size());
    Wait(1);
    ASSERT_EQ(sent + 1, relay_.posted.size());
    if (sent <= PushSender::kMaxRepeatDoublings) wait *= 2;
  }
  relay_.Answer(9, 200);

  // It has connected.
  sender_->Cancel(client.device_id);
  Wait(wait * 10);
  EXPECT_EQ(10, relay_.posted.size());
}

TEST_F(PushSenderTest, ARemoteThatAnsweredIsNotPushedToAgain) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  relay_.Answer(0, 200);
  sender_->Answered(client.device_id);
  Wait(PushSender::kRepeatMsec * 100);
  EXPECT_EQ(1, relay_.posted.size());
}

TEST_F(PushSenderTest, APushThatFailsIsTriedAgainLessAndLess) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  qint64 wait = PushSender::kRetryMsec;
  for (int sent = 1; sent < 10; ++sent) {
    SCOPED_TRACE(sent);
    ASSERT_EQ(sent, relay_.posted.size());
    // Without an answer, the status is 0.
    relay_.Answer(sent - 1, sent == 1 ? 0 : sent == 2 ? 429 : 502);
    // A change made meanwhile goes with it.
    Wake(client);
    Wait(wait - 1);
    EXPECT_EQ(sent, relay_.posted.size());
    Wait(1);
    if (sent <= PushSender::kMaxRetryDoublings) wait *= 2;
  }
  ASSERT_EQ(10, relay_.posted.size());

  // One that gets through is the first the remote hasn't answered.
  relay_.Answer(9, 200);
  Wait(PushSender::kRepeatMsec - 1);
  EXPECT_EQ(10, relay_.posted.size());
  Wait(1);
  EXPECT_EQ(11, relay_.posted.size());
}

TEST_F(PushSenderTest, APushThatCannotWorkIsNotTriedAgain) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  relay_.Answer(0, 400);
  Wait(PushSender::kRetryMsec * 100);
  EXPECT_EQ(1, relay_.posted.size());
}

TEST_F(PushSenderTest, AFailedPushIsNotTriedAgainOnceTheRemoteConnects) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  sender_->Cancel(client.device_id);
  relay_.Answer(0, 502);
  Wait(PushSender::kRetryMsec * 100);
  EXPECT_EQ(1, relay_.posted.size());
}

TEST_F(PushSenderTest, ARemoteThatConnectsFirstIsNotPushedTo) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  sender_->Cancel(client.device_id);
  Wait();
  EXPECT_TRUE(relay_.posted.isEmpty());
}

TEST_F(PushSenderTest, RemotesThatTakeNoPushesGetNone) {
  const RemotePairing::Client client = Pair("token");
  pairing_->SetPushRegistration(client.device_id, {});
  Wake(client);
  Wait();
  EXPECT_TRUE(relay_.posted.isEmpty());
}

TEST_F(PushSenderTest, ATokenThatIsGoneIsForgotten) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  // A relay that isn't there says nothing about the token.
  relay_.Answer(0, 404);
  Wake(client);
  Wait(PushSender::kRepeatMsec);
  ASSERT_EQ(2, relay_.posted.size());

  relay_.Answer(1, 410);
  sender_->Answered(client.device_id);
  Wake(client);
  Wait();
  EXPECT_EQ(2, relay_.posted.size());
}

TEST_F(PushSenderTest, ANewTokenOutlivesTheOldOne) {
  const RemotePairing::Client client = Pair("old");
  Wake(client);
  Wait();
  ASSERT_EQ(1, relay_.posted.size());
  pairing_->SetPushRegistration(client.device_id, Apns("new"));
  relay_.Answer(0, 410);
  sender_->Answered(client.device_id);
  Wake(client);
  Wait();
  ASSERT_EQ(2, relay_.posted.size());
  EXPECT_EQ(QString("6e6577"), relay_.posted[1].body["token"].toString());
}

TEST_F(PushSenderTest, AndroidPhonesArePushedToDirectly) {
  const RemotePairing::Client client = Pair("token");
  cpb::remote::RequestReportPushRegistration report;
  report.set_service(cpb::remote::PUSH_SERVICE_WEB_PUSH);
  cpb::remote::WebPushSubscription* web_push = report.mutable_web_push();
  web_push->set_endpoint("https://push.example.com/a%2Fb?c");
  web_push->set_encryption_algorithm(
      cpb::remote::PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM);
  web_push->set_signature_algorithm(
      cpb::remote::PUSH_SIGNATURE_ALGORITHM_ES256);
  const QByteArray phone_key = webpush::NewPrivateKey();
  web_push->set_public_key(webpush::PublicKey(phone_key).toStdString());
  web_push->set_auth_secret(std::string(16, 'a'));
  const QByteArray signing_key = pairing_->WebPushEs256Key(client.device_id);
  ASSERT_TRUE(pairing_->SetPushRegistration(client.device_id,
                                            PushSender::Registration(report)));
  Wake(client);
  Wait();

  ASSERT_EQ(1, relay_.posted.size());
  const QNetworkRequest& request = relay_.posted[0].request;
  EXPECT_EQ("https://push.example.com/a%2Fb?c", request.url().toEncoded());
  EXPECT_EQ("aes128gcm", request.rawHeader("Content-Encoding"));
  EXPECT_EQ("86400", request.rawHeader("TTL"));
  EXPECT_EQ("high", request.rawHeader("Urgency"));
  EXPECT_EQ("nudge", request.rawHeader("Topic"));
  const QByteArray authorization = request.rawHeader("Authorization");
  EXPECT_TRUE(authorization.startsWith("vapid t="));
  EXPECT_TRUE(authorization.endsWith(
      remotekeys::ToBase64Url(webpush::PublicKey(signing_key))));
  // The header, a nudge with its nonce and tag, the end marker and the tag.
  EXPECT_EQ(86 + (12 + 11 + 16) + 1 + 16, relay_.posted[0].data.size());
  cpb::remote::PushNudge nudge;
  ASSERT_TRUE(pushnudge::Open(
      remotekeys::PushKey(client.secret),
      Decrypt(relay_.posted[0].data, phone_key, QByteArray(16, 'a')), &nudge));
  EXPECT_EQ(1, nudge.count());
  EXPECT_EQ(cpb::remote::PUSH_REASON_SYNC_EDITS, nudge.reason());

  // A push service says an endpoint has gone with a 404 as well.
  relay_.Answer(0, 404);
  sender_->Answered(client.device_id);
  Wake(client);
  Wait();
  EXPECT_EQ(1, relay_.posted.size());
}

TEST_F(PushSenderTest, SubscriptionsThatCannotBePushedToAreNotKept) {
  using Report = cpb::remote::RequestReportPushRegistration;
  Report good;
  good.set_service(cpb::remote::PUSH_SERVICE_WEB_PUSH);
  cpb::remote::WebPushSubscription* web_push = good.mutable_web_push();
  web_push->set_encryption_algorithm(
      cpb::remote::PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM);
  web_push->set_signature_algorithm(
      cpb::remote::PUSH_SIGNATURE_ALGORITHM_ES256);
  web_push->set_endpoint("https://push.example.com/1");
  web_push->set_public_key(std::string(65, 'k'));
  web_push->set_auth_secret(std::string(16, 'a'));
  EXPECT_FALSE(PushSender::Registration(good).token.isEmpty());

  Report in_the_clear = good;
  in_the_clear.mutable_web_push()->set_endpoint("http://push.example.com/1");
  Report file = good;
  file.mutable_web_push()->set_endpoint("file:///etc/passwd");
  Report short_auth = good;
  short_auth.mutable_web_push()->set_auth_secret("short");
  Report no_key = good;
  no_key.mutable_web_push()->clear_public_key();
  // As a newer algorithm would look.
  Report no_encryption = good;
  no_encryption.mutable_web_push()->clear_encryption_algorithm();
  Report no_signature = good;
  no_signature.mutable_web_push()->clear_signature_algorithm();
  Report no_service = good;
  no_service.clear_service();
  for (const Report& bad : {in_the_clear, file, short_auth, no_key,
                            no_encryption, no_signature, no_service}) {
    SCOPED_TRACE(bad.ShortDebugString());
    EXPECT_TRUE(PushSender::Registration(bad).token.isEmpty());
  }
}

TEST(WebPushTest, EncryptsAsInRfc8291) {
  EXPECT_EQ(
      "DGv6ra1nlYgDCS1FRnbzlwAAEABBBP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIg"
      "Dll6e3vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A_yl95bQpu6cVPTpK4Mqgkf1CXztLVB"
      "St2Ks3oZwbuwXPXLWyouBWLVWGNWQexSgSxsj_Qulcy4a-fN",
      remotekeys::ToBase64Url(webpush::Encrypt(
          "When I grow up, I want to be a watermelon",
          FromBase64("BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTB"
                     "Hm4bjyPjs7Vd8pZGH6SRpkNtoIAiw4"),
          FromBase64("BTBZMqHH6r4Tts7J_aSIgg"),
          FromBase64("yfWPiYE-n46HLnH0KqZOF1fJJU3MYrct3AELtAQ-oRw"),
          FromBase64("DGv6ra1nlYgDCS1FRnbzlw"))));
}

TEST(WebPushTest, EachMessageHasItsOwnKeyAndSalt) {
  const QByteArray p256dh = webpush::PublicKey(webpush::NewPrivateKey());
  const QByteArray auth(16, 'a');
  const QByteArray first = webpush::Encrypt("hello", p256dh, auth);
  const QByteArray second = webpush::Encrypt("hello", p256dh, auth);
  EXPECT_EQ(86 + 5 + 1 + 16, first.size());
  EXPECT_NE(first.left(16), second.left(16));
  EXPECT_NE(first.mid(21, 65), second.mid(21, 65));
}

TEST(WebPushTest, InvalidKeysAreRefused) {
  const QByteArray auth(16, 'a');
  QByteArray p256dh = webpush::PublicKey(webpush::NewPrivateKey());
  EXPECT_FALSE(webpush::Encrypt("hello", p256dh, auth).isEmpty());
  // No longer a point on the curve.
  p256dh[64] = char(p256dh[64] ^ 1);
  EXPECT_TRUE(webpush::Encrypt("hello", p256dh, auth).isEmpty());
  EXPECT_TRUE(webpush::Encrypt("hello", QByteArray(), auth).isEmpty());
  EXPECT_TRUE(webpush::PublicKey(QByteArray(32, '\0')).isEmpty());
  EXPECT_TRUE(webpush::PublicKey(QByteArray(32, '\xff')).isEmpty());
  // Qt's TLS on the same thread would take an error left behind for its own.
  EXPECT_EQ(0, ERR_peek_error());
}

TEST(WebPushTest, SignsForTheEndpointsOrigin) {
  const QByteArray key = webpush::NewPrivateKey();
  const QDateTime expires = QDateTime::fromSecsSinceEpoch(1453523768);
  const QByteArray header = webpush::Authorization(
      QUrl("https://push.example.net/p/abc?d"), key, expires);
  const QList<QByteArray> parts =
      header.mid(int(strlen("vapid t="))).split(',')[0].split('.');
  ASSERT_EQ(3, parts.size());
  EXPECT_EQ(
      "ES256",
      QJsonDocument::fromJson(FromBase64(parts[0])).object()["alg"].toString());
  const QJsonObject claims =
      QJsonDocument::fromJson(FromBase64(parts[1])).object();
  EXPECT_EQ("https://push.example.net", claims["aud"].toString());
  EXPECT_EQ(1453523768, claims["exp"].toInteger());
  EXPECT_FALSE(claims["sub"].toString().isEmpty());

  QByteArray message = parts[0];
  message.append('.');
  message.append(parts[1]);
  EXPECT_TRUE(Verifies(webpush::PublicKey(key), message, FromBase64(parts[2])));
  EXPECT_FALSE(Verifies(webpush::PublicKey(webpush::NewPrivateKey()), message,
                        FromBase64(parts[2])));

  const QByteArray with_port = webpush::Authorization(
      QUrl("https://push.example.net:8443/p"), key, expires);
  EXPECT_EQ("https://push.example.net:8443",
            QJsonDocument::fromJson(FromBase64(with_port.split('.')[1]))
                .object()["aud"]
                .toString());
}

}  // namespace
