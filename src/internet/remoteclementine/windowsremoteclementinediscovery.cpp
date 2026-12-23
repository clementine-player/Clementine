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

#include "windowsremoteclementinediscovery.h"

#include "core/logging.h"
#include "networkremote/windowsdnssdbrowser.h"

WindowsRemoteClementineDiscovery::WindowsRemoteClementineDiscovery(
    QObject* parent)
    : RemoteClementineDiscovery(parent),
      browser_(new WindowsDnsSdBrowser(kServiceType, this)) {
  connect(browser_, &WindowsDnsSdBrowser::ServiceAdded, this,
          [this](const QString& service) { ServiceAdded(service); });
  connect(browser_, &WindowsDnsSdBrowser::ServiceRemoved, this,
          [this](const QString& service) { ServiceRemoved(service); });
  connect(browser_, &WindowsDnsSdBrowser::ServiceResolved, this,
          [this](const QString& service,
                 const WindowsDnsSdBrowser::Service& resolved) {
            const QString suffix = QString(".") + kServiceType;
            const int suffix_pos =
                resolved.instance.indexOf(suffix, 0, Qt::CaseInsensitive);
            const QString instance = suffix_pos > 0
                                         ? resolved.instance.left(suffix_pos)
                                         : resolved.instance;

            QStringList txt_strings;
            txt_strings.reserve(resolved.txt.size());
            for (const QByteArray& entry : resolved.txt) {
              txt_strings << QString::fromUtf8(entry);
            }
            const QMap<QString, QString> txt = ParseTxtStrings(txt_strings);

            DiscoveredClementine server;
            server.service_key = service;
            server.name = instance;
            server.port = resolved.port;
            server.sid = txt.value(QStringLiteral("sid"));

            if (resolved.address.isNull()) {
              ResolveHost(service, server, resolved.host);
            } else {
              server.host = resolved.address.toString();
              ServiceResolved(service, server);
            }
          });
}

WindowsRemoteClementineDiscovery::~WindowsRemoteClementineDiscovery() {}

void WindowsRemoteClementineDiscovery::Start() {
  if (!WindowsDnsSdBrowser::Available()) {
    qLog(Warning)
        << "This version of Windows can't look for Remote Clementine servers";
    return;
  }
  if (browser_->Start()) {
    qLog(Debug) << "Looking for Remote Clementine servers";
  }
}
