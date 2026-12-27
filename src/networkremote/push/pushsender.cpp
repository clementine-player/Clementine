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

#include <QDateTime>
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
#include "networkremote/push/pushnudge.h"
#include "networkremote/push/webpush.h"

const char PushSender::kRelayUrl[] = "https://data.clementine-player.org/push";
const int PushSender::kDelayMsec = 10 * 1000;
const int PushSender::kRepeatMsec = 20 * 60 * 1000;
const int PushSender::kMaxRepeatDoublings = 6;
const int PushSender::kRetryMsec = 5 * 60 * 1000;
const int PushSender::kMaxRetryDoublings = 6;

namespace {

// The answers when a token or endpoint doesn't reach the app any more, such as
// after it was removed from the phone. Only Web Push services give the first.
const int kStatusNotFound = 404;
const int kStatusGone = 410;
const int kStatusTooManyRequests = 429;

// The answers are short, and their text isn't used. More than this is cut off.
const int kMaxAnswerSize = 16 * 1024;

// Whether a push answered with |status| might get through later. It's 0 if
// there was no answer.
bool MayWorkLater(int status) {
  return status == 0 || status == kStatusTooManyRequests || status >= 500;
}

// How long a push service keeps a push for a phone it can't reach.
const int kTtlSecs = 24 * 60 * 60;
// How long a push's signature is good for. A push service takes 24 hours at
// most, and this leaves room for a clock that's wrong.
const int kSignatureLifetimeSecs = 12 * 60 * 60;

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

RemotePairing::PushRegistration PushSender::Registration(
    const cpb::remote::RequestReportPushRegistration& report) {
  RemotePairing::PushRegistration ret;
  switch (report.service()) {
    case cpb::remote::PUSH_SERVICE_APNS_PRODUCTION:
    case cpb::remote::PUSH_SERVICE_APNS_SANDBOX:
      ret.token = QByteArray::fromStdString(report.token());
      break;
    case cpb::remote::PUSH_SERVICE_WEB_PUSH: {
      const cpb::remote::WebPushSubscription& web_push = report.web_push();
      const QByteArray endpoint =
          QByteArray::fromStdString(web_push.endpoint());
      if (web_push.encryption_algorithm() !=
              cpb::remote::PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM ||
          web_push.signature_algorithm() !=
              cpb::remote::PUSH_SIGNATURE_ALGORITHM_ES256 ||
          !webpush::IsEndpoint(QUrl::fromEncoded(endpoint)) ||
          web_push.public_key().size() != size_t(webpush::kPublicKeySize) ||
          web_push.auth_secret().size() != size_t(webpush::kAuthSize)) {
        return ret;
      }
      ret.token = endpoint;
      ret.public_key = QByteArray::fromStdString(web_push.public_key());
      ret.auth_secret = QByteArray::fromStdString(web_push.auth_secret());
      ret.encryption_algorithm = web_push.encryption_algorithm();
      ret.signature_algorithm = web_push.signature_algorithm();
      break;
    }
    default:
      return ret;
  }
  ret.service = report.service();
  return ret;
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

  cpb::remote::PushNudge nudge;
  nudge.set_count(push.count);
  nudge.set_reason(reason);
  const QByteArray sealed = pushnudge::Seal(push.key, nudge);
  QNetworkReply* reply = push.to.service == cpb::remote::PUSH_SERVICE_WEB_PUSH
                             ? PostWebPush(push, sealed)
                             : PostToRelay(push, sealed);
  if (!reply) {
    qLog(Warning) << "Couldn't make a push to" << device_id;
    return;
  }
  Device* device = &devices_[device_id];
  device->not_before = now_() + (qint64(kRepeatMsec) << std::min(
                                     device->unanswered, kMaxRepeatDoublings));
  device->sending = ++last_number_;
  LimitReplySize(reply, kMaxAnswerSize);
  connect(reply, &QNetworkReply::finished, this,
          [this, reply, device_id, to = push.to, reason,
           number = device->sending]() {
            Finished(reply, device_id, to, reason, number);
          });
}

QNetworkReply* PushSender::PostToRelay(const RemotePairing::Push& push,
                                       const QByteArray& nudge) {
  const RemotePairing::PushRegistration& to = push.to;
  QJsonObject body;
  body["sandbox"] = to.service == cpb::remote::PUSH_SERVICE_APNS_SANDBOX;
  body["token"] = QString::fromLatin1(to.token.toHex());
  body["nudge"] = QString::fromLatin1(remotekeys::ToBase64Url(nudge));
  QNetworkRequest request(relay_);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  return network_->post(request,
                        QJsonDocument(body).toJson(QJsonDocument::Compact));
}

QNetworkReply* PushSender::PostWebPush(const RemotePairing::Push& push,
                                       const QByteArray& nudge) {
  const RemotePairing::PushRegistration& to = push.to;
  // Such as ones a later version kept.
  if (to.encryption_algorithm !=
          cpb::remote::PUSH_ENCRYPTION_ALGORITHM_P256_AES128GCM ||
      to.signature_algorithm != cpb::remote::PUSH_SIGNATURE_ALGORITHM_ES256) {
    return nullptr;
  }
  const QUrl endpoint = QUrl::fromEncoded(to.token);
  const QByteArray body =
      webpush::Encrypt(nudge, to.public_key, to.auth_secret);
  const QByteArray authorization = webpush::Authorization(
      endpoint, push.web_push_es256_key,
      QDateTime::currentDateTimeUtc().addSecs(kSignatureLifetimeSecs));
  if (body.isEmpty() || authorization.isEmpty()) return nullptr;

  QNetworkRequest request(endpoint);
  request.setHeader(QNetworkRequest::ContentTypeHeader,
                    "application/octet-stream");
  request.setRawHeader("Content-Encoding", "aes128gcm");
  request.setRawHeader("Authorization", authorization);
  request.setRawHeader("TTL", QByteArray::number(kTtlSecs));
  // Wakes a phone that's dozing.
  request.setRawHeader("Urgency", "high");
  // Replaces one the phone hasn't got yet, as the latest is enough.
  request.setRawHeader("Topic", "nudge");
  // The signature is only for this endpoint.
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::ManualRedirectPolicy);
  return network_->post(request, body);
}

