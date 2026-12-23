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

#include "remotecovers.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QPainter>
#include <algorithm>

#include "covers/albumcoverloader.h"
#include "library/librarybackend.h"

const int RemoteCovers::kMaxLoadingPerClient = 4;
const int RemoteCovers::kMaxItems = 100;
const int RemoteCovers::kDefaultSize = 200;
const int RemoteCovers::kMaxSize = 1000;

namespace {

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

}  // namespace

RemoteCovers::Hooks RemoteCovers::HooksFor(LibraryBackendInterface* library,
                                           AlbumCoverLoader* loader) {
  Hooks hooks;
  hooks.song = [library](const QUrl& url) {
    return library->GetSongsByUrl(url).value(0);
  };
  hooks.load = [loader](const AlbumCoverLoaderOptions& options,
                        const Song& song) {
    return loader->LoadImageAsync(options, song);
  };
  hooks.cancel = [loader](quint64 id) { loader->CancelTask(id); };
  return hooks;
}

RemoteCovers::RemoteCovers(const Hooks& hooks, QObject* parent)
    : QObject(parent), hooks_(hooks) {}

void RemoteCovers::HandleMessage(int client_id, const QByteArray& data) {
  cpb::remote::Message msg;
  if (!msg.ParseFromArray(data.constData(), data.size())) return;
  if (msg.type() != cpb::remote::REQUEST_COVERS) return;

  const cpb::remote::RequestCovers& request = msg.request_covers();
  const int size = request.max_size() > 0
                       ? std::min(request.max_size(), kMaxSize)
                       : kDefaultSize;

  Client* client = &clients_[client_id];
  client->waiting.clear();
  const int count = std::min(request.items_size(), kMaxItems);
  for (int i = 0; i < count; ++i) {
    const cpb::remote::RequestCovers::Item& item = request.items(i);
    // One that's loading already is sent when it's done.
    const auto same = [&item, size](const Item& other) {
      return other.song_url == item.song_url() && other.size == size;
    };
    if (std::any_of(client->loading.cbegin(), client->loading.cend(), same) ||
        std::any_of(client->waiting.cbegin(), client->waiting.cend(), same)) {
      continue;
    }
    client->waiting << Item{item.song_url(), item.known_hash(), size};
  }
  LoadNext(client_id);
}

void RemoteCovers::ClientDisconnected(int client_id) {
  const Client client = clients_.take(client_id);
  for (auto it = client.loading.cbegin(); it != client.loading.cend(); ++it) {
    hooks_.cancel(it.key());
  }
}

void RemoteCovers::ImageLoaded(quint64 id, const QImage& image) {
  for (auto it = clients_.begin(); it != clients_.end(); ++it) {
    if (!it->loading.contains(id)) continue;

    const int client_id = it.key();
    Send(client_id, it->loading.take(id), image);
    LoadNext(client_id);
    return;
  }
}

void RemoteCovers::LoadNext(int client_id) {
  Client* client = &clients_[client_id];
  while (!client->waiting.isEmpty() &&
         client->loading.count() < kMaxLoadingPerClient) {
    const Item item = client->waiting.takeFirst();
    const Song song = hooks_.song(
        QUrl::fromEncoded(QByteArray::fromStdString(item.song_url)));
    if (!song.is_valid()) {
      Send(client_id, item, QImage());
      continue;
    }

    AlbumCoverLoaderOptions options;
    options.desired_height_ = item.size;
    options.pad_output_image_ = false;
    client->loading[hooks_.load(options, song)] = item;
  }
}

void RemoteCovers::Send(int client_id, const Item& item, const QImage& image) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::COVER);
  cpb::remote::ResponseCover* response = msg.mutable_response_cover();
  response->set_song_url(item.song_url);

  const QByteArray data = image.isNull() ? QByteArray() : ToJpeg(image);
  if (data.isEmpty()) {
    response->set_status(cpb::remote::ResponseCover::STATUS_NO_COVER);
  } else {
    const std::string hash =
        QCryptographicHash::hash(data, QCryptographicHash::Sha1)
            .toHex()
            .toStdString();
    response->set_hash(hash);
    if (hash == item.known_hash) {
      response->set_status(cpb::remote::ResponseCover::STATUS_NOT_MODIFIED);
    } else {
      response->set_status(cpb::remote::ResponseCover::STATUS_OK);
      response->set_data(data.constData(), data.size());
    }
  }

  const std::string out = msg.SerializeAsString();
  emit SendToClient(client_id, QByteArray(out.data(), out.size()));
}
