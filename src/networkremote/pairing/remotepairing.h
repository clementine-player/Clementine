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

#ifndef NETWORKREMOTE_PAIRING_REMOTEPAIRING_H_
#define NETWORKREMOTE_PAIRING_REMOTEPAIRING_H_

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QList>
#include <QMap>
#include <QString>
#include <functional>

#include "core/synchronized.h"
#include "networkremote/pairing/remotekeys.h"

// The remotes paired with this Clementine, each with its own device secret,
// and the pairing code and link secret that pair a new one. See "Encryption" in
// docs/remote-protocol.md.
//
// Kept in Clementine's settings, so that resetting them unpairs every phone,
// as it gives Clementine a new server id. The network remote's thread uses it
// for handshakes and the settings page shows it, so every method may be called
// from any thread.
class RemotePairing {
 public:
  // How long a pairing code and link secret are taken for.
  static const int kPairingCodeLifetimeSecs;
  // After this many failed pairing handshakes from one address within
  // kPairingFailureWindowSecs, pairing from that address is refused until the
  // oldest of them is that old.
  static const int kPairingFailuresAllowed;
  static const int kPairingFailureWindowSecs;
  // How long a removed client's record is kept, so that it can be told it
  // was removed.
  static const int kRemovedRecordLifetimeDays;

  // What the pairing page shows: the words to type, and the QR code's link
  // secret.
  struct Offer {
    QString code;
    QByteArray link_secret;
  };

  // Where a client's pushes go, as it reported.
  struct PushRegistration {
    // A cpb::remote::PushService.
    int service = 0;
    // The token APNs gave it, or its Web Push endpoint. Empty if it takes no
    // pushes.
    QByteArray token;
    // For Web Push, the subscription's keys.
    QByteArray public_key;
    QByteArray auth_secret;
    // And how messages to it are encrypted and signed: a
    // cpb::remote::PushEncryptionAlgorithm and PushSignatureAlgorithm.
    int encryption_algorithm = 0;
    int signature_algorithm = 0;

    bool operator==(const PushRegistration& other) const = default;
  };

  struct Client {
    // Names the record. Only sent in PAIRED.
    QString device_id;
    // The device secret its keys are derived from.
    QByteArray secret;
    // While it re-keys: the secret PAIRED gave it, which replaces |secret| at
    // the first handshake made with it.
    QByteArray new_secret;
    // As the client gave it, with control and direction characters removed.
    QString name;
    // A cpb::remote::ClientPlatform.
    int platform = 0;
    QDateTime paired_at;
    // When it was removed from the paired phones, or null if it wasn't.
    QDateTime removed_at;
    PushRegistration push;
    // The private key Web Push messages to it are signed with, or empty if it
    // hasn't needed one.
    QByteArray web_push_es256_key;
    // How many pushes it's been sent.
    quint64 push_count = 0;
  };

  // Kept in |settings_group| of the default QSettings. |now| is for tests.
  RemotePairing(
      const QString& settings_group, const QString& server_id,
      std::function<QDateTime()> now = &QDateTime::currentDateTimeUtc);

  // Reads the paired clients, if any were saved. Returns false if they were
  // saved by a later version, which leaves no clients paired.
  bool Load();

  // The server id the clients pair with.
  QString server_id() const;

  // The pre-shared key for |identity|, or an empty array to refuse the
  // handshake: an unknown device, or a pairing code that isn't being taken.
  // For a device identity, fills in whose it is, which may be a removed
  // client's.
  QByteArray KeyFor(remotekeys::Identity* identity);

  // Whether a pairing handshake from |peer| may be tried now.
  bool PairingAllowedFrom(const QHostAddress& peer);

  // A handshake with |identity|, as KeyFor filled it in, completed. One made
  // with a client's new secret finishes its re-key.
  void HandshakeSucceeded(const remotekeys::Identity& identity);

  // A handshake from |peer| with a pairing identity failed, as a wrong code
  // does.
  void PairingHandshakeFailed(const QHostAddress& peer);

  // Pairs a client that connected with |via|, a pairing identity, and saves
  // it, removing |replaces_device_id|'s record if there is one. Returns false,
  // pairing nothing, if the offer isn't being taken any more or the settings
  // can't be written. Pairing uses the offer up.
  bool Pair(const remotekeys::Identity& via, const QString& name, int platform,
            const QString& replaces_device_id, Client* paired);

  // Gives |device_id| a new secret, which it takes over from the old one as
  // HandshakeSucceeded describes, and saves it. Returns false if there's no
  // such client, it was removed, or the settings can't be written.
  bool Rekey(const QString& device_id, QByteArray* new_secret);

  // Removes a client from the paired phones, keeping its record for
  // kRemovedRecordLifetimeDays. Returns false if it wasn't paired.
  bool Forget(const QString& device_id);

  // Keeps where |device_id|'s pushes go, or that it takes none if
  // |registration| has no token. Returns false if it's too long, there's no
  // such client, it was removed, or the settings can't be written.
  bool SetPushRegistration(const QString& device_id,
                           const PushRegistration& registration);

  // Has |device_id|'s next push count higher than |last_count|, the last it
  // took. It ignores lower ones, and ours is lower if the settings were
  // restored from an older copy.
  void RaisePushCount(const QString& device_id, quint64 last_count);

  // Stops pushes to |device_id|, unless it has given another token than
  // |token| since.
  void ForgetPushToken(const QString& device_id, const QByteArray& token);

  // What it takes to push to a client once.
  struct Push {
    PushRegistration to;
    // What to sign a Web Push message with.
    QByteArray web_push_es256_key;
    // What to seal the nudge with, and its count.
    QByteArray key;
    quint64 count = 0;
  };
  // Counts a push to |device_id| and fills in |push| for it. Returns false if
  // there's no such client, it was removed or takes no pushes, or the
  // settings can't be written.
  bool NextPush(const QString& device_id, Push* push);

  // The private key Web Push messages to |device_id| are signed with, which is
  // made and saved the first time. Its subscription only takes messages signed
  // with it. Each client has its own, so that push services can't tell by it
  // which are paired with the same Clementine. Empty if there's no such
  // client, or it can't be made or saved.
  QByteArray WebPushEs256Key(const QString& device_id);

  // The paired clients, newest first, without removed ones.
  QList<Client> Clients() const;

  // The offer to show: the current one while it's being taken, otherwise a
  // new one.
  Offer PairingOffer();
  // Replaces the offer with a new one, to show.
  Offer NewPairingOffer();

 private:
  // Everything that changes, which any thread may read or change.
  struct State {
    QMap<QString, Client> clients;
    Offer offer;
    QDateTime offer_made;
    // Recent failed pairing handshakes, by address.
    QHash<QHostAddress, QList<QDateTime>> pairing_failures;
  };

  bool OfferAccepted(const State& state) const;
  Offer MakeOffer(State* state) const;
  // Forgets failures that no longer count, and returns whether |peer| may try
  // pairing now.
  bool PairingAllowed(const QHostAddress& peer, State* state) const;
  // Drops removed records older than kRemovedRecordLifetimeDays.
  void DropExpired(State* state) const;
  bool Save(State* state) const;

  const QString settings_group_;
  const std::function<QDateTime()> now_;
  const QString server_id_;

  Synchronized<State> state_;
};

#endif  // NETWORKREMOTE_PAIRING_REMOTEPAIRING_H_
