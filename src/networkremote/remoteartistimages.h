/* This file is part of Clementine.
   Copyright 2026, David Sansome <me@davidsansome.com>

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

#ifndef NETWORKREMOTE_REMOTEARTISTIMAGES_H_
#define NETWORKREMOTE_REMOTEARTISTIMAGES_H_

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QString>
#include <QUrl>
#include <functional>
#include <memory>
#include <string>

#include "remotecontrolmessages.pb.h"

class QNetworkAccessManager;
class QNetworkReply;
class QThreadPool;

// Sends network remote clients artist images on demand, using a pull-through
// persistent disk cache backed by Clementine's artist images endpoint.
//
// Desktop users who never receive REQUEST_ARTIST_IMAGES incur zero network
// traffic and zero disk activity (neither the network manager, worker pool,
// nor cache directory is created until needed).
//
// Lives on the main thread; all disk I/O, image decoding/scaling/encoding,
// SHA-256 hashing, and cache eviction run on a bounded worker thread pool so
// the UI thread never blocks.
class RemoteArtistImages : public QObject {
  Q_OBJECT

 public:
  static const int kMaxLoadingPerClient;
  static const int kMaxGlobalInFlight;
  static const int kMaxItems;
  static const int kDefaultSize;
  static const int kMaxSize;
  static const int kMaxArtistLength;
  static const int kMinPreferredImageSize;
  static const int kMaxImageDimension;
  static const qint64 kMaxImagePixels;
  static const qint64 kMaxMetadataBytes;
  static const qint64 kMaxDownloadBytes;
  static const qint64 kPositiveCacheTtlSecs;
  static const qint64 kNegativeCacheTtlSecs;
  static const qint64 kDefaultMaxCacheBytes;
  static const char* kDefaultEndpointUrl;

  struct Options {
    // Persistent disk cache directory. Defaults to
    // QStandardPaths::CacheLocation + "/artistimages".
    QString cache_dir;
    // Upstream metadata endpoint URL. Defaults to kDefaultEndpointUrl.
    QUrl endpoint_url;
    // Optional non-owning QNetworkAccessManager for tests. If null, a
    // NetworkAccessManager is created lazily on the first cache miss.
    QNetworkAccessManager* network = nullptr;
    // Maximum disk cache size in bytes before oldest-written eviction by file
    // mtime on write (mtime is used for TTL and not updated on cache hits).
    qint64 max_cache_bytes = kDefaultMaxCacheBytes;
    // Positive and negative cache TTLs in seconds.
    qint64 positive_ttl_secs = kPositiveCacheTtlSecs;
    qint64 negative_ttl_secs = kNegativeCacheTtlSecs;
    // Clock returning current Unix time in seconds (injectable for tests).
    std::function<qint64()> now_secs;
  };

  explicit RemoteArtistImages(QObject* parent = nullptr);
  explicit RemoteArtistImages(const Options& options,
                              QObject* parent = nullptr);
  ~RemoteArtistImages() override;

  // SHA-256 lowercase hex key of the normalized artist name
  // (artist.trimmed().toLower()).
  static QString CacheKey(const QString& artist);

  // Whether |url| is an allowed HTTP(S) image target. Defense-in-depth
  // scheme/IP-literal/redirect check (not DNS-level pinning) on top of
  // trusting data.clementine-player.org. When |allow_private_targets| is false
  // (the default when the configured metadata endpoint is not loopback),
  // loopback, link-local, private/CGNAT IP literals, and
  // localhost/.local/.internal hosts are rejected.
  static bool IsAllowedImageUrl(const QUrl& url,
                                bool allow_private_targets = false);

  // Whether |size| is within kMaxImageDimension per side and kMaxImagePixels
  // total pixels.
  static bool IsAllowedImageSize(const QSize& size);

  // Picks the candidate image URL from the fetchimages JSON array whose
  // longest edge is >= target_size (smallest such), or the largest available
  // if none reaches target_size. Ignores disallowed URLs.
  static QUrl ChooseCandidate(const QJsonArray& results, int target_size,
                              bool allow_private_targets = false);

 public slots:
  void HandleMessage(int client_id, const QByteArray& data);
  void ClientDisconnected(int client_id);

 signals:
  void SendToClient(int client_id, const QByteArray& data);

 private:
  enum class CacheStatus {
    Miss,
    Hit,
    NegativeHit,
  };

  struct EncodedImage {
    QByteArray jpeg;
    std::string hash;
  };

  struct CacheLookupResult {
    CacheStatus status = CacheStatus::Miss;
    EncodedImage encoded;
  };

  struct StoreResult {
    bool ok = false;
    QHash<int, EncodedImage> by_size;
  };

  struct Item {
    std::string artist;
    QString trimmed_artist;
    QString normalized_key;
    std::string known_hash;
    int size = 0;
  };

  struct Client {
    QList<Item> waiting;
    // Keyed by internal load id. Covers both async cache lookups and upstream
    // fetches for this client.
    QMap<quint64, Item> loading;
  };

  struct InFlightFetch {
    struct Waiter {
      int client_id = 0;
      quint64 load_id = 0;
    };
    QString artist_query;
    int requested_max_size = 0;
    bool started = false;
    bool storing = false;
    QPointer<QNetworkReply> reply;
    QList<Waiter> waiters;
  };

  QNetworkAccessManager* Network();
  QThreadPool* WorkerPool();

  void LoadNext(int client_id);
  void StartCacheLookup(int client_id, quint64 load_id, const Item& item);
  void OnCacheLookupFinished(const CacheLookupResult& result, int client_id,
                             quint64 load_id);

  void EnqueueUpstreamFetch(int client_id, quint64 load_id, const Item& item);
  void PumpGlobalFetches();
  void StartMetadataFetch(const QString& normalized_key);
  void OnMetadataFinished(const QString& normalized_key, QNetworkReply* reply);
  void StartImageDownload(const QString& normalized_key, const QUrl& image_url);
  void OnImageFinished(const QString& normalized_key, QNetworkReply* reply);
  void OnImageStored(const StoreResult& result, const QString& normalized_key);
  void WriteNegativeCacheAsyncAndComplete(const QString& normalized_key);
  void CompleteInFlightNoImage(const QString& normalized_key);

  void AttachRedirectGuard(QNetworkReply* reply);
  void AbortReply(QNetworkReply* reply);
  void SendEncoded(int client_id, const Item& item,
                   const EncodedImage& encoded);
  void SendNoImage(int client_id, const Item& item);

  QString cache_dir_;
  QUrl endpoint_url_;
  bool allow_private_targets_;
  QNetworkAccessManager* network_;
  std::unique_ptr<QThreadPool> worker_pool_;
  std::shared_ptr<QMutex> cache_mutex_;
  qint64 max_cache_bytes_;
  qint64 positive_ttl_secs_;
  qint64 negative_ttl_secs_;
  std::function<qint64()> now_secs_;

  quint64 next_load_id_;
  int active_upstream_fetches_;
  QMap<int, Client> clients_;
  // RemoteClient::id_ is monotonically increasing (sNextId++ in
  // remoteclient.cpp) and never reused within a process lifetime, so recording
  // disconnected IDs safely drops late queued messages after disconnect.
  QSet<int> disconnected_clients_;
  QList<int> disconnected_order_;
  QHash<QString, InFlightFetch> in_flight_;
  QList<QString> pending_upstream_keys_;
};

#endif  // NETWORKREMOTE_REMOTEARTISTIMAGES_H_
