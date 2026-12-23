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

#include "remoteclementinediscovery.h"

#include <QDebug>
#include <QHostAddress>
#include <QHostInfo>
#include <algorithm>

#include "config.h"
#include "core/logging.h"
#include "networkremote/pairing/remotekeys.h"
#include "networkremote/sync/serverid.h"

#if defined(Q_OS_MAC)
#include "bonjourremoteclementinediscovery.h"
#elif defined(Q_OS_WIN)
#include "windowsremoteclementinediscovery.h"
#elif defined(HAVE_DBUS)
#include "avahiremoteclementinediscovery.h"
#endif

const char* RemoteClementineDiscovery::kServiceType = "_clementine._tcp";

QDebug operator<<(QDebug dbg, const DiscoveredClementine& server) {
  QDebugStateSaver saver(dbg);
  dbg.nospace().noquote() << server.name << " at " << server.host << ":"
                          << server.port;
  if (!server.sid.isEmpty()) dbg << " (sid=" << server.sid << ")";
  return dbg;
}

RemoteClementineDiscovery* RemoteClementineDiscovery::Create(QObject* parent) {
#if defined(Q_OS_MAC)
  return new BonjourRemoteClementineDiscovery(parent);
#elif defined(Q_OS_WIN)
  return new WindowsRemoteClementineDiscovery(parent);
#elif defined(HAVE_DBUS)
  return new AvahiRemoteClementineDiscovery(parent);
#else
  Q_UNUSED(parent);
  return nullptr;
#endif
}

RemoteClementineDiscovery::RemoteClementineDiscovery(QObject* parent)
    : QObject(parent) {}

RemoteClementineDiscovery::~RemoteClementineDiscovery() {}

QList<DiscoveredClementine> RemoteClementineDiscovery::Servers() const {
  QList<DiscoveredClementine> result = servers_.values();
  std::sort(result.begin(), result.end(),
            [](const DiscoveredClementine& a, const DiscoveredClementine& b) {
              const int name_cmp = a.name.compare(b.name, Qt::CaseInsensitive);
              if (name_cmp != 0) return name_cmp < 0;
              if (a.host != b.host) return a.host < b.host;
              if (a.port != b.port) return a.port < b.port;
              return a.service_key < b.service_key;
            });
  return result;
}

QMap<QString, QString> RemoteClementineDiscovery::ParseTxtRecords(
    const QByteArray& raw_txt) {
  QStringList records;
  int pos = 0;
  while (pos < raw_txt.size()) {
    const int length = static_cast<quint8>(raw_txt[pos++]);
    if (pos + length > raw_txt.size()) break;
    if (length > 0) {
      records << QString::fromUtf8(raw_txt.constData() + pos, length);
    }
    pos += length;
  }
  return ParseTxtStrings(records);
}

QMap<QString, QString> RemoteClementineDiscovery::ParseTxtStrings(
    const QStringList& records) {
  QMap<QString, QString> result;
  for (const QString& record : records) {
    const int equals = record.indexOf('=');
    if (equals <= 0) continue;
    // RFC 6763 section 6.4: keys are case-insensitive and the first occurrence
    // wins.
    const QString key = record.left(equals).toLower();
    if (!result.contains(key)) {
      result.insert(key, record.mid(equals + 1));
    }
  }
  return result;
}

void RemoteClementineDiscovery::SetOwnSidForTesting(const QString& sid) {
  own_sid_ = sid;
  own_sid_initialized_ = true;

  if (own_sid_.isEmpty()) return;

  QStringList matching_services;
  for (auto it = resolved_by_service_.constBegin();
       it != resolved_by_service_.constEnd(); ++it) {
    if (it.value().sid == own_sid_) {
      matching_services << it.key();
    }
  }

  bool changed = false;
  for (const QString& service_key : matching_services) {
    changed = ForgetService(service_key) || changed;
  }
  if (changed) emit ServersChanged(Servers());
}

QString RemoteClementineDiscovery::OwnSid() const {
  if (!own_sid_initialized_) {
    own_sid_ =
        QString::fromLatin1(remotekeys::ZeroconfTag(NetworkRemoteServerId()));
    own_sid_initialized_ = true;
  }
  return own_sid_;
}

QString RemoteClementineDiscovery::StripTrailingDots(const QString& host) {
  QString cleaned = host.trimmed();
  while (cleaned.endsWith('.')) cleaned.chop(1);
  return cleaned;
}

QString RemoteClementineDiscovery::LogicalKey(
    const DiscoveredClementine& server) {
  if (!server.sid.isEmpty()) {
    return QStringLiteral("sid:") + server.sid;
  }
  return QStringLiteral("addr:%1:%2")
      .arg(server.host.toLower())
      .arg(server.port);
}

bool RemoteClementineDiscovery::SameEndpoint(const DiscoveredClementine& a,
                                             const DiscoveredClementine& b) {
  return a.name == b.name && a.host == b.host && a.port == b.port &&
         a.sid == b.sid;
}

int RemoteClementineDiscovery::HostRank(const QString& host) {
  QHostAddress address;
  if (!address.setAddress(host)) return 0;
  if (address.protocol() == QAbstractSocket::IPv4Protocol) {
    if (!address.isLinkLocal() && !address.isLoopback()) return 3;
    return 2;
  }
  if (address.protocol() == QAbstractSocket::IPv6Protocol) {
    if (!address.isLinkLocal() && !address.isLoopback()) return 1;
  }
  return 0;
}

