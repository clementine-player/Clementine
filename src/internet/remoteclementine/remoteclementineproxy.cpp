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

#include "internet/remoteclementine/remoteclementineproxy.h"

#include <openssl/crypto.h>

#include <QHostAddress>
#include <QList>
#include <QMutexLocker>
#include <QPair>
#include <QRandomGenerator>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include "core/logging.h"
#include "internet/remoteclementine/tlspsksocket.h"
#include "networkremote/pairing/remotekeys.h"

namespace {

constexpr int kNonceByteLength = 16;
constexpr int kMaxHeadSize = 8 * 1024;
constexpr int kHeadTimeoutMsec = 10000;
constexpr qint64 kChunkSize = 64 * 1024;
constexpr qint64 kHighWaterMark = 256 * 1024;
constexpr int kMaxConcurrentSessions = 64;

QString GenerateSessionNonce() {
  QByteArray raw(kNonceByteLength, '\0');
  for (int i = 0; i < kNonceByteLength; ++i) {
    raw[i] = static_cast<char>(QRandomGenerator::system()->bounded(256));
  }
  return QString::fromLatin1(remotekeys::ToBase64Url(raw));
}

bool HasControlChars(const QByteArray& value) {
  for (char ch : value) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7f) return true;
  }
  return false;
}

bool IsValidHttpTokenChar(unsigned char c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
      (c >= '0' && c <= '9')) {
    return true;
  }
  switch (c) {
    case '!':
    case '#':
    case '$':
    case '%':
    case '&':
    case '\'':
    case '*':
    case '+':
    case '-':
    case '.':
    case '^':
    case '_':
    case '`':
    case '|':
    case '~':
      return true;
    default:
      return false;
  }
}

bool IsValidHeaderName(const QByteArray& name) {
  if (name.isEmpty()) return false;
  for (char ch : name) {
    if (!IsValidHttpTokenChar(static_cast<unsigned char>(ch))) return false;
  }
  return true;
}

bool IsValidHeaderValue(const QByteArray& value) {
  for (char ch : value) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '\t') continue;
    if (c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

bool IsStrippedHeader(const QByteArray& lower_name,
                      const QSet<QByteArray>& connection_tokens) {
  if (lower_name == "connection" || lower_name == "keep-alive" ||
      lower_name.startsWith("proxy-") || lower_name == "te" ||
      lower_name == "upgrade" || lower_name == "expect" ||
      lower_name == "transfer-encoding" || lower_name == "content-length") {
    return true;
  }
  return connection_tokens.contains(lower_name);
}

bool ConstantTimeEquals(const char* a, const char* b, int length) {
  unsigned char diff = 0;
  for (int i = 0; i < length; ++i) {
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  }
  return diff == 0;
}

void CleanseAndClear(QByteArray* secret) {
  if (!secret->isEmpty()) {
    OPENSSL_cleanse(secret->data(), static_cast<size_t>(secret->size()));
    secret->clear();
  }
}

}  // namespace

