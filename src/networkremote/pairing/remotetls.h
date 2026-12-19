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

#ifndef NETWORKREMOTE_PAIRING_REMOTETLS_H_
#define NETWORKREMOTE_PAIRING_REMOTETLS_H_

#include <QSslConfiguration>
#include <QTcpServer>

#include "networkremote/pairing/remotekeys.h"

class QSslSocket;
class RemotePairing;

// TLS 1.3 with pre-shared keys on the network remote's port. See
// "Encryption" in docs/remote-protocol.md.
namespace remotetls {

// Whether this build's Qt can do it: a TLS backend with TLS 1.3 and PSK.
bool Available();

// The key exchange groups Clementine takes, in OpenSSL's syntax, most
// preferred first: X25519MLKEM768 and x25519 where Qt's OpenSSL has the
// hybrid group, x25519 alone where it doesn't. The first call finds out by
// starting a handshake on a loopback connection.
QByteArray Groups();

// How Clementine's side of the connection is set up: TLS 1.3 only, no
// certificates, one cipher suite, and the key exchange groups above.
QSslConfiguration ServerConfiguration();

// A QTcpServer whose connections are QSslSockets, so that one can start TLS
// once its first byte has been peeked at. Until then a QSslSocket is a plain
// QTcpSocket, and its first bytes stay unread.
class SslTcpServer : public QTcpServer {
  Q_OBJECT

 public:
  explicit SslTcpServer(QObject* parent = nullptr);

 protected:
  void incomingConnection(qintptr descriptor) override;
};

// Starts the server's side of the handshake on |socket|, taking keys from
// |pairing|. Once it's done, |socket| emits encrypted() and
// Identity(socket) says which key it used. A failed handshake closes
// |socket|; one with the pairing code counts against the code.
void StartServerHandshake(QSslSocket* socket, RemotePairing* pairing);

// The identity of the key |socket|'s handshake used: Unknown until it named
// one.
remotekeys::Identity Identity(const QSslSocket* socket);

}  // namespace remotetls

#endif  // NETWORKREMOTE_PAIRING_REMOTETLS_H_
