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

#include "internet/remoteclementine/tlspsksocket.h"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/obj_mac.h>
#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <QMetaObject>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>

#include "core/logging.h"

namespace {

constexpr char kCipherSuite[] = "TLS_CHACHA20_POLY1305_SHA256";
constexpr char kHybridGroups[] = "X25519MLKEM768:X25519";
constexpr char kClassicalGroups[] = "X25519";

// Upper bound on plaintext buffered in memory before pausing TCP reads so a
// slow consumer exerts backpressure onto the remote peer.
constexpr qint64 kMaxReadBufferSize = 256 * 1024;
constexpr int kIoChunkSize = 16 * 1024;
constexpr int kWriteChunkSize = 64 * 1024;

QString LastOpenSslError() {
  QStringList parts;
  unsigned long code = 0;
  while ((code = ERR_get_error()) != 0) {
    char buf[256];
    ERR_error_string_n(code, buf, sizeof(buf));
    parts << QString::fromLatin1(buf);
  }
  if (parts.isEmpty()) return QStringLiteral("TLS error");
  return parts.join(QStringLiteral("; "));
}

void CleanseAndClear(QByteArray* data) {
  if (!data->isEmpty()) {
    OPENSSL_cleanse(data->data(), static_cast<size_t>(data->size()));
    data->clear();
  }
}

}  // namespace

struct TlsPskSocket::SslState {
  SSL_CTX* ctx = nullptr;
  SSL* ssl = nullptr;
  // Owned by |ssl| after SSL_set_bio().
  BIO* rbio = nullptr;
  BIO* wbio = nullptr;

  ~SslState() {
    if (ssl) SSL_free(ssl);
    if (ctx) SSL_CTX_free(ctx);
  }

  static int RejectServerCertificate(int /*preverify_ok*/,
                                     X509_STORE_CTX* /*ctx*/) {
    // External PSK is the sole authentication mechanism; never accept a
    // certificate-based TLS handshake fallback.
    return 0;
  }

  static void MsgCallback(int write_p, int /*version*/, int content_type,
                          const void* /*buf*/, size_t /*len*/, SSL* ssl,
                          void* /*arg*/) {
    if (write_p || content_type != SSL3_RT_ALERT) return;
    TlsPskSocket* self = static_cast<TlsPskSocket*>(SSL_get_app_data(ssl));
    if (self) self->received_tls_alert_ = true;
  }

  static int UseSessionCallback(SSL* ssl, const EVP_MD* md,
                                const unsigned char** id, size_t* id_length,
                                SSL_SESSION** session) {
    TlsPskSocket* self = static_cast<TlsPskSocket*>(SSL_get_app_data(ssl));
    if (!self || self->identity_.isEmpty() || self->psk_.isEmpty()) {
      *session = nullptr;
      return 1;
    }

    // TLS_CHACHA20_POLY1305_SHA256 (0x13, 0x03): the hash the PSK is bound to.
    static const unsigned char kChaCha20Poly1305Sha256[] = {0x13, 0x03};
    const SSL_CIPHER* cipher = SSL_CIPHER_find(ssl, kChaCha20Poly1305Sha256);
    if (!cipher || (md && md != SSL_CIPHER_get_handshake_digest(cipher))) {
      *session = nullptr;
      return 1;
    }

    SSL_SESSION* s = SSL_SESSION_new();
    if (!s) return 0;
    if (SSL_SESSION_set1_master_key(
            s, reinterpret_cast<const unsigned char*>(self->psk_.constData()),
            static_cast<size_t>(self->psk_.size())) != 1 ||
        SSL_SESSION_set_cipher(s, cipher) != 1 ||
        SSL_SESSION_set_protocol_version(s, TLS1_3_VERSION) != 1 ||
        SSL_SESSION_set_max_early_data(s, 0) != 1) {
      SSL_SESSION_free(s);
      return 0;
    }

    *session = s;
    *id = reinterpret_cast<const unsigned char*>(self->identity_.constData());
    *id_length = static_cast<size_t>(self->identity_.size());
    return 1;
  }
};

