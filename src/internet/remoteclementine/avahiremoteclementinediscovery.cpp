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

#include "avahiremoteclementinediscovery.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QHostAddress>

#include "core/closure.h"
#include "core/logging.h"

namespace {

const char* kAvahiService = "org.freedesktop.Avahi";
const char* kServerInterface = "org.freedesktop.Avahi.Server";
const char* kServer2Interface = "org.freedesktop.Avahi.Server2";
const char* kBrowserInterface = "org.freedesktop.Avahi.ServiceBrowser";

// From avahi-common/address.h.
const int kAvahiIfUnspec = -1;
const int kAvahiProtoUnspec = -1;
const int kAvahiProtoInet = 0;

// Calls |method| on Avahi and passes the reply, or the error, to |callback|
// unless |receiver| has been destroyed by then.
template <typename Callback>
void CallAvahi(QObject* receiver, const QString& path, const char* interface,
               const char* method, const QList<QVariant>& arguments,
               Callback callback) {
  QDBusMessage call =
      QDBusMessage::createMethodCall(kAvahiService, path, interface, method);
  call.setArguments(arguments);
  QDBusPendingCallWatcher* watcher = new QDBusPendingCallWatcher(
      QDBusConnection::systemBus().asyncCall(call), receiver);
  NewClosure(watcher, &QDBusPendingCallWatcher::finished, receiver,
             [watcher, callback](QDBusPendingCallWatcher*) {
               callback(watcher->reply());
             });
  QObject::connect(watcher, SIGNAL(finished(QDBusPendingCallWatcher*)), watcher,
                   SLOT(deleteLater()));
}

}  // namespace

AvahiRemoteClementineDiscovery::AvahiRemoteClementineDiscovery(QObject* parent)
    : RemoteClementineDiscovery(parent) {}

AvahiRemoteClementineDiscovery::~AvahiRemoteClementineDiscovery() {
  // Avahi frees the browser when our connection closes too, but the system
  // bus connection lasts as long as Clementine does.
  if (!browser_path_.isEmpty()) {
    QDBusConnection::systemBus().call(
        QDBusMessage::createMethodCall(kAvahiService, browser_path_,
                                       kBrowserInterface, "Free"),
        QDBus::NoBlock);
  }
}

void AvahiRemoteClementineDiscovery::Start() {
  if (starting_ || !browser_path_.isEmpty()) return;
  starting_ = true;

  CallAvahi(
      this, "/", kServer2Interface, "ServiceBrowserPrepare",
      {kAvahiIfUnspec, kAvahiProtoUnspec, QString(kServiceType), QString(), 0u},
      [this](const QDBusMessage& reply) { BrowserPrepared(reply); });
}

void AvahiRemoteClementineDiscovery::BrowserPrepared(
    const QDBusMessage& reply) {
  starting_ = false;
  if (reply.type() == QDBusMessage::ErrorMessage) {
    qLog(Warning)
        << "Couldn't look for Remote Clementine servers with Avahi (it needs"
        << "Avahi 0.8 or later):" << reply.errorMessage();
    return;
  }
  browser_path_ = reply.arguments().value(0).value<QDBusObjectPath>().path();

  QDBusConnection bus = QDBusConnection::systemBus();
  bus.connect(kAvahiService, browser_path_, kBrowserInterface, "ItemNew", this,
              SLOT(ItemNew(int, int, QString, QString, QString, uint)));
  bus.connect(kAvahiService, browser_path_, kBrowserInterface, "ItemRemove",
              this,
              SLOT(ItemRemove(int, int, QString, QString, QString, uint)));
  bus.connect(kAvahiService, browser_path_, kBrowserInterface, "Failure", this,
              SLOT(Failure(QString)));

  CallAvahi(this, browser_path_, kBrowserInterface, "Start", {},
            [](const QDBusMessage& reply) {
              if (reply.type() == QDBusMessage::ErrorMessage) {
                qLog(Warning) << "Couldn't start looking for Remote Clementine"
                              << "servers:" << reply.errorMessage();
              } else {
                qLog(Debug) << "Looking for Remote Clementine servers";
              }
            });
}

QString AvahiRemoteClementineDiscovery::ServiceKey(int iface, int protocol,
                                                   const QString& name,
                                                   const QString& domain) {
  return QString("%1/%2/%3.%4").arg(iface).arg(protocol).arg(name, domain);
}

void AvahiRemoteClementineDiscovery::ItemNew(int iface, int protocol,
                                             const QString& name,
                                             const QString& type,
                                             const QString& domain, uint) {
  const QString service_key = ServiceKey(iface, protocol, name, domain);
  ServiceAdded(service_key);

  // Ask for an IPv4 address first, falling back to any address family if none
  // is available.
  ResolveService(service_key, iface, protocol, name, type, domain,
                 kAvahiProtoInet);
}

void AvahiRemoteClementineDiscovery::ResolveService(
    const QString& service_key, int iface, int protocol, const QString& name,
    const QString& type, const QString& domain, int aprotocol) {
  CallAvahi(this, "/", kServerInterface, "ResolveService",
            {iface, protocol, name, type, domain, aprotocol, 0u},
            [this, service_key, iface, protocol, name, type, domain,
             aprotocol](const QDBusMessage& reply) {
              Resolved(service_key, iface, protocol, name, type, domain,
                       aprotocol, reply);
            });
}

void AvahiRemoteClementineDiscovery::Resolved(
    const QString& service_key, int iface, int protocol, const QString& name,
    const QString& type, const QString& domain, int aprotocol,
    const QDBusMessage& reply) {
  if (!IsLive(service_key)) return;

  if (reply.type() == QDBusMessage::ErrorMessage) {
    if (aprotocol == kAvahiProtoInet) {
      ResolveService(service_key, iface, protocol, name, type, domain,
                     kAvahiProtoUnspec);
      return;
    }
    qLog(Debug) << "Couldn't resolve Remote Clementine service" << service_key
                << ":" << reply.errorMessage();
    return;
  }

  // (interface, protocol, name, type, domain, host, aprotocol, address, port,
  // txt, flags)
  const QList<QVariant> args = reply.arguments();
  if (args.size() < 10) {
    qLog(Warning) << "Unexpected reply from Avahi resolving" << service_key;
    return;
  }

  const QList<QByteArray> raw_txt = qdbus_cast<QList<QByteArray>>(args[9]);
  QStringList txt_strings;
  txt_strings.reserve(raw_txt.size());
  for (const QByteArray& entry : raw_txt) {
    txt_strings << QString::fromUtf8(entry);
  }
  const QMap<QString, QString> txt = ParseTxtStrings(txt_strings);

  DiscoveredClementine server;
  server.service_key = service_key;
  server.name = args[2].toString();
  server.port = args[8].value<quint16>();
  server.sid = txt.value(QStringLiteral("sid"));

  const QString address_str = args[7].toString();
  const QHostAddress address(address_str);
  if (!address.isNull() &&
      !(address.protocol() == QAbstractSocket::IPv6Protocol &&
        address.isLinkLocal() && address.scopeId().isEmpty())) {
    server.host = address_str;
  } else {
    server.host = StripTrailingDots(args[5].toString());
  }

  ServiceResolved(service_key, server);
}

void AvahiRemoteClementineDiscovery::ItemRemove(int iface, int protocol,
                                                const QString& name,
                                                const QString&,
                                                const QString& domain, uint) {
  ServiceRemoved(ServiceKey(iface, protocol, name, domain));
}

void AvahiRemoteClementineDiscovery::Failure(const QString& error) {
  qLog(Warning) << "Avahi stopped looking for Remote Clementine servers:"
                << error;
}
