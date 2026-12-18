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
#include <QMutexLocker>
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

  QMutexLocker l(&mutex_);
  clients_.clear();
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
    if (client.device_id.isEmpty() || client.secret.isEmpty()) continue;
    clients_[client.device_id] = client;
  }
  s.endArray();
  DropExpiredLocked();
  return true;
}

QString RemotePairing::server_id() const { return server_id_; }

QByteArray RemotePairing::KeyFor(Identity* identity) {
  QMutexLocker l(&mutex_);
  switch (identity->kind) {
    case KeyKind::Device:
      // Every client is tried, so how long this takes doesn't say which.
      // Removed ones are too, so that they can be told.
      for (const Client& client : clients_) {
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
        const Client& client = clients_[identity->id];
        return remotekeys::DevicePsk(identity->new_secret ? client.new_secret
                                                          : client.secret);
      }
    case KeyKind::Pairing:
      return OfferAcceptedLocked() ? remotekeys::PairingKey(offer_.code)
                                   : QByteArray();
    case KeyKind::Link:
      return OfferAcceptedLocked() ? remotekeys::LinkKey(offer_.link_secret)
                                   : QByteArray();
    case KeyKind::Unknown:
      break;
  }
  return QByteArray();
}

void RemotePairing::HandshakeSucceeded(const Identity& identity) {
  if (identity.kind != KeyKind::Device || !identity.new_secret) return;
  QMutexLocker l(&mutex_);
  auto it = clients_.find(identity.id);
  if (it == clients_.end() || it->new_secret.isEmpty() ||
      it->removed_at.isValid()) {
    return;
  }
  const Client before = *it;
  it->secret = it->new_secret;
  it->new_secret.clear();
  if (!SaveLocked()) *it = before;
}

bool RemotePairing::PairingAllowedFrom(const QHostAddress& peer) {
  QMutexLocker l(&mutex_);
  const QDateTime now = now_();
  // Forget failures that no longer count, so the table stays small.
  for (auto it = pairing_failures_.begin(); it != pairing_failures_.end();) {
    QList<QDateTime>* failures = &it.value();
    while (!failures->isEmpty() &&
           failures->first().secsTo(now) >= kPairingFailureWindowSecs) {
      failures->removeFirst();
    }
    if (failures->isEmpty()) {
      it = pairing_failures_.erase(it);
    } else {
      ++it;
    }
  }
  return pairing_failures_.value(peer).size() < kPairingFailuresAllowed;
}

void RemotePairing::PairingHandshakeFailed(const QHostAddress& peer) {
  // A handshake refused because of earlier failures wasn't a guess, so it
  // doesn't make the wait longer.
  if (!PairingAllowedFrom(peer)) return;
  QMutexLocker l(&mutex_);
  pairing_failures_[peer] << now_();
}

bool RemotePairing::Pair(const Identity& via, const QString& name, int platform,
                         const QString& replaces_device_id, Client* paired) {
  QMutexLocker l(&mutex_);
  if (!remotekeys::IsPairing(via.kind) || !OfferAcceptedLocked()) {
    return false;
  }

  const QMap<QString, Client> before = clients_;
  clients_.remove(replaces_device_id);
  Client client;
  client.device_id = remotekeys::NewDeviceId();
  client.secret = remotekeys::NewDeviceSecret();
  client.name = CleanName(name);
  client.platform = platform;
  client.paired_at = now_();
  clients_[client.device_id] = client;

  if (!SaveLocked()) {
    clients_ = before;
    return false;
  }
  // An offer pairs one client: the next one to show is new.
  offer_ = Offer();
  *paired = client;
  return true;
}

bool RemotePairing::Rekey(const QString& device_id, QByteArray* new_secret) {
  QMutexLocker l(&mutex_);
  auto it = clients_.find(device_id);
  if (it == clients_.end() || it->removed_at.isValid()) return false;
  const Client before = *it;
  it->new_secret = remotekeys::NewDeviceSecret();
  if (!SaveLocked()) {
    *it = before;
    return false;
  }
  *new_secret = it->new_secret;
  return true;
}

bool RemotePairing::Forget(const QString& device_id) {
  QMutexLocker l(&mutex_);
  auto it = clients_.find(device_id);
  if (it == clients_.end() || it->removed_at.isValid()) return false;
  const Client before = *it;
  it->removed_at = now_();
  it->new_secret.clear();
  if (!SaveLocked()) {
    clients_[device_id] = before;
    return false;
  }
  return true;
}

QList<RemotePairing::Client> RemotePairing::Clients() const {
  QMutexLocker l(&mutex_);
  QList<Client> ret;
  for (const Client& client : clients_) {
    if (!client.removed_at.isValid()) ret << client;
  }
  std::stable_sort(ret.begin(), ret.end(),
                   [](const Client& a, const Client& b) {
                     return a.paired_at > b.paired_at;
                   });
  return ret;
}

RemotePairing::Offer RemotePairing::PairingOffer() {
  QMutexLocker l(&mutex_);
  if (OfferAcceptedLocked()) return offer_;
  return NewPairingOfferLocked();
}

RemotePairing::Offer RemotePairing::NewPairingOffer() {
  QMutexLocker l(&mutex_);
  return NewPairingOfferLocked();
}

bool RemotePairing::OfferAcceptedLocked() const {
  return !offer_.code.isEmpty() &&
         offer_made_.secsTo(now_()) < kPairingCodeLifetimeSecs;
}

RemotePairing::Offer RemotePairing::NewPairingOfferLocked() {
  offer_.code = remotekeys::NewPairingCode();
  offer_.link_secret = remotekeys::NewLinkSecret();
  offer_made_ = now_();
  return offer_;
}

void RemotePairing::DropExpiredLocked() {
  const QDateTime now = now_();
  for (auto it = clients_.begin(); it != clients_.end();) {
    if (it->removed_at.isValid() &&
        it->removed_at.daysTo(now) >= kRemovedRecordLifetimeDays) {
      it = clients_.erase(it);
    } else {
      ++it;
    }
  }
}

bool RemotePairing::SaveLocked() {
  DropExpiredLocked();
  QSettings s;
  // Before the keys are written, in case the file is already there.
  RestrictToUser(s);
  s.beginGroup(settings_group_);
  s.remove("");
  s.setValue("version", kSettingsVersion);
  s.beginWriteArray("clients", clients_.size());
  int i = 0;
  for (const Client& client : clients_) {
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