TlsPskSocket::TlsPskSocket(QObject* parent)
    : QObject(parent),
      tcp_(new QTcpSocket(this)),
      connect_timer_(new QTimer(this)) {
  tcp_->setReadBufferSize(kMaxReadBufferSize);

  connect_timer_->setSingleShot(true);
  connect(connect_timer_, &QTimer::timeout, this,
          &TlsPskSocket::OnConnectTimeout);

  connect(tcp_, &QTcpSocket::connected, this, &TlsPskSocket::OnTcpConnected);
  connect(tcp_, &QIODevice::readyRead, this, &TlsPskSocket::OnTcpReadyRead);
  connect(tcp_, &QIODevice::bytesWritten, this,
          &TlsPskSocket::OnTcpBytesWritten);
  connect(tcp_, &QTcpSocket::disconnected, this,
          &TlsPskSocket::OnTcpDisconnected);
  connect(tcp_, &QAbstractSocket::errorOccurred, this,
          &TlsPskSocket::OnTcpErrorOccurred);
}

TlsPskSocket::~TlsPskSocket() {
  connect_timer_->stop();
  if (tcp_) {
    tcp_->disconnect(this);
    tcp_->abort();
    tcp_->setParent(nullptr);
    tcp_->deleteLater();
    tcp_ = nullptr;
  }
  ResetSsl();
  CleanseAndClear(&psk_);
  identity_.clear();
}

void TlsPskSocket::ConnectToHost(const QString& host, quint16 port,
                                 const QByteArray& identity,
                                 const QByteArray& psk, int timeout_msec) {
  Abort();

  identity_ = identity;
  psk_ = psk;
  negotiated_group_.clear();
  read_buffer_.clear();
  write_buffer_.clear();
  received_tls_alert_ = false;
  closing_ = false;
  pump_scheduled_ = false;

  QString ssl_error;
  if (!InitSsl(&ssl_error)) {
    qLog(Warning) << "Failed to initialize TLS 1.3 PSK client:" << ssl_error;
    state_ = State::Closed;
    QMetaObject::invokeMethod(
        this,
        [this, ssl_error]() {
          emit ErrorOccurred(Error::ConnectFailed, ssl_error);
        },
        Qt::QueuedConnection);
    return;
  }

  state_ = State::ConnectingTcp;
  if (timeout_msec > 0) {
    connect_timer_->start(timeout_msec);
  }
  tcp_->connectToHost(host, port);
}

qint64 TlsPskSocket::Write(const QByteArray& data) {
  if (state_ == State::Idle || state_ == State::Closed || closing_) {
    return -1;
  }
  if (data.isEmpty()) return 0;

  write_buffer_.append(data);
  if (state_ == State::Encrypted) {
    FlushPlaintext();
  }
  return data.size();
}

QByteArray TlsPskSocket::ReadAll() {
  if (read_buffer_.isEmpty()) return QByteArray();
  QByteArray out = read_buffer_;
  read_buffer_.clear();
  SchedulePumpIfReadable();
  return out;
}

QByteArray TlsPskSocket::Read(qint64 max_size) {
  if (max_size <= 0 || read_buffer_.isEmpty()) return QByteArray();
  const qsizetype count =
      qMin<qint64>(max_size, static_cast<qint64>(read_buffer_.size()));
  QByteArray out = read_buffer_.left(count);
  read_buffer_.remove(0, count);
  SchedulePumpIfReadable();
  return out;
}

qint64 TlsPskSocket::BytesAvailable() const { return read_buffer_.size(); }

qint64 TlsPskSocket::BytesToWrite() const {
  qint64 total = write_buffer_.size() + tcp_->bytesToWrite();
  if (ssl_ && ssl_->wbio) {
    const int pending = BIO_pending(ssl_->wbio);
    if (pending > 0) total += pending;
  }
  return total;
}

bool TlsPskSocket::IsEncrypted() const { return state_ == State::Encrypted; }