void RemoteClementineDiscovery::ServiceAdded(const QString& service_key) {
  live_services_ << service_key;
}

void RemoteClementineDiscovery::ServiceResolved(
    const QString& service_key, const DiscoveredClementine& server) {
  if (!IsLive(service_key)) return;

  DiscoveredClementine resolved = server;
  if (resolved.service_key.isEmpty()) resolved.service_key = service_key;
  resolved.host = StripTrailingDots(resolved.host);
  if (resolved.name.isEmpty()) resolved.name = resolved.host;

  if (!resolved.is_valid()) {
    qLog(Debug) << "Ignoring incomplete Remote Clementine service"
                << service_key;
    return;
  }

  // Filter out this Clementine instance's own advertisement.
  const QString own_sid = OwnSid();
  if (!own_sid.isEmpty() && !resolved.sid.isEmpty() &&
      resolved.sid == own_sid) {
    qLog(Debug) << "Ignoring own Remote Clementine advertisement"
                << service_key;
    if (ForgetService(service_key)) emit ServersChanged(Servers());
    return;
  }

  const QString key = LogicalKey(resolved);
  bool changed = false;
  const QString old_key = service_to_key_.value(service_key);
  if (!old_key.isEmpty() && old_key != key) {
    changed = ForgetService(service_key);
  }

  service_to_key_[service_key] = key;
  resolved_by_service_[service_key] = resolved;

  auto it = servers_.find(key);
  if (it == servers_.end()) {
    qLog(Info) << "Found Remote Clementine server" << resolved;
    servers_.insert(key, resolved);
    changed = true;
  } else if (it->service_key == service_key) {
    if (!SameEndpoint(*it, resolved)) {
      qLog(Info) << "Updated Remote Clementine server" << resolved;
      changed = true;
    }
    *it = resolved;
  } else if (HostRank(resolved.host) > HostRank(it->host)) {
    if (!SameEndpoint(*it, resolved)) {
      qLog(Info) << "Updated Remote Clementine server" << resolved;
      changed = true;
    }
    *it = resolved;
  }

  if (changed) emit ServersChanged(Servers());
}

void RemoteClementineDiscovery::ResolveHost(const QString& service_key,
                                            const DiscoveredClementine& server,
                                            const QString& host) {
  const QString clean_host = StripTrailingDots(host);
  if (clean_host.isEmpty()) return;

  QHostAddress literal;
  if (literal.setAddress(clean_host)) {
    DiscoveredClementine resolved = server;
    resolved.host = literal.toString();
    ServiceResolved(service_key, resolved);
    return;
  }

  QHostInfo::lookupHost(
      clean_host, this,
      [this, service_key, server, clean_host](const QHostInfo& info) {
        if (!IsLive(service_key)) return;

        QString chosen_host;
        QString fallback_ipv4;
        QString fallback_ipv6;
        for (const QHostAddress& address : info.addresses()) {
          if (address.protocol() == QAbstractSocket::IPv4Protocol) {
            if (!address.isLinkLocal() && !address.isLoopback()) {
              chosen_host = address.toString();
              break;
            }
            if (fallback_ipv4.isEmpty()) {
              fallback_ipv4 = address.toString();
            }
          } else if (address.protocol() == QAbstractSocket::IPv6Protocol) {
            if (!address.isLinkLocal() && !address.isLoopback() &&
                fallback_ipv6.isEmpty()) {
              fallback_ipv6 = address.toString();
            }
          }
        }
        if (chosen_host.isEmpty()) chosen_host = fallback_ipv4;
        if (chosen_host.isEmpty()) chosen_host = fallback_ipv6;
        if (chosen_host.isEmpty()) {
          qLog(Debug) << "No IP address for Remote Clementine service"
                      << service_key << "on" << clean_host << info.errorString()
                      << "- using hostname";
          chosen_host = clean_host;
        }

        DiscoveredClementine resolved = server;
        resolved.host = chosen_host;
        ServiceResolved(service_key, resolved);
      });
}

void RemoteClementineDiscovery::ServiceRemoved(const QString& service_key) {
  live_services_.remove(service_key);
  if (ForgetService(service_key)) {
    emit ServersChanged(Servers());
  }
}

bool RemoteClementineDiscovery::ForgetService(const QString& service_key) {
  resolved_by_service_.remove(service_key);
  const QString key = service_to_key_.take(service_key);
  if (key.isEmpty()) return false;

  // Check whether another live advertisement still represents |key|, choosing
  // the highest-ranked remaining endpoint if the active one went away.
  const DiscoveredClementine* best = nullptr;
  for (auto it = service_to_key_.constBegin(); it != service_to_key_.constEnd();
       ++it) {
    if (it.value() != key) continue;
    auto resolved_it = resolved_by_service_.constFind(it.key());
    if (resolved_it == resolved_by_service_.constEnd()) continue;
    if (!best || HostRank(resolved_it->host) > HostRank(best->host)) {
      best = &resolved_it.value();
    }
  }

  if (best) {
    auto existing_it = servers_.find(key);
    if (existing_it != servers_.end() &&
        existing_it->service_key == service_key) {
      const bool changed = !SameEndpoint(*existing_it, *best);
      *existing_it = *best;
      return changed;
    }
    return false;
  }

  qLog(Info) << "Lost Remote Clementine server" << servers_.value(key);
  return servers_.remove(key) > 0;
}
