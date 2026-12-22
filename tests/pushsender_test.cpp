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

#include <QCoreApplication>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QSettings>
#include <QTest>
#include <memory>

#include "gtest/gtest.h"
#include "mock_networkaccessmanager.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/push/pushnudge.h"

namespace {

const char kSettingsGroup[] = "PushSenderTest";
const char kRelay[] = "https://relay.example.com/push";

// Keeps what's posted, and answers when told to.
class FakeRelay : public QNetworkAccessManager {
 public:
  struct Posted {
    QUrl url;
    QJsonObject body;
    MockNetworkReply* reply;
  };

  // Answers the request at |index| with |status|.
  void Answer(int index, int status) {
    posted[index].reply->setAttribute(QNetworkRequest::HttpStatusCodeAttribute,
                                      status);
    posted[index].reply->Done();
  }

  QList<Posted> posted;

 protected:
  QNetworkReply* createRequest(Operation op, const QNetworkRequest& request,
                               QIODevice* data) override {
    EXPECT_EQ(PostOperation, op);
    MockNetworkReply* reply = new MockNetworkReply(QByteArray());
    // As a real one does, so that those nobody answers are deleted too.
    reply->setParent(this);
    posted << Posted{request.url(),
                     QJsonDocument::fromJson(data->readAll()).object(), reply};
    return reply;
  }
};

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
    EXPECT_TRUE(pairing_->SetPushRegistration(
        client.device_id, cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, token));
    return client;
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
  FakeRelay relay_;
  std::unique_ptr<RemotePairing> pairing_;
  std::unique_ptr<PushSender> sender_;
};

TEST_F(PushSenderTest, PostsASealedNudgeToTheRelay) {
  const RemotePairing::Client client = Pair(QByteArray(32, '\xab'));
  Wake(client);
  Wait();

  ASSERT_EQ(1, relay_.posted.size());
  EXPECT_EQ(QUrl(kRelay), relay_.posted[0].url);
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
      client.device_id, cpb::remote::PUSH_SERVICE_APNS_SANDBOX, "token");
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

TEST_F(PushSenderTest, APushThatFailsIsTriedAgainAFewTimes) {
  const RemotePairing::Client client = Pair("token");
  Wake(client);
  Wait();
  qint64 wait = PushSender::kRetryMsec;
  for (int retry = 1; retry <= PushSender::kMaxRetries; ++retry) {
    SCOPED_TRACE(retry);
    ASSERT_EQ(retry, relay_.posted.size());
    // Without an answer, the status is 0.
    relay_.Answer(retry - 1, retry == 1 ? 0 : retry == 2 ? 429 : 502);
    // A change made meanwhile goes with it.
    Wake(client);
    Wait(wait - 1);
    EXPECT_EQ(retry, relay_.posted.size());
    Wait(1);
    wait *= 2;
  }
  ASSERT_EQ(PushSender::kMaxRetries + 1, relay_.posted.size());
  relay_.Answer(PushSender::kMaxRetries, 502);
  Wait(wait * 10);
  EXPECT_EQ(PushSender::kMaxRetries + 1, relay_.posted.size());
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
  pairing_->SetPushRegistration(client.device_id, 0, QByteArray());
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
  pairing_->SetPushRegistration(
      client.device_id, cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, "new");
  relay_.Answer(0, 410);
  sender_->Answered(client.device_id);
  Wake(client);
  Wait();
  ASSERT_EQ(2, relay_.posted.size());
  EXPECT_EQ(QString("6e6577"), relay_.posted[1].body["token"].toString());
}

}  // namespace
