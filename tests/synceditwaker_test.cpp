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

#include "networkremote/push/synceditwaker.h"

#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <memory>

#include "fake_pushrelay.h"
#include "gtest/gtest.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/push/pushsender.h"
#include "networkremote/sync/synceditqueue.h"

namespace {

const char kSettingsGroup[] = "SyncEditWakerTest";

// With a real queue and sender, so that what's tested is when a phone is
// pushed to.
class SyncEditWakerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    QCoreApplication::setOrganizationName("ClementineTests");
    QSettings().remove(kSettingsGroup);
    pairing_.reset(new RemotePairing(kSettingsGroup, "server"));
    edits_.reset(new SyncEditQueue(dir_.path()));
    sender_.reset(new PushSender(
        pairing_.get(), &relay_, QUrl("https://relay.example.com/push"),
        PushSender::kDelayMsec, [this]() { return now_; }));
    waker_.reset(new SyncEditWaker(edits_.get(), sender_.get()));

    pairing_->PairingOffer();
    remotekeys::Identity pairing_identity;
    pairing_identity.kind = remotekeys::KeyKind::Pairing;
    RemotePairing::Client client;
    ASSERT_TRUE(pairing_->Pair(pairing_identity, "iPhone",
                               cpb::remote::CLIENT_PLATFORM_IOS, QString(),
                               &client));
    phone_ = client.device_id;
    ASSERT_TRUE(pairing_->SetPushRegistration(
        phone_, {cpb::remote::PUSH_SERVICE_APNS_PRODUCTION, "token"}));
  }

  void TearDown() override { QSettings().remove(kSettingsGroup); }

  // Makes a change for the phone, and returns its id.
  QString Change() {
    cpb::remote::SyncEdit edit;
    edit.set_kind(cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE);
    edit.set_rule_id("rule_3f2c9a1e-0000-4000-8000-000000000001");
    edit.set_base_revision(2);
    const QString id = edits_->Add(phone_, edit);
    waker_->EditQueued(phone_);
    return id;
  }

  // The phone applies the change |edit_id|.
  void Answer(const QString& edit_id) {
    cpb::remote::RequestReportSyncEditsResult results;
    cpb::remote::SyncEditResult* result = results.add_results();
    result->set_edit_id(edit_id.toStdString());
    result->set_outcome(cpb::remote::SYNC_EDIT_OUTCOME_APPLIED);
    ASSERT_TRUE(edits_->TakeResults(phone_, results));
    waker_->EditsAnswered(phone_);
  }

  void Connect() { waker_->SetConnected({phone_}); }
  void Disconnect() { waker_->SetConnected({}); }

  // Lets |msec| pass, by the sender's clock.
  void Wait(qint64 msec) {
    now_ += msec;
    sender_->SendDue();
  }

  // How many pushes were sent |msec| later. Each gets through.
  int PushesAfter(qint64 msec) {
    const int before = relay_.posted.size();
    Wait(msec);
    for (int i = before; i < relay_.posted.size(); ++i) relay_.Answer(i, 200);
    return relay_.posted.size() - before;
  }

  static constexpr qint64 kDayMsec = 24 * 60 * 60 * 1000;

  qint64 now_ = 0;
  QTemporaryDir dir_;
  FakePushRelay relay_;
  std::unique_ptr<RemotePairing> pairing_;
  std::unique_ptr<SyncEditQueue> edits_;
  std::unique_ptr<PushSender> sender_;
  std::unique_ptr<SyncEditWaker> waker_;
  QString phone_;
};

TEST_F(SyncEditWakerTest, AChangeIsPushedUntilItIsAnswered) {
  waker_->ServerStarted({phone_});
  EXPECT_EQ(0, PushesAfter(kDayMsec));

  const QString edit = Change();
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
  // The phone couldn't connect.
  EXPECT_EQ(0, PushesAfter(PushSender::kRepeatMsec - 1));
  EXPECT_EQ(1, PushesAfter(1));

  Connect();
  Answer(edit);
  Disconnect();
  EXPECT_EQ(0, PushesAfter(kDayMsec));

  // It answered, so the next change doesn't wait.
  Change();
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
}

TEST_F(SyncEditWakerTest, AConnectedPhoneIsNotPushedTo) {
  waker_->ServerStarted({phone_});
  Change();
  Connect();
  Change();
  EXPECT_EQ(0, PushesAfter(kDayMsec));

  // It went out of range without answering.
  Disconnect();
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
}

TEST_F(SyncEditWakerTest, APhoneThatAnsweredSomeIsPushedToForTheRest) {
  waker_->ServerStarted({phone_});
  const QString first = Change();
  Change();
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
  Connect();
  Answer(first);
  Disconnect();
  EXPECT_EQ(0, PushesAfter(PushSender::kRepeatMsec - 1));
  EXPECT_EQ(1, PushesAfter(1));
}

TEST_F(SyncEditWakerTest, AChangeThatIsTakenBackIsNotPushed) {
  waker_->ServerStarted({phone_});
  const QString first = Change();
  const QString second = Change();
  ASSERT_TRUE(edits_->Cancel(phone_, first));
  waker_->EditCancelled(phone_);
  // The other still waits.
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));

  ASSERT_TRUE(edits_->Cancel(phone_, second));
  waker_->EditCancelled(phone_);
  EXPECT_EQ(0, PushesAfter(kDayMsec));
}

TEST_F(SyncEditWakerTest, PushesOnlyWhileTheServerRuns) {
  Change();
  EXPECT_EQ(0, PushesAfter(kDayMsec));
  // The change has waited since before the server started.
  waker_->ServerStarted({phone_});
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));

  // The phone's connection goes with the server.
  Connect();
  waker_->ServerStopped();
  Disconnect();
  Change();
  EXPECT_EQ(0, PushesAfter(kDayMsec));
  waker_->ServerStarted({phone_});
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
}

TEST_F(SyncEditWakerTest, AForgottenPhoneIsNotPushedTo) {
  waker_->ServerStarted({phone_});
  Change();
  EXPECT_EQ(1, PushesAfter(PushSender::kDelayMsec));
  edits_->Remove(phone_);
  waker_->Forgotten(phone_);
  EXPECT_EQ(0, PushesAfter(kDayMsec));
}

}  // namespace
