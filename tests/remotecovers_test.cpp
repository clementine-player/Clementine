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

#include "networkremote/remotecovers.h"

#include <QSignalSpy>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <memory>

#include "core/database.h"
#include "covers/albumcoverloader.h"
#include "gtest/gtest.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "test_utils.h"

namespace {

using cpb::remote::RequestCovers;
using cpb::remote::ResponseCover;

const char kUrl[] = "file:///music/Nocturnes%20Op.%209/1.mp3";

std::string UrlOf(int i) {
  return "file:///music/" + std::to_string(i) + ".mp3";
}

class RemoteCoversTest : public ::testing::Test {
 protected:
  void SetUp() override {
    RemoteCovers::Hooks hooks;
    hooks.song = [this](const QUrl& url) {
      Song song;
      if (url == missing_) return song;
      song.Init("Title", "Artist", "Album", 1000);
      song.set_url(url);
      return song;
    };
    hooks.load = [this](const AlbumCoverLoaderOptions& options,
                        const Song& song) {
      loads_ << options;
      loaded_urls_ << song.url();
      return static_cast<quint64>(loads_.count());
    };
    hooks.cancel = [this](quint64 id) { cancelled_ << id; };
    covers_.reset(new RemoteCovers(hooks));
    sent_.reset(
        new QSignalSpy(covers_.get(), SIGNAL(SendToClient(int, QByteArray))));
  }

  void Request(const RequestCovers& request, int client_id = 1) {
    cpb::remote::Message msg;
    msg.set_type(cpb::remote::REQUEST_COVERS);
    *msg.mutable_request_covers() = request;
    const std::string data = msg.SerializeAsString();
    covers_->HandleMessage(client_id, QByteArray(data.data(), data.size()));
  }

  // Asks for the covers of songs |from| to |to|.
  void RequestRange(int from, int to, int client_id = 1) {
    RequestCovers request;
    for (int i = from; i <= to; ++i) {
      request.add_items()->set_song_url(UrlOf(i));
    }
    Request(request, client_id);
  }

  void RequestOne(const std::string& url, int max_size = 0,
                  const std::string& known_hash = std::string()) {
    RequestCovers request;
    RequestCovers::Item* item = request.add_items();
    item->set_song_url(url);
    if (!known_hash.empty()) item->set_known_hash(known_hash);
    if (max_size) request.set_max_size(max_size);
    Request(request);
  }

  // The last cover sent.
  ResponseCover Last() {
    cpb::remote::Message msg;
    EXPECT_FALSE(sent_->isEmpty());
    if (sent_->isEmpty()) return ResponseCover();
    const QByteArray data = sent_->last()[1].toByteArray();
    EXPECT_TRUE(msg.ParseFromArray(data.constData(), data.size()));
    EXPECT_EQ(cpb::remote::COVER, msg.type());
    return msg.response_cover();
  }

  static QImage Image(const QColor& color) {
    QImage image(20, 10, QImage::Format_RGB32);
    image.fill(color);
    return image;
  }

