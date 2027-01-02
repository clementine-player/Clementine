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

#include "convertresponder.h"

#include <QDateTime>
#include <QFileInfo>
#include <QTcpSocket>
#include <QTimer>

#include "core/logging.h"
#include "mediahttpserver.h"

const int ConvertResponder::kWaitMsec = 20000;

ConvertResponder::ConvertResponder(QTcpSocket* socket, const QByteArray& token,
                                   const StreamItem& item,
                                   const QByteArray& range,
                                   const QByteArray& if_range, bool head_only,
                                   const ConversionWaiter& waiter,
                                   QObject* parent)
    : DirectResponder(socket, token, parent),
      item_(item),
      range_(range),
      if_range_(if_range),
      head_only_(head_only),
      timeout_(new QTimer(this)) {
  if (!waiter) {
    answered_ = true;
    MediaHttpServer::WriteError(socket_, HttpStatus::NotFound);
    return;
  }

  timeout_->setSingleShot(true);
  connect(timeout_, &QTimer::timeout, this, &ConvertResponder::TimedOut);
  timeout_->start(kWaitMsec);
  waiter(item, converted_.Callback());
}

ConvertResponder::~ConvertResponder() {}

QByteArray ConvertResponder::FileETag(const StreamItem& item,
                                      const QString& path) {
  // item.etag is quoted.
  QByteArray etag = item.etag;
  if (etag.endsWith('"')) etag.chop(1);
  return etag + ':' +
         QByteArray::number(
             QFileInfo(path).lastModified().toMSecsSinceEpoch()) +
         '"';
}

void ConvertResponder::Converted(const QString& path) {
  if (answered_) return;
  answered_ = true;
  timeout_->stop();

  if (path.isEmpty()) {
    MediaHttpServer::WriteError(socket_, HttpStatus::InternalServerError);
    return;
  }

  const QByteArray etag = FileETag(item_, path);
  // A download resumes only from the same file: otherwise it starts over.
  const QByteArray range =
      !if_range_.isEmpty() && if_range_ != etag ? QByteArray() : range_;
  Serve(path, item_.ContentType(), etag, range, head_only_, HttpHeaderList());
}

void ConvertResponder::TimedOut() {
  if (answered_) return;
  answered_ = true;
  qLog(Info) << "A song for a remote is still converting";
  MediaHttpServer::WriteError(socket_, HttpStatus::ServiceUnavailable);
}
