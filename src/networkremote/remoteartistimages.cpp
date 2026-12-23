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

#include "remoteartistimages.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUrlQuery>
#include <algorithm>

#include "core/closure.h"
#include "core/concurrentrun.h"
#include "core/logging.h"
#include "core/network.h"

const int RemoteArtistImages::kMaxLoadingPerClient = 4;
const int RemoteArtistImages::kMaxGlobalInFlight = 8;
const int RemoteArtistImages::kMaxItems = 100;
const int RemoteArtistImages::kDefaultSize = 200;
const int RemoteArtistImages::kMaxSize = 1000;
const int RemoteArtistImages::kMaxArtistLength = 256;
const int RemoteArtistImages::kMinPreferredImageSize = 500;
const int RemoteArtistImages::kMaxImageDimension = 8000;
const qint64 RemoteArtistImages::kMaxImagePixels = 40LL * 1000 * 1000;
const qint64 RemoteArtistImages::kMaxMetadataBytes = 1LL * 1024 * 1024;
const qint64 RemoteArtistImages::kMaxDownloadBytes = 16LL * 1024 * 1024;
const qint64 RemoteArtistImages::kPositiveCacheTtlSecs = 30LL * 24 * 60 * 60;
const qint64 RemoteArtistImages::kNegativeCacheTtlSecs = 7LL * 24 * 60 * 60;
const qint64 RemoteArtistImages::kDefaultMaxCacheBytes = 100LL * 1024 * 1024;
const char* RemoteArtistImages::kDefaultEndpointUrl =
    "https://data.clementine-player.org/fetchimages";

namespace {

constexpr int kNetworkTimeoutMsec = 15000;
constexpr int kMaxRedirects = 5;
constexpr int kWorkerThreads = 2;
constexpr int kMaxDisconnectedHistory = 1024;

QString StripHostBracketsAndDots(const QString& raw_host) {
  QString host = raw_host.trimmed().toLower();
  if (host.startsWith('[') && host.endsWith(']') && host.size() > 2) {
    host = host.mid(1, host.size() - 2);
  }
  while (host.endsWith('.')) {
    host.chop(1);
  }
  return host;
}

bool IsLoopbackHost(const QString& raw_host) {
  const QString host = StripHostBracketsAndDots(raw_host);
  if (host.isEmpty()) return false;
  if (host == "localhost" || host.endsWith(".localhost")) return true;

  QHostAddress addr(host);
  if (addr.isNull()) return false;
  bool is_v4 = false;
  const quint32 v4 = addr.toIPv4Address(&is_v4);
  if (is_v4) addr = QHostAddress(v4);
  return addr.isLoopback();
}

bool LooksLikeObfuscatedNumericIp(const QString& host) {
  if (host.isEmpty()) return false;
  // Reject hosts composed only of digits/dots/hex-prefix (e.g. 2130706433,
  // 0x7f000001, 0177.0.0.1) that QHostAddress didn't parse as a standard IP.
  bool all_numeric_or_hex = true;
  for (const QChar ch : host) {
    const bool ok =
        ch.isDigit() || ch == '.' || ch == 'x' || (ch >= 'a' && ch <= 'f');
    if (!ok) {
      all_numeric_or_hex = false;
      break;
    }
  }
  return all_numeric_or_hex && host[0].isDigit();
}

QImage ScaleToFit(const QImage& image, int max_size) {
  if (image.isNull() || max_size <= 0) return image;
  if (image.width() <= max_size && image.height() <= max_size) return image;
  return image.scaled(QSize(max_size, max_size), Qt::KeepAspectRatio,
                      Qt::SmoothTransformation);
}

QByteArray ToJpeg(const QImage& image) {
  QImage opaque = image;
  if (image.hasAlphaChannel()) {
    // JPEGs have no transparency, and would show it as black.
    opaque = QImage(image.size(), QImage::Format_RGB32);
    opaque.fill(Qt::white);
    QPainter p(&opaque);
    p.drawImage(0, 0, image);
  }

  QByteArray data;
  QBuffer buffer(&data);
  buffer.open(QIODevice::WriteOnly);
  opaque.save(&buffer, "JPG");
  return data;
}

std::string Sha256Hex(const QByteArray& data) {
  return QCryptographicHash::hash(data, QCryptographicHash::Sha256)
      .toHex()
      .toStdString();
}

bool IsAllowedImageFormat(const QByteArray& format) {
  const QByteArray lower = format.toLower();
  return lower == "jpeg" || lower == "jpg" || lower == "png" ||
         lower == "webp" || lower == "gif";
}

QImage DecodeBoundedImage(QIODevice* device, const char* format = nullptr) {
  QImageReader reader(device, format ? QByteArray(format) : QByteArray());
  if (!IsAllowedImageFormat(reader.format())) return QImage();
  const QSize declared = reader.size();
  if (!declared.isValid() ||
      !RemoteArtistImages::IsAllowedImageSize(declared)) {
    return QImage();
  }
  const QImage image = reader.read();
  if (image.isNull() || !RemoteArtistImages::IsAllowedImageSize(image.size())) {
    return QImage();
  }
  return image;
}

QImage DecodeBoundedImageBytes(const QByteArray& bytes,
                               const char* format = nullptr) {
  QBuffer buf;
  buf.setData(bytes);
  if (!buf.open(QIODevice::ReadOnly)) return QImage();
  return DecodeBoundedImage(&buf, format);
}

QImage LoadBoundedImageFile(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return QImage();
  QImage image = DecodeBoundedImage(&file, "JPG");
  if (image.isNull()) {
    file.seek(0);
    image = DecodeBoundedImage(&file);
  }
  return image;
}

// Removes expired .missing (7d) and .jpg (30d) entries so zero-byte negative
// cache markers cannot accumulate unboundedly, then evicts oldest-written
// entries (by file mtime, which tracks TTL and is intentionally not modified
// on cache hits) until total size is at or below max_cache_bytes.
void EvictOldestWritten(const QString& cache_dir, qint64 max_cache_bytes,
                        qint64 now_secs, qint64 positive_ttl_secs,
                        qint64 negative_ttl_secs,
                        const QString& keep_filename) {
  QDir dir(cache_dir);
  const QFileInfoList all_entries =
      dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);

