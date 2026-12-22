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

#include <QFile>
#include <QSettings>
#include <algorithm>

#include "core/logging.h"

using remotekeys::Identity;
using remotekeys::KeyKind;

const int RemotePairing::kPairingCodeLifetimeSecs = 10 * 60;
const int RemotePairing::kPairingFailuresAllowed = 5;
const int RemotePairing::kPairingFailureWindowSecs = 60;
const int RemotePairing::kRemovedRecordLifetimeDays = 365;

namespace {

const int kSettingsVersion = 1;
// Longer names are cut.
const int kMaxNameLength = 100;
// Apple's are 32 bytes today, and it says not to count on that.
const int kMaxPushTokenSize = 256;

// |name| as a client sent it, without control characters or ones that change
// the direction of the text around it.
QString CleanName(const QString& name) {
  QString clean;
  for (const QChar c : name) {
    if (c.category() == QChar::Other_Control ||
        c.category() == QChar::Other_Format) {
      continue;
    }
    clean += c;
  }
  return clean.trimmed().left(kMaxNameLength);
}

QByteArray SecretFrom(const QVariant& value) {
  const QByteArray secret = QByteArray::fromBase64(value.toString().toLatin1());
  return secret.size() == remotekeys::kKeySize ? secret : QByteArray();
}

QString SecretTo(const QByteArray& secret) {
  return QString::fromLatin1(secret.toBase64());
}

// The keys let anyone holding them in as that phone, so only this user may
// read the settings file that has them. Qt keeps a file's permissions when it
// rewrites it. On Windows the registry and on macOS the preferences are the
// user's own already.
void RestrictToUser(const QSettings& s) {
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  if (QFile::exists(s.fileName())) {
    QFile::setPermissions(s.fileName(),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  }
#else
  Q_UNUSED(s);
#endif
}

}  // namespace

RemotePairing::RemotePairing(const QString& settings_group,
                             const QString& server_id,
                             std::function<QDateTime()> now)
    : settings_group_(settings_group), now_(now), server_id_(server_id) {}

bool RemotePairing::Load() {
  QSettings s;
  s.beginGroup(settings_group_);
  if (!s.contains("version")) return true;
  if (s.value("version").toInt() != kSettingsVersion) {
    qLog(Error) << "Couldn't read the paired remotes from" << s.fileName()
                << "group" << settings_group_;
    return false;
  }

  auto state = state_.Lock();
  state->clients.clear();
  const int count = s.beginReadArray("clients");
  for (int i = 0; i < count; ++i) {
    s.setArrayIndex(i);
    Client client;
    client.device_id = s.value("device_id").toString();
    client.secret = SecretFrom(s.value("secret"));
    client.new_secret = SecretFrom(s.value("new_secret"));
    client.name = s.value("name").toString();
    client.platform = s.value("platform").toInt();
    client.paired_at =
        QDateTime::fromString(s.value("paired_at").toString(), Qt::ISODate);
    client.removed_at =
        QDateTime::fromString(s.value("removed_at").toString(), Qt::ISODate);
    client.push_service = s.value("push_service").toInt();
    client.push_token =
        QByteArray::fromBase64(s.value("push_token").toString().toLatin1());
    client.push_count = s.value("push_count").toULongLong();
    if (client.device_id.isEmpty() || client.secret.isEmpty()) continue;
    state->clients[client.device_id] = client;
  }
  s.endArray();
  DropExpired(state.get());
  return true;
}

QString RemotePairing::server_id() const { return server_id_; }

QByteArray RemotePairing::KeyFor(Identity* identity) {
  auto state = state_.Lock();
  switch (identity->kind) {
    case KeyKind::Device:
      // Every client is tried, so how long this takes doesn't say which.
      // Removed ones are too, so that they can be told.
      for (const Client& client : state->clients) {
        const bool current =
            remotekeys::IdentityMatches(*identity, client.secret);
        const bool upcoming =
            !client.new_secret.isEmpty() &&
            remotekeys::IdentityMatches(*identity, client.new_secret);
        if (current || upcoming) {
          identity->id = client.device_id;
          identity->new_secret = upcoming;
          identity->removed = client.removed_at.isValid();
        }
      }
      if (identity->id.isEmpty()) return QByteArray();
      {
        const Client& client = state->clients[identity->id];
        return remotekeys::DevicePsk(identity->new_secret ? client.new_secret
                                                          : client.secret);
      }
    case KeyKind::Pairing:
      return OfferAccepted(*state) ? remotekeys::PairingKey(state->offer.code)
                                   : QByteArray();
    case KeyKind::Link:
      return OfferAccepted(*state)
                 ? remotekeys::LinkKey(state->offer.link_secret)
                 : QByteArray();
    case KeyKind::Unknown:
      break;
  }
  return QByteArray();
}

void RemotePairing::HandshakeSucceeded(const Identity& identity) {
  if (identity.kind != KeyKind::Device || !identity.new_secret) return;
  auto state = state_.Lock();
  auto it = state->clients.find(identity.id);
  if (it == state->clients.end() || it->new_secret.isEmpty() ||
      it->removed_at.isValid()) {
    return;
  }
  const Client before = *it;
  it->secret = it->new_secret;
  it->new_secret.clear();
  if (!Save(state.get())) *it = before;
}

bool RemotePairing::PairingAllowedFrom(const QHostAddress& peer) {
  return PairingAllowed(peer, state_.Lock().get());
}

void RemotePairing::PairingHandshakeFailed(const QHostAddress& peer) {
  auto state = state_.Lock();
  // A handshake refused because of earlier failures wasn't a guess, so it
  // doesn't make the wait longer.
  if (!PairingAllowed(peer, state.get())) return;
  state->pairing_failures[peer] << now_();
}

bool RemotePairing::Pair(const Identity& via, const QString& name, int platform,
                         const QString& replaces_device_id, Client* paired) {
  auto state = state_.Lock();
  if (!remotekeys::IsPairing(via.kind) || !OfferAccepted(*state)) {
    return false;
  }

  const QMap<QString, Client> before = state->clients;
  state->clients.remove(replaces_device_id);
  Client client;
  client.device_id = remotekeys::NewDeviceId();
  client.secret = remotekeys::NewDeviceSecret();
  client.name = CleanName(name);
  client.platform = platform;
  client.paired_at = now_();
  state->clients[client.device_id] = client;

  if (!Save(state.get())) {
    state->clients = before;
    return false;
  }
  // An offer pairs one client: the next one to show is new.
  state->offer = Offer();
  *paired = client;
  return true;
}

bool RemotePairing::Rekey(const QString& device_id, QByteArray* new_secret) {
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->removed_at.isValid()) return false;
  const Client before = *it;
  it->new_secret = remotekeys::NewDeviceSecret();
  if (!Save(state.get())) {
    *it = before;
    return false;
  }
  *new_secret = it->new_secret;
  return true;
}

