/* This file is part of Clementine.
   Copyright 2027, John Maguire <john.maguire@gmail.com>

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

#ifndef NETWORKREMOTE_STREAMING_RELAYRESPONDER_H_
#define NETWORKREMOTE_STREAMING_RELAYRESPONDER_H_

#include <QByteArray>
#include <QUrl>
#include <functional>
#include <memory>

#include "core/httpmessage.h"
#include "core/replyslot.h"
#include "streamitemtable.h"
#include "streamresponder.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

// Where to fetch a song on an Internet service from, as its UrlHandler says.
struct RelaySource {
  // Invalid if the song can't be fetched.
  QUrl url;
  // If not empty, sent as the Authorization header.
  QByteArray authorization;
};

// Finds where |song| can be fetched from, and calls |done| with it, once, from
// any thread.
using RelayResolver = std::function<void(
    const Song& song, std::function<void(const RelaySource&)> done)>;

// Sends a song that's on an Internet service, such as Plex, to a remote that
// syncs it: byte for byte as the service sends it, passing a Range on so that
// downloads resume.
class RelayResponder : public StreamResponder {
  Q_OBJECT

 public:
  // How long the service has to say where the song is, and to start sending
  // it.
  static const int kResolveTimeoutMsec;

  // Takes ownership of |socket|.
  RelayResponder(QTcpSocket* socket, const QByteArray& token,
                 const StreamItem& item, const QByteArray& range,
                 bool head_only, QNetworkAccessManager* network,
                 const RelayResolver& resolver, QObject* parent);
  ~RelayResponder();

 private:
  void Fetch(const RelaySource& source);
  void ReadHead();
  void Pump();
  void Finished();
  // Stops fetching and closes the connection: once what's queued is sent, or
  // straight away if |failed|, so that the remote doesn't take a part for the
  // whole.
  void End(bool failed);
  // Sends an error instead, if nothing has been sent yet.
  void Fail(HttpStatus status);

  QNetworkAccessManager* network_;
  const QByteArray content_type_;
  const QByteArray etag_;
  const QByteArray range_;
  const bool head_only_;
  QTimer* resolve_timeout_;
  QNetworkReply* reply_ = nullptr;
  bool head_sent_ = false;
  bool ended_ = false;
  // The resolver's answer, dropped if this has gone by then.
  ReplySlot<RelaySource> found_{this, &RelayResponder::Fetch};
};

#endif  // NETWORKREMOTE_STREAMING_RELAYRESPONDER_H_