class RemoteClementineProxy::ProxySession : public QObject {
 public:
  ProxySession(RemoteClementineProxy* proxy, QTcpSocket* client,
               const QByteArray& expected_nonce)
      : QObject(proxy),
        proxy_(proxy),
        client_(client),
        head_timer_(new QTimer(this)),
        expected_nonce_(expected_nonce) {
    client_->setParent(this);
    client_->setReadBufferSize(kMaxHeadSize + 4);
    client_->setSocketOption(QAbstractSocket::LowDelayOption, 1);

    head_timer_->setSingleShot(true);
    connect(head_timer_, &QTimer::timeout, this, [this]() {
      if (!head_parsed_) {
        WriteHttpError(408, "Request Timeout");
      }
    });

    connect(client_, &QIODevice::readyRead, this,
            [this]() { OnClientReadyRead(); });
    connect(client_, &QIODevice::bytesWritten, this,
            [this](qint64) { PumpUpstreamToClient(); });
    connect(client_, &QTcpSocket::disconnected, this,
            [this]() { OnClientDisconnected(); });
    connect(client_, &QAbstractSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError err) {
              if (err != QAbstractSocket::RemoteHostClosedError) {
                AbortAndFinish();
              }
            });
  }

  void Start() {
    if (finished_) return;
    head_timer_->start(kHeadTimeoutMsec);
    if (client_->bytesAvailable() > 0) {
      OnClientReadyRead();
    }
  }

  ~ProxySession() override {
    if (proxy_) proxy_->sessions_.remove(this);
    if (upstream_) {
      upstream_->disconnect(this);
      upstream_->Abort();
    }
    if (client_) {
      client_->disconnect(this);
      client_->abort();
      client_->setParent(nullptr);
      client_->deleteLater();
      client_ = nullptr;
    }
  }

  void ForceClose() {
    proxy_ = nullptr;
    finished_ = true;
    head_timer_->stop();
    if (upstream_) {
      upstream_->disconnect(this);
      upstream_->Abort();
    }
    if (client_) {
      client_->disconnect(this);
      client_->abort();
    }
    deleteLater();
  }

  void AbortAndFinish() {
    if (finished_) return;
    finished_ = true;
    head_timer_->stop();
    if (upstream_) {
      upstream_->disconnect(this);
      upstream_->Abort();
    }
    if (client_) {
      client_->disconnect(this);
      client_->abort();
    }
    deleteLater();
  }

  void WriteHttpError(int code, const char* reason) {
    if (finished_) return;
    finished_ = true;
    head_timer_->stop();
    if (upstream_) {
      upstream_->disconnect(this);
      upstream_->Abort();
    }
    if (!client_ || client_->state() == QAbstractSocket::UnconnectedState) {
      deleteLater();
      return;
    }

    const QByteArray body = QByteArray(reason) + "\n";
    const QByteArray response = QStringLiteral(
                                    "HTTP/1.1 %1 %2\r\n"
                                    "Content-Type: text/plain\r\n"
                                    "Content-Length: %3\r\n"
                                    "Connection: close\r\n\r\n")
                                    .arg(code)
                                    .arg(QLatin1String(reason))
                                    .arg(body.size())
                                    .toLatin1() +
                                body;

    client_->disconnect(this);
    connect(client_, &QTcpSocket::disconnected, this, &QObject::deleteLater);
    QTimer::singleShot(kHeadTimeoutMsec, this, [this]() {
      if (client_) client_->abort();
      deleteLater();
    });
    client_->write(response);
    client_->disconnectFromHost();
  }

 private:
  void OnClientReadyRead() {
    if (finished_ || head_parsed_) return;

    const QByteArray peeked = client_->peek(kMaxHeadSize + 4);
    const int head_end = peeked.indexOf("\r\n\r\n");

    // Reject bare LF or bare CR anywhere in the request head immediately
    // (prevents smuggling and avoids hanging on pure-LF input).
    const int scan_limit = (head_end == -1) ? peeked.size() : head_end;
    for (int i = 0; i < scan_limit; ++i) {
      if (peeked[i] == '\n' && (i == 0 || peeked[i - 1] != '\r')) {
        WriteHttpError(400, "Bad Request");
        return;
      }
      if (peeked[i] == '\r' && (i + 1 < scan_limit && peeked[i + 1] != '\n')) {
        WriteHttpError(400, "Bad Request");
        return;
      }
    }

    if (head_end == -1) {
      if (peeked.size() > kMaxHeadSize) {
        WriteHttpError(431, "Request Header Fields Too Large");
      }
      return;
    }

    head_parsed_ = true;
    head_timer_->stop();
    const QByteArray raw_head = client_->read(head_end + 4);
    const QByteArray head_block = raw_head.left(head_end);

    QList<QByteArray> lines;
    int pos = 0;
    while (pos <= head_block.size()) {
      const int crlf = head_block.indexOf("\r\n", pos);
      if (crlf == -1) {
        lines.append(head_block.mid(pos));
        break;
      }
      lines.append(head_block.mid(pos, crlf - pos));
      pos = crlf + 2;
    }
    if (lines.isEmpty() || lines[0].isEmpty()) {
      WriteHttpError(400, "Bad Request");
      return;
    }

    const QByteArray& request_line = lines[0];
    if (request_line.contains('\r') || request_line.contains('\n') ||
        request_line.contains('\0')) {
      WriteHttpError(400, "Bad Request");
      return;
    }
    const QList<QByteArray> parts = request_line.split(' ');
    if (parts.size() != 3 || parts[2].size() != 8 ||
        !parts[2].startsWith("HTTP/1.") || parts[2][7] < '0' ||
        parts[2][7] > '9') {
      WriteHttpError(400, "Bad Request");
      return;
    }

    // Parse and validate every header line (reject bare CR/LF, obs-fold, and
    // invalid header syntax) before forwarding.
    QList<QPair<QByteArray, QByteArray>> parsed_headers;
    QSet<QByteArray> connection_tokens;
    for (int i = 1; i < lines.size(); ++i) {
      const QByteArray& line = lines[i];
      if (line.isEmpty() || line.contains('\r') || line.contains('\n') ||
          line.contains('\0')) {
        WriteHttpError(400, "Bad Request");
        return;
      }
      // Reject obsolete line folding (obs-fold).
      if (line[0] == ' ' || line[0] == '\t') {
        WriteHttpError(400, "Bad Request");
        return;
      }
      const int colon = line.indexOf(':');
      if (colon <= 0) {
        WriteHttpError(400, "Bad Request");
        return;
      }
      const QByteArray name = line.left(colon);
      const QByteArray value = line.mid(colon + 1).trimmed();
      if (!IsValidHeaderName(name) || !IsValidHeaderValue(value)) {
        WriteHttpError(400, "Bad Request");
        return;
      }
      const QByteArray lower_name = name.toLower();
      if (lower_name == "connection") {
        for (const QByteArray& token : value.split(',')) {
          const QByteArray trimmed = token.trimmed().toLower();
          if (!trimmed.isEmpty()) connection_tokens.insert(trimmed);
        }
      }
      parsed_headers.append(qMakePair(name, value));
    }

    const QByteArray& method = parts[0];
    const QByteArray& target = parts[1];
    const QByteArray& version = parts[2];

    if (method != "GET" && method != "HEAD") {
      WriteHttpError(403, "Forbidden");
      return;
    }

    if (HasControlChars(target)) {
      WriteHttpError(403, "Forbidden");
      return;
    }

    // Target must begin with /<session_nonce>/...
    const int prefix_len = 1 + expected_nonce_.size();
    if (expected_nonce_.isEmpty() || target.size() <= prefix_len ||
        target[0] != '/' || target[prefix_len] != '/' ||
        !ConstantTimeEquals(target.constData() + 1, expected_nonce_.constData(),
                            expected_nonce_.size())) {
      WriteHttpError(403, "Forbidden");
      return;
    }

    // Strip /<session_nonce>, preserving the leading '/' of the server path
    // and any query string.
    const QByteArray stripped_target = target.mid(prefix_len);
    const int question = stripped_target.indexOf('?');
    const QByteArray stripped_path =
        (question == -1) ? stripped_target : stripped_target.left(question);

    if (!proxy_ ||
        !proxy_->allowed_paths_.contains(QString::fromUtf8(stripped_path))) {
      WriteHttpError(404, "Not Found");
      return;
    }

    if (proxy_->upstream_host_.isEmpty() || proxy_->upstream_port_ == 0 ||
        proxy_->device_secret_.size() != remotekeys::kKeySize) {
      WriteHttpError(503, "Service Unavailable");
      return;
    }

    // Rebuild the HTTP/1.x request head from validated header lines, stripping
    // hop-by-hop and body-framing headers and forcing Connection: close.
    rewritten_head_.clear();
    rewritten_head_ += method + ' ' + stripped_target + ' ' + version + "\r\n";
    for (const QPair<QByteArray, QByteArray>& header : parsed_headers) {
      if (IsStrippedHeader(header.first.toLower(), connection_tokens)) {
        continue;
      }
      rewritten_head_ += header.first + ": " + header.second + "\r\n";
    }
    rewritten_head_ += "Connection: close\r\n\r\n";

    StartUpstream();
  }

  void StartUpstream() {
    upstream_ = new TlsPskSocket(this);
    connect(upstream_, &TlsPskSocket::Encrypted, this, [this](const QString&) {
      if (finished_) return;
      upstream_->Write(rewritten_head_);
      rewritten_head_.clear();
    });
    connect(upstream_, &TlsPskSocket::ReadyRead, this,
            [this]() { PumpUpstreamToClient(); });
    connect(upstream_, &TlsPskSocket::Disconnected, this, [this]() {
      if (finished_) return;
      upstream_closed_ = true;
      PumpUpstreamToClient();
    });
    connect(upstream_, &TlsPskSocket::ErrorOccurred, this,
            [this](TlsPskSocket::Error, const QString& message) {
              if (finished_) return;
              qLog(Warning)
                  << "Remote Clementine proxy upstream error:" << message;
              if (!wrote_any_response_) {
                WriteHttpError(502, "Bad Gateway");
              } else {
                AbortAndFinish();
              }
            });

    const QByteArray identity =
        remotekeys::NewDeviceIdentity(proxy_->device_secret_);
    const QByteArray psk = remotekeys::DevicePsk(proxy_->device_secret_);
    upstream_->ConnectToHost(proxy_->upstream_host_, proxy_->upstream_port_,
                             identity, psk);
  }

  void PumpUpstreamToClient() {
    if (finished_ || !client_) return;

    while (upstream_ && upstream_->BytesAvailable() > 0 &&
           client_->bytesToWrite() < kHighWaterMark) {
      const QByteArray chunk = upstream_->Read(kChunkSize);
      if (chunk.isEmpty()) break;
      if (client_->write(chunk) == -1) {
        AbortAndFinish();
        return;
      }
      wrote_any_response_ = true;
    }

    if (upstream_closed_ && (!upstream_ || upstream_->BytesAvailable() == 0)) {
      if (!wrote_any_response_) {
        WriteHttpError(502, "Bad Gateway");
      } else {
        finished_ = true;
        if (upstream_) {
          upstream_->disconnect(this);
          upstream_->Abort();
        }
        client_->disconnectFromHost();
        if (client_->state() == QAbstractSocket::UnconnectedState) {
          deleteLater();
        }
      }
    }
  }

  void OnClientDisconnected() {
    if (upstream_) {
      upstream_->disconnect(this);
      upstream_->Abort();
    }
    finished_ = true;
    deleteLater();
  }

  RemoteClementineProxy* proxy_;
  QTcpSocket* client_;
  TlsPskSocket* upstream_ = nullptr;
  QTimer* head_timer_;
  QByteArray expected_nonce_;
  QByteArray rewritten_head_;
  bool head_parsed_ = false;
  bool upstream_closed_ = false;
  bool wrote_any_response_ = false;
  bool finished_ = false;
};

