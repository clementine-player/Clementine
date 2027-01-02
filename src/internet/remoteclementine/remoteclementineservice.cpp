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

#include "remoteclementineservice.h"

#include <QAction>
#include <QFile>
#include <QFuture>
#include <QFutureWatcher>
#include <QMenu>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPromise>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QSqlQuery>
#include <QTimer>
#include <QtConcurrentRun>
#include <algorithm>

#include "core/application.h"
#include "core/database.h"
#include "core/logging.h"
#include "core/mergedproxymodel.h"
#include "core/player.h"
#include "core/taskmanager.h"
#include "core/utilities.h"
#include "covers/albumcoverloader.h"
#include "globalsearch/globalsearch.h"
#include "globalsearch/librarysearchprovider.h"
#include "internet/remoteclementine/remoteclementineparser.h"
#include "internet/remoteclementine/remoteclementineproxy.h"
#include "internet/remoteclementine/remoteclementineurlhandler.h"
#include "library/librarybackend.h"
#include "library/libraryfilterwidget.h"
#include "library/librarymodel.h"
#include "library/libraryview.h"
#include "networkremote/pairing/remotekeys.h"
#include "networkremote/sync/syncsourceid.h"
#include "ui/iconloader.h"

const char* RemoteClementineService::kServiceName = "Remote Clementine";
const char* RemoteClementineService::kSettingsGroup = "RemoteClementine";
const char* RemoteClementineService::kSongsTable = "remote_clementine_songs";
const char* RemoteClementineService::kFtsTable = "remote_clementine_songs_fts";

