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

#include "remoteclementineconnection.h"

#include <QFile>
#include <QMetaObject>
#include <QSysInfo>
#include <QTimer>
#include <QtEndian>
#include <cstring>

#include "core/logging.h"
#include "core/utilities.h"
#include "networkremote/pairing/remotekeys.h"
#include "remotecontrolmessages.pb.h"

namespace {

constexpr quint32 kMaxPreAuthMessageLength = 64 * 1024;
constexpr quint32 kMaxMessageLength = 64 * 1024 * 1024;
// What a library may be when the server doesn't say how big it is.
constexpr qint64 kMaxLibrarySize = 4LL * 1024 * 1024 * 1024;
constexpr int kKeepAliveTimeoutMsec = 35 * 1000;
constexpr int kLibraryTimeoutMsec = 30 * 1000;
constexpr int kManifestTimeoutMsec = 15 * 1000;

constexpr const char* kHybridKeyExchangeGroup = "X25519MLKEM768";

// The 8 Direct MIME types supported by StreamPlanner (streamplanner.cpp).
constexpr const char* kDirectMimeTypes[] = {
    "audio/mpeg",
    "audio/flac",
    "audio/ogg; codecs=vorbis",
    "audio/ogg; codecs=opus",
    "audio/mp4",
    "audio/ogg; codecs=flac",
    "audio/wav",
    "audio/aiff",
};

QByteArray SerializeFramedMessage(cpb::remote::Message* msg) {
  msg->set_version(msg->default_instance().version());
  const std::string body = msg->SerializeAsString();
  QByteArray frame;
  frame.resize(4 + static_cast<int>(body.size()));
  qToBigEndian(static_cast<quint32>(body.size()),
               reinterpret_cast<uchar*>(frame.data()));
  if (!body.empty()) {
    std::memcpy(frame.data() + 4, body.data(), body.size());
  }
  return frame;
}

QString DisconnectReasonText(cpb::remote::ReasonDisconnect reason) {
  switch (reason) {
    case cpb::remote::Server_Shutdown:
      return RemoteClementineConnection::tr("Remote Clementine shut down.");
    case cpb::remote::Wrong_Auth_Code:
      return RemoteClementineConnection::tr("Authentication rejected.");
    case cpb::remote::Not_Authenticated:
      return RemoteClementineConnection::tr("Not authenticated.");
    case cpb::remote::Download_Forbidden:
      return RemoteClementineConnection::tr(
          "Downloads are disabled on the remote Clementine.");
    case cpb::remote::Not_Local_Network:
      return RemoteClementineConnection::tr(
          "Remote Clementine only accepts local network connections.");
    case cpb::remote::Too_Many_Wrong_Auth_Codes:
      return RemoteClementineConnection::tr(
          "Too many failed authentication attempts.");
    case cpb::remote::Pairing_Refused:
      return RemoteClementineConnection::tr(
          "Pairing was refused by the remote Clementine.");
    case cpb::remote::Device_Forgotten:
      return RemoteClementineConnection::tr(
          "This computer was removed from the remote Clementine's paired "
          "devices.");
  }
  return RemoteClementineConnection::tr("Disconnected by remote server.");
}

// Defer destruction of TlsPskSocket (and its child QTcpSocket) to the next
// event-loop turn so Qt6's QAbstractSocketPrivate::canReadNotification() never
// sees its socket deleted synchronously inside a ReadyRead/Error slot.
void RetireSocket(QObject* receiver, std::unique_ptr<TlsPskSocket>* slot,
                  bool graceful_close) {
  if (!slot || !*slot) return;
  TlsPskSocket* sock = slot->release();
  sock->disconnect(receiver);
  if (graceful_close) {
    sock->Close();
  } else {
    sock->Abort();
  }
  sock->setParent(nullptr);
  sock->deleteLater();
}

}  // namespace

void RemoteClementineConnection::FrameReader::Reset() {
  buffer.clear();
  expected_length = 0;
  has_length = false;
}

void RemoteClementineConnection::FrameReader::Append(const QByteArray& data) {
  if (!data.isEmpty()) {
    buffer.append(data);
  }
}

