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
#ifndef NETWORKREMOTE_PAIRING_PAIRINGLINK_H_
#define NETWORKREMOTE_PAIRING_PAIRINGLINK_H_

#include <QByteArray>
#include <QHostAddress>
#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>

// The clementine-remote://pair link that Clementine shows as a QR code, as
// "Pairing codes" in docs/remote-protocol.md describes.
namespace pairinglink {

// How many addresses go in a link, before the .local name.
constexpr int kMaxAddresses = 4;

// The hosts to put in a link, most likely first: up to kMaxAddresses of
// |addresses|, IPv4 before IPv6, private networks first and Tailscale's
// next, and by number among those alike, so that the order doesn't depend on
// the order they're given in. Then |host_name| as a .local name if there is
// one. Loopback, link-local and
// unspecified addresses are left out, since a phone can't use them.
QStringList Hosts(const QList<QHostAddress>& addresses,
                  const QString& host_name);

// The link itself, with each value percent-encoded and |link_secret| in
// unpadded base64url.
QString Link(const QStringList& hosts, quint16 port, const QString& server_id,
             const QByteArray& link_secret);

// The parsed contents of a v=1 pairing link.
struct ParsedLink {
  QStringList hosts;
  quint16 port = 0;
  QString server_id;
  QByteArray link_secret;  // 32 raw bytes
};

// Parses a clementine-remote://pair?... or https://... v=1 pairing link into
// |out|. Returns false without modifying |out| if |text| is invalid.
bool ParseLink(const QString& text, ParsedLink* out);

// |text| as a QR code, black on white, with the standard four-module quiet
// zone, each module |module_size| pixels square. Null if it doesn't fit.
QImage QrCode(const QString& text, int module_size);

}  // namespace pairinglink

#endif  // NETWORKREMOTE_PAIRING_PAIRINGLINK_H_
