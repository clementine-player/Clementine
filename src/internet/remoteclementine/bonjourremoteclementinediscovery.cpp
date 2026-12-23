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

#include "bonjourremoteclementinediscovery.h"

#include <QPointer>
#include <QSocketNotifier>
#include <QtEndian>

#include "core/logging.h"

BonjourRemoteClementineDiscovery::BonjourRemoteClementineDiscovery(
    QObject* parent)
    : RemoteClementineDiscovery(parent) {}

BonjourRemoteClementineDiscovery::~BonjourRemoteClementineDiscovery() {
  for (Resolve* resolve : resolves_) {
    Stop(&resolve->operation);
    delete resolve;
  }
  Stop(&browse_);
}

void BonjourRemoteClementineDiscovery::Start() {
  if (browse_.ref) return;

  const DNSServiceErrorType error =
      DNSServiceBrowse(&browse_.ref, 0, kDNSServiceInterfaceIndexAny,
                       kServiceType, nullptr, &BrowseReply, this);
  if (error != kDNSServiceErr_NoError) {
    qLog(Warning) << "Couldn't look for Remote Clementine servers, error"
                  << error;
    browse_.ref = nullptr;
    return;
  }
  Watch(&browse_);
  qLog(Debug) << "Looking for Remote Clementine servers";
}

void BonjourRemoteClementineDiscovery::Watch(Operation* op) {
  op->notifier = new QSocketNotifier(DNSServiceRefSockFD(op->ref),
                                     QSocketNotifier::Read, this);
  DNSServiceRef ref = op->ref;
  QPointer<QSocketNotifier> notifier(op->notifier);
  connect(op->notifier, &QSocketNotifier::activated, this, [ref, notifier]() {
    // This may stop the operation, which disables and deletes the notifier.
    const DNSServiceErrorType error = DNSServiceProcessResult(ref);
    if (error != kDNSServiceErr_NoError && notifier && notifier->isEnabled()) {
      qLog(Warning) << "Bonjour DNSServiceProcessResult failed, error" << error;
      notifier->setEnabled(false);
    }
  });
}

void BonjourRemoteClementineDiscovery::Stop(Operation* op) {
  if (op->notifier) {
    // Stop() can run inside the notifier's own signal.
    op->notifier->setEnabled(false);
    op->notifier->deleteLater();
    op->notifier = nullptr;
  }
  if (op->ref) {
    DNSServiceRefDeallocate(op->ref);
    op->ref = nullptr;
  }
}

QString BonjourRemoteClementineDiscovery::ServiceKey(uint32_t iface,
                                                     const char* name,
                                                     const char* domain) {
  return QString("%1/%2.%3")
      .arg(iface)
      .arg(QString::fromUtf8(name), QString::fromUtf8(domain));
}

void DNSSD_API BonjourRemoteClementineDiscovery::BrowseReply(
    DNSServiceRef, DNSServiceFlags flags, uint32_t iface,
    DNSServiceErrorType error, const char* name, const char* type,
    const char* domain, void* context) {
  BonjourRemoteClementineDiscovery* self =
      static_cast<BonjourRemoteClementineDiscovery*>(context);
  if (error != kDNSServiceErr_NoError) {
    qLog(Warning) << "Stopped looking for Remote Clementine servers, error"
                  << error;
    Stop(&self->browse_);
    return;
  }

  if (flags & kDNSServiceFlagsAdd) {
    self->ServiceFound(iface, name, type, domain);
  } else {
    self->ServiceGone(ServiceKey(iface, name, domain));
  }
}

void BonjourRemoteClementineDiscovery::ServiceFound(uint32_t iface,
                                                    const char* name,
                                                    const char* type,
                                                    const char* domain) {
  const QString service_key = ServiceKey(iface, name, domain);
  ServiceAdded(service_key);
  CancelResolve(service_key);

  Resolve* resolve =
      new Resolve{this, service_key, QString::fromUtf8(name), Operation()};
  const DNSServiceErrorType error =
      DNSServiceResolve(&resolve->operation.ref, 0, iface, name, type, domain,
                        &ResolveReply, resolve);
  if (error != kDNSServiceErr_NoError) {
    qLog(Debug) << "Couldn't resolve Remote Clementine service" << service_key
                << ", error" << error;
    delete resolve;
    return;
  }
  Watch(&resolve->operation);
  resolves_[service_key] = resolve;
}

void BonjourRemoteClementineDiscovery::ServiceGone(const QString& service_key) {
  CancelResolve(service_key);
  ServiceRemoved(service_key);
}

void BonjourRemoteClementineDiscovery::CancelResolve(
    const QString& service_key) {
  Resolve* resolve = resolves_.take(service_key);
  if (!resolve) return;
  Stop(&resolve->operation);
  delete resolve;
}

void DNSSD_API BonjourRemoteClementineDiscovery::ResolveReply(
    DNSServiceRef, DNSServiceFlags, uint32_t, DNSServiceErrorType error,
    const char*, const char* host, uint16_t port, uint16_t txt_length,
    const unsigned char* txt, void* context) {
  Resolve* resolve = static_cast<Resolve*>(context);
  BonjourRemoteClementineDiscovery* self = resolve->owner;
  const QString service_key = resolve->service_key;
  const QString name = resolve->name;

  DiscoveredClementine server;
  server.service_key = service_key;
  server.name = name;
  // In network byte order.
  server.port = qFromBigEndian(port);
  if (error == kDNSServiceErr_NoError && txt && txt_length > 0) {
    const QMap<QString, QString> records = ParseTxtRecords(
        QByteArray(reinterpret_cast<const char*>(txt), txt_length));
    server.sid = records.value(QStringLiteral("sid"));
  }
  const QString host_name = (error == kDNSServiceErr_NoError && host)
                                ? QString::fromUtf8(host)
                                : QString();

  // One answer is enough. Deallocating the ref from its own callback is
  // allowed.
  self->CancelResolve(service_key);

  if (error != kDNSServiceErr_NoError || host_name.isEmpty()) {
    qLog(Debug) << "Couldn't resolve Remote Clementine service" << service_key
                << ", error" << error;
    return;
  }
  self->ResolveHost(service_key, server, host_name);
}