bool RemoteClementineConnection::FrameReader::NextFrame(quint32 max_length,
                                                        QByteArray* out,
                                                        bool* oversized) {
  if (oversized) *oversized = false;

  if (!has_length) {
    if (buffer.size() < 4) return false;
    expected_length = qFromBigEndian<quint32>(
        reinterpret_cast<const uchar*>(buffer.constData()));
    if (expected_length > max_length) {
      Reset();
      if (oversized) *oversized = true;
      return false;
    }
    buffer.remove(0, 4);
    has_length = true;
  }

  if (static_cast<quint32>(buffer.size()) < expected_length) return false;

  const int frame_len = static_cast<int>(expected_length);
  if (buffer.size() == frame_len) {
    *out = buffer;
    buffer.clear();
  } else {
    *out = buffer.left(frame_len);
    buffer.remove(0, frame_len);
  }
  has_length = false;
  expected_length = 0;
  return true;
}

RemoteClementineConnection::RemoteClementineConnection(QObject* parent)
    : QObject(parent),
      keep_alive_timer_(new QTimer(this)),
      library_timer_(new QTimer(this)) {
  keep_alive_timer_->setSingleShot(true);
  connect(keep_alive_timer_, &QTimer::timeout, this,
          &RemoteClementineConnection::OnKeepAliveTimeout);

  library_timer_->setSingleShot(true);
  connect(library_timer_, &QTimer::timeout, this,
          &RemoteClementineConnection::OnLibraryTimeout);
}

RemoteClementineConnection::~RemoteClementineConnection() {
  ClearPendingManifests();
  TearDownLibraryDownload(true);
  TearDownMainSocket();
}

void RemoteClementineConnection::PairWithWords(
    const QString& host, quint16 port, const QString& server_name,
    const QString& canonical_code, const QString& replaces_device_id) {
  TearDownLibraryDownload(true);
  TearDownMainSocket();
  ClearPendingManifests();
  mode_ = Mode::Idle;
  phase_ = Phase::Idle;

  if (host.trimmed().isEmpty() || port == 0) {
    emit PairingFailed(tr("Invalid server host or port."));
    return;
  }
  if (canonical_code.isEmpty()) {
    emit PairingFailed(tr("Invalid pairing code."));
    return;
  }

  const QByteArray psk = remotekeys::PairingKey(canonical_code);
  if (psk.size() != remotekeys::kKeySize) {
    emit PairingFailed(tr("Invalid pairing code."));
    return;
  }

  mode_ = Mode::PairingWords;
  phase_ = Phase::Handshaking;
  authenticated_ = false;
  negotiated_group_.clear();
  capabilities_ = RemoteServerCapabilities();

  pending_hosts_ = QStringList{host.trimmed()};
  pending_host_index_ = 0;
  pending_port_ = port;
  pending_server_name_ = server_name;
  pending_replaces_device_id_ = replaces_device_id;
  pending_expected_server_id_.clear();
  pending_psk_identity_ = QByteArray(remotekeys::kPairingIdentity);
  pending_psk_ = psk;
  last_attempt_error_.clear();

  StartSocketAttempt();
}

void RemoteClementineConnection::PairWithLink(
    const pairinglink::ParsedLink& link, const QString& server_name,
    const QString& replaces_device_id) {
  TearDownLibraryDownload(true);
  TearDownMainSocket();
  ClearPendingManifests();
  mode_ = Mode::Idle;
  phase_ = Phase::Idle;

  if (link.hosts.isEmpty() || link.port == 0 || link.server_id.isEmpty() ||
      link.link_secret.size() != remotekeys::kKeySize) {
    emit PairingFailed(tr("Invalid pairing link."));
    return;
  }

  mode_ = Mode::PairingLink;
  phase_ = Phase::Handshaking;
  authenticated_ = false;
  negotiated_group_.clear();
  capabilities_ = RemoteServerCapabilities();

  pending_hosts_ = link.hosts;
  pending_host_index_ = 0;
  pending_port_ = link.port;
  pending_server_name_ = server_name;
  pending_replaces_device_id_ = replaces_device_id;
  pending_expected_server_id_ = link.server_id;
  pending_psk_identity_ = QByteArray(remotekeys::kLinkIdentity);
  pending_psk_ = remotekeys::LinkKey(link.link_secret);
  last_attempt_error_.clear();

  StartSocketAttempt();
}