RemoteClementineProxy::RemoteClementineProxy(QObject* parent)
    : QObject(parent), server_(new QTcpServer(this)) {
  connect(server_, &QTcpServer::newConnection, this,
          &RemoteClementineProxy::OnNewConnection);
}

RemoteClementineProxy::~RemoteClementineProxy() {
  Stop();
  ClearUpstream();
}

bool RemoteClementineProxy::Start() {
  if (server_->isListening()) return true;

  if (!server_->listen(QHostAddress::LocalHost, 0)) {
    qLog(Warning) << "Failed to start Remote Clementine proxy:"
                  << server_->errorString();
    return false;
  }

  const QString nonce = GenerateSessionNonce();
  const quint16 bound_port = server_->serverPort();
  {
    QMutexLocker locker(&state_mutex_);
    running_ = true;
    port_ = bound_port;
    session_nonce_ = nonce;
  }

  qLog(Debug) << "Remote Clementine proxy listening on 127.0.0.1:"
              << bound_port;
  return true;
}

void RemoteClementineProxy::Stop() {
  CloseAllSessions();
  if (server_->isListening()) {
    server_->close();
  }
  QMutexLocker locker(&state_mutex_);
  running_ = false;
  port_ = 0;
  session_nonce_.clear();
}

bool RemoteClementineProxy::IsRunning() const {
  QMutexLocker locker(&state_mutex_);
  return running_;
}