QString TlsPskSocket::negotiated_group() const { return negotiated_group_; }

void TlsPskSocket::Close() {
  if (state_ == State::Idle || state_ == State::Closed) return;

  connect_timer_->stop();
  closing_ = true;

  if (state_ == State::Encrypted && ssl_ && ssl_->ssl) {
    QPointer<TlsPskSocket> self(this);
    FlushPlaintext();
    if (!self || state_ != State::Encrypted) return;
    SSL_shutdown(ssl_->ssl);
    FlushWriteBio();
    if (tcp_) tcp_->disconnectFromHost();
    return;
  }

  state_ = State::Closed;
  tcp_->abort();
  ResetSsl();
}

void TlsPskSocket::Abort() {
  connect_timer_->stop();
  state_ = State::Closed;
  closing_ = false;
  pump_scheduled_ = false;
  received_tls_alert_ = false;
  write_buffer_.clear();
  read_buffer_.clear();
  tcp_->abort();
  ResetSsl();
  CleanseAndClear(&psk_);
  identity_.clear();
}

bool TlsPskSocket::InitSsl(QString* error_out) {
  ResetSsl();
  ERR_clear_error();

  std::unique_ptr<SslState> state(new SslState);
  state->ctx = SSL_CTX_new(TLS_client_method());
  if (!state->ctx) {
    if (error_out) *error_out = LastOpenSslError();
    return false;
  }

  if (SSL_CTX_set_min_proto_version(state->ctx, TLS1_3_VERSION) != 1 ||
      SSL_CTX_set_max_proto_version(state->ctx, TLS1_3_VERSION) != 1) {
    if (error_out) *error_out = LastOpenSslError();
    return false;
  }

  if (SSL_CTX_set_ciphersuites(state->ctx, kCipherSuite) != 1) {
    if (error_out) *error_out = LastOpenSslError();
    return false;
  }

  if (SSL_CTX_set1_groups_list(state->ctx, kHybridGroups) != 1) {
    ERR_clear_error();
    if (SSL_CTX_set1_groups_list(state->ctx, kClassicalGroups) != 1) {
      if (error_out) *error_out = LastOpenSslError();
      return false;
    }
  }

  SSL_CTX_set_session_cache_mode(state->ctx, SSL_SESS_CACHE_OFF);
  SSL_CTX_set_max_early_data(state->ctx, 0);
  SSL_CTX_set_verify(state->ctx, SSL_VERIFY_PEER,
                     &SslState::RejectServerCertificate);
  SSL_CTX_set_mode(state->ctx, SSL_MODE_ENABLE_PARTIAL_WRITE |
                                   SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER |
                                   SSL_MODE_AUTO_RETRY);

  state->ssl = SSL_new(state->ctx);
  if (!state->ssl) {
    if (error_out) *error_out = LastOpenSslError();
    return false;
  }

  SSL_set_app_data(state->ssl, this);
  SSL_set_connect_state(state->ssl);
  SSL_set_psk_use_session_callback(state->ssl, &SslState::UseSessionCallback);
  SSL_set_msg_callback(state->ssl, &SslState::MsgCallback);

  state->rbio = BIO_new(BIO_s_mem());
  state->wbio = BIO_new(BIO_s_mem());
  if (!state->rbio || !state->wbio) {
    if (state->rbio) BIO_free(state->rbio);
    if (state->wbio) BIO_free(state->wbio);
    if (error_out) *error_out = LastOpenSslError();
    return false;
  }

  BIO_set_mem_eof_return(state->rbio, -1);
  BIO_set_mem_eof_return(state->wbio, -1);
  SSL_set_bio(state->ssl, state->rbio, state->wbio);

  ssl_ = std::move(state);
  return true;
}

void TlsPskSocket::ResetSsl() { ssl_.reset(); }