void RemoteClementineConnection::Connect(
    const RemoteClementineCredentials& credentials) {
  TearDownLibraryDownload(true);
  TearDownMainSocket();
  ClearPendingManifests();
  mode_ = Mode::Idle;
  phase_ = Phase::Idle;

  if (!credentials.is_valid()) {
    emit ConnectFailed(TlsPskSocket::Error::ConnectFailed,
                       tr("Invalid credentials."));
    return;
  }

  credentials_ = credentials;
  capabilities_ = RemoteServerCapabilities();
  mode_ = Mode::Connecting;
  phase_ = Phase::Handshaking;
  authenticated_ = false;
  negotiated_group_.clear();

  pending_hosts_ = QStringList{credentials_.host};
  pending_host_index_ = 0;
  pending_port_ = credentials_.port;
  pending_server_name_ = credentials_.server_name;
  pending_replaces_device_id_.clear();
  pending_expected_server_id_.clear();
  pending_psk_identity_ =
      remotekeys::NewDeviceIdentity(credentials_.device_secret);
  pending_psk_ = remotekeys::DevicePsk(credentials_.device_secret);
  last_attempt_error_.clear();

  StartSocketAttempt();
}

void RemoteClementineConnection::Disconnect() {
  TearDownLibraryDownload(true);
  if (socket_ && socket_->IsEncrypted()) {
    cpb::remote::Message msg;
    msg.set_type(cpb::remote::DISCONNECT);
    SendMessage(socket_.get(), &msg);
    RetireSocket(this, &socket_, true);
  } else {
    TearDownMainSocket();
  }
  keep_alive_timer_->stop();
  frame_reader_.Reset();
  ClearPendingManifests();
  pending_psk_.clear();
  pending_psk_identity_.clear();
  mode_ = Mode::Idle;
  phase_ = Phase::Idle;
  authenticated_ = false;
  negotiated_group_.clear();
}

bool RemoteClementineConnection::IsConnected() const {
  return phase_ == Phase::Connected && socket_ && socket_->IsEncrypted();
}

const RemoteClementineCredentials& RemoteClementineConnection::credentials()
    const {
  return credentials_;
}

const RemoteServerCapabilities& RemoteClementineConnection::capabilities()
    const {
  return capabilities_;
}

void RemoteClementineConnection::FetchLibrary() {
  if (!credentials_.is_valid()) {
    emit LibraryDownloadFailed(tr("Not connected to a remote server."));
    return;
  }

  TearDownLibraryDownload(true);

  const QString temp_path = Utilities::GetTemporaryFileName();
  if (temp_path.isEmpty()) {
    emit LibraryDownloadFailed(
        tr("Could not allocate a temporary file for library download."));
    return;
  }

  auto file = std::make_unique<QFile>(temp_path);
  if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    QFile::remove(temp_path);
    emit LibraryDownloadFailed(
        tr("Could not open temporary file for library download."));
    return;
  }

  library_temp_path_ = temp_path;
  library_file_ = std::move(file);
  library_frame_reader_.Reset();
  library_expected_chunks_ = 0;
  library_received_chunks_ = 0;
  library_expected_hash_.clear();

  library_socket_ = std::make_unique<TlsPskSocket>(this);
  connect(library_socket_.get(), &TlsPskSocket::Encrypted, this,
          &RemoteClementineConnection::OnLibraryEncrypted);
  connect(library_socket_.get(), &TlsPskSocket::ReadyRead, this,
          &RemoteClementineConnection::OnLibraryReadyRead);
  connect(library_socket_.get(), &TlsPskSocket::Disconnected, this,
          &RemoteClementineConnection::OnLibraryDisconnected);
  connect(library_socket_.get(), &TlsPskSocket::ErrorOccurred, this,
          &RemoteClementineConnection::OnLibraryError);

  library_timer_->start(kLibraryTimeoutMsec);
  library_socket_->ConnectToHost(
      credentials_.host, credentials_.port,
      remotekeys::NewDeviceIdentity(credentials_.device_secret),
      remotekeys::DevicePsk(credentials_.device_secret));
}

void RemoteClementineConnection::ResolveSource(const QString& source_id) {
  if (source_id.isEmpty()) {
    QMetaObject::invokeMethod(
        this,
        [this, source_id]() {
          emit ManifestFailed(source_id, tr("Empty sync source ID."));
        },
        Qt::QueuedConnection);
    return;
  }
  if (!IsConnected()) {
    QMetaObject::invokeMethod(
        this,
        [this, source_id]() {
          emit ManifestFailed(source_id, tr("Not connected to remote server."));
        },
        Qt::QueuedConnection);
    return;
  }
  if (pending_manifests_.contains(source_id)) {
    return;
  }

  QTimer* timer = new QTimer(this);
  timer->setSingleShot(true);
  connect(timer, &QTimer::timeout, this, [this, source_id]() {
    QTimer* expired = pending_manifests_.take(source_id);
    if (!expired) return;
    expired->deleteLater();
    emit ManifestFailed(source_id,
                        tr("Timed out waiting for remote track list."));
  });
  pending_manifests_.insert(source_id, timer);
  timer->start(kManifestTimeoutMsec);

  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_SYNC_MANIFEST);
  cpb::remote::RequestSyncManifest* req = msg.mutable_request_sync_manifest();
  req->set_source_id(source_id.toStdString());
  req->set_quality(cpb::remote::SYNC_QUALITY_ORIGINAL);
  req->set_lossless(cpb::remote::SYNC_LOSSLESS_KEEP);
  for (const char* mime : kDirectMimeTypes) {
    req->add_supported_formats()->set_mime_type(mime);
  }
  SendMessage(socket_.get(), &msg);
}

