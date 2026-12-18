// Serves refserver.sh's ports with Qt's TLS (QSslServer), so a reference client can find what
// Clementine's own TLS stack can do. Prints one "QTLSPROBE {json}" line per event.
//
//   qtlsprobe CERT_DIR
//
// CERT_DIR holds the certificates and keys refserver.sh makes (ecdsa.crt/.key etc.).

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSslCertificate>
#include <QSslCipher>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslPreSharedKeyAuthenticator>
#include <QSslServer>
#include <QSslSocket>
#include <QTextStream>
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QSslKeyingMaterial>
#endif
#ifdef TLSPROBE_OPENSSL
#include <openssl/evp.h>
#include <openssl/pem.h>
#endif

namespace {

const QByteArray kExporterLabel = "EXPORTER-clementine-probe";

void Emit(QJsonObject o) {
  o["qt"] = qVersion();
  QTextStream(stdout) << "QTLSPROBE "
                      << QJsonDocument(o).toJson(QJsonDocument::Compact) << "\n";
  QTextStream(stdout).flush();
}

QByteArray Psk() {
  QByteArray k;
  for (int i = 0; i < 32; ++i) k.append(char(i));
  return k;
}

struct Case {
  quint16 port;
  QString name;
  QString groups;     // SSL_CONF "Groups", empty for the default.
  QString cert;       // Name of the certificate in CERT_DIR, empty for none (PSK).
  bool via_ssl_conf;  // Load the certificate through SSL_CONF rather than QSslKey.
  bool tls13_only;
  bool psk;
  bool www;
};

class Probe : public QObject {
 public:
  explicit Probe(const QString& cert_dir) : cert_dir_(cert_dir) {}