void TlsPskSocket::FeedReadBioFromTcp(bool drain_all) {
  if (!ssl_ || !ssl_->rbio) return;

  while (tcp_->bytesAvailable() > 0) {
    if (!drain_all && state_ == State::Encrypted &&
        read_buffer_.size() >= kMaxReadBufferSize) {
      break;
    }
    const QByteArray chunk = tcp_->read(kWriteChunkSize);
    if (chunk.isEmpty()) break;
    int offset = 0;
    while (offset < chunk.size()) {
      const int written = BIO_write(ssl_->rbio, chunk.constData() + offset,
                                    static_cast<int>(chunk.size() - offset));
      if (written <= 0) break;
      offset += written;
    }
  }
}

void TlsPskSocket::FlushWriteBio() {
  if (!ssl_ || !ssl_->wbio) return;

  char buf[kIoChunkSize];
  while (BIO_pending(ssl_->wbio) > 0) {
    const int n = BIO_read(ssl_->wbio, buf, sizeof(buf));
    if (n <= 0) break;
    if (tcp_->state() == QAbstractSocket::ConnectedState) {
      tcp_->write(buf, n);
    }
  }
}

void TlsPskSocket::OnTcpConnected() {
  if (!tcp_ || state_ != State::ConnectingTcp) return;

  tcp_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
  state_ = State::Handshaking;
  DriveHandshake();
}

void TlsPskSocket::OnTcpReadyRead() {
  if (!tcp_) return;

  if (state_ == State::Handshaking) {
    FeedReadBioFromTcp(/*drain_all=*/true);
    DriveHandshake();
  } else if (state_ == State::Encrypted) {
    PumpEncrypted(/*drain_all=*/false);
  }
}

void TlsPskSocket::OnTcpBytesWritten(qint64 bytes) {
  if (!tcp_ || state_ != State::Encrypted) return;

  QPointer<TlsPskSocket> self(this);
  if (!write_buffer_.isEmpty()) {
    FlushPlaintext();
    if (!self || state_ != State::Encrypted) return;
  }
  emit BytesWritten(bytes);
}

void TlsPskSocket::OnTcpDisconnected() {
  if (!tcp_ || state_ == State::Closed || state_ == State::Idle) return;

  if (state_ == State::Handshaking) {
    // Drain any TLS alert or non-TLS bytes still buffered before deciding
    // whether the peer rejected the handshake or simply closed TCP.
    QPointer<TlsPskSocket> self(this);
    if (tcp_->bytesAvailable() > 0) {
      FeedReadBioFromTcp(/*drain_all=*/true);
      DriveHandshake();
      if (!self) return;
    }
    if (state_ == State::Handshaking) {
      const Error err =
          received_tls_alert_ ? Error::HandshakeRejected : Error::ConnectFailed;
      const QString msg = received_tls_alert_
                              ? QStringLiteral("TLS handshake rejected by peer")
                              : QStringLiteral(
                                    "Remote host closed connection "
                                    "during TLS handshake");
      Fail(err, msg);
    } else if (state_ == State::Encrypted) {
      PumpEncrypted(/*drain_all=*/true);
      if (!self || state_ != State::Encrypted) return;
      FinishCleanDisconnect();
    }
    return;
  }

  if (state_ == State::ConnectingTcp) {
    Fail(Error::ConnectFailed, tcp_->errorString());
    return;
  }

  if (state_ == State::Encrypted) {
    QPointer<TlsPskSocket> self(this);
    PumpEncrypted(/*drain_all=*/true);
    if (!self || state_ != State::Encrypted) return;
    FinishCleanDisconnect();
  }
}