void RemoteClementineConnection::StartSocketAttempt() {
  TearDownMainSocket();
  if (pending_host_index_ < 0 || pending_host_index_ >= pending_hosts_.size()) {
    HandleMainFailure(TlsPskSocket::Error::ConnectFailed,
                      last_attempt_error_.isEmpty()
                          ? tr("Could not connect to remote server.")
                          : last_attempt_error_);
    return;
  }

  active_host_ = pending_hosts_.at(pending_host_index_);
  phase_ = Phase::Handshaking;
  frame_reader_.Reset();

  socket_ = std::make_unique<TlsPskSocket>(this);
  connect(socket_.get(), &TlsPskSocket::Encrypted, this,
          &RemoteClementineConnection::OnSocketEncrypted);
  connect(socket_.get(), &TlsPskSocket::ReadyRead, this,
          &RemoteClementineConnection::OnSocketReadyRead);
  connect(socket_.get(), &TlsPskSocket::Disconnected, this,
          &RemoteClementineConnection::OnSocketDisconnected);
  connect(socket_.get(), &TlsPskSocket::ErrorOccurred, this,
          &RemoteClementineConnection::OnSocketError);

  socket_->ConnectToHost(active_host_, pending_port_, pending_psk_identity_,
                         pending_psk_);
}

void RemoteClementineConnection::TearDownMainSocket() {
  keep_alive_timer_->stop();
  frame_reader_.Reset();
  RetireSocket(this, &socket_, false);
}

void RemoteClementineConnection::TearDownLibraryDownload(
    bool remove_temp_file) {
  library_timer_->stop();
  library_frame_reader_.Reset();
  RetireSocket(this, &library_socket_, false);
  if (library_file_) {
    library_file_->close();
    library_file_.reset();
  }
  if (remove_temp_file && !library_temp_path_.isEmpty()) {
    QFile::remove(library_temp_path_);
  }
  library_temp_path_.clear();
  library_expected_chunks_ = 0;
  library_received_chunks_ = 0;
  library_expected_hash_.clear();
}

void RemoteClementineConnection::ClearPendingManifests() {
  for (auto it = pending_manifests_.cbegin(); it != pending_manifests_.cend();
       ++it) {
    if (QTimer* timer = it.value()) {
      timer->stop();
      timer->deleteLater();
    }
  }
  pending_manifests_.clear();
}

void RemoteClementineConnection::FailPendingManifests(const QString& reason) {
  if (pending_manifests_.isEmpty()) return;
  const QStringList pending = pending_manifests_.keys();
  ClearPendingManifests();
  for (const QString& source_id : pending) {
    emit ManifestFailed(source_id, reason);
  }
}

void RemoteClementineConnection::HandleMainFailure(TlsPskSocket::Error error,
                                                   const QString& message) {
  const Mode prev_mode = mode_;
  const Phase prev_phase = phase_;

  TearDownMainSocket();
  mode_ = Mode::Idle;
  phase_ = Phase::Idle;
  authenticated_ = false;
  pending_psk_.clear();
  pending_psk_identity_.clear();

  const QString effective_message =
      message.isEmpty() ? tr("Connection to remote Clementine failed.")
                        : message;
  FailPendingManifests(effective_message);

  if (prev_mode == Mode::PairingWords || prev_mode == Mode::PairingLink) {
    emit PairingFailed(effective_message);
  } else if (prev_phase != Phase::Connected) {
    emit ConnectFailed(error, effective_message);
  } else {
    emit Disconnected(effective_message);
  }
}

void RemoteClementineConnection::SendMessage(TlsPskSocket* socket,
                                             cpb::remote::Message* msg) {
  if (!socket || !socket->IsEncrypted()) return;
  socket->Write(SerializeFramedMessage(msg));
}

