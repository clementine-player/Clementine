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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESERVICE_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESERVICE_H_

#include <QHash>
#include <QList>
#include <QMutex>
#include <QPointer>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QUrl>
#include <memory>

#include "core/song.h"
#include "internet/core/internetmodel.h"
#include "internet/core/internetservice.h"
#include "internet/remoteclementine/remoteclementineconnection.h"
#include "internet/remoteclementine/remoteclementinediscovery.h"
#include "internet/remoteclementine/tlspsksocket.h"
#include "networkremote/pairing/pairinglink.h"

class QAction;
class QSortFilterProxyModel;
class QTimer;

class LibraryBackend;
class LibraryFilterWidget;
class LibraryModel;
class RemoteClementineProxy;
class RemoteClementineUrlHandler;

class RemoteClementineService : public InternetService {
  Q_OBJECT

 public:
  RemoteClementineService(Application* app, InternetModel* parent);
  ~RemoteClementineService() override;

  enum LoginState {
    LoginState_NotConfigured,
    LoginState_Connecting,
    LoginState_Connected,
    LoginState_SyncUnavailable,
    LoginState_ServerUnreachable,
    LoginState_AuthFailed,
    LoginState_DeviceForgotten,
  };
  Q_ENUM(LoginState)

  static const char* kServiceName;
  static const char* kSettingsGroup;
  static const char* kSongsTable;
  static const char* kFtsTable;
  static constexpr quint16 kDefaultPort = 5500;

  QStandardItem* CreateRootItem() override;
  void LazyPopulate(QStandardItem* item) override;
  void ShowContextMenu(const QPoint& global_pos) override;
  QWidget* HeaderWidget() const override;
  void ReloadSettings() override;

  bool ConfigRequired() override {
    return login_state_ != LoginState_Connected;
  }
  bool NeedsSetup() override {
    return login_state_ == LoginState_NotConfigured ||
           login_state_ == LoginState_DeviceForgotten;
  }

  LoginState login_state() const { return login_state_; }
  const RemoteClementineCredentials& credentials() const {
    return credentials_;
  }
  const RemoteServerCapabilities& capabilities() const { return capabilities_; }
  RemoteClementineDiscovery* discovery() const { return discovery_; }

  bool is_paired() const { return credentials_.is_valid(); }
  bool is_pairing() const { return pairing_in_progress_; }
  bool is_syncing() const { return sync_in_progress_; }
  QString server_id() const { return credentials_.server_id; }
  QString server_name() const;
  QString last_error() const { return last_error_; }

  bool CanStream() const;
  bool IsCurrentPlayingUrl(const QUrl& url) const;
  QUrl CachedMediaUrl(const QString& remote_url) const;

  void ResolveTrackAsync(const QUrl& original_url, const QString& remote_url,
                         const QString& sync_source_id, int remote_song_id);

  void PairWithWords(const QString& host, quint16 port,
                     const QString& server_name, const QString& canonical_code);
  void PairWithLink(const pairinglink::ParsedLink& link,
                    const QString& server_name = QString());
  void Unpair();

 signals:
  void LoginStateChanged(RemoteClementineService::LoginState state);
  void PairingSucceeded();
  void PairingFailed(const QString& message);
  void CredentialsChanged();
  void SyncStateChanged(bool syncing);

 public slots:
  void ShowConfig() override;
  void RefreshCatalogue();

 private slots:
  void OnPaired(const RemoteClementineCredentials& credentials);
  void OnCredentialsUpdated(const RemoteClementineCredentials& credentials);
  void OnPairingFailed(const QString& message);
  void OnConnected(const RemoteServerCapabilities& caps);
  void OnConnectFailed(TlsPskSocket::Error error, const QString& message);
  void OnDeviceForgotten();
  void OnDisconnected(const QString& reason);
  void OnLibraryDownloadProgress(int received_chunks, int total_chunks);
  void OnLibraryDownloaded(const QString& temp_sqlite_path);
  void OnLibraryDownloadFailed(const QString& message);
  void OnManifestResolved(const QString& source_id,
                          const QList<ResolvedRemoteItem>& items);
  void OnManifestFailed(const QString& source_id, const QString& message);
  void OnDiscoveredServersChanged(const QList<DiscoveredClementine>& servers);
  void OnReconnectTimeout();

 private:
  struct PendingTrackLoad {
    QUrl original_url;
    QString remote_url;
    QString active_source_id;
    int remote_song_id = -1;
    bool tried_song_fallback = false;
  };

  struct CoverState {
    QString server_id;
    bool can_stream = false;
    QHash<QString, QUrl> cover_urls;  // remote_url -> proxy cover URL
  };

  struct ImportResult {
    bool ok = false;
    SongList songs;
    QString error;
  };

  void ApplyLibraryViewSettings(bool reset);
  void PrefetchCoverSource(const QString& source_id);
  void PumpCoverPrefetchQueue();
  void ScheduleCoverArtRefresh(const QString& album_key, bool refresh_all);
  void FlushCoverArtRefresh();

  void SetLoginState(LoginState state);
  void ConnectWithCredentials();
  void ConnectToCandidate(const QString& host, quint16 port,
                          const QString& server_name);
  void ClearFailoverCandidate();
  void ScheduleReconnect();
  bool TryZeroconfFailover();
  QString LookupDiscoveredName(const QString& server_id) const;

  void CheckLibraryEmptyAndSync(const QString& server_id);
  void StartLibrarySync();
  void FinishSyncTask();
  void OnLibraryImported(quint64 generation, const QString& server_id,
                         const ImportResult& result);
  void OnLibraryWriteFinished(quint64 generation, const QString& server_id,
                              bool ok);
  void ClearLibrary();

  void ResetSessionCache();
  void FailPendingLoads();
  void ClearCoverState();

  static RemoteClementineCredentials LoadCredentials();
  static void SaveCredentials(const RemoteClementineCredentials& creds);
  static void ClearStoredCredentials();

  RemoteClementineUrlHandler* url_handler_;
  RemoteClementineConnection* connection_;
  RemoteClementineProxy* proxy_;
  RemoteClementineDiscovery* discovery_;
  QTimer* reconnect_timer_;
  QTimer* cover_refresh_timer_;

  QStandardItem* root_;
  std::shared_ptr<LibraryBackend> library_backend_;
  LibraryModel* library_model_;
  bool library_initialized_;
  QPointer<LibraryFilterWidget> library_filter_;
  QSortFilterProxyModel* library_sort_model_;
  QAction* refresh_action_;

  RemoteClementineCredentials credentials_;
  RemoteServerCapabilities capabilities_;
  QString candidate_host_;
  quint16 candidate_port_;
  QString candidate_server_name_;
  bool trying_failover_candidate_;
  QString forgotten_server_id_;
  QString forgotten_device_id_;
  QString last_error_;
  LoginState login_state_;
  bool pairing_in_progress_;
  int reconnect_backoff_msec_;

  int sync_task_id_;
  bool sync_in_progress_;
  quint64 sync_generation_;

  QHash<QString, ResolvedRemoteItem> resolved_items_;
  QList<PendingTrackLoad> pending_loads_;
  QSet<QString> cover_prefetch_attempted_;
  QSet<QString> cover_prefetch_in_flight_;
  QQueue<QString> cover_prefetch_queue_;
  QSet<QString> cover_prefetch_queued_;
  bool dropped_cover_prefetch_;
  QSet<QString> pending_refresh_albums_;
  bool refresh_all_missing_covers_;

  mutable QMutex cover_mutex_;
  CoverState cover_state_;
};

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESERVICE_H_