void PushSender::Repeat(Device* device, cpb::remote::PushReason reason,
                        qint64 due) {
  // A change made since goes with it, so there's still only one push.
  device->not_before = due;
  device->due = due;
  if (device->waiting == cpb::remote::PUSH_REASON_UNSPECIFIED) {
    device->waiting = reason;
  }
  Schedule();
}

void PushSender::Finished(QNetworkReply* reply, const QString& device_id,
                          const RemotePairing::PushRegistration& to,
                          cpb::remote::PushReason reason, int number) {
  reply->deleteLater();
  const int status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  auto it = devices_.find(device_id);
  // Not if it was cancelled since, such as when the remote connected.
  const bool current = it != devices_.end() && it->sending == number;
  if (current) it->sending = 0;

  if (status >= 200 && status < 300) {
    if (current) {
      it->failures = 0;
      ++it->unanswered;
      Repeat(&*it, reason, it->not_before);
    }
    return;
  }
  if (status == kStatusGone ||
      (status == kStatusNotFound &&
       to.service == cpb::remote::PUSH_SERVICE_WEB_PUSH)) {
    qLog(Info) << "Push token gone for" << device_id;
    pairing_->ForgetPushToken(device_id, to.token);
    return;
  }
  // Not errorString(), which has the URL in it.
  qLog(Warning) << "Couldn't push to" << device_id << status << reply->error();
  if (!current || !MayWorkLater(status)) return;
  const int doublings = std::min(it->failures, kMaxRetryDoublings);
  ++it->failures;
  Repeat(&*it, reason, now_() + (qint64(kRetryMsec) << doublings));
}