void RemoteClementineConnection::SendRequestPair(
    const QString& replaces_device_id) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_PAIR);
  cpb::remote::RequestPair* req = msg.mutable_request_pair();
  QString client_name = QSysInfo::machineHostName().trimmed();
  if (client_name.isEmpty()) client_name = QStringLiteral("Clementine");
  req->set_client_name(client_name.toStdString());
  req->set_platform(cpb::remote::CLIENT_PLATFORM_UNSPECIFIED);
  if (!replaces_device_id.isEmpty()) {
    req->set_replaces_device_id(replaces_device_id.toStdString());
  }
  SendMessage(socket_.get(), &msg);
}

void RemoteClementineConnection::SendConnect(TlsPskSocket* socket,
                                             bool downloader) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::CONNECT);
  cpb::remote::RequestConnect* req = msg.mutable_request_connect();
  req->set_send_playlist_songs(false);
  if (downloader) {
    req->set_downloader(true);
  }
  SendMessage(socket, &msg);
}

void RemoteClementineConnection::OnSocketEncrypted(const QString& group) {
  if (!socket_ || sender() != socket_.get()) return;

  negotiated_group_ = group;
  frame_reader_.Reset();
  keep_alive_timer_->start(kKeepAliveTimeoutMsec);

  if (mode_ == Mode::PairingWords || mode_ == Mode::PairingLink) {
    authenticated_ = false;
    phase_ = Phase::WaitingPaired;
    SendRequestPair(pending_replaces_device_id_);
    return;
  }

  authenticated_ = true;
  // Per docs/remote-protocol.md §"Re-keying and new algorithms", upgrade the
  // stored device secret when the session negotiates X25519MLKEM768 and the
  // secret was delivered over a weaker group.
  if (negotiated_group_ == QLatin1String(kHybridKeyExchangeGroup) &&
      credentials_.key_exchange_group !=
          QLatin1String(kHybridKeyExchangeGroup)) {
    phase_ = Phase::WaitingPaired;
    SendRequestPair(QString());
    return;
  }

  phase_ = Phase::WaitingInfo;
  SendConnect(socket_.get(), false);
}

void RemoteClementineConnection::OnSocketReadyRead() {
  if (!socket_ || sender() != socket_.get()) return;

  const QByteArray bytes = socket_->ReadAll();
  if (bytes.isEmpty()) return;

  keep_alive_timer_->start(kKeepAliveTimeoutMsec);
  frame_reader_.Append(bytes);

  while (socket_) {
    QByteArray payload;
    bool oversized = false;
    const quint32 max_len =
        authenticated_ ? kMaxMessageLength : kMaxPreAuthMessageLength;
    if (!frame_reader_.NextFrame(max_len, &payload, &oversized)) {
      if (oversized) {
        qLog(Warning) << "Remote Clementine sent an oversized message";
        HandleMainFailure(TlsPskSocket::Error::Disconnected,
                          tr("Remote server sent an oversized message."));
      }
      break;
    }
    HandleMessage(payload);
  }
}

void RemoteClementineConnection::OnSocketDisconnected() {
  if (!socket_ || sender() != socket_.get()) return;

  if (mode_ == Mode::PairingLink && phase_ == Phase::Handshaking &&
      pending_host_index_ + 1 < pending_hosts_.size()) {
    last_attempt_error_ = tr("Remote server closed the connection.");
    ++pending_host_index_;
    StartSocketAttempt();
    return;
  }

  HandleMainFailure(TlsPskSocket::Error::Disconnected,
                    tr("Connection closed by remote server."));
}

void RemoteClementineConnection::OnSocketError(TlsPskSocket::Error error,
                                               const QString& message) {
  if (!socket_ || sender() != socket_.get()) return;

  if (mode_ == Mode::PairingLink && phase_ == Phase::Handshaking &&
      pending_host_index_ + 1 < pending_hosts_.size()) {
    last_attempt_error_ = message;
    ++pending_host_index_;
    StartSocketAttempt();
    return;
  }

  QString err = message;
  if (err.isEmpty() && error == TlsPskSocket::Error::HandshakeRejected &&
      (mode_ == Mode::PairingWords || mode_ == Mode::PairingLink)) {
    err = tr("Pairing rejected. Check the pairing code and try again.");
  }
  HandleMainFailure(error, err);
}

