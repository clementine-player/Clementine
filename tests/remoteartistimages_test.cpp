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

#include "networkremote/remoteartistimages.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>

#include "gtest/gtest.h"
#include "test_utils.h"

namespace {

using cpb::remote::RequestArtistImages;
using cpb::remote::ResponseArtistImage;

bool WaitUntil(const std::function<bool()>& condition, int timeout_ms = 5000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() >= timeout_ms) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  return true;
}

QByteArray MakeJpegBytes(int width, int height, const QColor& color) {
  QImage image(width, height, QImage::Format_RGB32);
  image.fill(color);
  QByteArray bytes;
  QBuffer buf(&bytes);
  buf.open(QIODevice::WriteOnly);
  image.save(&buf, "JPG");
  return bytes;
}

QByteArray MakePngBytes(int width, int height, const QColor& color) {
  QImage image(width, height, QImage::Format_RGB32);
  image.fill(color);
  QByteArray bytes;
  QBuffer buf(&bytes);
  buf.open(QIODevice::WriteOnly);
  image.save(&buf, "PNG");
  return bytes;
}

quint32 PngCrc32(const uchar* data, int length) {
  quint32 crc = 0xffffffffU;
  for (int i = 0; i < length; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
  }
  return crc ^ 0xffffffffU;
}

// Builds a real PNG header (8-byte signature + 25-byte IHDR chunk with
// big-endian width/height and CRC-32) without allocating pixel memory, to
// verify QImageReader bomb checks before decode on an allowed PNG format.
QByteArray MakePngHeaderWithDimensions(quint32 width, quint32 height) {
  static const uchar kSignature[8] = {0x89, 'P',  'N',  'G',
                                      '\r', '\n', 0x1a, '\n'};
  QByteArray png;
  png.reserve(33);
  png.append(reinterpret_cast<const char*>(kSignature), 8);

  uchar ihdr_len[4];
  qToBigEndian<quint32>(13, ihdr_len);
  png.append(reinterpret_cast<const char*>(ihdr_len), 4);

  QByteArray chunk_type_and_data(17, '\0');
  memcpy(chunk_type_and_data.data(), "IHDR", 4);
  qToBigEndian<quint32>(
      width, reinterpret_cast<uchar*>(chunk_type_and_data.data() + 4));
  qToBigEndian<quint32>(
      height, reinterpret_cast<uchar*>(chunk_type_and_data.data() + 8));
  chunk_type_and_data[12] = 8;  // bit depth
  chunk_type_and_data[13] = 2;  // color type: RGB
  chunk_type_and_data[14] = 0;  // compression
  chunk_type_and_data[15] = 0;  // filter
  chunk_type_and_data[16] = 0;  // interlace
  png.append(chunk_type_and_data);

  uchar crc_be[4];
  qToBigEndian<quint32>(
      PngCrc32(reinterpret_cast<const uchar*>(chunk_type_and_data.constData()),
               chunk_type_and_data.size()),
      crc_be);
  png.append(reinterpret_cast<const char*>(crc_be), 4);
  return png;
}

class FakeReply : public QNetworkReply {
 public:
  explicit FakeReply(const QNetworkRequest& req, QObject* parent = nullptr)
      : QNetworkReply(parent),
        pos_(0),
        aborted_(false),
        finished_(false),
        redirect_allowed_(false) {
    setRequest(req);
    setUrl(req.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setOpenMode(QIODevice::ReadOnly);
    setFinished(false);
    connect(this, &QNetworkReply::redirectAllowed, this,
            [this]() { redirect_allowed_ = true; });
  }

  bool was_aborted() const { return aborted_; }
  bool was_redirect_allowed() const { return redirect_allowed_; }

  void TriggerRedirect(const QUrl& target) {
    redirect_allowed_ = false;
    emit redirected(target);
  }

  void EmitDownloadProgress(qint64 received, qint64 total) {
    emit downloadProgress(received, total);
  }

  void Complete(int http_status, const QByteArray& body,
                QNetworkReply::NetworkError err = QNetworkReply::NoError) {
    if (finished_) return;
    finished_ = true;
    data_ = body;
    pos_ = 0;
    if (http_status > 0) {
      setAttribute(QNetworkRequest::HttpStatusCodeAttribute, http_status);
    }
    if (err != QNetworkReply::NoError) {
      setError(err, "fake error");
    }
    setFinished(true);
    emit finished();
  }

  void abort() override {
    if (finished_) return;
    finished_ = true;
    aborted_ = true;
    setError(QNetworkReply::OperationCanceledError, "aborted");
    setFinished(true);
    emit finished();
  }

  qint64 bytesAvailable() const override {
    return data_.size() - pos_ + QNetworkReply::bytesAvailable();
  }

 protected:
  qint64 readData(char* data, qint64 max_size) override {
    if (pos_ >= data_.size()) return -1;
    const qint64 n = std::min<qint64>(data_.size() - pos_, max_size);
    memcpy(data, data_.constData() + pos_, static_cast<size_t>(n));
    pos_ += n;
    return n;
  }

 private:
  QByteArray data_;
  qint64 pos_;
  bool aborted_;
  bool finished_;
  bool redirect_allowed_;
};

class FakeNetworkAccessManager : public QNetworkAccessManager {
 public:
  QList<FakeReply*> replies;
  QList<QUrl> requested_urls;

