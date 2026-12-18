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

#include "networkremote/pairing/pairinglink.h"

#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <vector>

#include "core/logging.h"
#include "networkremote/pairing/remotekeys.h"
#include "qrcodegen.h"

namespace pairinglink {

namespace {

// Networks that a home or office LAN, or Tailscale, gives out.
const char* kLocalNetworks[] = {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16",
                                "100.64.0.0/10", "fc00::/7"};

bool OnLocalNetwork(const QHostAddress& address) {
  for (const char* network : kLocalNetworks) {
    if (address.isInSubnet(QHostAddress::parseSubnet(network))) return true;
  }
  return false;
}

// Lower is likelier to be what the phone can reach.
int Rank(const QHostAddress& address) {
  const bool v4 = address.protocol() == QAbstractSocket::IPv4Protocol;
  return (v4 ? 0 : 2) + (OnLocalNetwork(address) ? 0 : 1);
}

}  // namespace

QStringList Hosts(const QList<QHostAddress>& addresses,
                  const QString& host_name) {
  QList<QHostAddress> usable;
  for (const QHostAddress& address : addresses) {
    if (address.isNull() || address.isLoopback() || address.isLinkLocal() ||
        address == QHostAddress(QHostAddress::Any) ||
        address == QHostAddress(QHostAddress::AnyIPv6) ||
        address == QHostAddress(QHostAddress::AnyIPv4)) {
      continue;
    }
    // An IPv4 address the system gave as IPv6, such as ::ffff:192.168.1.20.
    bool ok = false;
    const QHostAddress v4(address.toIPv4Address(&ok));
    QHostAddress plain = ok ? v4 : address;
    // The link carries no zone.
    plain.setScopeId(QString());
    if (!usable.contains(plain)) usable << plain;
  }
  std::stable_sort(usable.begin(), usable.end(),
                   [](const QHostAddress& left, const QHostAddress& right) {
                     return Rank(left) < Rank(right);
                   });

  QStringList hosts;
  for (const QHostAddress& address : usable.mid(0, kMaxAddresses)) {
    hosts << address.toString();
  }
  QString name = host_name.trimmed();
  if (!name.isEmpty()) {
    if (!name.endsWith(".local", Qt::CaseInsensitive)) name += ".local";
    hosts << name;
  }
  return hosts;
}

QString Link(const QStringList& hosts, quint16 port, const QString& server_id,
             const QByteArray& link_secret) {
  QUrlQuery query;
  query.addQueryItem("v", "1");
  for (const QString& host : hosts) query.addQueryItem("host", host);
  query.addQueryItem("port", QString::number(port));
  query.addQueryItem("id", server_id);
  query.addQueryItem("secret",
                     QString::fromLatin1(remotekeys::ToBase64Url(link_secret)));

  QUrl url;
  url.setScheme("clementine-remote");
  url.setHost("pair");
  url.setQuery(query);
  return url.toString(QUrl::FullyEncoded);
}

QImage QrCode(const QString& text, int module_size) {
  std::vector<uint8_t> temp(qrcodegen_BUFFER_LEN_MAX);
  std::vector<uint8_t> qr(qrcodegen_BUFFER_LEN_MAX);
  if (!qrcodegen_encodeText(text.toUtf8().constData(), temp.data(), qr.data(),
                            qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                            qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
    qLog(Error) << "Couldn't make a QR code of" << text.size() << "characters";
    return QImage();
  }

  const int size = qrcodegen_getSize(qr.data());
  constexpr int kQuietZone = 4;
  const int modules = size + 2 * kQuietZone;
  QImage image(modules, modules, QImage::Format_Mono);
  image.setColor(0, qRgb(255, 255, 255));
  image.setColor(1, qRgb(0, 0, 0));
  image.fill(0);
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      if (qrcodegen_getModule(qr.data(), x, y))
        image.setPixel(x + kQuietZone, y + kQuietZone, 1);
    }
  }
  return image.scaled(modules * module_size, modules * module_size,
                      Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

}  // namespace pairinglink