void RemoteClementineConnection::OnKeepAliveTimeout() {
  if (!socket_) return;
  qLog(Warning) << "Remote Clementine keep-alive timed out";
  HandleMainFailure(TlsPskSocket::Error::Disconnected,
                    tr("Connection to remote Clementine timed out."));
}

void RemoteClementineConnection::HandleMessage(const QByteArray& payload) {
  cpb::remote::Message msg;
  if (!msg.ParseFromArray(payload.constData(), payload.size())) {
    qLog(Warning) << "Failed to parse protobuf from remote Clementine";
    return;
  }

  switch (msg.type()) {
    case cpb::remote::PAIRED:
      if (msg.has_response_paired()) {
        HandlePaired(msg.response_paired());
      }
      break;
    case cpb::remote::INFO:
      if (msg.has_response_clementine_info()) {
        HandleInfo(msg.response_clementine_info());
      }
      break;
    case cpb::remote::DISCONNECT:
      HandleDisconnect(msg.response_disconnect());
      break;
    case cpb::remote::SYNC_MANIFEST:
      if (msg.has_response_sync_manifest()) {
        HandleSyncManifest(msg.response_sync_manifest());
      }
      break;
    case cpb::remote::KEEP_ALIVE:
    default:
      break;
  }
}

void RemoteClementineConnection::HandlePaired(
    const cpb::remote::ResponsePaired& paired) {
  if (phase_ != Phase::WaitingPaired) return;

  const QString device_id = QString::fromStdString(paired.device_id());
  const QByteArray device_secret(
      paired.device_secret().data(),
      static_cast<int>(paired.device_secret().size()));
  const QString server_id = QString::fromStdString(paired.server_id());

  if (device_id.isEmpty() || device_secret.size() != remotekeys::kKeySize ||
      server_id.isEmpty()) {
    HandleMainFailure(TlsPskSocket::Error::Disconnected,
                      tr("Remote server returned invalid pairing data."));
    return;
  }

  if (mode_ == Mode::PairingWords || mode_ == Mode::PairingLink) {
    if (!pending_expected_server_id_.isEmpty() &&
        server_id != pending_expected_server_id_) {
      HandleMainFailure(TlsPskSocket::Error::HandshakeRejected,
                        tr("Server identity does not match the pairing link."));
      return;
    }

    credentials_.server_id = server_id;
    credentials_.server_name = pending_server_name_;
    credentials_.host = active_host_;
    credentials_.port = pending_port_;
    credentials_.device_id = device_id;
    credentials_.device_secret = device_secret;
    credentials_.key_exchange_group = negotiated_group_;

    authenticated_ = true;
    mode_ = Mode::Connecting;
    pending_psk_.clear();
    pending_psk_identity_.clear();

    emit Paired(credentials_);
    if (!socket_ || phase_ != Phase::WaitingPaired) return;

    phase_ = Phase::WaitingInfo;
    SendConnect(socket_.get(), false);
    return;
  }

  // Re-keying an existing paired session over device PSK.
  if (server_id != credentials_.server_id) {
    HandleMainFailure(TlsPskSocket::Error::HandshakeRejected,
                      tr("Server identity mismatch during re-key."));
    return;
  }

  credentials_.device_id = device_id;
  credentials_.device_secret = device_secret;
  credentials_.key_exchange_group = negotiated_group_;

  emit CredentialsUpdated(credentials_);
  if (!socket_ || phase_ != Phase::WaitingPaired) return;

  // Per docs/remote-protocol.md, the server keeps the connection open after
  // PAIRED and keeps accepting the old secret until the first handshake with
  // the new secret, so we proceed with CONNECT immediately.
  phase_ = Phase::WaitingInfo;
  SendConnect(socket_.get(), false);
}

void RemoteClementineConnection::HandleInfo(
    const cpb::remote::ResponseClementineInfo& info) {
  capabilities_.version = QString::fromStdString(info.version());
  capabilities_.server_id = QString::fromStdString(info.server_id());
  capabilities_.allow_downloads = info.allow_downloads();
  capabilities_.has_sync = false;
  // SERVER_FEATURE_COVERS will be wired once PR #7848 lands in the proto.
  capabilities_.has_covers = false;

  for (int i = 0; i < info.features_size(); ++i) {
    if (info.features(i) == cpb::remote::SERVER_FEATURE_SYNC) {
      capabilities_.has_sync = true;
    }
  }

  if (phase_ == Phase::WaitingInfo) {
    phase_ = Phase::Connected;
    emit Connected(capabilities_);
  }
}

