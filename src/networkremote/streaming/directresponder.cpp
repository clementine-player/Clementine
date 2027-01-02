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

#include "directresponder.h"

#include <QTcpSocket>

#include "core/logging.h"
#include "mediahttpserver.h"

namespace {
const qint64 kChunkSize = 64 * 1024;
// Keep this much queued in the socket and no more, so a whole file is never
// read into memory.
const qint64 kHighWater = 256 * 1024;
}  // namespace

DirectResponder::DirectResponder(QTcpSocket* socket, const QByteArray& token,
                                 const StreamItem& item,
                                 const QByteArray& range, bool head_only,
                                 const HttpHeaderList& extra_headers,
                                 QObject* parent)
    : DirectResponder(socket, token, parent) {
  Serve(item.req.MediaUrl().toLocalFile(), item.ContentType(), item.etag, range,
        head_only, extra_headers);
}

DirectResponder::DirectResponder(QTcpSocket* socket, const QByteArray& token,
                                 QObject* parent)
    : StreamResponder(socket, token, Direct, parent), remaining_(0) {}

DirectResponder::~DirectResponder() {}

void DirectResponder::Serve(const QString& path, const QString& content_type,
                            const QByteArray& etag, const QByteArray& range,
                            bool head_only,
                            const HttpHeaderList& extra_headers) {
  file_.setFileName(path);
  if (!file_.open(QIODevice::ReadOnly)) {
    qLog(Warning) << "Couldn't open" << file_.fileName() << "to stream";
    MediaHttpServer::WriteError(socket_, HttpStatus::NotFound);
    return;
  }

  const qint64 size = file_.size();
  qint64 first = 0;
  qint64 last = size - 1;
  const ByteRange::Result result = ByteRange::Parse(range, size, &first, &last);

  if (result == ByteRange::Unsatisfiable) {
    socket_->write(HttpResponseHead(HttpStatus::RangeNotSatisfiable)
                       .AddUnsatisfiedRange(size)
                       .Add("Content-Length", 0)
                       .Serialize());
    socket_->disconnectFromHost();
    return;
  }

  const bool partial = result == ByteRange::Partial;
  HttpResponseHead head(partial ? HttpStatus::PartialContent : HttpStatus::Ok);
  if (partial) head.AddContentRange(first, last, size);
  head.Add("Content-Type", content_type.toLatin1())
      .Add("Content-Length", last - first + 1)
      .Add("Accept-Ranges", "bytes");
  if (!etag.isEmpty()) head.Add("ETag", etag);
  head.Add("Cache-Control", "no-store").Add(extra_headers);
  socket_->write(head.Serialize());

  if (head_only) {
    socket_->disconnectFromHost();
    return;
  }

  file_.seek(first);
  remaining_ = last - first + 1;
  connect(socket_, SIGNAL(bytesWritten(qint64)), SLOT(Pump()));
  Pump();
}

void DirectResponder::Pump() {
  while (remaining_ > 0 && socket_->bytesToWrite() < kHighWater) {
    const QByteArray data = file_.read(qMin(kChunkSize, remaining_));
    if (data.isEmpty()) {
      // The file got shorter under us.
      socket_->abort();
      return;
    }
    socket_->write(data);
    remaining_ -= data.size();
  }

  if (remaining_ == 0) {
    disconnect(socket_, SIGNAL(bytesWritten(qint64)), this, SLOT(Pump()));
    // Sends what's still queued, then closes.
    socket_->disconnectFromHost();
  }
}
