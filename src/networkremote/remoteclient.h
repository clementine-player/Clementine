#ifndef REMOTECLIENT_H
#define REMOTECLIENT_H

#include <QHostAddress>
#include <QTcpSocket>
#include <atomic>
#include <memory>

#include "core/application.h"
#include "core/sleepinhibitor.h"
#include "networkremote/pairing/remotekeys.h"
#include "remotecontrolmessages.pb.h"
#include "songsender.h"

class AuthAttemptLimiter;
class RemotePairing;

class RemoteClient : public QObject {
  Q_OBJECT
 public:
  // |auth_limiter| is shared by every connection, and outlives this one.
  // |link| is the key the client connected with over TLS, or Unknown for a
  // client in the clear. |pairing| pairs it if that's the pairing code.
  RemoteClient(Application* app, QTcpSocket* client,
               AuthAttemptLimiter* auth_limiter,
               const remotekeys::Identity& link = remotekeys::Identity(),
               RemotePairing* pairing = nullptr);
  ~RemoteClient();

  // This method checks if client is authenticated before sending the data
  void SendData(cpb::remote::Message* msg);
  void SendRaw(const QByteArray& serialized_proto);
  QAbstractSocket::SocketState State();
  bool is_closing() const { return closing_; }
  bool is_authenticated() const { return authenticated_; }
  // The paired remote's device id, once it's connected with its key or paired
  // on this connection; empty otherwise.
  QString device_id() const {
    return link_.kind == remotekeys::KeyKind::Device ? link_.id : QString();
  }
  qint64 bytesToWrite() const { return client_->bytesToWrite(); }
  void setDownloader(bool downloader);
  bool isDownloader() { return downloader_; }
  // |retry_after_msec| is sent, rounded up to seconds, if it's set.
  void DisconnectClient(cpb::remote::ReasonDisconnect reason,
                        qint64 retry_after_msec = 0);
  void FlushBeforeDelete(int timeout_ms = 200);

  SongSender* song_sender() { return song_sender_.get(); }
  const QString& files_root_folder() const { return files_root_folder_; }
  const QStringList& files_music_extensions() const {
    return files_music_extensions_;
  }
  bool allow_downloads() const { return allow_downloads_; }

  // Unique for the life of the process, so other threads can refer to a
  // client without holding a pointer to it.
  int id() const { return id_; }
  QHostAddress local_address() const { return client_->localAddress(); }
  quint16 local_port() const { return client_->localPort(); }
  QHostAddress peer_address() const { return client_->peerAddress(); }

 private slots:
  void IncomingData();
  void SocketDisconnected();

 signals:
  void Parse(const cpb::remote::Message& msg);
  void Disconnected(int id);
  void BytesWritten(qint64 bytes);
  // A new remote paired over this connection, which is its own from now on.
  void Paired();

 private:
  void ParseMessage(const QByteArray& data);
  // Over the pairing code, the only message is REQUEST_PAIR.
  void Pair(const cpb::remote::Message& msg);
  // REQUEST_PAIR over a device identity: gives it a new secret.
  void Rekey();
  void SendPaired(const QString& device_id, const QByteArray& secret);

  // Sends data to client without check if authenticated
  void SendDataToClient(cpb::remote::Message* msg);
  void WriteFramedBytes(const char* data, qint64 length);

  static std::atomic<int> sNextId;

  Application* app_;
  const int id_;

  AuthAttemptLimiter* auth_limiter_;
  remotekeys::Identity link_;
  RemotePairing* pairing_;
  bool use_auth_code_;
  int auth_code_;
  bool authenticated_;
  bool allow_downloads_;
  bool downloader_;
  bool closing_;
  bool disconnected_emitted_;
  // Keeps the computer awake while a downloader's connected.
  std::unique_ptr<SleepInhibitor::Hold> download_hold_;

  QTcpSocket* client_;
  bool reading_protobuf_;
  quint32 expected_length_;
  QByteArray buffer_;
  std::unique_ptr<SongSender> song_sender_;

  QString files_root_folder_;
  QStringList files_music_extensions_;
};

#endif  // REMOTECLIENT_H
