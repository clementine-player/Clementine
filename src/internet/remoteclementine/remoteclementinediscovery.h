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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEDISCOVERY_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEDISCOVERY_H_

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QMetaType>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

class QDebug;

// A remote Clementine server discovered on the local network via Zeroconf.
struct DiscoveredClementine {
  QString service_key;
  QString name;
  QString host;
  quint16 port = 0;
  QString sid;  // TXT record "sid" (base64url tag of server_id)

  bool is_valid() const { return !host.isEmpty() && port != 0; }

  bool operator==(const DiscoveredClementine& other) const {
    return service_key == other.service_key && name == other.name &&
           host == other.host && port == other.port && sid == other.sid;
  }
  bool operator!=(const DiscoveredClementine& other) const {
    return !(*this == other);
  }
};

QDebug operator<<(QDebug dbg, const DiscoveredClementine& server);

Q_DECLARE_METATYPE(DiscoveredClementine)

// Finds remote Clementine instances on the local network by browsing for
// _clementine._tcp.
//
// A server may be advertised on multiple interfaces and address families, so
// the platform browser can report several services for the same Clementine.
// This class deduplicates them (by TXT "sid" when present, otherwise by
// resolved host and port), filters out this Clementine instance's own
// advertisement, and emits ServersChanged whenever the visible list changes.
class RemoteClementineDiscovery : public QObject {
  Q_OBJECT

 public:
  static const char* kServiceType;  // "_clementine._tcp"

  // Creates the discovery backend for this platform, or returns nullptr if no
  // backend is compiled in (matches CastDiscovery::Create).
  static RemoteClementineDiscovery* Create(QObject* parent = nullptr);

  explicit RemoteClementineDiscovery(QObject* parent = nullptr);
  ~RemoteClementineDiscovery() override;

  virtual void Start() = 0;
  QList<DiscoveredClementine> Servers() const;

  // Exposed for unit testing TXT parsing and self-filtering:
  static QMap<QString, QString> ParseTxtRecords(const QByteArray& raw_txt);
  static QMap<QString, QString> ParseTxtStrings(const QStringList& records);
  void SetOwnSidForTesting(const QString& sid);

 signals:
  void ServersChanged(const QList<DiscoveredClementine>& servers);

 protected:
  // Subclasses report each advertisement as it comes and goes, then what it
  // resolves to. |service_key| identifies one advertisement (for example, by
  // interface, protocol, and instance name) and is only compared with other
  // keys from the same subclass.
  void ServiceAdded(const QString& service_key);
  void ServiceRemoved(const QString& service_key);
  bool IsLive(const QString& service_key) const {
    return live_services_.contains(service_key);
  }

  // Ignored unless |service_key| is still live, so a resolve that finishes
  // after its advertisement went away doesn't bring the server back.
  void ServiceResolved(const QString& service_key,
                       const DiscoveredClementine& server);

  // For platforms whose resolver gives a host name rather than an address:
  // looks up |host| (preferring IPv4, falling back to IPv6 or the cleaned host
  // name), then calls ServiceResolved.
  void ResolveHost(const QString& service_key,
                   const DiscoveredClementine& server, const QString& host);

  static QString StripTrailingDots(const QString& host);

 private:
  QString OwnSid() const;
  static QString LogicalKey(const DiscoveredClementine& server);
  static bool SameEndpoint(const DiscoveredClementine& a,
                           const DiscoveredClementine& b);
  static int HostRank(const QString& host);

  // Forgets what |service_key| resolved to, promoting any surviving
  // advertisement for the same logical server. Returns true if the visible
  // server list changed.
  bool ForgetService(const QString& service_key);

  mutable QString own_sid_;
  mutable bool own_sid_initialized_ = false;
  QSet<QString> live_services_;
  // Advertisement service_key -> logical key in |servers_|.
  QMap<QString, QString> service_to_key_;
  // Advertisement service_key -> its resolved server details.
  QMap<QString, DiscoveredClementine> resolved_by_service_;
  // Logical key -> representative server exposed via Servers().
  QMap<QString, DiscoveredClementine> servers_;
};

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEDISCOVERY_H_