  FakeReply* TakeFirst() {
    EXPECT_FALSE(replies.isEmpty());
    return replies.isEmpty() ? nullptr : replies.takeFirst();
  }

 protected:
  QNetworkReply* createRequest(Operation op, const QNetworkRequest& request,
                               QIODevice* outgoing_data) override {
    Q_UNUSED(op);
    Q_UNUSED(outgoing_data);
    requested_urls << request.url();
    FakeReply* reply = new FakeReply(request, this);
    replies << reply;
    return reply;
  }
};

class RemoteArtistImagesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    now_ = QDateTime::currentSecsSinceEpoch();
    cache_dir_ = dir_.filePath("artistimages");
    CreateService();
  }

  void CreateService(
      qint64 max_cache_bytes = RemoteArtistImages::kDefaultMaxCacheBytes) {
    RemoteArtistImages::Options opts;
    opts.cache_dir = cache_dir_;
    opts.endpoint_url = QUrl("https://example.test/fetchimages");
    opts.network = &nam_;
    opts.max_cache_bytes = max_cache_bytes;
    opts.now_secs = [this]() { return now_; };
    service_.reset(new RemoteArtistImages(opts));
    sent_.reset(
        new QSignalSpy(service_.get(), SIGNAL(SendToClient(int, QByteArray))));
  }

  void Request(const RequestArtistImages& request, int client_id = 1) {
    cpb::remote::Message msg;
    msg.set_type(cpb::remote::REQUEST_ARTIST_IMAGES);
    *msg.mutable_request_artist_images() = request;
    const std::string data = msg.SerializeAsString();
    service_->HandleMessage(client_id, QByteArray(data.data(), data.size()));
  }

  void RequestOne(const std::string& artist, int max_size = 0,
                  const std::string& known_hash = std::string(),
                  int client_id = 1) {
    RequestArtistImages request;
    RequestArtistImages::Item* item = request.add_items();
    item->set_artist(artist);
    if (!known_hash.empty()) item->set_known_hash(known_hash);
    if (max_size != 0) request.set_max_size(max_size);
    Request(request, client_id);
  }

  bool WaitForReplies(int count) {
    return WaitUntil([this, count]() { return nam_.replies.count() >= count; });
  }

  bool WaitForSent(int count) {
    return WaitUntil([this, count]() { return sent_->count() >= count; });
  }

  ResponseArtistImage SentAt(int index) {
    cpb::remote::Message msg;
    EXPECT_LT(index, sent_->count());
    if (index >= sent_->count()) return ResponseArtistImage();
    const QByteArray data = (*sent_)[index][1].toByteArray();
    EXPECT_TRUE(msg.ParseFromArray(data.constData(), data.size()));
    EXPECT_EQ(cpb::remote::ARTIST_IMAGE, msg.type());
    return msg.response_artist_image();
  }

  ResponseArtistImage Last() {
    EXPECT_FALSE(sent_->isEmpty());
    return sent_->isEmpty() ? ResponseArtistImage()
                            : SentAt(sent_->count() - 1);
  }

  QTemporaryDir dir_;
  QString cache_dir_;
  qint64 now_ = 0;
  FakeNetworkAccessManager nam_;
  std::unique_ptr<RemoteArtistImages> service_;
  std::unique_ptr<QSignalSpy> sent_;
};

TEST_F(RemoteArtistImagesTest, ZeroDiskOrNetworkActivityWhenIdle) {
  EXPECT_FALSE(QDir(cache_dir_).exists());
  EXPECT_TRUE(nam_.requested_urls.isEmpty());
}

