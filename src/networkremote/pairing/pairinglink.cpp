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

#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <vector>

#include "core/logging.h"
#include "networkremote/pairing/remotekeys.h"
#include "qrcodegen.h"

namespace pairinglink {

namespace {

// Networks that a home or office LAN gives out, then Tailscale's.
const char* kPrivateNetworks[] = {"10.0.0.0/8", "172.16.0.0/12",
                                  "192.168.0.0/16"};
const char* kSharedNetworks[] = {"100.64.0.0/10"};
const char* kUniqueLocalNetworks[] = {"fc00::/7"};

template <size_t N>
bool InAny(const QHostAddress& address, const char* const (&networks)[N]) {
  for (const char* network : networks) {
    if (address.isInSubnet(QHostAddress::parseSubnet(network))) return true;
  }
  return false;
}

// Lower is likelier to be what the phone can reach.
int Rank(const QHostAddress& address) {
  if (address.protocol() == QAbstractSocket::IPv4Protocol) {
    if (InAny(address, kPrivateNetworks)) return 0;
    if (InAny(address, kSharedNetworks)) return 1;
    return 2;
  }
  return InAny(address, kUniqueLocalNetworks) ? 3 : 4;
}

// The address's 16 bytes, with an IPv4 address mapped into IPv6, so that
// addresses of one rank sort by their numbers.
QByteArray SortKey(const QHostAddress& address) {
  const Q_IPV6ADDR bytes = address.toIPv6Address();
  return QByteArray(reinterpret_cast<const char*>(bytes.c), 16);
}

// 32 bytes in unpadded base64url.
constexpr int kBase64SecretLength = 43;

bool SingleQueryValue(const QUrlQuery& query, const QString& key,
                      QString* out) {
  const QStringList values = query.allQueryItemValues(key, QUrl::FullyDecoded);
  if (values.size() != 1) return false;
  *out = values.first();
  return true;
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
  // By rank, then by number, so that the same addresses always give the
  // same list, and the same link, whatever order the system gave them in.
  std::sort(usable.begin(), usable.end(),
            [](const QHostAddress& left, const QHostAddress& right) {
              const int left_rank = Rank(left);
              const int right_rank = Rank(right);
              if (left_rank != right_rank) return left_rank < right_rank;
              return SortKey(left) < SortKey(right);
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

bool ParseLink(const QString& text, ParsedLink* out) {
  if (!out) return false;

  const QString trimmed = text.trimmed();
  if (trimmed.isEmpty()) return false;

  const QUrl url(trimmed, QUrl::StrictMode);
  if (!url.isValid()) return false;

  const QString scheme = url.scheme();
  if (scheme == "clementine-remote") {
    if (url.host().compare("pair", Qt::CaseInsensitive) != 0) return false;
    if (!url.path().isEmpty() && url.path() != "/") return false;
  } else if (scheme == "https") {
    if (url.host().isEmpty()) return false;
  } else {
    return false;
  }

  const QUrlQuery query(url);

  QString version;
  if (!SingleQueryValue(query, "v", &version) || version != "1") {
    return false;
  }

  QStringList hosts;
  for (const QString& raw_host :
       query.allQueryItemValues("host", QUrl::FullyDecoded)) {
    const QString host = raw_host.trimmed();
    if (!host.isEmpty()) hosts << host;
  }
  if (hosts.isEmpty()) return false;

  QString port_str;
  if (!SingleQueryValue(query, "port", &port_str)) return false;
  static const QRegularExpression kDigits("^[0-9]+$");
  if (!kDigits.match(port_str).hasMatch()) return false;
  bool port_ok = false;
  const uint port = port_str.toUInt(&port_ok, 10);
  if (!port_ok || port < 1 || port > 65535) return false;

  QString server_id;
  if (!SingleQueryValue(query, "id", &server_id) || server_id.isEmpty()) {
    return false;
  }

  QString secret_str;
  if (!SingleQueryValue(query, "secret", &secret_str)) return false;
  static const QRegularExpression kBase64Url("^[A-Za-z0-9_-]+$");
  if (secret_str.size() != kBase64SecretLength ||
      !kBase64Url.match(secret_str).hasMatch()) {
    return false;
  }
  const QByteArray secret_ascii = secret_str.toLatin1();
  const QByteArray secret =
      QByteArray::fromBase64(secret_ascii, QByteArray::Base64UrlEncoding |
                                               QByteArray::OmitTrailingEquals);
  if (secret.size() != remotekeys::kKeySize ||
      remotekeys::ToBase64Url(secret) != secret_ascii) {
    return false;
  }

  out->hosts = hosts;
  out->port = static_cast<quint16>(port);
  out->server_id = server_id;
  out->link_secret = secret;
  return true;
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