namespace {

constexpr int kInitialReconnectMsec = 5000;
constexpr int kMaxReconnectMsec = 30000;
constexpr int kMaxConcurrentCoverPrefetches = 4;
constexpr int kMaxQueuedCoverPrefetches = 64;
constexpr int kCoverRefreshDelayMsec = 250;

// The device secret grants authenticated access to the remote Clementine, so
// only this user may read the settings file holding it. On Windows (registry)
// and macOS (preferences), settings are already private to the user.
void RestrictToUser(const QSettings& s) {
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  if (QFile::exists(s.fileName())) {
    QFile::setPermissions(s.fileName(),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  }
#else
  Q_UNUSED(s);
#endif
}

bool SameCredentials(const RemoteClementineCredentials& a,
                     const RemoteClementineCredentials& b) {
  return a.server_id == b.server_id && a.host == b.host && a.port == b.port &&
         a.device_id == b.device_id && a.device_secret == b.device_secret;
}

}  // namespace

RemoteClementineService::RemoteClementineService(Application* app,
                                                 InternetModel* parent)
    : InternetService(kServiceName, app, parent, parent),
      url_handler_(new RemoteClementineUrlHandler(this, this)),
      connection_(new RemoteClementineConnection(this)),
      proxy_(new RemoteClementineProxy(this)),
      discovery_(RemoteClementineDiscovery::Create(this)),
      reconnect_timer_(new QTimer(this)),
      cover_refresh_timer_(new QTimer(this)),
      root_(nullptr),
      library_model_(nullptr),
      library_initialized_(false),
      library_filter_(nullptr),
      library_sort_model_(new QSortFilterProxyModel(this)),
      refresh_action_(nullptr),
      candidate_port_(0),
      trying_failover_candidate_(false),
      login_state_(LoginState_NotConfigured),
      pairing_in_progress_(false),
      reconnect_backoff_msec_(kInitialReconnectMsec),
      sync_task_id_(0),
      sync_in_progress_(false),
      sync_generation_(0),
      dropped_cover_prefetch_(false),
      refresh_all_missing_covers_(false) {
  app_->player()->RegisterUrlHandler(url_handler_);

  connect(connection_, &RemoteClementineConnection::Paired, this,
          &RemoteClementineService::OnPaired);
  connect(connection_, &RemoteClementineConnection::CredentialsUpdated, this,
          &RemoteClementineService::OnCredentialsUpdated);
  connect(connection_, &RemoteClementineConnection::PairingFailed, this,
          &RemoteClementineService::OnPairingFailed);
  connect(connection_, &RemoteClementineConnection::Connected, this,
          &RemoteClementineService::OnConnected);
  connect(connection_, &RemoteClementineConnection::ConnectFailed, this,
          &RemoteClementineService::OnConnectFailed);
  connect(connection_, &RemoteClementineConnection::DeviceForgotten, this,
          &RemoteClementineService::OnDeviceForgotten);
  connect(connection_, &RemoteClementineConnection::Disconnected, this,
          &RemoteClementineService::OnDisconnected);
  connect(connection_, &RemoteClementineConnection::LibraryDownloadProgress,
          this, &RemoteClementineService::OnLibraryDownloadProgress);
  connect(connection_, &RemoteClementineConnection::LibraryDownloaded, this,
          &RemoteClementineService::OnLibraryDownloaded);
  connect(connection_, &RemoteClementineConnection::LibraryDownloadFailed, this,
          &RemoteClementineService::OnLibraryDownloadFailed);
  connect(connection_, &RemoteClementineConnection::ManifestResolved, this,
          &RemoteClementineService::OnManifestResolved);
  connect(connection_, &RemoteClementineConnection::ManifestFailed, this,
          &RemoteClementineService::OnManifestFailed);

  reconnect_timer_->setSingleShot(true);
  connect(reconnect_timer_, &QTimer::timeout, this,
          &RemoteClementineService::OnReconnectTimeout);

  cover_refresh_timer_->setSingleShot(true);
  connect(cover_refresh_timer_, &QTimer::timeout, this,
          &RemoteClementineService::FlushCoverArtRefresh);

  if (discovery_) {
    connect(discovery_, &RemoteClementineDiscovery::ServersChanged, this,
            &RemoteClementineService::OnDiscoveredServersChanged);
    discovery_->Start();
  }

  library_backend_.reset(new LibraryBackend,
                         [](QObject* obj) { obj->deleteLater(); });
  library_backend_->moveToThread(app_->database()->thread());
  library_backend_->Init(app_->database(), kSongsTable, kFtsTable);

  library_model_ = new LibraryModel(library_backend_, app_, this);
  library_model_->set_show_various_artists(false);
  library_model_->set_show_smart_playlists(false);

  library_filter_ = new LibraryFilterWidget(0);
  library_filter_->SetSettingsGroup(kSettingsGroup);
  library_filter_->SetLibraryModel(library_model_);
  library_filter_->SetFilterHint(tr("Search Remote Clementine"));
  library_filter_->SetAgeFilterEnabled(false);

  library_sort_model_->setSourceModel(library_model_);
  SetOwnLibrary(library_backend_.get(), library_model_, library_sort_model_);
  library_sort_model_->setSortRole(LibraryModel::Role_SortText);
  library_sort_model_->setDynamicSortFilter(true);
  library_sort_model_->setSortLocaleAware(true);
  library_sort_model_->sort(0);

  context_menu_.reset(new QMenu);
  context_menu_->addActions(GetPlaylistActions());
  context_menu_->addSeparator();
  refresh_action_ = context_menu_->addAction(
      IconLoader::Load("view-refresh", IconLoader::Base),
      tr("Refresh catalogue"), this, SLOT(RefreshCatalogue()));
  QAction* config_action = context_menu_->addAction(
      IconLoader::Load("configure", IconLoader::Base),
      tr("Configure Remote Clementine..."), this, SLOT(ShowConfig()));
  context_menu_->addSeparator();
  context_menu_->addMenu(library_filter_->menu());

  library_filter_->AddMenuAction(config_action);

  AlbumCoverLoader::SetCoverUrlResolver(
      kServiceName, [this](const QString& art) -> QUrl {
        QString server_id;
        QString remote_url;
        QString sync_source_id;
        if (!RemoteClementineParser::ParseCoverArtUrl(
                art, &server_id, &remote_url, &sync_source_id)) {
          return QUrl();
        }
        QUrl resolved;
        bool should_prefetch = false;
        {
          QMutexLocker l(&cover_mutex_);
          if (server_id != cover_state_.server_id) return QUrl();
          resolved = cover_state_.cover_urls.value(remote_url);
          should_prefetch = !resolved.isValid() && cover_state_.can_stream &&
                            !sync_source_id.isEmpty();
        }
        if (should_prefetch) {
          QMetaObject::invokeMethod(
              this,
              [this, sync_source_id]() { PrefetchCoverSource(sync_source_id); },
              Qt::QueuedConnection);
        }
        return resolved;
      });

  app_->global_search()->AddProvider(new LibrarySearchProvider(
      library_backend_.get(), tr("Remote Clementine"), "remoteclementine",
      QIcon(":/icon.png"), true, app_, this));
}

RemoteClementineService::~RemoteClementineService() {
  AlbumCoverLoader::SetCoverUrlResolver(kServiceName,
                                        AlbumCoverLoader::CoverUrlResolver());
  FinishSyncTask();
  proxy_->Stop();
  // library_filter_ starts unparented and is reparented by
  // InternetViewContainer if opened; QPointer clears if destroyed first.
  delete library_filter_.data();
}

QStandardItem* RemoteClementineService::CreateRootItem() {
  root_ = new QStandardItem(QIcon(":/icon.png"), kServiceName);
  root_->setData(true, InternetModel::Role_CanLazyLoad);
  return root_;
}

void RemoteClementineService::LazyPopulate(QStandardItem* item) {
  switch (item->data(InternetModel::Role_Type).toInt()) {
    case InternetModel::Type_Service:
      ApplyLibraryViewSettings(/*reset=*/false);
      library_initialized_ = true;
      library_model_->Init();
      model()->merged_model()->AddSubModel(item->index(), library_sort_model_);
      break;

    default:
      break;
  }
}

void RemoteClementineService::ShowContextMenu(const QPoint& global_pos) {
  const bool is_valid = model()->current_index().model() == library_sort_model_;

  GetAppendToPlaylistAction()->setEnabled(is_valid);
  GetReplacePlaylistAction()->setEnabled(is_valid);
  GetOpenInNewPlaylistAction()->setEnabled(is_valid);
  if (refresh_action_) {
    refresh_action_->setEnabled(connection_->IsConnected() &&
                                !sync_in_progress_);
  }
  PopupContextMenu(global_pos);
}

QWidget* RemoteClementineService::HeaderWidget() const {
  return library_filter_;
}

void RemoteClementineService::ShowConfig() {
  app_->OpenSettingsDialogAtPage(SettingsDialog::Page_RemoteClementine);
}

QString RemoteClementineService::server_name() const {
  if (!credentials_.server_name.isEmpty()) return credentials_.server_name;
  return credentials_.host;
}

bool RemoteClementineService::CanStream() const {
  return login_state_ == LoginState_Connected && capabilities_.has_sync &&
         capabilities_.allow_downloads && proxy_->IsRunning();
}

bool RemoteClementineService::IsCurrentPlayingUrl(const QUrl& url) const {
  if (!app_ || !app_->player()) return false;
  PlaylistItemPtr current = app_->player()->GetCurrentItem();
  return current && current->Url() == url;
}

QUrl RemoteClementineService::CachedMediaUrl(const QString& remote_url) const {
  auto it = resolved_items_.constFind(remote_url);
  if (it == resolved_items_.constEnd() || it->media_path.isEmpty()) {
    return QUrl();
  }
  return proxy_->UrlForPath(it->media_path);
}

void RemoteClementineService::ResolveTrackAsync(const QUrl& original_url,
                                                const QString& remote_url,
                                                const QString& sync_source_id,
                                                int remote_song_id) {
  for (const PendingTrackLoad& existing : pending_loads_) {
    if (existing.original_url == original_url) return;
  }

  PendingTrackLoad load;
  load.original_url = original_url;
  load.remote_url = remote_url;
  load.active_source_id = sync_source_id;
  load.remote_song_id = remote_song_id;
  if (remote_song_id <= 0 ||
      sync_source_id == SyncSourceId::ForSong(remote_song_id).ToString()) {
    load.tried_song_fallback = true;
  }
  pending_loads_.append(load);
  connection_->ResolveSource(sync_source_id);
}

void RemoteClementineService::ReloadSettings() {
  if (library_initialized_) {
    ApplyLibraryViewSettings(/*reset=*/true);
  }
  if (pairing_in_progress_) return;

  const RemoteClementineCredentials stored = LoadCredentials();

  // Settings are reloaded whenever any page in the Settings dialog is saved.
  // Keep an active or already-connecting session intact if credentials match.
  if (stored.is_valid() && SameCredentials(stored, credentials_) &&
      (login_state_ == LoginState_Connected ||
       login_state_ == LoginState_SyncUnavailable ||
       login_state_ == LoginState_Connecting)) {
    if (!stored.server_name.isEmpty()) {
      credentials_.server_name = stored.server_name;
    }
    return;
  }

  if (!stored.is_valid()) {
    if (credentials_.is_valid()) {
      reconnect_timer_->stop();
      ClearFailoverCandidate();
      connection_->Disconnect();
      ResetSessionCache();
      proxy_->ClearUpstream();
      FinishSyncTask();
      credentials_ = RemoteClementineCredentials();
      capabilities_ = RemoteServerCapabilities();
      ClearLibrary();
      emit CredentialsChanged();
      SetLoginState(LoginState_NotConfigured);
    }
    return;
  }

  const bool server_changed = credentials_.server_id != stored.server_id;
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  connection_->Disconnect();
  ResetSessionCache();
  proxy_->ClearUpstream();
  FinishSyncTask();

  credentials_ = stored;
  capabilities_ = RemoteServerCapabilities();
  if (server_changed) {
    QSettings s;
    s.beginGroup(kSettingsGroup);
    if (s.value("synced_server_id").toString() != credentials_.server_id) {
      ClearLibrary();
    }
  }

  emit CredentialsChanged();
  ConnectWithCredentials();
}

void RemoteClementineService::PairWithWords(const QString& host, quint16 port,
                                            const QString& server_name,
                                            const QString& canonical_code) {
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  connection_->Disconnect();
  ResetSessionCache();
  FinishSyncTask();

  pairing_in_progress_ = true;
  last_error_.clear();
  SetLoginState(LoginState_Connecting);

  QString replaces_device_id;
  if (credentials_.is_valid() && credentials_.host == host &&
      credentials_.port == port) {
    replaces_device_id = credentials_.device_id;
  } else if (!forgotten_device_id_.isEmpty()) {
    replaces_device_id = forgotten_device_id_;
  }

  connection_->PairWithWords(host, port, server_name, canonical_code,
                             replaces_device_id);
}

void RemoteClementineService::PairWithLink(const pairinglink::ParsedLink& link,
                                           const QString& server_name) {
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  connection_->Disconnect();
  ResetSessionCache();
  FinishSyncTask();

  pairing_in_progress_ = true;
  last_error_.clear();
  SetLoginState(LoginState_Connecting);

  QString replaces_device_id;
  if (credentials_.is_valid() && credentials_.server_id == link.server_id) {
    replaces_device_id = credentials_.device_id;
  } else if (!forgotten_device_id_.isEmpty() &&
             forgotten_server_id_ == link.server_id) {
    replaces_device_id = forgotten_device_id_;
  }

  QString display_name = server_name;
  if (display_name.isEmpty()) {
    display_name = LookupDiscoveredName(link.server_id);
  }

  connection_->PairWithLink(link, display_name, replaces_device_id);
}

void RemoteClementineService::Unpair() {
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  pairing_in_progress_ = false;
  connection_->Disconnect();
  ResetSessionCache();
  proxy_->ClearUpstream();
  FinishSyncTask();

  credentials_ = RemoteClementineCredentials();
  capabilities_ = RemoteServerCapabilities();
  forgotten_server_id_.clear();
  forgotten_device_id_.clear();
  last_error_.clear();

  ClearStoredCredentials();
  ClearLibrary();

  emit CredentialsChanged();
  SetLoginState(LoginState_NotConfigured);
}

void RemoteClementineService::RefreshCatalogue() {
  if (!connection_->IsConnected()) return;
  StartLibrarySync();
}

void RemoteClementineService::OnPaired(
    const RemoteClementineCredentials& credentials) {
  pairing_in_progress_ = false;
  last_error_.clear();
  forgotten_server_id_.clear();
  forgotten_device_id_.clear();

  const bool server_changed = !credentials_.server_id.isEmpty() &&
                              credentials_.server_id != credentials.server_id;

  credentials_ = credentials;
  if (credentials_.server_name.isEmpty()) {
    credentials_.server_name = LookupDiscoveredName(credentials_.server_id);
  }

  SaveCredentials(credentials_);
  if (server_changed) {
    ClearLibrary();
  }

  emit CredentialsChanged();
  emit PairingSucceeded();
}

void RemoteClementineService::OnCredentialsUpdated(
    const RemoteClementineCredentials& credentials) {
  const QString previous_name = credentials_.server_name;
  credentials_ = credentials;
  if (credentials_.server_name.isEmpty()) {
    credentials_.server_name =
        previous_name.isEmpty() ? candidate_server_name_ : previous_name;
  }
  ClearFailoverCandidate();
  SaveCredentials(credentials_);
  if (proxy_->IsRunning()) {
    proxy_->SetUpstream(credentials_.host, credentials_.port,
                        credentials_.device_secret);
  }
  emit CredentialsChanged();
}

void RemoteClementineService::OnPairingFailed(const QString& message) {
  pairing_in_progress_ = false;
  last_error_ = message;
  emit PairingFailed(message);

  if (credentials_.is_valid()) {
    ConnectWithCredentials();
  } else {
    SetLoginState(LoginState_NotConfigured);
  }
}

void RemoteClementineService::OnConnected(
    const RemoteServerCapabilities& caps) {
  reconnect_timer_->stop();
  reconnect_backoff_msec_ = kInitialReconnectMsec;
  capabilities_ = caps;
  last_error_.clear();

  // Only persist a Zeroconf-discovered endpoint after the TLS PSK handshake
  // proves it is actually our paired server.
  bool credentials_changed = false;
  if (trying_failover_candidate_ && !candidate_host_.isEmpty() &&
      candidate_port_ > 0) {
    if (credentials_.host != candidate_host_ ||
        credentials_.port != candidate_port_) {
      qLog(Info) << "Verified Remote Clementine failover address"
                 << candidate_host_ << ":" << candidate_port_;
      credentials_.host = candidate_host_;
      credentials_.port = candidate_port_;
      credentials_changed = true;
    }
    if (credentials_.server_name.isEmpty() &&
        !candidate_server_name_.isEmpty()) {
      credentials_.server_name = candidate_server_name_;
      credentials_changed = true;
    }
  }
  ClearFailoverCandidate();

  if (credentials_.server_name.isEmpty()) {
    const QString discovered_name =
        LookupDiscoveredName(credentials_.server_id);
    if (!discovered_name.isEmpty()) {
      credentials_.server_name = discovered_name;
      credentials_changed = true;
    }
  }
  if (credentials_changed) {
    SaveCredentials(credentials_);
    emit CredentialsChanged();
  }

  if (!proxy_->IsRunning() && !proxy_->Start()) {
    qLog(Error) << "Failed to start Remote Clementine loopback proxy";
  }
  if (proxy_->IsRunning()) {
    proxy_->SetUpstream(credentials_.host, credentials_.port,
                        credentials_.device_secret);
  }

  {
    QMutexLocker l(&cover_mutex_);
    cover_state_.server_id = credentials_.server_id;
    cover_state_.cover_urls.clear();
  }

  if (caps.has_sync && caps.allow_downloads) {
    SetLoginState(LoginState_Connected);
    if (library_initialized_) {
      ScheduleCoverArtRefresh(QString(), /*refresh_all=*/true);
    }
  } else {
    SetLoginState(LoginState_SyncUnavailable);
  }

  QSettings s;
  s.beginGroup(kSettingsGroup);
  const QString synced_server_id = s.value("synced_server_id").toString();
  if (synced_server_id != credentials_.server_id) {
    StartLibrarySync();
  } else {
    CheckLibraryEmptyAndSync(credentials_.server_id);
  }
}

void RemoteClementineService::OnConnectFailed(TlsPskSocket::Error error,
                                              const QString& message) {
  last_error_ = message;
  ResetSessionCache();
  capabilities_ = RemoteServerCapabilities();

  // If an unverified mDNS failover candidate failed (even with a handshake
  // rejection, e.g. from a spoofed advertisement), discard the candidate and
  // keep the last known-good saved host for normal reconnection.
  if (trying_failover_candidate_) {
    qLog(Warning) << "Discovered Remote Clementine candidate" << candidate_host_
                  << ":" << candidate_port_ << "failed (" << message
                  << "); keeping saved host" << credentials_.host << ":"
                  << credentials_.port;
    ClearFailoverCandidate();
    SetLoginState(LoginState_ServerUnreachable);
    ScheduleReconnect();
    return;
  }

  if (TryZeroconfFailover()) {
    return;
  }

  if (error == TlsPskSocket::Error::HandshakeRejected) {
    // Per docs/remote-protocol.md, never delete the device secret on a failed
    // handshake; let the user decide whether to retry or pair again.
    SetLoginState(LoginState_AuthFailed);
    return;
  }

  SetLoginState(LoginState_ServerUnreachable);
  ScheduleReconnect();
}

void RemoteClementineService::OnDeviceForgotten() {
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  pairing_in_progress_ = false;

  forgotten_server_id_ = credentials_.server_id;
  forgotten_device_id_ = credentials_.device_id;

  connection_->Disconnect();
  ResetSessionCache();
  proxy_->ClearUpstream();
  FinishSyncTask();

  credentials_ = RemoteClementineCredentials();
  capabilities_ = RemoteServerCapabilities();
  last_error_ = tr(
      "This computer was removed from the remote Clementine's paired devices.");

  ClearStoredCredentials();
  ClearLibrary();

  emit CredentialsChanged();
  SetLoginState(LoginState_DeviceForgotten);
}

void RemoteClementineService::OnDisconnected(const QString& reason) {
  ResetSessionCache();
  capabilities_ = RemoteServerCapabilities();

  if (!credentials_.is_valid() || pairing_in_progress_ ||
      login_state_ == LoginState_DeviceForgotten ||
      login_state_ == LoginState_NotConfigured) {
    return;
  }

  last_error_ = reason;
  if (trying_failover_candidate_) {
    ClearFailoverCandidate();
    SetLoginState(LoginState_ServerUnreachable);
    ScheduleReconnect();
    return;
  }
  if (TryZeroconfFailover()) {
    return;
  }

  SetLoginState(LoginState_ServerUnreachable);
  ScheduleReconnect();
}

void RemoteClementineService::OnLibraryDownloadProgress(int received_chunks,
                                                        int total_chunks) {
  if (sync_task_id_) {
    app_->task_manager()->SetTaskProgress(sync_task_id_, received_chunks,
                                          total_chunks);
  }
}

void RemoteClementineService::OnLibraryDownloaded(
    const QString& temp_sqlite_path) {
  if (!sync_in_progress_ || !credentials_.is_valid()) {
    QFile::remove(temp_sqlite_path);
    return;
  }

  const quint64 generation = sync_generation_;
  const QString server_id = credentials_.server_id;

  QFuture<ImportResult> future =
      QtConcurrent::run([temp_sqlite_path, server_id]() -> ImportResult {
        ImportResult result;
        result.ok = RemoteClementineParser::ImportSongsFromSqlite(
            temp_sqlite_path, server_id, &result.songs, &result.error);
        QFile::remove(temp_sqlite_path);
        return result;
      });

  QFutureWatcher<ImportResult>* watcher =
      new QFutureWatcher<ImportResult>(this);
  connect(watcher, &QFutureWatcher<ImportResult>::finished, this,
          [this, watcher, generation, server_id]() {
            const ImportResult result = watcher->result();
            watcher->deleteLater();
            OnLibraryImported(generation, server_id, result);
          });
  watcher->setFuture(future);
}

void RemoteClementineService::OnLibraryDownloadFailed(const QString& message) {
  qLog(Warning) << "Remote Clementine library download failed:" << message;
  FinishSyncTask();
}

void RemoteClementineService::OnLibraryImported(quint64 generation,
                                                const QString& server_id,
                                                const ImportResult& result) {
  if (generation != sync_generation_ || server_id != credentials_.server_id) {
    return;
  }

  if (!result.ok) {
    FinishSyncTask();
    qLog(Warning) << "Remote Clementine library import failed:" << result.error;
    return;
  }

  qLog(Info) << "Imported" << result.songs.size()
             << "songs from Remote Clementine server" << server_name();

  auto promise = std::make_shared<QPromise<bool>>();
  QFutureWatcher<bool>* watcher = new QFutureWatcher<bool>(this);
  connect(watcher, &QFutureWatcher<bool>::finished, this,
          [this, watcher, generation, server_id]() {
            const bool ok = !watcher->isCanceled() &&
                            watcher->future().resultCount() > 0 &&
                            watcher->result();
            watcher->deleteLater();
            OnLibraryWriteFinished(generation, server_id, ok);
          });
  watcher->setFuture(promise->future());
  promise->start();

  QMetaObject::invokeMethod(
      library_backend_.get(),
      [backend = library_backend_, songs = result.songs, promise]() {
        backend->DeleteAll();
        if (!songs.isEmpty()) {
          backend->AddOrUpdateSongs(songs);
        }
        promise->addResult(true);
        promise->finish();
      },
      Qt::QueuedConnection);
}

void RemoteClementineService::OnLibraryWriteFinished(quint64 generation,
                                                     const QString& server_id,
                                                     bool ok) {
  if (generation != sync_generation_ || server_id != credentials_.server_id) {
    return;
  }

  FinishSyncTask();
  if (!ok) {
    return;
  }

  QSettings s;
  s.beginGroup(kSettingsGroup);
  s.setValue("synced_server_id", server_id);
}

void RemoteClementineService::OnManifestResolved(
    const QString& source_id, const QList<ResolvedRemoteItem>& items) {
  bool added_new_cover = false;
  {
    QMutexLocker l(&cover_mutex_);
    cover_state_.server_id = credentials_.server_id;
    for (const ResolvedRemoteItem& item : items) {
      if (!item.media_path.isEmpty()) {
        proxy_->AllowPath(item.media_path);
      }
      if (!item.cover_path.isEmpty()) {
        proxy_->AllowPath(item.cover_path);
        const QUrl cover_url = proxy_->UrlForPath(item.cover_path);
        if (cover_url.isValid()) {
          if (cover_state_.cover_urls.value(item.remote_url) != cover_url) {
            cover_state_.cover_urls.insert(item.remote_url, cover_url);
            added_new_cover = true;
          }
        }
      }
      if (!item.remote_url.isEmpty()) {
        resolved_items_.insert(item.remote_url, item);
      }
    }
  }

  if (added_new_cover && library_initialized_) {
    const SyncSourceId parsed = SyncSourceId::Parse(source_id);
    if (parsed.kind() == SyncSourceId::Kind::Album &&
        parsed.parts().size() >= 2) {
      ScheduleCoverArtRefresh(parsed.parts()[1], /*refresh_all=*/false);
    } else {
      ScheduleCoverArtRefresh(QString(), /*refresh_all=*/true);
    }
  }

  if (cover_prefetch_in_flight_.remove(source_id)) {
    PumpCoverPrefetchQueue();
  }

  QList<UrlHandler::LoadResult> results;
  QStringList fallback_sources;

  for (auto it = pending_loads_.begin(); it != pending_loads_.end();) {
    if (it->active_source_id != source_id) {
      ++it;
      continue;
    }

    // Always match strictly by remote_url so an older server with renumbered
    // rowids can never play the wrong track.
    auto item_it = resolved_items_.constFind(it->remote_url);
    if (item_it != resolved_items_.constEnd() &&
        !item_it->media_path.isEmpty()) {
      const QUrl media_url = proxy_->UrlForPath(item_it->media_path);
      results.append(UrlHandler::LoadResult(
          it->original_url,
          media_url.isValid() ? UrlHandler::LoadResult::TrackAvailable
                              : UrlHandler::LoadResult::Error,
          media_url));
      it = pending_loads_.erase(it);
      continue;
    }

    if (!it->tried_song_fallback && it->remote_song_id > 0) {
      const QString song_source =
          SyncSourceId::ForSong(it->remote_song_id).ToString();
      if (song_source != it->active_source_id) {
        it->tried_song_fallback = true;
        it->active_source_id = song_source;
        fallback_sources.append(song_source);
        ++it;
        continue;
      }
    }

    qLog(Warning) << "Remote Clementine track not found in manifest for"
                  << source_id << ":" << it->remote_url;
    results.append(UrlHandler::LoadResult(it->original_url,
                                          UrlHandler::LoadResult::Error));
    it = pending_loads_.erase(it);
  }

  for (const QString& fallback : fallback_sources) {
    connection_->ResolveSource(fallback);
  }
  for (const UrlHandler::LoadResult& result : results) {
    url_handler_->FinishAsyncLoad(result);
  }
}

void RemoteClementineService::OnManifestFailed(const QString& source_id,
                                               const QString& message) {
  qLog(Warning) << "Remote Clementine manifest resolution failed for"
                << source_id << ":" << message;

  if (cover_prefetch_in_flight_.remove(source_id)) {
    PumpCoverPrefetchQueue();
  }

  QList<UrlHandler::LoadResult> results;
  QStringList fallback_sources;

  for (auto it = pending_loads_.begin(); it != pending_loads_.end();) {
    if (it->active_source_id != source_id) {
      ++it;
      continue;
    }

    if (!it->tried_song_fallback && it->remote_song_id > 0) {
      const QString song_source =
          SyncSourceId::ForSong(it->remote_song_id).ToString();
      if (song_source != it->active_source_id) {
        it->tried_song_fallback = true;
        it->active_source_id = song_source;
        fallback_sources.append(song_source);
        ++it;
        continue;
      }
    }

    results.append(UrlHandler::LoadResult(it->original_url,
                                          UrlHandler::LoadResult::Error));
    it = pending_loads_.erase(it);
  }

  for (const QString& fallback : fallback_sources) {
    connection_->ResolveSource(fallback);
  }
  for (const UrlHandler::LoadResult& result : results) {
    url_handler_->FinishAsyncLoad(result);
  }
}

void RemoteClementineService::OnDiscoveredServersChanged(
    const QList<DiscoveredClementine>& servers) {
  if (!credentials_.is_valid() || pairing_in_progress_) return;

  if (login_state_ != LoginState_ServerUnreachable &&
      login_state_ != LoginState_AuthFailed) {
    return;
  }

  const QString target_sid =
      QString::fromLatin1(remotekeys::ZeroconfTag(credentials_.server_id));
  for (const DiscoveredClementine& server : servers) {
    if (server.sid != target_sid || !server.is_valid()) continue;

    const bool endpoint_changed =
        server.host != credentials_.host || server.port != credentials_.port;
    if (endpoint_changed) {
      qLog(Info) << "Trying discovered Remote Clementine candidate"
                 << server.host << ":" << server.port << "for" << server_name();
      ConnectToCandidate(server.host, server.port, server.name);
    } else if (login_state_ == LoginState_ServerUnreachable) {
      ConnectWithCredentials();
    }
    break;
  }
}

void RemoteClementineService::OnReconnectTimeout() {
  if (!credentials_.is_valid() || pairing_in_progress_) return;
  if (login_state_ == LoginState_Connected ||
      login_state_ == LoginState_SyncUnavailable ||
      login_state_ == LoginState_Connecting) {
    return;
  }
  ConnectWithCredentials();
}

void RemoteClementineService::ApplyLibraryViewSettings(bool reset) {
  if (!library_model_) return;
  QSettings s;
  s.beginGroup(LibraryView::kSettingsGroup);
  library_model_->set_pretty_covers(s.value("pretty_covers", true).toBool(),
                                    reset);
  library_model_->set_show_dividers(s.value("show_dividers", true).toBool(),
                                    reset);
}

void RemoteClementineService::PrefetchCoverSource(const QString& source_id) {
  if (!CanStream() || !connection_->IsConnected() || source_id.isEmpty()) {
    return;
  }
  if (cover_prefetch_attempted_.contains(source_id) ||
      cover_prefetch_in_flight_.contains(source_id) ||
      cover_prefetch_queued_.contains(source_id)) {
    return;
  }
  if (cover_prefetch_queue_.size() >= kMaxQueuedCoverPrefetches) {
    const QString dropped = cover_prefetch_queue_.dequeue();
    cover_prefetch_queued_.remove(dropped);
    dropped_cover_prefetch_ = true;
  }
  cover_prefetch_queue_.enqueue(source_id);
  cover_prefetch_queued_.insert(source_id);
  PumpCoverPrefetchQueue();
}

void RemoteClementineService::PumpCoverPrefetchQueue() {
  while (CanStream() && connection_->IsConnected() &&
         cover_prefetch_in_flight_.size() < kMaxConcurrentCoverPrefetches &&
         !cover_prefetch_queue_.isEmpty()) {
    const QString source_id = cover_prefetch_queue_.dequeue();
    cover_prefetch_queued_.remove(source_id);
    if (cover_prefetch_attempted_.contains(source_id) ||
        cover_prefetch_in_flight_.contains(source_id)) {
      continue;
    }
    cover_prefetch_attempted_.insert(source_id);
    cover_prefetch_in_flight_.insert(source_id);
    connection_->ResolveSource(source_id);
  }
  if (dropped_cover_prefetch_ && cover_prefetch_queue_.isEmpty() &&
      cover_prefetch_in_flight_.isEmpty() && library_initialized_) {
    dropped_cover_prefetch_ = false;
    ScheduleCoverArtRefresh(QString(), /*refresh_all=*/true);
  }
}

void RemoteClementineService::ScheduleCoverArtRefresh(const QString& album_key,
                                                      bool refresh_all) {
  if (!library_model_ || !library_model_->use_pretty_covers()) return;
  if (refresh_all || album_key.isEmpty()) {
    refresh_all_missing_covers_ = true;
    pending_refresh_albums_.clear();
  } else if (!refresh_all_missing_covers_) {
    pending_refresh_albums_.insert(album_key);
  }
  if (!cover_refresh_timer_->isActive()) {
    cover_refresh_timer_->start(kCoverRefreshDelayMsec);
  }
}

void RemoteClementineService::FlushCoverArtRefresh() {
  if (!library_model_) return;
  const bool refresh_all = refresh_all_missing_covers_;
  const QSet<QString> albums = pending_refresh_albums_;
  refresh_all_missing_covers_ = false;
  pending_refresh_albums_.clear();
  if (!refresh_all && albums.isEmpty()) return;
  library_model_->RefreshMissingAlbumArt(refresh_all ? QSet<QString>()
                                                     : albums);
}

void RemoteClementineService::SetLoginState(LoginState state) {
  const bool changed = (state != login_state_);
  login_state_ = state;
  {
    QMutexLocker l(&cover_mutex_);
    cover_state_.can_stream = CanStream();
  }
  if (!changed) return;
  qLog(Debug) << "Remote Clementine login state changed:"
              << Utilities::EnumToString(staticMetaObject, "LoginState", state);
  emit LoginStateChanged(state);
}

void RemoteClementineService::ConnectWithCredentials() {
  if (!credentials_.is_valid()) {
    SetLoginState(LoginState_NotConfigured);
    return;
  }
  reconnect_timer_->stop();
  ClearFailoverCandidate();
  SetLoginState(LoginState_Connecting);
  connection_->Connect(credentials_);
}

void RemoteClementineService::ConnectToCandidate(const QString& host,
                                                 quint16 port,
                                                 const QString& server_name) {
  if (!credentials_.is_valid() || host.isEmpty() || port == 0) return;

  reconnect_timer_->stop();
  candidate_host_ = host;
  candidate_port_ = port;
  candidate_server_name_ = server_name;
  trying_failover_candidate_ = true;

  RemoteClementineCredentials attempt = credentials_;
  attempt.host = host;
  attempt.port = port;

  SetLoginState(LoginState_Connecting);
  connection_->Connect(attempt);
}

void RemoteClementineService::ClearFailoverCandidate() {
  candidate_host_.clear();
  candidate_port_ = 0;
  candidate_server_name_.clear();
  trying_failover_candidate_ = false;
}

void RemoteClementineService::ScheduleReconnect() {
  if (!credentials_.is_valid() || pairing_in_progress_) return;
  reconnect_timer_->start(reconnect_backoff_msec_);
  reconnect_backoff_msec_ =
      std::min(reconnect_backoff_msec_ * 2, kMaxReconnectMsec);
}

bool RemoteClementineService::TryZeroconfFailover() {
  if (!credentials_.is_valid() || !discovery_ || trying_failover_candidate_) {
    return false;
  }

  const QString target_sid =
      QString::fromLatin1(remotekeys::ZeroconfTag(credentials_.server_id));
  for (const DiscoveredClementine& server : discovery_->Servers()) {
    if (server.sid != target_sid || !server.is_valid()) continue;
    if (server.host == credentials_.host && server.port == credentials_.port) {
      continue;
    }

    qLog(Info) << "Trying Zeroconf failover candidate for" << server_name()
               << "at" << server.host << ":" << server.port;
    ConnectToCandidate(server.host, server.port, server.name);
    return true;
  }
  return false;
}

QString RemoteClementineService::LookupDiscoveredName(
    const QString& server_id) const {
  if (!discovery_ || server_id.isEmpty()) return QString();
  const QString target_sid =
      QString::fromLatin1(remotekeys::ZeroconfTag(server_id));
  for (const DiscoveredClementine& server : discovery_->Servers()) {
    if (server.sid == target_sid && !server.name.isEmpty()) {
      return server.name;
    }
  }
  return QString();
}

void RemoteClementineService::CheckLibraryEmptyAndSync(
    const QString& server_id) {
  auto promise = std::make_shared<QPromise<bool>>();
  QFutureWatcher<bool>* watcher = new QFutureWatcher<bool>(this);
  connect(watcher, &QFutureWatcher<bool>::finished, this,
          [this, watcher, server_id]() {
            const bool is_empty = !watcher->isCanceled() &&
                                  watcher->future().resultCount() > 0 &&
                                  watcher->result();
            watcher->deleteLater();
            if (is_empty && connection_->IsConnected() &&
                credentials_.server_id == server_id) {
              StartLibrarySync();
            }
          });
  watcher->setFuture(promise->future());
  promise->start();

  QMetaObject::invokeMethod(
      library_backend_.get(),
      [backend = library_backend_, promise]() {
        bool is_empty = false;
        {
          QMutexLocker l(backend->db()->Mutex());
          QSqlDatabase db(backend->db()->Connect());
          QSqlQuery q(db);
          q.prepare(QString("SELECT 1 FROM %1 LIMIT 1").arg(kSongsTable));
          if (q.exec() && !backend->db()->CheckErrors(q)) {
            is_empty = !q.next();
          }
        }
        promise->addResult(is_empty);
        promise->finish();
      },
      Qt::QueuedConnection);
}

void RemoteClementineService::StartLibrarySync() {
  if (sync_in_progress_ || !connection_->IsConnected()) return;
  sync_in_progress_ = true;
  ++sync_generation_;
  sync_task_id_ =
      app_->task_manager()->StartTask(tr("Fetching Remote Clementine library"));
  emit SyncStateChanged(true);
  connection_->FetchLibrary();
}

void RemoteClementineService::FinishSyncTask() {
  if (sync_task_id_) {
    app_->task_manager()->SetTaskFinished(sync_task_id_);
    sync_task_id_ = 0;
  }
  if (sync_in_progress_) {
    sync_in_progress_ = false;
    ++sync_generation_;
    emit SyncStateChanged(false);
  }
}

void RemoteClementineService::ClearLibrary() {
  QSettings s;
  s.beginGroup(kSettingsGroup);
  s.remove("synced_server_id");
  QMetaObject::invokeMethod(
      library_backend_.get(),
      [backend = library_backend_]() { backend->DeleteAll(); },
      Qt::QueuedConnection);
}

void RemoteClementineService::ResetSessionCache() {
  resolved_items_.clear();
  cover_prefetch_attempted_.clear();
  cover_prefetch_in_flight_.clear();
  cover_prefetch_queue_.clear();
  cover_prefetch_queued_.clear();
  dropped_cover_prefetch_ = false;
  pending_refresh_albums_.clear();
  refresh_all_missing_covers_ = false;
  cover_refresh_timer_->stop();
  proxy_->ClearAllowedPaths();
  ClearCoverState();
  FailPendingLoads();
}

void RemoteClementineService::FailPendingLoads() {
  if (pending_loads_.isEmpty()) return;
  const QList<PendingTrackLoad> loads = pending_loads_;
  pending_loads_.clear();
  for (const PendingTrackLoad& load : loads) {
    url_handler_->FinishAsyncLoad(UrlHandler::LoadResult(
        load.original_url, UrlHandler::LoadResult::Error));
  }
}

void RemoteClementineService::ClearCoverState() {
  QMutexLocker l(&cover_mutex_);
  cover_state_.server_id.clear();
  cover_state_.can_stream = false;
  cover_state_.cover_urls.clear();
}

RemoteClementineCredentials RemoteClementineService::LoadCredentials() {
  QSettings s;
  s.beginGroup(kSettingsGroup);

  RemoteClementineCredentials creds;
  creds.server_id = s.value("server_id").toString();
  creds.server_name = s.value("server_name").toString();
  creds.host = s.value("host").toString();
  const int port = s.value("port", 0).toInt();
  if (port > 0 && port <= 65535) {
    creds.port = static_cast<quint16>(port);
  }
  creds.device_id = s.value("device_id").toString();
  const QByteArray secret =
      QByteArray::fromBase64(s.value("device_secret").toString().toLatin1());
  if (secret.size() == remotekeys::kKeySize) {
    creds.device_secret = secret;
  }
  creds.key_exchange_group = s.value("key_exchange_group").toString();
  return creds;
}

void RemoteClementineService::SaveCredentials(
    const RemoteClementineCredentials& creds) {
  QSettings s;
  s.beginGroup(kSettingsGroup);
  s.setValue("server_id", creds.server_id);
  s.setValue("server_name", creds.server_name);
  s.setValue("host", creds.host);
  s.setValue("port", static_cast<int>(creds.port));
  s.setValue("device_id", creds.device_id);
  s.setValue("device_secret",
             QString::fromLatin1(creds.device_secret.toBase64()));
  s.setValue("key_exchange_group", creds.key_exchange_group);
  s.sync();
  RestrictToUser(s);
}

void RemoteClementineService::ClearStoredCredentials() {
  QSettings s;
  s.beginGroup(kSettingsGroup);
  s.remove("server_id");
  s.remove("server_name");
  s.remove("host");
  s.remove("port");
  s.remove("device_id");
  s.remove("device_secret");
  s.remove("key_exchange_group");
  s.sync();
}