bool RemotePairing::Forget(const QString& device_id) {
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->removed_at.isValid()) return false;
  const Client before = *it;
  it->removed_at = now_();
  it->new_secret.clear();
  it->push_token.clear();
  if (!Save(state.get())) {
    state->clients[device_id] = before;
    return false;
  }
  return true;
}

bool RemotePairing::SetPushRegistration(const QString& device_id, int service,
                                        const QByteArray& token) {
  if (token.size() > kMaxPushTokenSize) return false;
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->removed_at.isValid()) return false;
  // Clients report it each time they connect, mostly unchanged.
  if (it->push_service == service && it->push_token == token) return true;
  const Client before = *it;
  it->push_service = service;
  it->push_token = token;
  if (!Save(state.get())) {
    state->clients[device_id] = before;
    return false;
  }
  return true;
}

void RemotePairing::RaisePushCount(const QString& device_id,
                                   quint64 last_count) {
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->push_count >= last_count) return;
  // If that can't be saved, the client only reports it again.
  it->push_count = last_count;
  Save(state.get());
}

void RemotePairing::ForgetPushToken(const QString& device_id,
                                    const QByteArray& token) {
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->push_token != token) return;
  // If that can't be saved, the token is only found to be gone again.
  it->push_token.clear();
  Save(state.get());
}