  QFileInfoList remaining;
  qint64 total_bytes = 0;
  for (const QFileInfo& fi : all_entries) {
    const QString name = fi.fileName();
    if (name != keep_filename) {
      const qint64 age = now_secs - fi.lastModified().toSecsSinceEpoch();
      const bool expired_missing =
          name.endsWith(".missing") && age >= negative_ttl_secs;
      const bool expired_jpg =
          name.endsWith(".jpg") && age >= positive_ttl_secs;
      if (expired_missing || expired_jpg) {
        QFile::remove(fi.absoluteFilePath());
        continue;
      }
    }
    remaining.append(fi);
    total_bytes += fi.size();
  }

  if (max_cache_bytes <= 0 || total_bytes <= max_cache_bytes) return;

  std::sort(remaining.begin(), remaining.end(),
            [](const QFileInfo& a, const QFileInfo& b) {
              const qint64 ta = a.lastModified().toMSecsSinceEpoch();
              const qint64 tb = b.lastModified().toMSecsSinceEpoch();
              if (ta != tb) return ta < tb;
              return a.fileName() < b.fileName();
            });

  for (const QFileInfo& fi : remaining) {
    if (total_bytes <= max_cache_bytes) break;
    if (fi.fileName() == keep_filename) continue;
    const qint64 size = fi.size();
    if (QFile::remove(fi.absoluteFilePath())) {
      total_bytes -= size;
    }
  }
}

QNetworkRequest MakeRequest(const QUrl& url) {
  QNetworkRequest request(url);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::UserVerifiedRedirectPolicy);
  request.setMaximumRedirectsAllowed(kMaxRedirects);
  request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                       QNetworkRequest::AlwaysNetwork);
  request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
  return request;
}

}  // namespace

RemoteArtistImages::RemoteArtistImages(QObject* parent)
    : RemoteArtistImages(Options(), parent) {}

RemoteArtistImages::RemoteArtistImages(const Options& options, QObject* parent)
    : QObject(parent),
      cache_dir_(options.cache_dir.isEmpty()
                     ? QStandardPaths::writableLocation(
                           QStandardPaths::CacheLocation) +
                           "/artistimages"
                     : options.cache_dir),
      endpoint_url_(options.endpoint_url.isValid() ? options.endpoint_url
                                                   : QUrl(kDefaultEndpointUrl)),
      allow_private_targets_(IsLoopbackHost(endpoint_url_.host())),
      network_(options.network),
      cache_mutex_(std::make_shared<QMutex>()),
      max_cache_bytes_(options.max_cache_bytes),
      positive_ttl_secs_(options.positive_ttl_secs),
      negative_ttl_secs_(options.negative_ttl_secs),
      now_secs_(options.now_secs
                    ? options.now_secs
                    : []() { return QDateTime::currentSecsSinceEpoch(); }),
      next_load_id_(0),
      active_upstream_fetches_(0) {}

