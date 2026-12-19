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

#include "networkremote/pairing/remotetls.h"

#include <QSslCipher>
#include <QSslKey>
#include <QSslPreSharedKeyAuthenticator>
#include <QSslSocket>
#include <QTimer>
#include <memory>

#include "core/lazy.h"
#include "core/logging.h"
#include "networkremote/pairing/remotepairing.h"

namespace remotetls {

namespace {

const char kIdentityKindProperty[] = "clementine_psk_kind";
const char kIdentityIdProperty[] = "clementine_psk_id";
const char kIdentityNewSecretProperty[] = "clementine_psk_new_secret";
const char kIdentityRemovedProperty[] = "clementine_psk_removed";
const char kHandshakeFailedProperty[] = "clementine_tls_failed";

// How long a socket whose handshake failed is given to send its alert and
// close, before it's aborted anyway.
constexpr int kFailedHandshakeCloseMsec = 1000;

// One suite, as the phones offer: it hashes with SHA-256, as every key is used
// with, and is quick without AES instructions (Bouncy Castle on Android is
// plain Java).
const char* kCipherSuites[] = {"TLS_CHACHA20_POLY1305_SHA256"};

// The hybrid post-quantum group first, then x25519 for a client without it,
// as docs/remote-protocol.md lists them; and x25519 alone, for an OpenSSL
// without the hybrid group (before 3.5).
const char kHybridGroups[] = "X25519MLKEM768:X25519";
const char kClassicalGroups[] = "X25519";

QSslConfiguration ConfigurationWithGroups(const QByteArray& groups) {
  QSslConfiguration conf = QSslConfiguration::defaultConfiguration();
  conf.setProtocol(QSsl::TlsV1_3OrLater);
  conf.setPeerVerifyMode(QSslSocket::VerifyNone);
  conf.setLocalCertificateChain({});
  conf.setPrivateKey(QSslKey());
  conf.setCaCertificates({});
  // The external PSK on every connection is what authenticates it: no
  // tickets to resume with. In TLS 1.3, OpenSSL takes this to mean stateful
  // tickets, and still sends them after each handshake, which Qt can't stop:
  // it gives OpenSSL's NumTickets command no server flag. They don't resume,
  // as Qt gives each server socket its own SSL_CTX and so its own session
  // cache, and a resumed session would name none of our keys, which
  // NetworkRemote refuses.
  conf.setSslOption(QSsl::SslOptionDisableSessionTickets, true);
  QList<QSslCipher> ciphers;
  for (const char* name : kCipherSuites) {
    const QSslCipher cipher(QString::fromLatin1(name), QSsl::TlsV1_3);
    if (!cipher.isNull()) ciphers << cipher;
  }
  if (!ciphers.isEmpty()) conf.setCiphers(ciphers);
  // Only these groups, not every one OpenSSL has.
  conf.setBackendConfigurationOption("Groups", groups);
  return conf;
}

// Whether Qt's TLS backend takes |groups|. Qt hands them to OpenSSL as a
// handshake starts, which fails there and then if OpenSSL doesn't know one,
// so this starts one on a loopback connection and sees whether it failed.
bool TakesGroups(const QByteArray& groups) {
  SslTcpServer server;
  if (!server.listen(QHostAddress::LocalHost)) return false;
  QTcpSocket client;
  client.connectToHost(QHostAddress::LocalHost, server.serverPort());
  if (!server.waitForNewConnection(5000)) return false;
  std::unique_ptr<QSslSocket> socket(
      qobject_cast<QSslSocket*>(server.nextPendingConnection()));
  if (!socket) return false;
  socket->setParent(nullptr);
  socket->setSslConfiguration(ConfigurationWithGroups(groups));
  bool failed = false;
  QObject::connect(socket.get(), &QSslSocket::errorOccurred,
                   [&failed]() { failed = true; });
  socket->startServerEncryption();
  const bool taken = !failed;
  socket->abort();
  return taken;
}

// Found out on the first handshake, on the thread the remote runs on.
const Lazy<QByteArray> groups([]() {
  QByteArray* chosen = new QByteArray(
      TakesGroups(kHybridGroups) ? kHybridGroups : kClassicalGroups);
  qLog(Debug) << "Remote TLS key exchange groups:" << *chosen;
  return chosen;
});

}  // namespace

bool Available() {
  return QSslSocket::supportsSsl() &&
         QSslSocket::isProtocolSupported(QSsl::TlsV1_3) &&
         QSslSocket::isFeatureSupported(QSsl::SupportedFeature::Psk);
}

QByteArray Groups() { return *groups; }

QSslConfiguration ServerConfiguration() {
  return ConfigurationWithGroups(Groups());
}

SslTcpServer::SslTcpServer(QObject* parent) : QTcpServer(parent) {}

void SslTcpServer::incomingConnection(qintptr descriptor) {
  QSslSocket* socket = new QSslSocket(this);
  if (!socket->setSocketDescriptor(descriptor)) {
    delete socket;
    return;
  }
  addPendingConnection(socket);
}

void StartServerHandshake(QSslSocket* socket, RemotePairing* pairing) {
  socket->setSslConfiguration(ServerConfiguration());

  QObject::connect(
      socket, &QSslSocket::preSharedKeyAuthenticationRequired, socket,
      [socket, pairing](QSslPreSharedKeyAuthenticator* authenticator) {
        remotekeys::Identity identity =
            remotekeys::ParseIdentity(authenticator->identity());
        socket->setProperty(kIdentityKindProperty, int(identity.kind));
        // An address that has failed to pair too often waits. Its handshake
        // fails as a wrong code's would.
        if (remotekeys::IsPairing(identity.kind) &&
            !pairing->PairingAllowedFrom(socket->peerAddress())) {
          return;
        }
        const QByteArray key = pairing->KeyFor(&identity);
        socket->setProperty(kIdentityIdProperty, identity.id);
        socket->setProperty(kIdentityNewSecretProperty, identity.new_secret);
        socket->setProperty(kIdentityRemovedProperty, identity.removed);
        // Leaving the key unset fails the handshake, which is all a client
        // with an unknown or refused key learns.
        if (!key.isEmpty()) authenticator->setPreSharedKey(key);
      });

  // Errors before the handshake finishes fail it. Afterwards the socket's
  // new owner deals with them.
  auto failed = [socket, pairing]() {
    if (socket->isEncrypted() ||
        socket->property(kHandshakeFailedProperty).toBool()) {
      return;
    }
    socket->setProperty(kHandshakeFailedProperty, true);
    const remotekeys::Identity identity = Identity(socket);
    qLog(Debug) << "TLS handshake from" << socket->peerAddress().toString()
                << "failed:" << socket->errorString();
    if (remotekeys::IsPairing(identity.kind)) {
      pairing->PairingHandshakeFailed(socket->peerAddress());
    }
    // Qt sends the TLS alert after this returns, and then closes the socket.
    // Aborting it here would lose the alert, and the alert is how a phone
    // tells a refused key, "not the Clementine it paired with", from a
    // connection that just dropped. The timer is in case it doesn't close.
    QObject::connect(socket, &QAbstractSocket::disconnected, socket,
                     &QObject::deleteLater);
    QTimer::singleShot(kFailedHandshakeCloseMsec, socket, [socket]() {
      socket->abort();
      socket->deleteLater();
    });
  };
  QObject::connect(socket, &QSslSocket::errorOccurred, socket, failed);
  // A client re-keying has proved it holds its new secret.
  QObject::connect(socket, &QSslSocket::encrypted, socket, [socket, pairing]() {
    pairing->HandshakeSucceeded(Identity(socket));
  });

  socket->startServerEncryption();
}

remotekeys::Identity Identity(const QSslSocket* socket) {
  remotekeys::Identity identity;
  identity.kind =
      remotekeys::KeyKind(socket->property(kIdentityKindProperty).toInt());
  identity.id = socket->property(kIdentityIdProperty).toString();
  identity.new_secret = socket->property(kIdentityNewSecretProperty).toBool();
  identity.removed = socket->property(kIdentityRemovedProperty).toBool();
  return identity;
}

}  // namespace remotetls