TEST_F(RemoteArtistImagesTest, ChooseCandidatePicksSmallestAtLeastTarget) {
  const QJsonArray results = QJsonDocument::fromJson(R"json([
    {"url": "https://img.test/160.jpg", "width": 160, "height": 160},
    {"url": "https://img.test/320.jpg", "width": 320, "height": 320},
    {"url": "https://img.test/640.jpg", "width": 640, "height": 640},
    {"url": "https://img.test/1000.jpg", "width": 1000, "height": 1000}
  ])json")
                                 .array();

  EXPECT_EQ(QUrl("https://img.test/640.jpg"),
            RemoteArtistImages::ChooseCandidate(results, 500));
  EXPECT_EQ(QUrl("https://img.test/1000.jpg"),
            RemoteArtistImages::ChooseCandidate(results, 800));
}

TEST_F(RemoteArtistImagesTest,
       ChooseCandidateFallsBackToLargestAndRejectsSsrfTargets) {
  const QJsonArray results = QJsonDocument::fromJson(R"json([
    {"url": "https://img.test/160.jpg", "width": 160, "height": 160},
    {"url": "https://img.test/320.jpg", "width": 320, "height": 240},
    {"url": "file:///etc/passwd", "width": 2000, "height": 2000},
    {"url": "http://127.0.0.1/secret.jpg", "width": 1000, "height": 1000},
    {"url": "http://localhost/secret.jpg", "width": 1000, "height": 1000},
    {"url": "http://printer.local/secret.jpg", "width": 1000, "height": 1000},
    {"url": "http://169.254.169.254/meta.jpg", "width": 1000, "height": 1000},
    {"url": "http://10.0.0.5/private.jpg", "width": 1000, "height": 1000},
    {"url": "http://172.16.0.1/private.jpg", "width": 1000, "height": 1000},
    {"url": "http://192.168.1.1/private.jpg", "width": 1000, "height": 1000},
    {"url": "http://[::1]/loopback.jpg", "width": 1000, "height": 1000},
    {"url": "http://[::ffff:127.0.0.1]/v4mapped.jpg", "width": 1000, "height": 1000},
    {"url": "http://100.64.0.1/cgnat.jpg", "width": 1000, "height": 1000},
    {"url": "http://2130706433/intip.jpg", "width": 1000, "height": 1000}
  ])json")
                                 .array();

  EXPECT_EQ(QUrl("https://img.test/320.jpg"),
            RemoteArtistImages::ChooseCandidate(results, 500));
  // With allow_private_targets = true (used for loopback test endpoints),
  // loopback HTTP(S) candidates are allowed while file:// is still rejected.
  EXPECT_EQ(QUrl("http://127.0.0.1/secret.jpg"),
            RemoteArtistImages::ChooseCandidate(results, 500, true));
}

TEST_F(RemoteArtistImagesTest, BlocksSsrfRedirectsWhenEndpointIsNotLoopback) {
  RequestOne("Redirect Artist", 200);
  ASSERT_TRUE(WaitForReplies(1));
  FakeReply* meta = nam_.TakeFirst();

  // Redirect to public HTTPS host is allowed.
  meta->TriggerRedirect(QUrl("https://cdn2.example.test/fetchimages"));
  EXPECT_TRUE(meta->was_redirect_allowed());
  EXPECT_FALSE(meta->was_aborted());

  // HTTPS -> HTTP downgrade is blocked and completes as STATUS_NO_IMAGE.
  meta->TriggerRedirect(QUrl("http://cdn2.example.test/fetchimages"));
  EXPECT_FALSE(meta->was_redirect_allowed());
  EXPECT_TRUE(meta->was_aborted());
  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // Complete with normal metadata and test redirect on image download.
  RequestOne("Redirect Image", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/img.jpg","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  FakeReply* img = nam_.TakeFirst();

  img->TriggerRedirect(QUrl("https://169.254.169.254/latest/meta-data"));
  EXPECT_FALSE(img->was_redirect_allowed());
  EXPECT_TRUE(img->was_aborted());
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());
}