bool RemotePairing::NextPush(const QString& device_id, Push* push) {
  auto state = state_.Lock();
  auto it = state->clients.find(device_id);
  if (it == state->clients.end() || it->removed_at.isValid() ||
      it->push_token.isEmpty()) {
    return false;
  }
  // Saved before it's used, so that no count is used twice.
  ++it->push_count;
  const Client client = *it;
  if (!Save(state.get())) {
    --state->clients[device_id].push_count;
    return false;
  }
  push->service = client.push_service;
  push->token = client.push_token;
  // While it re-keys, the client still has the old secret, and may not have
  // got the new one.
  push->key = remotekeys::PushKey(client.secret);
  push->count = client.push_count;
  return true;
}

QList<RemotePairing::Client> RemotePairing::Clients() const {
  QList<Client> ret;
  {
    auto state = state_.Lock();
    for (const Client& client : state->clients) {
      if (!client.removed_at.isValid()) ret << client;
    }
  }
  std::stable_sort(ret.begin(), ret.end(),
                   [](const Client& a, const Client& b) {
                     return a.paired_at > b.paired_at;
                   });
  return ret;
}

RemotePairing::Offer RemotePairing::PairingOffer() {
  auto state = state_.Lock();
  if (OfferAccepted(*state)) return state->offer;
  return MakeOffer(state.get());
}

RemotePairing::Offer RemotePairing::NewPairingOffer() {
  return MakeOffer(state_.Lock().get());
}

bool RemotePairing::OfferAccepted(const State& state) const {
  return !state.offer.code.isEmpty() &&
         state.offer_made.secsTo(now_()) < kPairingCodeLifetimeSecs;
}

RemotePairing::Offer RemotePairing::MakeOffer(State* state) const {
  state->offer.code = remotekeys::NewPairingCode();
  state->offer.link_secret = remotekeys::NewLinkSecret();
  state->offer_made = now_();
  return state->offer;
}

bool RemotePairing::PairingAllowed(const QHostAddress& peer,
                                   State* state) const {
  const QDateTime now = now_();
  // Forget failures that no longer count, so the table stays small.
  for (auto it = state->pairing_failures.begin();
       it != state->pairing_failures.end();) {
    QList<QDateTime>* failures = &it.value();
    while (!failures->isEmpty() &&
           failures->first().secsTo(now) >= kPairingFailureWindowSecs) {
      failures->removeFirst();
    }
    if (failures->isEmpty()) {
      it = state->pairing_failures.erase(it);
    } else {
      ++it;
    }
  }
  return state->pairing_failures.value(peer).size() < kPairingFailuresAllowed;
}

void RemotePairing::DropExpired(State* state) const {
  const QDateTime now = now_();
  for (auto it = state->clients.begin(); it != state->clients.end();) {
    if (it->removed_at.isValid() &&
        it->removed_at.daysTo(now) >= kRemovedRecordLifetimeDays) {
      it = state->clients.erase(it);
    } else {
      ++it;
    }
  }
}

bool RemotePairing::Save(State* state) const {
  DropExpired(state);
  QSettings s;
  // Before the keys are written, in case the file is already there.
  RestrictToUser(s);
  s.beginGroup(settings_group_);
  s.remove("");
  s.setValue("version", kSettingsVersion);
  s.beginWriteArray("clients", state->clients.size());
  int i = 0;
  for (const Client& client : state->clients) {
    s.setArrayIndex(i++);
    s.setValue("device_id", client.device_id);
    s.setValue("secret", SecretTo(client.secret));
    if (!client.new_secret.isEmpty()) {
      s.setValue("new_secret", SecretTo(client.new_secret));
    }
    s.setValue("name", client.name);
    s.setValue("platform", client.platform);
    s.setValue("paired_at", client.paired_at.toString(Qt::ISODate));
    if (client.removed_at.isValid()) {
      s.setValue("removed_at", client.removed_at.toString(Qt::ISODate));
    }
    if (!client.push_token.isEmpty()) {
      s.setValue("push_service", client.push_service);
      s.setValue("push_token",
                 QString::fromLatin1(client.push_token.toBase64()));
    }
    if (client.push_count > 0) s.setValue("push_count", client.push_count);
  }
  s.endArray();
  s.endGroup();
  s.sync();
  if (s.status() != QSettings::NoError) {
    qLog(Error) << "Couldn't save the paired remotes to" << s.fileName();
    return false;
  }
  RestrictToUser(s);
  return true;
}
