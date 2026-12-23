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

#ifndef INTERNET_REMOTECLEMENTINE_TLSPSKSOCKET_H_
#define INTERNET_REMOTECLEMENTINE_TLSPSKSOCKET_H_

#include <QAbstractSocket>
#include <QByteArray>
#include <QObject>
#include <QString>
#include <memory>

class QTcpSocket;
class QTimer;

// Non-blocking TLS 1.3 external-PSK client socket backed by QTcpSocket and
// OpenSSL memory BIOs (BIO_s_mem), running entirely on Qt's event loop.
//
// Offers TLS 1.3 only, TLS_CHACHA20_POLY1305_SHA256, and key exchange groups
// X25519MLKEM768:X25519 (falling back to X25519 on OpenSSL < 3.5), with no
// certificates, no session resumption, and no early data.
class TlsPskSocket : public QObject {
  Q_OBJECT

 public:
  enum class Error {
    // TCP connect failed, reset, or timed out before a TLS rejection arrived.
    ConnectFailed,
    // Peer sent a TLS alert, a non-TLS reply, or failed handshake verification.
    HandshakeRejected,
    // Connection dropped or suffered a TLS error after encryption succeeded.
    Disconnected,
  };
  Q_ENUM(Error)

  explicit TlsPskSocket(QObject* parent = nullptr);
  ~TlsPskSocket() override;

  void ConnectToHost(const QString& host, quint16 port,
                     const QByteArray& identity, const QByteArray& psk,
                     int timeout_msec = 10000);

  qint64 Write(const QByteArray& data);
  QByteArray ReadAll();
  QByteArray Read(qint64 max_size);
  qint64 BytesAvailable() const;
  qint64 BytesToWrite() const;
  bool IsEncrypted() const;
  QString negotiated_group() const;

  void Close();
  void Abort();

 signals:
  void Encrypted(const QString& group);
  void ReadyRead();
  void BytesWritten(qint64 bytes);
  void Disconnected();
  void ErrorOccurred(TlsPskSocket::Error error, const QString& message);

 private:
  struct SslState;

  enum class State {
    Idle,
    ConnectingTcp,
    Handshaking,
    Encrypted,
    Closed,
  };

  void OnTcpConnected();
  void OnTcpReadyRead();
  void OnTcpBytesWritten(qint64 bytes);
  void OnTcpDisconnected();
  void OnTcpErrorOccurred(QAbstractSocket::SocketError socket_error);
  void OnConnectTimeout();

  bool InitSsl(QString* error_out);
  void ResetSsl();
  void FeedReadBioFromTcp(bool drain_all);
  void FlushWriteBio();
  void DriveHandshake();
  void FlushPlaintext();
  void PumpEncrypted(bool drain_all);
  void SchedulePumpIfReadable();
  void FinishCleanDisconnect();
  void Fail(Error error, const QString& message);

  QTcpSocket* tcp_;
  QTimer* connect_timer_;
  std::unique_ptr<SslState> ssl_;

  State state_ = State::Idle;
  QByteArray identity_;
  QByteArray psk_;
  QString negotiated_group_;

  QByteArray read_buffer_;
  QByteArray write_buffer_;

  bool received_tls_alert_ = false;
  bool closing_ = false;
  bool pump_scheduled_ = false;
};

#endif  // INTERNET_REMOTECLEMENTINE_TLSPSKSOCKET_H_