  void Start(const Case& c) {
    QSslConfiguration conf = QSslConfiguration::defaultConfiguration();
    conf.setPeerVerifyMode(QSslSocket::VerifyNone);
    conf.setProtocol(c.tls13_only ? QSsl::TlsV1_3OrLater
                                  : (c.psk ? QSsl::TlsV1_2 : QSsl::SecureProtocols));
    QJsonObject setup{{"event", "setup"}, {"case", c.name}, {"port", c.port}};
    if (!c.groups.isEmpty()) conf.setBackendConfigurationOption("Groups", c.groups);
    if (!c.cert.isEmpty()) {
      const QString crt = cert_dir_ + "/" + c.cert + ".crt";
      const QString key = cert_dir_ + "/" + c.cert + ".key";
      // fromData rather than fromPath, which found nothing on Windows.
      QFile cf(crt);
      if (!cf.open(QIODevice::ReadOnly)) setup["cert_open_error"] = cf.errorString();
      const QList<QSslCertificate> certs = QSslCertificate::fromData(cf.readAll());
      setup["qsslcertificate_parses"] = !certs.isEmpty() && !certs.first().isNull();
      setup["qsslcertificate_frompath"] = !QSslCertificate::fromPath(crt).isEmpty();
      QFile kf(key);
      if (!kf.open(QIODevice::ReadOnly)) setup["key_open_error"] = kf.errorString();
      const QByteArray key_pem = kf.readAll();
      QSslKey qkey;
      for (QSsl::KeyAlgorithm a : {QSsl::Ec, QSsl::Rsa, QSsl::Dsa}) {
        qkey = QSslKey(key_pem, a);
        if (!qkey.isNull()) break;
      }
      setup["qsslkey_parses"] = !qkey.isNull();
      if (c.via_ssl_conf) {
        // QSslKey only parses RSA, DSA, EC and DH keys, and Qt's SSL_CONF commands can't load
        // certificates (no SSL_CONF_FLAG_CERTIFICATE). Others go in as an opaque EVP_PKEY.
#ifdef TLSPROBE_OPENSSL
        if (qkey.isNull()) {
          BIO* bio = BIO_new_mem_buf(key_pem.constData(), int(key_pem.size()));
          EVP_PKEY* pkey = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
          BIO_free(bio);
          setup["opaque_key_loaded"] = pkey != nullptr;
          if (pkey) qkey = QSslKey(Qt::HANDLE(pkey), QSsl::PrivateKey);
          setup["opaque_qsslkey_valid"] = !qkey.isNull();
        }
#else
        setup["opaque_key_loaded"] = "not-built";
#endif
        if (!certs.isEmpty()) conf.setLocalCertificate(certs.first());
        conf.setPrivateKey(qkey);
      } else {
        if (!certs.isEmpty()) conf.setLocalCertificate(certs.first());
        conf.setPrivateKey(qkey);
      }
    }
    if (c.psk && !c.tls13_only) {
      QList<QSslCipher> ciphers;
      for (const char* n : {"PSK-AES128-GCM-SHA256", "PSK-AES256-GCM-SHA384",
                            "PSK-CHACHA20-POLY1305"}) {
        QSslCipher ci(QString::fromLatin1(n));
        if (!ci.isNull()) ciphers << ci;
      }
      setup["psk12_ciphers"] = int(ciphers.size());
      conf.setCiphers(ciphers);
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    conf.setKeyingMaterial({QSslKeyingMaterial(kExporterLabel, 32)});
#endif
    auto* server = new QSslServer(this);
    server->setSslConfiguration(conf);
    server->setHandshakeTimeout(10000);
    const Case cc = c;
    connect(server, &QSslServer::preSharedKeyAuthenticationRequired, this,
            [cc](QSslSocket*, QSslPreSharedKeyAuthenticator* auth) {
              Emit({{"event", "psk_callback"}, {"case", cc.name},
                    {"identity", QString::fromUtf8(auth->identity())}});
              if (auth->identity() == "clementine") auth->setPreSharedKey(Psk());
            });
    connect(server, &QSslServer::errorOccurred, this,
            [cc](QSslSocket* s, QAbstractSocket::SocketError) {
              Emit({{"event", "error"}, {"case", cc.name}, {"error", s->errorString()}});
            });
    connect(server, &QSslServer::handshakeInterruptedOnError, this,
            [cc](QSslSocket*, const QSslError& e) {
              Emit({{"event", "handshake_error"}, {"case", cc.name}, {"error", e.errorString()}});
            });
    connect(server, &QSslServer::pendingConnectionAvailable, this, [this, server, cc]() {
      while (QTcpSocket* t = server->nextPendingConnection()) {
        auto* s = static_cast<QSslSocket*>(t);
        Encrypted(s, cc);
      }
    });
    setup["listening"] = server->listen(QHostAddress::Any, c.port);
    if (!server->isListening()) setup["listen_error"] = server->errorString();
    Emit(setup);
  }

 private:
  void Encrypted(QSslSocket* s, const Case& c) {
    QSslConfiguration conf = s->sslConfiguration();
    QJsonObject o{{"event", "connected"}, {"case", c.name}, {"port", c.port},
                  {"protocol", int(s->sessionProtocol())},
                  {"cipher", s->sessionCipher().name()}};
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    QList<QSslKeyingMaterial> km = conf.takeKeyingMaterial();
    o["exporter"] = km.isEmpty() ? QString() : QString::fromLatin1(km.first().value().toHex().toUpper());
    s->setSslConfiguration(conf);
#else
    o["exporter"] = "unsupported-qt";
#endif
    Emit(o);
    connect(s, &QSslSocket::readyRead, s, [s, c, o]() {
      s->readAll();
      if (c.www) {
        QByteArray page = "HTTP/1.0 200 ok\r\nContent-type: text/plain\r\n\r\n";
        page += "Protocol: " + QByteArray::number(o["protocol"].toInt()) + "\n";
        page += "Cipher: " + o["cipher"].toString().toLatin1() + "\n";
        page += "Exporter: " + o["exporter"].toString().toLatin1() + "\n";
        s->write(page);
        s->disconnectFromHost();
      }
    });
    connect(s, &QSslSocket::disconnected, s, &QObject::deleteLater);
  }

  QString cert_dir_;
};

}  // namespace

int main(int argc, char** argv) {
  QCoreApplication app(argc, argv);
  if (argc < 2) {
    QTextStream(stderr) << "usage: qtlsprobe CERT_DIR\n";
    return 2;
  }
  QJsonArray backends;
  for (const QString& b : QSslSocket::availableBackends()) backends << b;
  Emit({{"event", "environment"},
        {"backends", backends},
        {"active_backend", QSslSocket::activeBackend()},
        {"library", QSslSocket::sslLibraryVersionString()},
        {"library_build", QSslSocket::sslLibraryBuildVersionString()},
        {"psk_feature", QSslSocket::isFeatureSupported(QSsl::SupportedFeature::Psk)},
        {"tls13", QSslSocket::isProtocolSupported(QSsl::TlsV1_3)}});

  Probe probe(QString::fromLocal8Bit(argv[1]));
  const QString all =
      "X25519MLKEM768:SecP256r1MLKEM768:SecP384r1MLKEM1024:MLKEM1024:MLKEM768:MLKEM512:"
      "X25519:secp256r1:secp384r1";
  QList<Case> cases = {
      {4400, "baseline", all, "ecdsa", false, false, false, true},
      // A server that sets no groups: what Clementine gets without asking.
      {4409, "default-groups", "", "ecdsa", false, true, false, true},
  };
  const QStringList groups = {"X25519MLKEM768", "SecP256r1MLKEM768", "SecP384r1MLKEM1024",
                              "MLKEM512",       "MLKEM768",          "MLKEM1024",
                              "X25519",         "secp256r1"};
  for (int i = 0; i < groups.size(); ++i)
    cases << Case{quint16(4401 + i), "group-" + groups[i], groups[i], "ecdsa", false, true, false, true};
  const QStringList certs = {"ecdsa", "rsa", "ed25519", "mldsa44", "mldsa65", "mldsa87"};
  for (int i = 0; i < certs.size(); ++i)
    cases << Case{quint16(4411 + i), "cert-" + certs[i], "", certs[i], true, true, false, true};
  // The same through Qt's own certificate and key classes, for the types they take.
  cases << Case{4417, "cert-ecdsa-qsslkey", "", "ecdsa", false, true, false, true}
        << Case{4418, "cert-rsa-qsslkey", "", "rsa", false, true, false, true};
  cases << Case{4421, "psk13", "X25519MLKEM768:MLKEM1024:X25519:secp256r1", "", false, true, true, true}
        << Case{4422, "psk12", "", "", false, false, true, true}
        << Case{4423, "psk13-mlkem1024", "MLKEM1024", "", false, true, true, true}
        << Case{4430, "exporter", "", "ecdsa", false, true, false, false};
  for (const Case& c : cases) probe.Start(c);
  return app.exec();
}