TEST_F(RemoteArtistImagesTest, RejectsOversizedMetadataResponse) {
  // Exceeding 1 MB via downloadProgress aborts immediately without negative
  // caching.
  RequestOne("Huge Meta Progress", 200);
  ASSERT_TRUE(WaitForReplies(1));
  FakeReply* meta1 = nam_.TakeFirst();
  meta1->EmitDownloadProgress(RemoteArtistImages::kMaxMetadataBytes + 1,
                              RemoteArtistImages::kMaxMetadataBytes + 1);
  EXPECT_TRUE(meta1->was_aborted());
  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // Exceeding 1 MB in body payload is also rejected without negative caching.
  RequestOne("Huge Meta Body", 200);
  ASSERT_TRUE(WaitForReplies(1));
  QByteArray oversized(RemoteArtistImages::kMaxMetadataBytes + 16, ' ');
  oversized[0] = '[';
  oversized[oversized.size() - 1] = ']';
  nam_.TakeFirst()->Complete(200, oversized);
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // Retry is NOT negative-cached.
  RequestOne("Huge Meta Body", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(500, "");
  ASSERT_TRUE(WaitForSent(3));
}

TEST_F(RemoteArtistImagesTest, RejectsImageBombsByDimensionAndPixelCount) {
  // 1. Image with width > 8000 px (kMaxImageDimension).
  RequestOne("Wide Bomb", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/wide.png","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakePngBytes(8001, 2, Qt::red));
  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());
  EXPECT_FALSE(QFile::exists(
      QDir(cache_dir_)
          .filePath(RemoteArtistImages::CacheKey("Wide Bomb") + ".jpg")));

  // 2. PNG header claiming 7000x7000 (49 MP > 40 MP limit), rejected before
  // pixel decode via QImageReader::size().
  RequestOne("Pixel Bomb", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/bomb.png","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakePngHeaderWithDimensions(7000, 7000));
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // 3. Disallowed format (e.g. BMP) is rejected even with small dimensions.
  QImage small_bmp(32, 32, QImage::Format_RGB32);
  small_bmp.fill(Qt::blue);
  QByteArray bmp_bytes;
  QBuffer bmp_buf(&bmp_bytes);
  ASSERT_TRUE(bmp_buf.open(QIODevice::WriteOnly));
  ASSERT_TRUE(small_bmp.save(&bmp_buf, "BMP"));

  RequestOne("Disallowed Format", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/small.bmp","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, bmp_bytes);
  ASSERT_TRUE(WaitForSent(3));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());
}

TEST_F(RemoteArtistImagesTest, PullThroughFetchCachesAndServesNotModified) {
  RequestOne("Radiohead", 200);
  ASSERT_TRUE(WaitForReplies(1));
  const QUrl meta_url = nam_.requested_urls.last();
  EXPECT_EQ("example.test", meta_url.host());
  EXPECT_EQ("Radiohead", QUrlQuery(meta_url).queryItemValue("artist"));

  FakeReply* meta = nam_.TakeFirst();
  meta->Complete(200, R"json([
    {"url": "https://cdn.test/small.jpg", "width": 300, "height": 300},
    {"url": "https://cdn.test/med.jpg", "width": 600, "height": 300},
    {"url": "https://cdn.test/big.jpg", "width": 1200, "height": 600}
  ])json");

  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(QUrl("https://cdn.test/med.jpg"), nam_.requested_urls.last());
  FakeReply* img_reply = nam_.TakeFirst();
  img_reply->Complete(200, MakeJpegBytes(600, 300, Qt::blue));

  ASSERT_TRUE(WaitForSent(1));
  const ResponseArtistImage first = Last();
  EXPECT_EQ("Radiohead", first.artist());
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, first.status());
  EXPECT_EQ(64u, first.hash().size());
  const QByteArray first_data = QByteArray::fromStdString(first.data());
  EXPECT_EQ(QCryptographicHash::hash(first_data, QCryptographicHash::Sha256)
                .toHex()
                .toStdString(),
            first.hash());
  EXPECT_EQ(QSize(200, 100), QImage::fromData(first_data, "JPG").size());

  // Cached on disk under SHA-256 of normalized artist.
  const QString expected_file =
      QDir(cache_dir_)
          .filePath(RemoteArtistImages::CacheKey("radiohead") + ".jpg");
  EXPECT_TRUE(QFile::exists(expected_file));

  // Second request with different case/whitespace hits cache with no network.
  const int requests_before = nam_.requested_urls.count();
  RequestOne("  RADIOHEAD  ", 200, first.hash());
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(requests_before, nam_.requested_urls.count());
  const ResponseArtistImage second = Last();
  EXPECT_EQ("  RADIOHEAD  ", second.artist());
  EXPECT_EQ(ResponseArtistImage::STATUS_NOT_MODIFIED, second.status());
  EXPECT_EQ(first.hash(), second.hash());
  EXPECT_FALSE(second.has_data());

  // Cache hit with stale known_hash returns STATUS_OK with image bytes.
  RequestOne("Radiohead", 200, "stale-hash");
  ASSERT_TRUE(WaitForSent(3));
  EXPECT_EQ(requests_before, nam_.requested_urls.count());
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, Last().status());
  EXPECT_EQ(first.hash(), Last().hash());
  EXPECT_TRUE(Last().has_data());

  // Different max_size scales from cached disk image without hitting network.
  RequestOne("Radiohead", 100);
  ASSERT_TRUE(WaitForSent(4));
  EXPECT_EQ(requests_before, nam_.requested_urls.count());
  const ResponseArtistImage small = Last();
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, small.status());
  EXPECT_NE(first.hash(), small.hash());
  EXPECT_EQ(
      QSize(100, 50),
      QImage::fromData(QByteArray::fromStdString(small.data()), "JPG").size());

  // After 30 days TTL expires and triggers a fresh upstream fetch.
  now_ += RemoteArtistImages::kPositiveCacheTtlSecs + 1;
  RequestOne("Radiohead", 200);
  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(requests_before + 1, nam_.requested_urls.count());
  nam_.TakeFirst()->Complete(500, "");
  ASSERT_TRUE(WaitForSent(5));
}

