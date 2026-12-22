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

#ifndef NETWORKREMOTE_PUSH_PUSHSENDER_H_
#define NETWORKREMOTE_PUSH_PUSHSENDER_H_

#include <QByteArray>
#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <functional>

#include "networkremote/pairing/remotepairing.h"
#include "remotecontrolmessages.pb.h"

class QNetworkAccessManager;
class QNetworkReply;

// Wakes paired remotes that aren't connected, so that they connect and get
// what's waiting for them. Pushes to iPhones go through the project's relay,
// since only the project may hold the key Apple takes them with. Pushes to
// Android phones go straight to their push services, as Web Push. See "Waking
// a phone" in docs/remote-protocol.md.
//
// Pushes are best effort: one that fails is tried again only a few times, as
// the remote gets what's waiting whenever it next connects.
class PushSender : public QObject {
  Q_OBJECT

 public:
  static const char kRelayUrl[];
  // How long a push waits, so that several changes made together send one.
  static const int kDelayMsec;
  // The least time between pushes to a remote that hasn't answered the last.
  // Apple delivers only two or three an hour. That doubles with each one it
  // doesn't answer, up to kMaxRepeatDoublings times (most of a day), so one
  // that never will isn't woken for ever.
  static const int kRepeatMsec;
  static const int kMaxRepeatDoublings;
  // How long after a push fails it's tried again. That doubles each time, up
  // to kMaxRetries times.
  static const int kRetryMsec;
  static const int kMaxRetries;

  // |pairing| and |network| must outlive this. |now|, in milliseconds since
  // any fixed time, is for tests.
  PushSender(RemotePairing* pairing, QNetworkAccessManager* network,
             const QUrl& relay = QUrl(kRelayUrl), int delay_msec = kDelayMsec,
             std::function<qint64()> now = nullptr, QObject* parent = nullptr);

  // What |report| says to keep, which has no token if pushes can't be sent to
  // it.
  static RemotePairing::PushRegistration Registration(
      const cpb::remote::RequestReportPushRegistration& report);

  // Pushes to |device_id| after the delay, if it takes pushes, or later if it
  // was pushed to recently and hasn't answered.
  void Wake(const QString& device_id, cpb::remote::PushReason reason);
  // Doesn't push to |device_id| after all, such as when it has connected.
  void Cancel(const QString& device_id);
  void CancelAll();
  // |device_id| has taken everything that was waiting for it, so the next
  // Wake() needn't be held back.
  void Answered(const QString& device_id);

 public slots:
  // Sends the pushes that are due. A timer calls it when one is.
  void SendDue();

 private:
  struct Device {
    // Why to push to it at |due|, or unspecified if nothing is waiting.
    cpb::remote::PushReason waiting = cpb::remote::PUSH_REASON_UNSPECIFIED;
    qint64 due = 0;
    // Not before this, because of the last push.
    qint64 not_before = 0;
    // Pushes that got through since it last took everything.
    int unanswered = 0;
    // Failures since a push last got through.
    int failures = 0;
    // The number of the push that's tried again if it fails, or 0.
    int sending = 0;
  };

  // Has the timer fire when the next push is due.
  void Schedule();
  void Send(const QString& device_id, cpb::remote::PushReason reason);
  // Each posts |nudge|, sealed. Null if it can't.
  QNetworkReply* PostToRelay(const RemotePairing::Push& push,
                             const QByteArray& nudge);
  QNetworkReply* PostWebPush(const RemotePairing::Push& push,
                             const QByteArray& nudge);
  void Finished(QNetworkReply* reply, const QString& device_id,
                const RemotePairing::PushRegistration& to,
                cpb::remote::PushReason reason, int number);

  RemotePairing* pairing_;
  QNetworkAccessManager* network_;
  const QUrl relay_;
  const int delay_msec_;
  std::function<qint64()> now_;
  QElapsedTimer clock_;
  QTimer timer_;
  QMap<QString, Device> devices_;
  int last_number_ = 0;
};

#endif  // NETWORKREMOTE_PUSH_PUSHSENDER_H_