void RemoteClementineConnection::HandleDisconnect(
    const cpb::remote::ResponseDisconnect& disconnect) {
  const cpb::remote::ReasonDisconnect reason = disconnect.reason_disconnect();
  const QString reason_text = DisconnectReasonText(reason);

  if (reason == cpb::remote::Device_Forgotten) {
    TearDownLibraryDownload(true);
    TearDownMainSocket();
    mode_ = Mode::Idle;
    phase_ = Phase::Idle;
    authenticated_ = false;
    credentials_.device_secret.clear();
    credentials_.device_id.clear();
    pending_psk_.clear();
    pending_psk_identity_.clear();
    FailPendingManifests(reason_text);
    emit DeviceForgotten();
    return;
  }

  TlsPskSocket::Error error = TlsPskSocket::Error::Disconnected;
  switch (reason) {
    case cpb::remote::Wrong_Auth_Code:
    case cpb::remote::Too_Many_Wrong_Auth_Codes:
    case cpb::remote::Not_Local_Network:
    case cpb::remote::Pairing_Refused:
      error = TlsPskSocket::Error::HandshakeRejected;
      break;
    default:
      break;
  }
  HandleMainFailure(error, reason_text);
}

void RemoteClementineConnection::HandleSyncManifest(
    const cpb::remote::ResponseSyncManifest& manifest) {
  const QString source_id = QString::fromStdString(manifest.source_id());
  if (QTimer* timer = pending_manifests_.take(source_id)) {
    timer->stop();
    timer->deleteLater();
  }

  switch (manifest.state()) {
    case cpb::remote::SYNC_MANIFEST_STATE_UNSPECIFIED:
    case cpb::remote::SYNC_MANIFEST_STATE_READY: {
      QList<ResolvedRemoteItem> items;
      items.reserve(manifest.items_size());
      for (int i = 0; i < manifest.items_size(); ++i) {
        const cpb::remote::SyncItem& pb_item = manifest.items(i);
        ResolvedRemoteItem item;
        item.remote_url = QString::fromStdString(pb_item.song().url());
        item.media_path = QString::fromStdString(pb_item.url());
        if (pb_item.has_art() && !pb_item.art().url().empty()) {
          item.cover_path = QString::fromStdString(pb_item.art().url());
        }
        item.mime_type = QString::fromStdString(pb_item.mime_type());
        if (!item.remote_url.isEmpty() && !item.media_path.isEmpty()) {
          items.append(item);
        }
      }
      emit ManifestResolved(source_id, items);
      break;
    }

    case cpb::remote::SYNC_MANIFEST_STATE_GONE: {
      const QString msg =
          manifest.has_message() && !manifest.message().empty()
              ? QString::fromStdString(manifest.message())
              : tr("Track or album is no longer available on the remote "
                   "server.");
      emit ManifestFailed(source_id, msg);
      break;
    }

    case cpb::remote::SYNC_MANIFEST_STATE_NEEDS_SETUP:
    default: {
      const QString msg =
          manifest.has_message() && !manifest.message().empty()
              ? QString::fromStdString(manifest.message())
              : tr("Remote server requires setup before streaming.");
      emit ManifestFailed(source_id, msg);
      break;
    }
  }
}

void RemoteClementineConnection::OnLibraryEncrypted(const QString& /*group*/) {
  if (!library_socket_ || sender() != library_socket_.get()) return;

  library_timer_->start(kLibraryTimeoutMsec);
  SendConnect(library_socket_.get(), true);

  cpb::remote::Message get_library;
  get_library.set_type(cpb::remote::GET_LIBRARY);
  SendMessage(library_socket_.get(), &get_library);
}

void RemoteClementineConnection::OnLibraryReadyRead() {
  if (!library_socket_ || sender() != library_socket_.get()) return;

  const QByteArray bytes = library_socket_->ReadAll();
  if (bytes.isEmpty()) return;

  library_timer_->start(kLibraryTimeoutMsec);
  library_frame_reader_.Append(bytes);

  while (library_socket_) {
    QByteArray payload;
    bool oversized = false;
    if (!library_frame_reader_.NextFrame(kMaxMessageLength, &payload,
                                         &oversized)) {
      if (oversized) {
        FailLibraryDownload(
            tr("Remote server sent an oversized library "
               "chunk."));
      }
      break;
    }
    HandleLibraryMessage(payload);
  }
}

void RemoteClementineConnection::OnLibraryDisconnected() {
  if (!library_socket_ || sender() != library_socket_.get()) return;
  FailLibraryDownload(tr("Library download interrupted."));
}

