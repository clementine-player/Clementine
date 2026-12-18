// TLS 1.3 PSK front end, as Clementine would be: accepts TLS with the probe's PSK and pipes the
// decrypted bytes to a plain TCP upstream (rangeserver.py).
//
//   pskproxy LISTEN_PORT UPSTREAM_PORT [GROUPS]
//
// Prints one "PSKPROXY {json}" line per connection.

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslPreSharedKeyAuthenticator>
#include <QSslServer>
#include <QSslSocket>
#include <QTcpSocket>
#include <QTextStream>

namespace {

void Emit(const QJsonObject& o) {
  QTextStream(stdout) << "PSKPROXY " << QJsonDocument(o).toJson(QJsonDocument::Compact) << "\n";
}

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  if (argc < 3) {
    QTextStream(stderr) << "usage: pskproxy LISTEN_PORT UPSTREAM_PORT [GROUPS]\n";
    return 2;
  }
  const quint16 listen_port = quint16(QByteArray(argv[1]).toUInt());
  const quint16 upstream_port = quint16(QByteArray(argv[2]).toUInt());
  QByteArray psk;
  for (int i = 0; i < 32; ++i) psk.append(char(i));

  QSslConfiguration conf = QSslConfiguration::defaultConfiguration();
  conf.setProtocol(QSsl::TlsV1_3OrLater);
  conf.setPeerVerifyMode(QSslSocket::VerifyNone);
  if (argc > 3) conf.setBackendConfigurationOption("Groups", QString::fromLocal8Bit(argv[3]));

  QSslServer server;
  server.setSslConfiguration(conf);
  QObject::connect(&server, &QSslServer::preSharedKeyAuthenticationRequired, &server,
                   [psk](QSslSocket*, QSslPreSharedKeyAuthenticator* auth) {
                     if (auth->identity() == "clementine") auth->setPreSharedKey(psk);
                   });
  QObject::connect(&server, &QSslServer::errorOccurred, &server,
                   [](QSslSocket* s, QAbstractSocket::SocketError) {
                     Emit({{"event", "error"}, {"error", s->errorString()}});
                   });
  QObject::connect(&server, &QSslServer::pendingConnectionAvailable, &server, [&]() {
    while (QTcpSocket* t = server.nextPendingConnection()) {
      auto* tls = static_cast<QSslSocket*>(t);
      Emit({{"event", "connected"}, {"cipher", tls->sessionCipher().name()},
            {"protocol", int(tls->sessionProtocol())}});
      auto* up = new QTcpSocket(tls);
      up->connectToHost(QHostAddress::LocalHost, upstream_port);
      QObject::connect(up, &QTcpSocket::connected, tls, [tls, up]() {
        if (tls->bytesAvailable()) up->write(tls->readAll());
      });
      QObject::connect(tls, &QSslSocket::readyRead, up, [tls, up]() {
        if (up->state() == QAbstractSocket::ConnectedState) up->write(tls->readAll());
      });
      QObject::connect(up, &QTcpSocket::readyRead, tls, [tls, up]() { tls->write(up->readAll()); });
      QObject::connect(up, &QTcpSocket::disconnected, tls, [tls]() { tls->disconnectFromHost(); });
      QObject::connect(tls, &QSslSocket::disconnected, up, [up]() { up->disconnectFromHost(); });
      QObject::connect(tls, &QSslSocket::disconnected, tls, &QObject::deleteLater);
    }
  });
  if (!server.listen(QHostAddress::Any, listen_port)) {
    Emit({{"event", "listen_error"}, {"error", server.errorString()}});
    return 1;
  }
  Emit({{"event", "listening"}, {"port", listen_port}, {"upstream", upstream_port},
        {"library", QSslSocket::sslLibraryVersionString()}, {"qt", qVersion()}});
  return app.exec();
}