void TlsPskSocket::OnTcpErrorOccurred(
    QAbstractSocket::SocketError socket_error) {
  if (!tcp_ || state_ == State::Closed || state_ == State::Idle) return;

  if (state_ == State::ConnectingTcp) {
    Fail(Error::ConnectFailed, tcp_->errorString());
    return;
  }

  if (state_ == State::Handshaking) {
    // A rejected PSK handshake often arrives as a TLS alert immediately
    // followed by RemoteHostClosedError; process buffered bytes first so the
    // alert is classified as HandshakeRejected rather than ConnectFailed.
    QPointer<TlsPskSocket> self(this);
    if (tcp_->bytesAvailable() > 0) {
      FeedReadBioFromTcp(/*drain_all=*/true);
      DriveHandshake();
      if (!self) return;
    }
    if (state_ == State::Handshaking) {
      const Error err =
          received_tls_alert_ ? Error::HandshakeRejected : Error::ConnectFailed;
      Fail(err, tcp_->errorString());
    }
    return;
  }

  if (state_ == State::Encrypted) {
    if (socket_error == QAbstractSocket::RemoteHostClosedError) {
      // Let OnTcpDisconnected() drain any trailing decrypted bytes and emit
      // Disconnected() cleanly.
      return;
    }
    Fail(Error::Disconnected, tcp_->errorString());
  }
}

void TlsPskSocket::OnConnectTimeout() {
  if (state_ != State::ConnectingTcp && state_ != State::Handshaking) return;
  Fail(Error::ConnectFailed, QStringLiteral("Connection timed out"));
}

void TlsPskSocket::DriveHandshake() {
  if (state_ != State::Handshaking || !ssl_ || !ssl_->ssl) return;

  ERR_clear_error();
  const int ret = SSL_do_handshake(ssl_->ssl);
  // Always flush outgoing handshake bytes (ClientHello, client Finished, or
  // client-generated TLS alerts on failure).
  FlushWriteBio();

  if (ret == 1) {
    if (SSL_session_reused(ssl_->ssl) != 1) {
      Fail(Error::HandshakeRejected,
           QStringLiteral("TLS handshake did not authenticate with PSK"));
      return;
    }

    connect_timer_->stop();
    state_ = State::Encrypted;
    CleanseAndClear(&psk_);

#if OPENSSL_VERSION_NUMBER >= 0x30200000L
    const int group_id = static_cast<int>(SSL_get_negotiated_group(ssl_->ssl));
    if (group_id != NID_undef) {
      const char* name = SSL_group_to_name(ssl_->ssl, group_id);
      if (name) negotiated_group_ = QString::fromLatin1(name);
    }
#else
    negotiated_group_ = QStringLiteral("X25519");
#endif

    QPointer<TlsPskSocket> self(this);
    if (!write_buffer_.isEmpty()) {
      FlushPlaintext();
      if (!self || state_ != State::Encrypted) return;
    }

    emit Encrypted(negotiated_group_);
    if (!self || state_ != State::Encrypted) return;

    // Drain any post-handshake records (such as TLS 1.3 NewSessionTicket) or
    // application data that arrived alongside Server Finished.
    PumpEncrypted(/*drain_all=*/false);
    return;
  }

  const int err = SSL_get_error(ssl_->ssl, ret);
  if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
    return;
  }

  const QString details = LastOpenSslError();
  const Error classified = (received_tls_alert_ || err == SSL_ERROR_SSL)
                               ? Error::HandshakeRejected
                               : Error::ConnectFailed;
  Fail(classified, details);
}

void TlsPskSocket::FlushPlaintext() {
  if (state_ != State::Encrypted || !ssl_ || !ssl_->ssl) return;

  while (!write_buffer_.isEmpty()) {
    const int chunk_len = static_cast<int>(
        qMin<qsizetype>(write_buffer_.size(), kWriteChunkSize));
    ERR_clear_error();
    const int written =
        SSL_write(ssl_->ssl, write_buffer_.constData(), chunk_len);
    FlushWriteBio();

    if (written > 0) {
      write_buffer_.remove(0, written);
      continue;
    }

    const int err = SSL_get_error(ssl_->ssl, written);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
      break;
    }

    Fail(Error::Disconnected, LastOpenSslError());
    return;
  }
}