RemoteArtistImages::~RemoteArtistImages() {
  for (auto it = in_flight_.begin(); it != in_flight_.end(); ++it) {
    AbortReply(it->reply.data());
  }
  in_flight_.clear();
  pending_upstream_keys_.clear();
  if (worker_pool_) {
    worker_pool_->waitForDone();
  }
}

QString RemoteArtistImages::CacheKey(const QString& artist) {
  const QByteArray normalized = artist.trimmed().toLower().toUtf8();
  return QString::fromLatin1(
      QCryptographicHash::hash(normalized, QCryptographicHash::Sha256).toHex());
}

bool RemoteArtistImages::IsAllowedImageUrl(const QUrl& url,
                                           bool allow_private_targets) {
  if (!url.isValid()) return false;
  const QString scheme = url.scheme().toLower();
  if (scheme != "http" && scheme != "https") return false;

  const QString host = StripHostBracketsAndDots(url.host());
  if (host.isEmpty()) return false;
  if (allow_private_targets) return true;

  if (host == "localhost" || host.endsWith(".localhost") ||
      host.endsWith(".local") || host.endsWith(".internal")) {
    return false;
  }

  QHostAddress addr(host);
  if (!addr.isNull()) {
    bool is_v4 = false;
    const quint32 v4 = addr.toIPv4Address(&is_v4);
    if (is_v4) addr = QHostAddress(v4);

    if (!addr.isGlobal() || addr.isLoopback() || addr.isLinkLocal() ||
        addr.isUniqueLocalUnicast() || addr.isMulticast() ||
        addr.isBroadcast() ||
        addr.isInSubnet(QHostAddress::parseSubnet("10.0.0.0/8")) ||
        addr.isInSubnet(QHostAddress::parseSubnet("172.16.0.0/12")) ||
        addr.isInSubnet(QHostAddress::parseSubnet("192.168.0.0/16")) ||
        addr.isInSubnet(QHostAddress::parseSubnet("100.64.0.0/10")) ||
        addr.isInSubnet(QHostAddress::parseSubnet("0.0.0.0/8"))) {
      return false;
    }
    return true;
  }

  if (LooksLikeObfuscatedNumericIp(host)) return false;
  return true;
}

bool RemoteArtistImages::IsAllowedImageSize(const QSize& size) {
  if (size.width() <= 0 || size.height() <= 0) return false;
  if (size.width() > kMaxImageDimension || size.height() > kMaxImageDimension) {
    return false;
  }
  const qint64 pixels = static_cast<qint64>(size.width()) * size.height();
  return pixels <= kMaxImagePixels;
}

QUrl RemoteArtistImages::ChooseCandidate(const QJsonArray& results,
                                         int target_size,
                                         bool allow_private_targets) {
  struct Candidate {
    QUrl url;
    int edge = 0;
    qint64 area = 0;
  };

  bool has_ge = false;
  Candidate best_ge;
  bool has_any = false;
  Candidate best_any;

  for (const QJsonValue& value : results) {
    if (!value.isObject()) continue;
    const QJsonObject obj = value.toObject();
    const QUrl url(obj["url"].toString());
    if (!IsAllowedImageUrl(url, allow_private_targets)) continue;

    const int width = std::max(0, obj["width"].toInt());
    const int height = std::max(0, obj["height"].toInt());
    const int edge = std::max(width, height);
    const qint64 area = static_cast<qint64>(width) * height;
    const Candidate cand{url, edge, area};

    if (edge >= target_size) {
      if (!has_ge || cand.edge < best_ge.edge ||
          (cand.edge == best_ge.edge && cand.area < best_ge.area)) {
        best_ge = cand;
        has_ge = true;
      }
    }
    if (!has_any || cand.edge > best_any.edge ||
        (cand.edge == best_any.edge && cand.area > best_any.area)) {
      best_any = cand;
      has_any = true;
    }
  }

  if (has_ge) return best_ge.url;
  if (has_any) return best_any.url;
  return QUrl();
}

QNetworkAccessManager* RemoteArtistImages::Network() {
  if (!network_) {
    network_ = new NetworkAccessManager(kNetworkTimeoutMsec, this);
  }
  return network_;
}

QThreadPool* RemoteArtistImages::WorkerPool() {
  if (!worker_pool_) {
    worker_pool_.reset(new QThreadPool);
    worker_pool_->setMaxThreadCount(kWorkerThreads);
  }
  return worker_pool_.get();
}

