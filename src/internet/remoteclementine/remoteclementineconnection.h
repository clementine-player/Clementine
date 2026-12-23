/* This file is part of Clementine.
   Copyright 2026, Clementine Developers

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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINECONNECTION_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINECONNECTION_H_

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>

#include "internet/remoteclementine/tlspsksocket.h"
#include "networkremote/pairing/pairinglink.h"
#include "networkremote/pairing/remotekeys.h"

class QFile;
class QTimer;

namespace cpb {
namespace remote {
class Message;
class ResponseClementineInfo;
class ResponseDisconnect;
class ResponseLibraryChunk;
class ResponsePaired;
class ResponseSyncManifest;
}  // namespace remote
}  // namespace cpb

struct RemoteClementineCredentials {
  QString server_id;
  QString server_name;
  QString host;
  quint16 port = 0;
  QString device_id;
  QByteArray device_secret;
  QString key_exchange_group;
  bool is_valid() const {
    return !server_id.isEmpty() && !host.isEmpty() && port > 0 &&
           !device_id.isEmpty() && device_secret.size() == remotekeys::kKeySize;
  }
};

struct RemoteServerCapabilities {
  QString version;
  QString server_id;
  bool allow_downloads = false;
  bool has_sync = false;
  bool has_covers = false;
};

struct ResolvedRemoteItem {
  QString remote_url;
  QString media_path;  // "/d/<token>/<id>"
  QString cover_path;  // "/a/<token>/<id>" or empty
  QString mime_type;
};

class RemoteClementineConnection : public QObject {
  Q_OBJECT

 public:
  explicit RemoteClementineConnection(QObject* parent = nullptr);
  ~RemoteClementineConnection() override;

  void PairWithWords(const QString& host, quint16 port,
                     const QString& server_name, const QString& canonical_code,
                     const QString& replaces_device_id = QString());
  void PairWithLink(const pairinglink::ParsedLink& link,
                    const QString& server_name,
                    const QString& replaces_device_id = QString());
  void Connect(const RemoteClementineCredentials& credentials);
  void Disconnect();
  bool IsConnected() const;
  const RemoteClementineCredentials& credentials() const;
  const RemoteServerCapabilities& capabilities() const;

  void FetchLibrary();
  void ResolveSource(const QString& source_id);

 signals:
  void Paired(const RemoteClementineCredentials& credentials);
  void CredentialsUpdated(const RemoteClementineCredentials& credentials);
  void PairingFailed(const QString& message);
  void Connected(const RemoteServerCapabilities& caps);
  void ConnectFailed(TlsPskSocket::Error error, const QString& message);
  void DeviceForgotten();
  void Disconnected(const QString& reason);
  void LibraryDownloadProgress(int received_chunks, int total_chunks);
  void LibraryDownloaded(const QString& temp_sqlite_path);
  void LibraryDownloadFailed(const QString& message);
  void ManifestResolved(const QString& source_id,
                        const QList<ResolvedRemoteItem>& items);
  void ManifestFailed(const QString& source_id, const QString& message);

 private:
  enum class Mode {
    Idle,
    PairingWords,
    PairingLink,
    Connecting,
  };

  enum class Phase {
    Idle,
    Handshaking,
    WaitingPaired,
    WaitingInfo,
    Connected,
  };

  struct FrameReader {
    void Reset();
    void Append(const QByteArray& data);
    bool NextFrame(quint32 max_length, QByteArray* out, bool* oversized);

    QByteArray buffer;
    quint32 expected_length = 0;
    bool has_length = false;
  };

  void StartSocketAttempt();
  void TearDownMainSocket();
  void TearDownLibraryDownload(bool remove_temp_file);
  void ClearPendingManifests();
  void FailPendingManifests(const QString& reason);
  void HandleMainFailure(TlsPskSocket::Error error, const QString& message);

  void SendMessage(TlsPskSocket* socket, cpb::remote::Message* msg);
  void SendRequestPair(const QString& replaces_device_id);
  void SendConnect(TlsPskSocket* socket, bool downloader);

  void OnSocketEncrypted(const QString& group);
  void OnSocketReadyRead();
  void OnSocketDisconnected();
  void OnSocketError(TlsPskSocket::Error error, const QString& message);
  void OnKeepAliveTimeout();

  void HandleMessage(const QByteArray& payload);
  void HandlePaired(const cpb::remote::ResponsePaired& paired);
  void HandleInfo(const cpb::remote::ResponseClementineInfo& info);
  void HandleDisconnect(const cpb::remote::ResponseDisconnect& disconnect);
  void HandleSyncManifest(const cpb::remote::ResponseSyncManifest& manifest);

  void OnLibraryEncrypted(const QString& group);
  void OnLibraryReadyRead();
  void OnLibraryDisconnected();
  void OnLibraryError(TlsPskSocket::Error error, const QString& message);
  void OnLibraryTimeout();
  void HandleLibraryMessage(const QByteArray& payload);
  void HandleLibraryChunk(const cpb::remote::ResponseLibraryChunk& chunk);
  void FailLibraryDownload(const QString& message);

  Mode mode_ = Mode::Idle;
  Phase phase_ = Phase::Idle;
  bool authenticated_ = false;
  QString negotiated_group_;

  RemoteClementineCredentials credentials_;
  RemoteServerCapabilities capabilities_;

  // Pending pairing / connection parameters.
  QStringList pending_hosts_;
  int pending_host_index_ = 0;
  QString active_host_;
  quint16 pending_port_ = 0;
  QString pending_server_name_;
  QString pending_replaces_device_id_;
  QString pending_expected_server_id_;
  QByteArray pending_psk_identity_;
  QByteArray pending_psk_;
  QString last_attempt_error_;

  std::unique_ptr<TlsPskSocket> socket_;
  FrameReader frame_reader_;
  QTimer* keep_alive_timer_ = nullptr;
  QHash<QString, QTimer*> pending_manifests_;

  // Secondary downloader connection for GET_LIBRARY.
  std::unique_ptr<TlsPskSocket> library_socket_;
  FrameReader library_frame_reader_;
  std::unique_ptr<QFile> library_file_;
  QString library_temp_path_;
  int library_expected_chunks_ = 0;
  int library_received_chunks_ = 0;
  QByteArray library_expected_hash_;
  QTimer* library_timer_ = nullptr;
};

Q_DECLARE_METATYPE(RemoteClementineCredentials)
Q_DECLARE_METATYPE(RemoteServerCapabilities)
Q_DECLARE_METATYPE(ResolvedRemoteItem)
Q_DECLARE_METATYPE(QList<ResolvedRemoteItem>)

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINECONNECTION_H_
