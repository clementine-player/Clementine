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

#ifndef INTERNET_REMOTECLEMENTINE_AVAHIREMOTECLEMENTINEDISCOVERY_H_
#define INTERNET_REMOTECLEMENTINE_AVAHIREMOTECLEMENTINEDISCOVERY_H_

#include "remoteclementinediscovery.h"

class QDBusMessage;

// Browses for _clementine._tcp with avahi-daemon over D-Bus.
//
// The browser is created with ServiceBrowserPrepare (Avahi 0.8 and later) and
// only started once its signals are connected. ServiceBrowserNew starts
// straight away, so servers that answer quickly could be reported before
// anything is listening.
class AvahiRemoteClementineDiscovery : public RemoteClementineDiscovery {
  Q_OBJECT

 public:
  explicit AvahiRemoteClementineDiscovery(QObject* parent = nullptr);
  ~AvahiRemoteClementineDiscovery() override;

  void Start() override;

 private slots:
  void ItemNew(int iface, int protocol, const QString& name,
               const QString& type, const QString& domain, uint flags);
  void ItemRemove(int iface, int protocol, const QString& name,
                  const QString& type, const QString& domain, uint flags);
  void Failure(const QString& error);

 private:
  static QString ServiceKey(int iface, int protocol, const QString& name,
                            const QString& domain);

  void BrowserPrepared(const QDBusMessage& reply);
  void ResolveService(const QString& service_key, int iface, int protocol,
                      const QString& name, const QString& type,
                      const QString& domain, int aprotocol);
  void Resolved(const QString& service_key, int iface, int protocol,
                const QString& name, const QString& type, const QString& domain,
                int aprotocol, const QDBusMessage& reply);

  bool starting_ = false;
  QString browser_path_;
};

#endif  // INTERNET_REMOTECLEMENTINE_AVAHIREMOTECLEMENTINEDISCOVERY_H_