void RemoteArtistImages::HandleMessage(int client_id, const QByteArray& data) {
  if (disconnected_clients_.contains(client_id)) return;

  cpb::remote::Message msg;
  if (!msg.ParseFromArray(data.constData(), data.size())) return;
  if (msg.type() != cpb::remote::REQUEST_ARTIST_IMAGES) return;

  const cpb::remote::RequestArtistImages& request = msg.request_artist_images();
  const int size = request.max_size() > 0
                       ? std::min(request.max_size(), kMaxSize)
                       : kDefaultSize;

  if (request.items_size() == 0 && !clients_.contains(client_id)) return;

  Client* client = &clients_[client_id];
  client->waiting.clear();
  const int count = std::min(request.items_size(), kMaxItems);
  for (int i = 0; i < count; ++i) {
    const cpb::remote::RequestArtistImages::Item& item = request.items(i);
    // One that's loading already is sent when it's done.
    const auto same = [&item, size](const Item& other) {
      return other.artist == item.artist() && other.size == size;
    };
    if (std::any_of(client->loading.cbegin(), client->loading.cend(), same) ||
        std::any_of(client->waiting.cbegin(), client->waiting.cend(), same)) {
      continue;
    }
    client->waiting << Item{item.artist(), QString(), QString(),
                            item.known_hash(), size};
  }
  LoadNext(client_id);
}

void RemoteArtistImages::ClientDisconnected(int client_id) {
  if (!disconnected_clients_.contains(client_id)) {
    disconnected_clients_.insert(client_id);
    disconnected_order_.append(client_id);
    while (disconnected_order_.size() > kMaxDisconnectedHistory) {
      disconnected_clients_.remove(disconnected_order_.takeFirst());
    }
  }

  const Client client = clients_.take(client_id);
  QSet<QString> keys;
  for (auto it = client.loading.cbegin(); it != client.loading.cend(); ++it) {
    if (!it->normalized_key.isEmpty()) {
      keys.insert(it->normalized_key);
    }
  }

  bool freed_slot = false;
  for (const QString& key : keys) {
    auto fit = in_flight_.find(key);
    if (fit == in_flight_.end()) continue;

    QList<InFlightFetch::Waiter>* waiters = &fit->waiters;
    waiters->erase(std::remove_if(waiters->begin(), waiters->end(),
                                  [client_id](const InFlightFetch::Waiter& w) {
                                    return w.client_id == client_id;
                                  }),
                   waiters->end());
    if (waiters->isEmpty() && !fit->storing) {
      const bool was_started = fit->started;
      QNetworkReply* reply = fit->reply.data();
      in_flight_.erase(fit);
      pending_upstream_keys_.removeAll(key);
      AbortReply(reply);
      if (was_started) {
        --active_upstream_fetches_;
        freed_slot = true;
      }
    }
  }

  if (freed_slot) {
    PumpGlobalFetches();
  }
}

void RemoteArtistImages::LoadNext(int client_id) {
  auto it = clients_.find(client_id);
  if (it == clients_.end()) return;

  while (!it->waiting.isEmpty() && it->loading.count() < kMaxLoadingPerClient) {
    Item item = it->waiting.takeFirst();
    const QString artist_qstr = QString::fromUtf8(
        item.artist.data(), static_cast<int>(item.artist.size()));
    const QString trimmed = artist_qstr.trimmed();
    if (trimmed.isEmpty() || artist_qstr.size() > kMaxArtistLength) {
      SendNoImage(client_id, item);
      // Yield back to the event loop if more items remain so a burst of
      // invalid entries doesn't monopolize the main thread.
      if (clients_.contains(client_id) &&
          !clients_[client_id].waiting.isEmpty()) {
        PostTo(this, &RemoteArtistImages::LoadNext, client_id);
      }
      return;
    }

    item.trimmed_artist = trimmed;
    item.normalized_key = CacheKey(trimmed);

    const quint64 load_id = ++next_load_id_;
    it->loading[load_id] = item;
    if (in_flight_.contains(item.normalized_key)) {
      EnqueueUpstreamFetch(client_id, load_id, item);
    } else {
      StartCacheLookup(client_id, load_id, item);
    }

    // Re-lookup in case anything modified clients_.
    it = clients_.find(client_id);
    if (it == clients_.end()) return;
  }
}

