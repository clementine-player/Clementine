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

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <algorithm>
#include <utility>

#include "core/logging.h"
#include "core/network.h"
#include "networkremote/pairing/remotekeys.h"
#include "networkremote/pairing/remotepairing.h"
#include "networkremote/push/pushnudge.h"

const char PushSender::kRelayUrl[] = "https://data.clementine-player.org/push";
const int PushSender::kDelayMsec = 10 * 1000;
const int PushSender::kRepeatMsec = 20 * 60 * 1000;
const int PushSender::kMaxRepeatDoublings = 6;
const int PushSender::kRetryMsec = 5 * 60 * 1000;
const int PushSender::kMaxRetries = 4;

namespace {

// The relay's answer when a token doesn't reach the app any more, such as
// after it was removed from the phone.
const int kStatusGone = 410;
const int kStatusTooManyRequests = 429;

// The answers are short, and their text isn't used. More than this is cut off.
const int kMaxAnswerSize = 16 * 1024;

// Whether a push answered with |status| might get through later. It's 0 if
// there was no answer.
bool MayWorkLater(int status) {
  return status == 0 || status == kStatusTooManyRequests || status >= 500;
}

}  // namespace

PushSender::PushSender(RemotePairing* pairing, QNetworkAccessManager* network,
                       const QUrl& relay, int delay_msec,
                       std::function<qint64()> now, QObject* parent)
    : QObject(parent),
      pairing_(pairing),
      network_(network),
      relay_(relay),
      delay_msec_(delay_msec),
      now_(std::move(now)),
      timer_(this) {
  if (!now_) {
    clock_.start();
    now_ = [this]() { return clock_.elapsed(); };
  }
  timer_.setSingleShot(true);
  connect(&timer_, &QTimer::timeout, this, &PushSender::SendDue);
}

void PushSender::Wake(const QString& device_id,
                      cpb::remote::PushReason reason) {
  Device* device = &devices_[device_id];
  // Not put off again by each change, so a long run of them can't hold the
  // push up.
  if (device->waiting == cpb::remote::PUSH_REASON_UNSPECIFIED) {
    device->due = std::max(now_() + delay_msec_, device->not_before);
  }
  device->waiting = reason;
  Schedule();
}

void PushSender::Cancel(const QString& device_id) {
  auto it = devices_.find(device_id);
  if (it == devices_.end()) return;
  it->waiting = cpb::remote::PUSH_REASON_UNSPECIFIED;
  it->sending = 0;
  it->failures = 0;
}

void PushSender::CancelAll() {
  const QStringList device_ids = devices_.keys();
  for (const QString& device_id : device_ids) Cancel(device_id);
}

void PushSender::Answered(const QString& device_id) {
  devices_.remove(device_id);
}

void PushSender::Schedule() {
  qint64 next = -1;
  for (const Device& device : std::as_const(devices_)) {
    if (device.waiting == cpb::remote::PUSH_REASON_UNSPECIFIED) continue;
    if (next < 0 || device.due < next) next = device.due;
  }
  if (next < 0) {
    timer_.stop();
  } else {
    timer_.start(int(std::max<qint64>(0, next - now_())));
  }
}

void PushSender::SendDue() {
  const qint64 now = now_();
  QMap<QString, cpb::remote::PushReason> due;
  for (auto it = devices_.begin(); it != devices_.end(); ++it) {
    if (it->waiting == cpb::remote::PUSH_REASON_UNSPECIFIED || it->due > now) {
      continue;
    }
    due[it.key()] = it->waiting;
    it->waiting = cpb::remote::PUSH_REASON_UNSPECIFIED;
  }
  for (auto it = due.begin(); it != due.end(); ++it) {
    Send(it.key(), it.value());
  }
  Schedule();
}

void PushSender::Send(const QString& device_id,
                      cpb::remote::PushReason reason) {
  RemotePairing::Push push;
  if (!pairing_->NextPush(device_id, &push)) return;

  QJsonObject body;
  switch (push.service) {
    case cpb::remote::PUSH_SERVICE_APNS_PRODUCTION:
      body["sandbox"] = false;
      break;
    case cpb::remote::PUSH_SERVICE_APNS_SANDBOX:
      body["sandbox"] = true;
      break;
    default:
      // One a later version of the remote has.
      return;
  }
  cpb::remote::PushNudge nudge;
  nudge.set_count(push.count);
  nudge.set_reason(reason);
  body["token"] = QString::fromLatin1(push.token.toHex());
  body["nudge"] = QString::fromLatin1(
      remotekeys::ToBase64Url(pushnudge::Seal(push.key, nudge)));

  QNetworkRequest request(relay_);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  QNetworkReply* reply = network_->post(
      request, QJsonDocument(body).toJson(QJsonDocument::Compact));
  Device* device = &devices_[device_id];
  device->not_before = now_() + (qint64(kRepeatMsec) << std::min(
                                     device->unanswered, kMaxRepeatDoublings));
  device->sending = ++last_number_;
  LimitReplySize(reply, kMaxAnswerSize);
  connect(reply, &QNetworkReply::finished, this,
          [this, reply, device_id, token = push.token, reason,
           number = device->sending]() {
            Finished(reply, device_id, token, reason, number);
          });
}

void PushSender::Finished(QNetworkReply* reply, const QString& device_id,
                          const QByteArray& token,
                          cpb::remote::PushReason reason, int number) {
  reply->deleteLater();
  const int status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  auto it = devices_.find(device_id);
  // Not if it was cancelled since, such as when the remote connected.
  const bool current = it != devices_.end() && it->sending == number;
  if (current) it->sending = 0;

  if (status == 200) {
    if (current) {
      it->failures = 0;
      ++it->unanswered;
    }
    return;
  }
  if (status == kStatusGone) {
    qLog(Info) << "Push token gone for" << device_id;
    pairing_->ForgetPushToken(device_id, token);
    return;
  }
  // Not errorString(), which has the URL in it.
  qLog(Warning) << "Couldn't push to" << device_id << status << reply->error();
  if (!current || !MayWorkLater(status)) return;
  if (it->failures >= kMaxRetries) {
    it->failures = 0;
    return;
  }
  // A change made since waits for this too, so there's still only one push.
  it->not_before = now_() + (qint64(kRetryMsec) << it->failures);
  ++it->failures;
  if (it->waiting == cpb::remote::PUSH_REASON_UNSPECIFIED) {
    it->waiting = reason;
  }
  it->due = it->not_before;
  Schedule();
}