void RemoteClementineConnection::OnLibraryError(TlsPskSocket::Error /*error*/,
                                                const QString& message) {
  if (!library_socket_ || sender() != library_socket_.get()) return;
  FailLibraryDownload(message.isEmpty() ? tr("Library download failed.")
                                        : message);
}

void RemoteClementineConnection::OnLibraryTimeout() {
  if (!library_socket_) return;
  FailLibraryDownload(tr("Library download timed out."));
}

void RemoteClementineConnection::HandleLibraryMessage(
    const QByteArray& payload) {
  cpb::remote::Message msg;
  if (!msg.ParseFromArray(payload.constData(), payload.size())) {
    qLog(Warning) << "Failed to parse library downloader protobuf";
    return;
  }

  switch (msg.type()) {
    case cpb::remote::LIBRARY_CHUNK:
      if (msg.has_response_library_chunk()) {
        HandleLibraryChunk(msg.response_library_chunk());
      }
      break;
    case cpb::remote::DISCONNECT:
      FailLibraryDownload(
          DisconnectReasonText(msg.response_disconnect().reason_disconnect()));
      break;
    default:
      break;
  }
}

void RemoteClementineConnection::HandleLibraryChunk(
    const cpb::remote::ResponseLibraryChunk& chunk) {
  if (!library_file_) return;

  const int chunk_number = chunk.chunk_number();
  const int chunk_count = chunk.chunk_count();
  if (chunk_count <= 0 || chunk_number != library_received_chunks_ + 1 ||
      chunk_number > chunk_count ||
      (library_expected_chunks_ > 0 &&
       chunk_count != library_expected_chunks_)) {
    FailLibraryDownload(tr("Received out-of-order library chunks."));
    return;
  }

  library_expected_chunks_ = chunk_count;

  if (chunk.has_file_hash() && !chunk.file_hash().empty()) {
    const QByteArray chunk_hash(chunk.file_hash().data(),
                                static_cast<int>(chunk.file_hash().size()));
    if (library_expected_hash_.isEmpty()) {
      library_expected_hash_ = chunk_hash;
    } else if (library_expected_hash_.toLower() != chunk_hash.toLower()) {
      FailLibraryDownload(tr("Inconsistent library checksum across chunks."));
      return;
    }
  }

  const std::string& data = chunk.data();
  // The server says how big the library is, and mustn't send more. A size
  // that doesn't fit in the message is negative.
  const qint64 size = chunk.size() > 0 ? chunk.size() : kMaxLibrarySize;
  if (library_file_->pos() + static_cast<qint64>(data.size()) > size) {
    FailLibraryDownload(tr("Library download failed."));
    return;
  }
  if (!data.empty()) {
    const qint64 written =
        library_file_->write(data.data(), static_cast<qint64>(data.size()));
    if (written != static_cast<qint64>(data.size())) {
      FailLibraryDownload(tr("Failed writing downloaded library to disk."));
      return;
    }
  }

  ++library_received_chunks_;
  emit LibraryDownloadProgress(library_received_chunks_,
                               library_expected_chunks_);
  if (!library_file_ || !library_socket_) return;

  if (library_received_chunks_ < library_expected_chunks_) {
    return;
  }

  // Final chunk received: flush, close, verify SHA-1, and hand off temp file.
  if (!library_file_->flush()) {
    FailLibraryDownload(tr("Failed flushing downloaded library to disk."));
    return;
  }
  library_file_->close();
  library_file_.reset();

  const QString completed_path = library_temp_path_;
  const QByteArray expected_hash = library_expected_hash_;

  if (!expected_hash.isEmpty()) {
    QFile verify_file(completed_path);
    const QByteArray actual_raw = Utilities::Sha1File(verify_file);
    const QByteArray actual_hex = actual_raw.toHex().toLower();
    const bool matches_hex = (actual_hex == expected_hash.toLower());
    const bool matches_raw =
        (expected_hash.size() == 20 && actual_raw == expected_hash);
    if (!matches_hex && !matches_raw) {
      FailLibraryDownload(tr("Downloaded library failed SHA-1 verification."));
      return;
    }
  }

  // Keep temp file on disk; ownership transfers to the LibraryDownloaded slot.
  TearDownLibraryDownload(false);
  emit LibraryDownloaded(completed_path);
}

void RemoteClementineConnection::FailLibraryDownload(const QString& message) {
  TearDownLibraryDownload(true);
  emit LibraryDownloadFailed(message);
}