void RemoteArtistImages::StartCacheLookup(int client_id, quint64 load_id,
                                          const Item& item) {
  const QString cache_dir = cache_dir_;
  const std::shared_ptr<QMutex> mutex = cache_mutex_;
  const QString key = item.normalized_key;
  const int target_size = item.size;
  const qint64 now = now_secs_();
  const qint64 positive_ttl = positive_ttl_secs_;
  const qint64 negative_ttl = negative_ttl_secs_;

  QFuture<CacheLookupResult> future = ConcurrentRun::Run<CacheLookupResult>(
      WorkerPool(),
      [cache_dir, mutex, key, target_size, now, positive_ttl, negative_ttl]() {
        CacheLookupResult res;
        QImage image;
        {
          QMutexLocker lock(mutex.get());
          const QDir dir(cache_dir);
          const QString pos_path = dir.filePath(key + ".jpg");
          const QFileInfo pos_info(pos_path);
          if (pos_info.exists() && pos_info.isFile()) {
            const qint64 age = now - pos_info.lastModified().toSecsSinceEpoch();
            if (age < positive_ttl) {
              image = LoadBoundedImageFile(pos_path);
              if (image.isNull()) {
                // Corrupt or oversized file on disk: remove and re-fetch.
                QFile::remove(pos_path);
              }
            }
          }

          if (image.isNull()) {
            const QString neg_path = dir.filePath(key + ".missing");
            const QFileInfo neg_info(neg_path);
            if (neg_info.exists() && neg_info.isFile()) {
              const qint64 age =
                  now - neg_info.lastModified().toSecsSinceEpoch();
              if (age < negative_ttl) {
                res.status = CacheStatus::NegativeHit;
                return res;
              }
            }
            res.status = CacheStatus::Miss;
            return res;
          }
        }

        // Scale, encode, and hash outside the disk mutex on the worker thread.
        const QByteArray jpeg = ToJpeg(ScaleToFit(image, target_size));
        if (jpeg.isEmpty()) {
          res.status = CacheStatus::Miss;
          return res;
        }
        res.status = CacheStatus::Hit;
        res.encoded.jpeg = jpeg;
        res.encoded.hash = Sha256Hex(jpeg);
        return res;
      });

  NewClosure(future, this, &RemoteArtistImages::OnCacheLookupFinished,
             client_id, load_id);
}

void RemoteArtistImages::OnCacheLookupFinished(const CacheLookupResult& result,
                                               int client_id, quint64 load_id) {
  auto cit = clients_.find(client_id);
  if (cit == clients_.end() || !cit->loading.contains(load_id)) return;

  if (result.status == CacheStatus::Hit) {
    const Item item = cit->loading.take(load_id);
    SendEncoded(client_id, item, result.encoded);
    PostTo(this, &RemoteArtistImages::LoadNext, client_id);
    return;
  }

  if (result.status == CacheStatus::NegativeHit) {
    const Item item = cit->loading.take(load_id);
    SendNoImage(client_id, item);
    PostTo(this, &RemoteArtistImages::LoadNext, client_id);
    return;
  }

  const Item item = cit->loading.value(load_id);
  EnqueueUpstreamFetch(client_id, load_id, item);
}

void RemoteArtistImages::EnqueueUpstreamFetch(int client_id, quint64 load_id,
                                              const Item& item) {
  auto fit = in_flight_.find(item.normalized_key);
  if (fit != in_flight_.end()) {
    fit->requested_max_size = std::max(fit->requested_max_size, item.size);
    fit->waiters << InFlightFetch::Waiter{client_id, load_id};
    return;
  }

  InFlightFetch fetch;
  fetch.artist_query = item.trimmed_artist;
  fetch.requested_max_size = item.size;
  fetch.waiters << InFlightFetch::Waiter{client_id, load_id};
  in_flight_.insert(item.normalized_key, fetch);
  pending_upstream_keys_.append(item.normalized_key);
  PumpGlobalFetches();
}

void RemoteArtistImages::PumpGlobalFetches() {
  while (active_upstream_fetches_ < kMaxGlobalInFlight &&
         !pending_upstream_keys_.isEmpty()) {
    const QString key = pending_upstream_keys_.takeFirst();
    auto fit = in_flight_.find(key);
    if (fit == in_flight_.end() || fit->started) continue;
    fit->started = true;
    ++active_upstream_fetches_;
    StartMetadataFetch(key);
  }
}

void RemoteArtistImages::AttachRedirectGuard(QNetworkReply* reply) {
  const bool allow_private = allow_private_targets_;
  connect(reply, &QNetworkReply::redirected, this,
          [reply, allow_private](const QUrl& redirected_url) {
            const bool https_downgrade =
                reply->url().scheme().compare("https", Qt::CaseInsensitive) ==
                    0 &&
                redirected_url.scheme().compare("http", Qt::CaseInsensitive) ==
                    0;
            if (https_downgrade ||
                !IsAllowedImageUrl(redirected_url, allow_private)) {
              qLog(Warning)
                  << "Blocking disallowed redirect for artist image fetch:"
                  << redirected_url;
              reply->abort();
              return;
            }
            emit reply->redirectAllowed();
          });
}

