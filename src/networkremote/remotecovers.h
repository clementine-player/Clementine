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

#ifndef NETWORKREMOTE_REMOTECOVERS_H_
#define NETWORKREMOTE_REMOTECOVERS_H_

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QMap>
#include <QObject>
#include <QUrl>
#include <functional>

#include "core/song.h"
#include "covers/albumcoverloaderoptions.h"
#include "remotecontrolmessages.pb.h"

class AlbumCoverLoader;
class LibraryBackendInterface;

// Sends network remote clients the covers of songs in the library.
//
// Clients name songs, never image files, so they can only get the covers the
// library's songs have.
//
// Lives on the main thread. The network remote's thread talks to it through
// queued signals carrying serialized messages, as with InternetBrowser.
class RemoteCovers : public QObject {
  Q_OBJECT

 public:
  struct Hooks {
    // The library's song with this URL, or an invalid one if it has none.
    std::function<Song(const QUrl& url)> song;
    // Starts loading a song's cover, and returns an id for ImageLoaded().
    std::function<quint64(const AlbumCoverLoaderOptions& options,
                          const Song& song)>
        load;
    std::function<void(quint64 id)> cancel;
  };
  // Hooks for the library's songs, loading their covers with |loader|, whose
  // ImageLoaded signal has to be connected to this one's.
  static Hooks HooksFor(LibraryBackendInterface* library,
                        AlbumCoverLoader* loader);

  // Loading takes turns with Clementine's own covers, and sending with
  // everything else the client is sent, so each client has only a few at once.
  static const int kMaxLoadingPerClient;
  static const int kMaxItems;
  static const int kDefaultSize;
  static const int kMaxSize;

  explicit RemoteCovers(const Hooks& hooks, QObject* parent = nullptr);

 public slots:
  void HandleMessage(int client_id, const QByteArray& data);
  void ClientDisconnected(int client_id);
  // Ignores ids that aren't from Hooks::load.
  void ImageLoaded(quint64 id, const QImage& image);

 signals:
  void SendToClient(int client_id, const QByteArray& data);

 private:
  struct Item {
    std::string song_url;
    std::string known_hash;
    int size;
  };
  struct Client {
    QList<Item> waiting;
    // By the loader's id.
    QMap<quint64, Item> loading;
  };

  void LoadNext(int client_id);
  void Send(int client_id, const Item& item, const QImage& image);

  Hooks hooks_;
  QMap<int, Client> clients_;
};

#endif  // NETWORKREMOTE_REMOTECOVERS_H_