quint16 RemoteClementineProxy::port() const {
  QMutexLocker locker(&state_mutex_);
  return port_;
}

void RemoteClementineProxy::SetUpstream(const QString& host, quint16 port,
                                        const QByteArray& device_secret) {
  upstream_host_ = host;
  upstream_port_ = port;
  CleanseAndClear(&device_secret_);
  device_secret_ = device_secret;
}

void RemoteClementineProxy::ClearUpstream() {
  CloseAllSessions();
  upstream_host_.clear();
  upstream_port_ = 0;
  CleanseAndClear(&device_secret_);
}

void RemoteClementineProxy::AllowPath(const QString& server_path) {
  if (server_path.isEmpty() || !server_path.startsWith(QLatin1Char('/'))) {
    return;
  }
  const int question = server_path.indexOf(QLatin1Char('?'));
  const QString path_only =
      (question == -1) ? server_path : server_path.left(question);
  allowed_paths_.insert(path_only);
}

void RemoteClementineProxy::ClearAllowedPaths() { allowed_paths_.clear(); }

QUrl RemoteClementineProxy::UrlForPath(const QString& server_path) const {
  if (server_path.isEmpty() || !server_path.startsWith(QLatin1Char('/'))) {
    return QUrl();
  }

  bool is_running = false;
  quint16 bound_port = 0;
  QString nonce;
  {
    QMutexLocker locker(&state_mutex_);
    is_running = running_;
    bound_port = port_;
    nonce = session_nonce_;
  }
  if (!is_running || bound_port == 0 || nonce.isEmpty()) {
    return QUrl();
  }

  QUrl url;
  url.setScheme(QStringLiteral("http"));
  url.setHost(QStringLiteral("127.0.0.1"));
  url.setPort(bound_port);

  const int question = server_path.indexOf(QLatin1Char('?'));
  if (question == -1) {
    const QString full_path = QStringLiteral("/") + nonce + server_path;
    url.setPath(full_path);
  } else {
    const QString full_path =
        QStringLiteral("/") + nonce + server_path.left(question);
    url.setPath(full_path);
    url.setQuery(server_path.mid(question + 1));
  }
  return url;
}

void RemoteClementineProxy::OnNewConnection() {
  QByteArray expected_nonce;
  {
    QMutexLocker locker(&state_mutex_);
    expected_nonce = session_nonce_.toLatin1();
  }

  while (QTcpSocket* client = server_->nextPendingConnection()) {
    if (!client->peerAddress().isLoopback()) {
      qLog(Warning) << "Rejecting non-loopback proxy connection from"
                    << client->peerAddress().toString();
      client->abort();
      client->deleteLater();
      continue;
    }

    ProxySession* session = new ProxySession(this, client, expected_nonce);
    sessions_.insert(session);
    if (sessions_.size() > kMaxConcurrentSessions) {
      session->WriteHttpError(503, "Service Unavailable");
      continue;
    }
    session->Start();
  }
}

void RemoteClementineProxy::CloseAllSessions() {
  const QList<ProxySession*> active = sessions_.values();
  sessions_.clear();
  for (ProxySession* session : active) {
    session->ForceClose();
  }
}