void RemoteArtistImages::StartMetadataFetch(const QString& normalized_key) {
  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) return;

  QUrl url = endpoint_url_;
  QUrlQuery query(url);
  query.addQueryItem("artist", fit->artist_query);
  url.setQuery(query);

  qLog(Debug) << "Fetching artist images metadata:" << url;

  QNetworkReply* reply = Network()->get(MakeRequest(url));
  if (!reply) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  // Re-lookup in case a synchronous mock NAM already completed or modified map.
  fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) {
    AbortReply(reply);
    return;
  }
  fit->reply = reply;
  AttachRedirectGuard(reply);

  auto abort_if_oversized = [this, normalized_key, reply](qint64 size_seen) {
    if (size_seen > kMaxMetadataBytes) {
      qLog(Warning) << "Aborting oversized artist images metadata response";
      auto it = in_flight_.find(normalized_key);
      if (it != in_flight_.end() && it->reply == reply) {
        it->reply.clear();
        AbortReply(reply);
        CompleteInFlightNoImage(normalized_key);
      }
    }
  };
  connect(reply, &QNetworkReply::downloadProgress, this,
          [abort_if_oversized](qint64 received, qint64 total) {
            abort_if_oversized(std::max(received, total));
          });
  connect(reply, &QNetworkReply::readyRead, this,
          [reply, abort_if_oversized]() {
            abort_if_oversized(reply->bytesAvailable());
          });
  connect(reply, &QNetworkReply::finished, this,
          [this, normalized_key, reply]() {
            OnMetadataFinished(normalized_key, reply);
          });
}

void RemoteArtistImages::OnMetadataFinished(const QString& normalized_key,
                                            QNetworkReply* reply) {
  reply->deleteLater();

  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end() || fit->reply != reply) return;
  fit->reply.clear();

  const int http_status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  const QNetworkReply::NetworkError net_error = reply->error();

  if (http_status == 404) {
    WriteNegativeCacheAsyncAndComplete(normalized_key);
    return;
  }

  if (net_error != QNetworkReply::NoError ||
      (http_status != 0 && http_status != 200)) {
    qLog(Debug) << "Artist images metadata request failed:" << http_status
                << net_error;
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  const QByteArray payload = reply->read(kMaxMetadataBytes + 1);
  if (payload.isEmpty() || payload.size() > kMaxMetadataBytes) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  QJsonParseError parse_error;
  const QJsonDocument doc = QJsonDocument::fromJson(payload, &parse_error);
  if (parse_error.error != QJsonParseError::NoError || !doc.isArray()) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  const QJsonArray results = doc.array();
  const int target_size =
      std::max(fit->requested_max_size, kMinPreferredImageSize);
  const QUrl image_url =
      ChooseCandidate(results, target_size, allow_private_targets_);
  if (!image_url.isValid()) {
    if (results.isEmpty()) {
      WriteNegativeCacheAsyncAndComplete(normalized_key);
    } else {
      CompleteInFlightNoImage(normalized_key);
    }
    return;
  }

  StartImageDownload(normalized_key, image_url);
}

void RemoteArtistImages::StartImageDownload(const QString& normalized_key,
                                            const QUrl& image_url) {
  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) return;

  qLog(Debug) << "Downloading artist image:" << image_url;

  QNetworkReply* reply = Network()->get(MakeRequest(image_url));
  if (!reply) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) {
    AbortReply(reply);
    return;
  }
  fit->reply = reply;
  AttachRedirectGuard(reply);

  auto abort_if_oversized = [this, normalized_key, reply](qint64 size_seen) {
    if (size_seen > kMaxDownloadBytes) {
      qLog(Warning) << "Aborting oversized artist image download";
      auto it = in_flight_.find(normalized_key);
      if (it != in_flight_.end() && it->reply == reply) {
        it->reply.clear();
        AbortReply(reply);
        CompleteInFlightNoImage(normalized_key);
      }
    }
  };
  connect(reply, &QNetworkReply::downloadProgress, this,
          [abort_if_oversized](qint64 received, qint64 total) {
            abort_if_oversized(std::max(received, total));
          });
  connect(reply, &QNetworkReply::readyRead, this,
          [reply, abort_if_oversized]() {
            abort_if_oversized(reply->bytesAvailable());
          });
  connect(reply, &QNetworkReply::finished, this,
          [this, normalized_key, reply]() {
            OnImageFinished(normalized_key, reply);
          });
}