  QUrl missing_;
  QList<AlbumCoverLoaderOptions> loads_;
  QList<QUrl> loaded_urls_;
  QList<quint64> cancelled_;
  std::unique_ptr<RemoteCovers> covers_;
  std::unique_ptr<QSignalSpy> sent_;
};

TEST_F(RemoteCoversTest, SendsACoverOnceItsLoaded) {
  RequestOne(kUrl);
  ASSERT_EQ(1, loads_.count());
  EXPECT_EQ(QUrl::fromEncoded(kUrl), loaded_urls_[0]);
  EXPECT_FALSE(loads_[0].pad_output_image_);
  EXPECT_TRUE(sent_->isEmpty());

  covers_->ImageLoaded(1, Image(Qt::blue));
  ASSERT_EQ(1, sent_->count());
  EXPECT_EQ(1, sent_->first()[0].toInt());
  const ResponseCover cover = Last();
  EXPECT_EQ(kUrl, cover.song_url());
  EXPECT_EQ(ResponseCover::STATUS_OK, cover.status());
  EXPECT_FALSE(cover.hash().empty());
  const QImage image =
      QImage::fromData(QByteArray::fromStdString(cover.data()), "JPG");
  EXPECT_EQ(QSize(20, 10), image.size());
}

TEST_F(RemoteCoversTest, DoesntSendACoverTheClientHas) {
  RequestOne(kUrl);
  covers_->ImageLoaded(1, Image(Qt::blue));
  const std::string hash = Last().hash();

  RequestOne(kUrl, 0, hash);
  covers_->ImageLoaded(2, Image(Qt::blue));
  EXPECT_EQ(ResponseCover::STATUS_NOT_MODIFIED, Last().status());
  EXPECT_EQ(hash, Last().hash());
  EXPECT_FALSE(Last().has_data());

  // It's changed since.
  RequestOne(kUrl, 0, hash);
  covers_->ImageLoaded(3, Image(Qt::red));
  EXPECT_EQ(ResponseCover::STATUS_OK, Last().status());
  EXPECT_NE(hash, Last().hash());
}

TEST_F(RemoteCoversTest, SaysWhenTheresNoCover) {
  RequestOne(kUrl);
  covers_->ImageLoaded(1, QImage());
  EXPECT_EQ(ResponseCover::STATUS_NO_COVER, Last().status());
  EXPECT_FALSE(Last().has_data());
}

TEST_F(RemoteCoversTest, OnlyLoadsCoversOfTheLibrarysSongs) {
  missing_ = QUrl("file:///home/me/private.jpg");
  RequestOne("file:///home/me/private.jpg");
  EXPECT_TRUE(loads_.isEmpty());
  EXPECT_EQ("file:///home/me/private.jpg", Last().song_url());
  EXPECT_EQ(ResponseCover::STATUS_NO_COVER, Last().status());
}

TEST_F(RemoteCoversTest, LimitsTheSize) {
  RequestOne(UrlOf(1));
  RequestOne(UrlOf(2), 144);
  RequestOne(UrlOf(3), 100000);
  RequestOne(UrlOf(4), -1);
  ASSERT_EQ(4, loads_.count());
  EXPECT_EQ(RemoteCovers::kDefaultSize, loads_[0].desired_height_);
  EXPECT_EQ(144, loads_[1].desired_height_);
  EXPECT_EQ(RemoteCovers::kMaxSize, loads_[2].desired_height_);
  EXPECT_EQ(RemoteCovers::kDefaultSize, loads_[3].desired_height_);
}

TEST_F(RemoteCoversTest, LoadsAFewAtATime) {
  const int limit = RemoteCovers::kMaxLoadingPerClient;
  RequestRange(1, 10);
  EXPECT_EQ(limit, loads_.count());
  covers_->ImageLoaded(1, Image(Qt::blue));
  EXPECT_EQ(limit + 1, loads_.count());

  // Another client doesn't wait for this one.
  RequestRange(1, 10, 2);
  EXPECT_EQ(2 * limit + 1, loads_.count());
}

TEST_F(RemoteCoversTest, ANewRequestReplacesTheLast) {
  const int limit = RemoteCovers::kMaxLoadingPerClient;
  RequestRange(1, 10);
  // The first is loading already, so it isn't loaded again.
  RequestCovers request;
  request.add_items()->set_song_url(UrlOf(1));
  request.add_items()->set_song_url(UrlOf(20));
  request.add_items()->set_song_url(UrlOf(20));
  Request(request);
  EXPECT_EQ(limit, loads_.count());

  for (int id = 1; id <= limit; ++id) {
    covers_->ImageLoaded(id, Image(Qt::blue));
  }
  ASSERT_EQ(limit + 1, loads_.count());
  EXPECT_EQ(QUrl(QString::fromStdString(UrlOf(20))), loaded_urls_.last());
}

TEST_F(RemoteCoversTest, IgnoresTooManyItems) {
  RequestRange(1, RemoteCovers::kMaxItems + 10);
  for (int id = 1; id <= RemoteCovers::kMaxItems + 10; ++id) {
    covers_->ImageLoaded(id, QImage());
  }
  EXPECT_EQ(RemoteCovers::kMaxItems, sent_->count());
}

TEST_F(RemoteCoversTest, StopsWhenAClientDisconnects) {
  RequestRange(1, 10);
  const int loading = loads_.count();
  covers_->ClientDisconnected(1);
  EXPECT_EQ(loading, cancelled_.count());

  // One it was too late to cancel.
  covers_->ImageLoaded(1, Image(Qt::blue));
  EXPECT_TRUE(sent_->isEmpty());
  EXPECT_EQ(loading, loads_.count());
}

// With the library and cover loader the network remote uses.
TEST_F(RemoteCoversTest, SendsTheCoversOfTheLibrary) {
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  QImage image(600, 300, QImage::Format_RGB32);
  image.fill(Qt::blue);
  const QString art = dir.filePath("cover.png");
  ASSERT_TRUE(image.save(art));

  MemoryDatabase database(nullptr);
  LibraryBackend library;
  library.Init(&database, Library::kSongsTable, Library::kDirsTable,
               Library::kSubdirsTable, Library::kFtsTable);
  library.AddDirectory(dir.path());
  Song song;
  song.Init("Nocturne", "Frédéric Chopin", "Nocturnes", 1000);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile("/music/Frédéric Chopin/50% #1 [live].mp3"));
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_art_automatic(art);
  library.AddOrUpdateSongs(SongList() << song);

  // What a client has in its copy of the library.
  std::string filename;
  {
    QMutexLocker l(database.Mutex());
    QSqlQuery q("SELECT filename FROM songs", database.Connect());
    ASSERT_TRUE(q.next());
    filename = q.value(0).toByteArray().toStdString();
  }

  AlbumCoverLoader loader;
  covers_.reset(new RemoteCovers(RemoteCovers::HooksFor(&library, &loader)));
  QObject::connect(
      &loader,
      qOverload<quint64, const QImage&>(&AlbumCoverLoader::ImageLoaded),
      covers_.get(), &RemoteCovers::ImageLoaded);
  sent_.reset(
      new QSignalSpy(covers_.get(), SIGNAL(SendToClient(int, QByteArray))));

  RequestOne(filename, 144);
  ASSERT_TRUE(sent_->count() == 1 || sent_->wait(5000));
  const ResponseCover cover = Last();
  EXPECT_EQ(filename, cover.song_url());
  ASSERT_EQ(ResponseCover::STATUS_OK, cover.status());
  EXPECT_EQ(
      QSize(144, 72),
      QImage::fromData(QByteArray::fromStdString(cover.data()), "JPG").size());

  // The cover's own path isn't a song.
  RequestOne(QUrl::fromLocalFile(art).toEncoded().toStdString());
  EXPECT_EQ(ResponseCover::STATUS_NO_COVER, Last().status());
}

TEST_F(RemoteCoversTest, IgnoresCoversLoadedForOthers) {
  RequestOne(kUrl);
  covers_->ImageLoaded(99, Image(Qt::blue));
  EXPECT_TRUE(sent_->isEmpty());
}

}  // namespace