TEST_F(RemoteArtistImagesTest, NegativeCachesHttp404ForSevenDays) {
  RequestOne("Unknown Band");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(404, "not found",
                             QNetworkReply::ContentNotFoundError);

  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ("Unknown Band", Last().artist());
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());
  EXPECT_FALSE(Last().has_data());

  // Re-request within 7 days uses negative cache (no network call).
  now_ += RemoteArtistImages::kNegativeCacheTtlSecs - 60;
  RequestOne("unknown band");
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(1, nam_.requested_urls.count());
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // After 7 days, negative cache expires and re-fetches upstream.
  now_ += 120;
  RequestOne("Unknown Band");
  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(2, nam_.requested_urls.count());
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/u.jpg","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakeJpegBytes(500, 500, Qt::green));
  ASSERT_TRUE(WaitForSent(3));
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, Last().status());
}

TEST_F(RemoteArtistImagesTest, DoesNotNegativeCache5xxOrNetworkErrors) {
  // HTTP 500 should not be negative-cached.
  RequestOne("Transient Artist");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(500, "internal error",
                             QNetworkReply::InternalServerError);
  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // Immediate retry hits upstream again.
  RequestOne("Transient Artist");
  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(2, nam_.requested_urls.count());

  // Network error (status 0) should also not be negative-cached.
  nam_.TakeFirst()->Complete(0, "", QNetworkReply::ConnectionRefusedError);
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, Last().status());

  // Next retry hits upstream again.
  RequestOne("Transient Artist");
  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(3, nam_.requested_urls.count());
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/t.jpg","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakeJpegBytes(500, 500, Qt::red));
  ASSERT_TRUE(WaitForSent(3));
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, Last().status());
}

TEST_F(RemoteArtistImagesTest, RejectsEmptyAndOverlongArtistNames) {
  RequestOne("");
  RequestOne("   \t  ");
  RequestOne(std::string(RemoteArtistImages::kMaxArtistLength + 1, 'a'));

  ASSERT_TRUE(WaitForSent(3));
  EXPECT_TRUE(nam_.requested_urls.isEmpty());
  EXPECT_FALSE(QDir(cache_dir_).exists());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(ResponseArtistImage::STATUS_NO_IMAGE, SentAt(i).status());
  }

  // Exactly kMaxArtistLength characters is allowed.
  RequestOne(std::string(RemoteArtistImages::kMaxArtistLength, 'b'));
  ASSERT_TRUE(WaitForReplies(1));
  EXPECT_EQ(1, nam_.requested_urls.count());
  nam_.TakeFirst()->Complete(500, "");
  ASSERT_TRUE(WaitForSent(4));
}

TEST_F(RemoteArtistImagesTest, ClampsMaxSize) {
  // Pre-seed cache with a 1200x600 image (capped on write to 1000x500).
  RequestOne("Sizing Artist", 200);
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/s.jpg","width":1200,"height":600}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakeJpegBytes(1200, 600, Qt::cyan));
  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(
      QSize(200, 100),
      QImage::fromData(QByteArray::fromStdString(Last().data()), "JPG").size());

  // Unset / negative -> default 200.
  RequestOne("Sizing Artist", -10);
  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(
      QSize(200, 100),
      QImage::fromData(QByteArray::fromStdString(Last().data()), "JPG").size());

  // Specific size -> 144.
  RequestOne("Sizing Artist", 144);
  ASSERT_TRUE(WaitForSent(3));
  EXPECT_EQ(
      QSize(144, 72),
      QImage::fromData(QByteArray::fromStdString(Last().data()), "JPG").size());

  // Excessive size -> clamped to kMaxSize (1000).
  RequestOne("Sizing Artist", 50000);
  ASSERT_TRUE(WaitForSent(4));
  EXPECT_EQ(
      QSize(1000, 500),
      QImage::fromData(QByteArray::fromStdString(Last().data()), "JPG").size());
}

