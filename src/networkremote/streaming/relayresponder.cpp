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

#include "relayresponder.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTcpSocket>
#include <QTimer>

#include "core/logging.h"
#include "mediahttpserver.h"

const int RelayResponder::kResolveTimeoutMsec = 30000;

namespace {
const qint64 kChunkSize = 64 * 1024;
// Keep this much queued in the socket, and in the reply from the service, and
// no more, so a whole file is never read into memory.
const qint64 kHighWater = 256 * 1024;
}  // namespace

RelayResponder::RelayResponder(QTcpSocket* socket, const QByteArray& token,
                               const StreamItem& item, const QByteArray& range,
                               bool head_only, QNetworkAccessManager* network,
                               const RelayResolver& resolver, QObject* parent)
    : StreamResponder(socket, token, Direct, parent),
      network_(network),
      content_type_(item.ContentType().toLatin1()),
      etag_(item.etag),
      range_(range),
      head_only_(head_only),
      resolve_timeout_(new QTimer(this)) {
  if (!resolver) {
    Fail(HttpStatus::NotFound);
    return;
  }

  resolve_timeout_->setSingleShot(true);
  connect(resolve_timeout_, &QTimer::timeout, this, [this]() {
    qLog(Warning) << "An Internet service took too long to send a song";
    Fail(HttpStatus::GatewayTimeout);
  });
  resolve_timeout_->start(kResolveTimeoutMsec);

  // It may answer on another thread, after this has gone.
  resolver(item.song, found_.Callback());
}

RelayResponder::~RelayResponder() {
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
  }
}

void RelayResponder::Fetch(const RelaySource& source) {
  if (ended_ || reply_) return;
  const QString scheme = source.url.scheme();
  if (!source.url.isValid() || (scheme != "http" && scheme != "https")) {
    qLog(Warning) << "Couldn't find where to fetch a song from";
    Fail(HttpStatus::BadGateway);
    return;
  }

  QNetworkRequest request(source.url);
  if (!source.authorization.isEmpty()) {
    request.setRawHeader("Authorization", source.authorization);
  }
  if (!range_.isEmpty()) request.setRawHeader("Range", range_);
  // Byte for byte, so that Content-Length and Range mean the file.
  request.setRawHeader("Accept-Encoding", "identity");
  // The service may stall too.
  request.setTransferTimeout(kResolveTimeoutMsec);

  reply_ = head_only_ ? network_->head(request) : network_->get(request);
  reply_->setParent(this);
  reply_->setReadBufferSize(kHighWater);
  connect(reply_, &QNetworkReply::metaDataChanged, this,
          &RelayResponder::ReadHead);
  connect(reply_, &QIODevice::readyRead, this, &RelayResponder::Pump);
  connect(reply_, &QNetworkReply::finished, this, &RelayResponder::Finished);
  connect(socket_, &QIODevice::bytesWritten, this, &RelayResponder::Pump);
}

void RelayResponder::ReadHead() {
  if (ended_ || head_sent_ || !reply_) return;
  const int status =
      reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  // Not there yet, or a redirect that's being followed.
  if (status == 0 || (status >= 300 && status < 400)) return;

  resolve_timeout_->stop();
  HttpResponseHead head(HttpStatus::Ok);
  switch (status) {
    case 200:
      break;
    case 206:
      head = HttpResponseHead(HttpStatus::PartialContent);
      head.Add("Content-Range", reply_->rawHeader("Content-Range"));
      break;
    case 416: {
      HttpResponseHead unsatisfiable(HttpStatus::RangeNotSatisfiable);
      if (reply_->hasRawHeader("Content-Range")) {
        unsatisfiable.Add("Content-Range", reply_->rawHeader("Content-Range"));
      }
      socket_->write(unsatisfiable.Add("Content-Length", 0).Serialize());
      head_sent_ = true;
      End(false);
      return;
    }
    case 404:
    case 410:
      Fail(HttpStatus::NotFound);
      return;
    default:
      qLog(Warning) << "An Internet service answered" << status << "for a song";
      Fail(HttpStatus::BadGateway);
      return;
  }

  head.Add("Content-Type", content_type_);
  // Without one, the end of the connection is the end of the song.
  if (reply_->hasRawHeader("Content-Length")) {
    head.Add("Content-Length", reply_->rawHeader("Content-Length"));
  }
  head.Add("Accept-Ranges", "bytes");
  if (!etag_.isEmpty()) head.Add("ETag", etag_);
  head.Add("Cache-Control", "no-store");
  socket_->write(head.Serialize());
  head_sent_ = true;

  if (head_only_) End(false);
}

void RelayResponder::Pump() {
  if (ended_ || !reply_) return;
  if (!head_sent_) {
    ReadHead();
    if (ended_ || !head_sent_) return;
  }

  while (socket_->bytesToWrite() < kHighWater && reply_->bytesAvailable() > 0) {
    socket_->write(reply_->read(kChunkSize));
  }

  if (reply_->isFinished() && reply_->bytesAvailable() == 0) {
    // A song that stopped part-way mustn't look whole.
    End(reply_->error() != QNetworkReply::NoError);
  }
}

void RelayResponder::Finished() {
  if (ended_) return;
  if (!head_sent_) {
    ReadHead();
    if (ended_) return;
    if (!head_sent_) {
      qLog(Warning) << "Couldn't fetch a song from an Internet service:"
                    << reply_->errorString();
      Fail(HttpStatus::BadGateway);
      return;
    }
  }
  Pump();
}

void RelayResponder::End(bool failed) {
  ended_ = true;
  resolve_timeout_->stop();
  if (reply_) {
    reply_->disconnect(this);
    if (!reply_->isFinished()) reply_->abort();
  }
  disconnect(socket_, &QIODevice::bytesWritten, this, &RelayResponder::Pump);
  if (failed) {
    socket_->abort();
  } else {
    // Sends what's still queued, then closes.
    socket_->disconnectFromHost();
  }
}

void RelayResponder::Fail(HttpStatus status) {
  if (head_sent_) {
    End(true);
    return;
  }
  head_sent_ = true;
  ended_ = true;
  resolve_timeout_->stop();
  if (reply_) {
    reply_->disconnect(this);
    if (!reply_->isFinished()) reply_->abort();
  }
  MediaHttpServer::WriteError(socket_, status);
}