void TlsPskSocket::PumpEncrypted(bool drain_all) {
  if (state_ != State::Encrypted || !ssl_ || !ssl_->ssl) return;

  FeedReadBioFromTcp(drain_all);

  bool got_plaintext = false;
  bool peer_closed_tls = false;
  QString tls_error;

  char buf[kIoChunkSize];
  while (drain_all || read_buffer_.size() < kMaxReadBufferSize) {
    const int rbio_before = BIO_pending(ssl_->rbio);
    ERR_clear_error();
    const int n = SSL_read(ssl_->ssl, buf, sizeof(buf));
    FlushWriteBio();

    if (n > 0) {
      read_buffer_.append(buf, n);
      got_plaintext = true;
      // Keep pulling from TCP while below the cap so large records finish.
      if (BIO_pending(ssl_->rbio) == 0 && tcp_->bytesAvailable() > 0 &&
          (drain_all || read_buffer_.size() < kMaxReadBufferSize)) {
        FeedReadBioFromTcp(drain_all);
      }
      continue;
    }

    const int err = SSL_get_error(ssl_->ssl, n);
    if (err == SSL_ERROR_WANT_READ) {
      // OpenSSL 3.x TLS 1.3 NewSessionTicket records are consumed inside
      // SSL_read and may leave additional records already buffered in rbio.
      const int rbio_after = BIO_pending(ssl_->rbio);
      if (rbio_after > 0 && rbio_after < rbio_before) {
        continue;
      }
      if (tcp_->bytesAvailable() > 0 &&
          (drain_all || read_buffer_.size() < kMaxReadBufferSize)) {
        const int before_feed = BIO_pending(ssl_->rbio);
        FeedReadBioFromTcp(drain_all);
        if (BIO_pending(ssl_->rbio) > before_feed) {
          continue;
        }
      }
      break;
    }
    if (err == SSL_ERROR_WANT_WRITE) {
      break;
    }
    if (err == SSL_ERROR_ZERO_RETURN) {
      peer_closed_tls = true;
      break;
    }

    tls_error = LastOpenSslError();
    break;
  }

  QPointer<TlsPskSocket> self(this);
  if (got_plaintext) {
    emit ReadyRead();
    if (!self || state_ != State::Encrypted) return;
  }

  if (!tls_error.isEmpty()) {
    Fail(Error::Disconnected, tls_error);
    return;
  }

  if (peer_closed_tls) {
    if (!closing_ && ssl_ && ssl_->ssl) {
      SSL_shutdown(ssl_->ssl);
      FlushWriteBio();
    }
    FinishCleanDisconnect();
  }
}

void TlsPskSocket::SchedulePumpIfReadable() {
  if (pump_scheduled_ || state_ != State::Encrypted || !ssl_ || !ssl_->ssl) {
    return;
  }
  if (read_buffer_.size() >= kMaxReadBufferSize) return;

  const bool has_pending = tcp_->bytesAvailable() > 0 ||
                           BIO_pending(ssl_->rbio) > 0 ||
                           SSL_pending(ssl_->ssl) > 0;
  if (!has_pending) return;

  pump_scheduled_ = true;
  QMetaObject::invokeMethod(
      this,
      [this]() {
        pump_scheduled_ = false;
        PumpEncrypted(/*drain_all=*/false);
      },
      Qt::QueuedConnection);
}

void TlsPskSocket::FinishCleanDisconnect() {
  if (state_ == State::Closed) return;

  connect_timer_->stop();
  state_ = State::Closed;
  closing_ = false;
  pump_scheduled_ = false;
  write_buffer_.clear();
  CleanseAndClear(&psk_);
  identity_.clear();
  ResetSsl();
  tcp_->disconnectFromHost();

  emit Disconnected();
}

void TlsPskSocket::Fail(Error error, const QString& message) {
  if (state_ == State::Closed) return;

  const bool was_encrypted = (state_ == State::Encrypted);
  connect_timer_->stop();
  state_ = State::Closed;
  closing_ = false;
  pump_scheduled_ = false;
  write_buffer_.clear();
  CleanseAndClear(&psk_);
  identity_.clear();
  ResetSsl();
  tcp_->abort();

  QPointer<TlsPskSocket> self(this);
  emit ErrorOccurred(error, message);
  if (was_encrypted && self) {
    emit Disconnected();
  }
}