void RemoteArtistImages::OnImageFinished(const QString& normalized_key,
                                         QNetworkReply* reply) {
  reply->deleteLater();

  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end() || fit->reply != reply) return;
  fit->reply.clear();

  const int http_status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  const QNetworkReply::NetworkError net_error = reply->error();
  if (net_error != QNetworkReply::NoError ||
      (http_status != 0 && http_status != 200)) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  const QByteArray bytes = reply->read(kMaxDownloadBytes + 1);
  if (bytes.isEmpty() || bytes.size() > kMaxDownloadBytes) {
    CompleteInFlightNoImage(normalized_key);
    return;
  }

  QSet<int> requested_sizes;
  for (const InFlightFetch::Waiter& waiter : fit->waiters) {
    auto cit = clients_.find(waiter.client_id);
    if (cit == clients_.end()) continue;
    auto lit = cit->loading.find(waiter.load_id);
    if (lit != cit->loading.end()) {
      requested_sizes.insert(lit->size);
    }
  }

  fit->storing = true;
  const QString cache_dir = cache_dir_;
  const std::shared_ptr<QMutex> mutex = cache_mutex_;
  const qint64 max_cache_bytes = max_cache_bytes_;
  const qint64 now = now_secs_();
  const qint64 positive_ttl = positive_ttl_secs_;
  const qint64 negative_ttl = negative_ttl_secs_;
  const QList<int> sizes = requested_sizes.values();

  QFuture<StoreResult> future = ConcurrentRun::Run<StoreResult>(
      WorkerPool(), [cache_dir, mutex, normalized_key, bytes, max_cache_bytes,
                     now, positive_ttl, negative_ttl, sizes]() {
        StoreResult result;
        const QImage image = DecodeBoundedImageBytes(bytes);
        if (image.isNull()) return result;

        const QImage bounded = ScaleToFit(image, kMaxSize);
        const QByteArray cached_jpeg = ToJpeg(bounded);
        if (cached_jpeg.isEmpty()) return result;

        {
          QMutexLocker lock(mutex.get());
          QDir dir(cache_dir);
          if (dir.mkpath(".")) {
            const QString path = dir.filePath(normalized_key + ".jpg");
            QSaveFile file(path);
            if (file.open(QIODevice::WriteOnly)) {
              if (file.write(cached_jpeg) == cached_jpeg.size() &&
                  file.commit()) {
                QFile::remove(dir.filePath(normalized_key + ".missing"));
                EvictOldestWritten(cache_dir, max_cache_bytes, now,
                                   positive_ttl, negative_ttl,
                                   QFileInfo(path).fileName());
              } else {
                file.cancelWriting();
              }
            }
          }
        }

        // Decode from the exact JPEG bytes written to disk so the first
        // response hashes identically to subsequent cache hits.
        QImage cached_image = DecodeBoundedImageBytes(cached_jpeg, "JPG");
        if (cached_image.isNull()) cached_image = bounded;

        for (int sz : sizes) {
          const QByteArray scaled_jpeg = ToJpeg(ScaleToFit(cached_image, sz));
          if (!scaled_jpeg.isEmpty()) {
            result.by_size.insert(
                sz, EncodedImage{scaled_jpeg, Sha256Hex(scaled_jpeg)});
          }
        }
        result.ok = true;
        return result;
      });

  NewClosure(future, this, &RemoteArtistImages::OnImageStored, normalized_key);
}

void RemoteArtistImages::OnImageStored(const StoreResult& result,
                                       const QString& normalized_key) {
  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) return;

  const InFlightFetch fetch = in_flight_.take(normalized_key);
  if (fetch.started) {
    --active_upstream_fetches_;
  }

  QList<int> clients_to_pump;
  for (const InFlightFetch::Waiter& waiter : fetch.waiters) {
    auto cit = clients_.find(waiter.client_id);
    if (cit == clients_.end()) continue;
    if (!cit->loading.contains(waiter.load_id)) continue;

    if (result.ok) {
      auto sit = result.by_size.find(cit->loading[waiter.load_id].size);
      if (sit != result.by_size.end()) {
        const Item item = cit->loading.take(waiter.load_id);
        SendEncoded(waiter.client_id, item, sit.value());
        if (!clients_to_pump.contains(waiter.client_id)) {
          clients_to_pump << waiter.client_id;
        }
      } else {
        // A waiter joined with a new size while storing; serve from the
        // freshly written disk cache on the worker pool.
        const Item item = cit->loading.value(waiter.load_id);
        StartCacheLookup(waiter.client_id, waiter.load_id, item);
      }
    } else {
      const Item item = cit->loading.take(waiter.load_id);
      SendNoImage(waiter.client_id, item);
      if (!clients_to_pump.contains(waiter.client_id)) {
        clients_to_pump << waiter.client_id;
      }
    }
  }

  for (int client_id : clients_to_pump) {
    if (clients_.contains(client_id)) {
      PostTo(this, &RemoteArtistImages::LoadNext, client_id);
    }
  }
  PumpGlobalFetches();
}