TEST_F(RemoteArtistImagesTest, ConcurrencyGlobalCapQueueReplacementAndClear) {
  const int limit = RemoteArtistImages::kMaxLoadingPerClient;
  RequestArtistImages req1;
  for (int i = 1; i <= 10; ++i) {
    req1.add_items()->set_artist("Artist " + std::to_string(i));
  }
  Request(req1, 1);
  ASSERT_TRUE(WaitForReplies(limit));
  EXPECT_EQ(limit, nam_.replies.count());

  // Two more clients (4 each) should hit the global cap of 8 across all
  // clients (4 from client 1 + 4 from client 2; client 3 waits for slots).
  RequestArtistImages req2;
  for (int i = 101; i <= 106; ++i) {
    req2.add_items()->set_artist("Artist " + std::to_string(i));
  }
  Request(req2, 2);
  ASSERT_TRUE(WaitForReplies(RemoteArtistImages::kMaxGlobalInFlight));

  RequestArtistImages req3;
  for (int i = 201; i <= 204; ++i) {
    req3.add_items()->set_artist("Artist " + std::to_string(i));
  }
  Request(req3, 3);
  // Let worker lookups finish and verify active replies never exceed 8.
  QTest::qWait(50);
  EXPECT_EQ(RemoteArtistImages::kMaxGlobalInFlight, nam_.replies.count());

  // Drop client 3 so remaining test checks queue replacement on client 1 and
  // empty-request clear on client 2.
  service_->ClientDisconnected(3);

  // Replace client 1's pending queue with Artist 1 (already loading) +
  // Artist 20.
  RequestArtistImages replace;
  replace.add_items()->set_artist("Artist 1");
  replace.add_items()->set_artist("Artist 20");
  replace.add_items()->set_artist("Artist 20");
  Request(replace, 1);
  EXPECT_EQ(2 * limit, nam_.replies.count());

  // Finish client 1's initial 4 in-flight requests.
  for (int i = 0; i < limit; ++i) {
    nam_.TakeFirst()->Complete(500, "");
  }
  ASSERT_TRUE(WaitUntil([this]() {
    return QUrlQuery(nam_.requested_urls.last()).queryItemValue("artist") ==
           "Artist 20";
  }));

  // Empty request clears client 2's waiting queue.
  Request(RequestArtistImages(), 2);
  const int urls_before_clear = nam_.requested_urls.count();
  while (!nam_.replies.isEmpty()) {
    nam_.TakeFirst()->Complete(500, "");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  EXPECT_EQ(urls_before_clear, nam_.requested_urls.count());
}

TEST_F(RemoteArtistImagesTest, IgnoresItemsBeyondMaxItems) {
  RequestArtistImages req;
  for (int i = 1; i <= RemoteArtistImages::kMaxItems + 10; ++i) {
    req.add_items()->set_artist("Batch " + std::to_string(i));
  }
  Request(req);

  ASSERT_TRUE(WaitUntil([this]() {
    while (!nam_.replies.isEmpty()) {
      nam_.TakeFirst()->Complete(500, "");
    }
    return sent_->count() >= RemoteArtistImages::kMaxItems;
  }));
  // Drain any straggler events and ensure no more than kMaxItems are sent.
  QTest::qWait(50);
  EXPECT_EQ(RemoteArtistImages::kMaxItems, sent_->count());
}

TEST_F(RemoteArtistImagesTest, DeduplicatesInFlightFetchesAcrossClients) {
  RequestOne("Daft Punk", 200, "", 1);
  ASSERT_TRUE(WaitForReplies(1));
  RequestOne("  daft punk ", 400, "", 2);
  QTest::qWait(20);
  ASSERT_EQ(1, nam_.replies.count());

  nam_.TakeFirst()->Complete(
      200,
      R"json([{"url":"https://cdn.test/dp.jpg","width":600,"height":600}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakeJpegBytes(600, 600, Qt::yellow));

  ASSERT_TRUE(WaitForSent(2));
  EXPECT_EQ(1, (*sent_)[0][0].toInt());
  EXPECT_EQ("Daft Punk", SentAt(0).artist());
  EXPECT_EQ(QSize(200, 200),
            QImage::fromData(QByteArray::fromStdString(SentAt(0).data()), "JPG")
                .size());

  EXPECT_EQ(2, (*sent_)[1][0].toInt());
  EXPECT_EQ("  daft punk ", SentAt(1).artist());
  EXPECT_EQ(QSize(400, 400),
            QImage::fromData(QByteArray::fromStdString(SentAt(1).data()), "JPG")
                .size());
}

TEST_F(RemoteArtistImagesTest,
       CleansUpAbortsAndIgnoresLateMessagesAfterDisconnect) {
  RequestArtistImages req;
  for (int i = 1; i <= 8; ++i) {
    req.add_items()->set_artist("Disc " + std::to_string(i));
  }
  Request(req, 1);
  ASSERT_TRUE(WaitForReplies(RemoteArtistImages::kMaxLoadingPerClient));

  QList<FakeReply*> active = nam_.replies;
  service_->ClientDisconnected(1);

  for (FakeReply* reply : active) {
    EXPECT_TRUE(reply->was_aborted());
  }
  EXPECT_TRUE(sent_->isEmpty());

  // A late queued message for the already-disconnected client_id is ignored
  // and must not recreate client state or start network requests.
  const int urls_after_disconnect = nam_.requested_urls.count();
  RequestOne("Late Artist", 200, "", 1);
  QTest::qWait(50);
  EXPECT_EQ(urls_after_disconnect, nam_.requested_urls.count());
  EXPECT_TRUE(sent_->isEmpty());

  // Shared in-flight request survives when only one of two clients disconnects.
  nam_.replies.clear();
  RequestOne("Shared Artist", 200, "", 10);
  ASSERT_TRUE(WaitForReplies(1));
  RequestOne("Shared Artist", 200, "", 20);
  ASSERT_EQ(1, nam_.replies.count());
  FakeReply* shared_meta = nam_.TakeFirst();

  service_->ClientDisconnected(10);
  EXPECT_FALSE(shared_meta->was_aborted());

  shared_meta->Complete(
      200,
      R"json([{"url":"https://cdn.test/sh.jpg","width":500,"height":500}])json");
  ASSERT_TRUE(WaitForReplies(1));
  nam_.TakeFirst()->Complete(200, MakeJpegBytes(500, 500, Qt::magenta));

  ASSERT_TRUE(WaitForSent(1));
  EXPECT_EQ(20, (*sent_)[0][0].toInt());
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, Last().status());
}

TEST_F(RemoteArtistImagesTest, EvictsOldestCacheEntriesByMtimeOnWrite) {
  const QByteArray img_bytes = MakeJpegBytes(400, 400, Qt::blue);
  // Allow roughly 2 cached files, so writing a 3rd evicts the oldest.
  const qint64 limit = img_bytes.size() * 2 + 512;
  CreateService(limit);

  int expected_sent = 0;
  auto fetch_artist = [this, &expected_sent](const std::string& name,
                                             const QColor& color) {
    RequestOne(name, 200);
    ASSERT_TRUE(WaitForReplies(1));
    nam_.TakeFirst()->Complete(
        200,
        R"json([{"url":"https://cdn.test/a.jpg","width":400,"height":400}])json");
    ASSERT_TRUE(WaitForReplies(1));
    nam_.TakeFirst()->Complete(200, MakeJpegBytes(400, 400, color));
    ASSERT_TRUE(WaitForSent(++expected_sent));
  };

  fetch_artist("Alpha", Qt::red);
  const QString alpha_path =
      QDir(cache_dir_).filePath(RemoteArtistImages::CacheKey("Alpha") + ".jpg");
  ASSERT_TRUE(QFile::exists(alpha_path));
  {
    QFile f(alpha_path);
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    ASSERT_TRUE(f.setFileTime(QDateTime::fromSecsSinceEpoch(now_ - 300),
                              QFileDevice::FileModificationTime));
  }

  fetch_artist("Beta", Qt::green);
  const QString beta_path =
      QDir(cache_dir_).filePath(RemoteArtistImages::CacheKey("Beta") + ".jpg");
  ASSERT_TRUE(QFile::exists(beta_path));
  {
    QFile f(beta_path);
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    ASSERT_TRUE(f.setFileTime(QDateTime::fromSecsSinceEpoch(now_ - 100),
                              QFileDevice::FileModificationTime));
  }

  // Seed an expired .missing file; the next write should sweep it too.
  const QString stale_missing =
      QDir(cache_dir_)
          .filePath(RemoteArtistImages::CacheKey("Expired Missing") +
                    ".missing");
  {
    QFile f(stale_missing);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    ASSERT_TRUE(f.setFileTime(
        QDateTime::fromSecsSinceEpoch(
            now_ - RemoteArtistImages::kNegativeCacheTtlSecs - 10),
        QFileDevice::FileModificationTime));
  }

  // Write Gamma; total size exceeds limit, so oldest (Alpha) must be evicted
  // and expired .missing marker must be swept.
  fetch_artist("Gamma", Qt::blue);
  const QString gamma_path =
      QDir(cache_dir_).filePath(RemoteArtistImages::CacheKey("Gamma") + ".jpg");

  EXPECT_FALSE(QFile::exists(stale_missing));
  EXPECT_FALSE(QFile::exists(alpha_path));
  EXPECT_TRUE(QFile::exists(beta_path));
  EXPECT_TRUE(QFile::exists(gamma_path));
}

TEST_F(RemoteArtistImagesTest, EndToEndOverLocalHttpServer) {
  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
  const quint16 port = server.serverPort();

  const QByteArray jpeg = MakeJpegBytes(500, 250, Qt::darkGreen);
  int http_hits = 0;

  QObject::connect(&server, &QTcpServer::newConnection, [&]() {
    while (QTcpSocket* sock = server.nextPendingConnection()) {
      QObject::connect(
          sock, &QTcpSocket::readyRead, [sock, port, jpeg, &http_hits]() {
            const QByteArray req = sock->readAll();
            ++http_hits;
            if (req.startsWith("GET /fetchimages?artist=Local%20Hero") ||
                req.startsWith("GET /fetchimages?artist=Local+Hero")) {
              const QByteArray body =
                  QString(
                      R"json([{"url":"http://127.0.0.1:%1/img.jpg","width":500,"height":250}])json")
                      .arg(port)
                      .toUtf8();
              sock->write(
                  "HTTP/1.1 200 OK\r\nContent-Type: "
                  "application/json\r\n"
                  "Content-Length: " +
                  QByteArray::number(body.size()) +
                  "\r\nConnection: close\r\n\r\n" + body);
            } else if (req.startsWith("GET /img.jpg")) {
              sock->write(
                  "HTTP/1.1 200 OK\r\nContent-Type: "
                  "image/jpeg\r\n"
                  "Content-Length: " +
                  QByteArray::number(jpeg.size()) +
                  "\r\nConnection: close\r\n\r\n" + jpeg);
            } else {
              sock->write(
                  "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n"
                  "Connection: close\r\n\r\n");
            }
            sock->disconnectFromHost();
          });
      QObject::connect(sock, &QTcpSocket::disconnected, sock,
                       &QObject::deleteLater);
    }
  });

  QNetworkAccessManager real_nam;
  RemoteArtistImages::Options opts;
  opts.cache_dir = dir_.filePath("e2e_cache");
  opts.endpoint_url =
      QUrl(QString("http://127.0.0.1:%1/fetchimages").arg(port));
  opts.network = &real_nam;
  RemoteArtistImages remote(opts);
  QSignalSpy spy(&remote, SIGNAL(SendToClient(int, QByteArray)));

  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_ARTIST_IMAGES);
  msg.mutable_request_artist_images()->set_max_size(120);
  msg.mutable_request_artist_images()->add_items()->set_artist("Local Hero");
  const std::string encoded = msg.SerializeAsString();
  remote.HandleMessage(1, QByteArray(encoded.data(), encoded.size()));

  ASSERT_TRUE(spy.count() == 1 || spy.wait(5000));
  cpb::remote::Message reply_msg;
  const QByteArray reply_bytes = spy.first()[1].toByteArray();
  ASSERT_TRUE(
      reply_msg.ParseFromArray(reply_bytes.constData(), reply_bytes.size()));
  EXPECT_EQ(cpb::remote::ARTIST_IMAGE, reply_msg.type());
  const ResponseArtistImage& resp = reply_msg.response_artist_image();
  EXPECT_EQ("Local Hero", resp.artist());
  EXPECT_EQ(ResponseArtistImage::STATUS_OK, resp.status());
  EXPECT_EQ(
      QSize(120, 60),
      QImage::fromData(QByteArray::fromStdString(resp.data()), "JPG").size());
  EXPECT_EQ(2, http_hits);
}

}  // namespace