void RemoteArtistImages::WriteNegativeCacheAsyncAndComplete(
    const QString& normalized_key) {
  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) return;
  fit->storing = true;

  const QString cache_dir = cache_dir_;
  const std::shared_ptr<QMutex> mutex = cache_mutex_;
  const qint64 max_cache_bytes = max_cache_bytes_;
  const qint64 now = now_secs_();
  const qint64 positive_ttl = positive_ttl_secs_;
  const qint64 negative_ttl = negative_ttl_secs_;

  QFuture<void> future = ConcurrentRun::Run<void>(
      WorkerPool(), [cache_dir, mutex, normalized_key, max_cache_bytes, now,
                     positive_ttl, negative_ttl]() {
        QMutexLocker lock(mutex.get());
        QDir dir(cache_dir);
        if (!dir.mkpath(".")) return;

        const QString path = dir.filePath(normalized_key + ".missing");
        QSaveFile file(path);
        if (file.open(QIODevice::WriteOnly)) {
          if (file.commit()) {
            QFile::remove(dir.filePath(normalized_key + ".jpg"));
            EvictOldestWritten(cache_dir, max_cache_bytes, now, positive_ttl,
                               negative_ttl, QFileInfo(path).fileName());
          } else {
            file.cancelWriting();
          }
        }
      });

  NewClosure(future, this, &RemoteArtistImages::CompleteInFlightNoImage,
             normalized_key);
}

void RemoteArtistImages::CompleteInFlightNoImage(
    const QString& normalized_key) {
  auto fit = in_flight_.find(normalized_key);
  if (fit == in_flight_.end()) return;

  const InFlightFetch fetch = in_flight_.take(normalized_key);
  if (fetch.started) {
    --active_upstream_fetches_;
  }

  QList<int> clients_to_pump;
  for (const InFlightFetch::Waiter& waiter : fetch.waiters) {
    auto cit = clients_.find(waiter.client_id);
    if (cit == clients_.end()) continue;
    if (!cit->loading.contains(waiter.load_id)) continue;

    const Item item = cit->loading.take(waiter.load_id);
    SendNoImage(waiter.client_id, item);
    if (!clients_to_pump.contains(waiter.client_id)) {
      clients_to_pump << waiter.client_id;
    }
  }

  for (int client_id : clients_to_pump) {
    if (clients_.contains(client_id)) {
      PostTo(this, &RemoteArtistImages::LoadNext, client_id);
    }
  }
  PumpGlobalFetches();
}

void RemoteArtistImages::AbortReply(QNetworkReply* reply) {
  if (!reply) return;
  reply->disconnect(this);
  if (reply->isRunning()) {
    reply->abort();
  }
  reply->deleteLater();
}

void RemoteArtistImages::SendEncoded(int client_id, const Item& item,
                                     const EncodedImage& encoded) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::ARTIST_IMAGE);
  cpb::remote::ResponseArtistImage* response =
      msg.mutable_response_artist_image();
  response->set_artist(item.artist);

  if (encoded.jpeg.isEmpty()) {
    response->set_status(cpb::remote::ResponseArtistImage::STATUS_NO_IMAGE);
  } else {
    response->set_hash(encoded.hash);
    if (encoded.hash == item.known_hash) {
      response->set_status(
          cpb::remote::ResponseArtistImage::STATUS_NOT_MODIFIED);
    } else {
      response->set_status(cpb::remote::ResponseArtistImage::STATUS_OK);
      response->set_data(encoded.jpeg.constData(), encoded.jpeg.size());
    }
  }

  const std::string out = msg.SerializeAsString();
  emit SendToClient(client_id, QByteArray(out.data(), out.size()));
}

void RemoteArtistImages::SendNoImage(int client_id, const Item& item) {
  SendEncoded(client_id, item, EncodedImage());
}
