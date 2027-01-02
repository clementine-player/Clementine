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

#include "mediahttpserver.h"

#include <QFile>
#include <QHostAddress>
#include <QMimeDatabase>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>

#include "core/logging.h"
#include "core/network.h"
#include "core/sleepinhibitor.h"
#include "core/timeconstants.h"
#include "directresponder.h"
#include "eventcallbacktable.h"
#include "pipelineresponder.h"
#include "streamitemtable.h"

const int MediaHttpServer::kMaxResponsesPerRenderer = 4;
const int MediaHttpServer::kMaxPipelinesPerRenderer = 2;
const int MediaHttpServer::kMaxResponses = 32;
const int MediaHttpServer::kMaxPendingRequests = 32;
const int MediaHttpServer::kMaxEventSize = 512 * 1024;
const int MediaHttpServer::kMaxCoverFileSize = 32 * 1024 * 1024;

namespace {

const int kMaxHeadSize = 8 * 1024;
const int kHeadTimeoutMsec = 10000;

// Aborts stalled direct responses once kHandledProperty exempts them from
// HandleConnection()'s header timeout, resetting whenever bytes drain.
void ArmSocketTimeout(QTcpSocket* socket, int msec) {
  QTimer* timer = new QTimer(socket);
  timer->setInterval(msec);
  timer->setSingleShot(true);
  QObject::connect(timer, &QTimer::timeout, socket,
                   [socket]() { socket->abort(); });
  QObject::connect(socket, &QIODevice::bytesWritten, timer,
                   [timer]() { timer->start(); });
  timer->start();
}
const char* kHandledProperty = "clementine_http_handled";
// Set on a connection that is TLS from a paired remote.
const char* kPairedProperty = "clementine_http_paired";
// Set on a connection whose request is HEAD, so that errors have no body.
const char* kHeadRequestProperty = "clementine_http_head_request";

}  // namespace

MediaHttpServer::MediaHttpServer(std::shared_ptr<StreamItemTable> items,
                                 std::shared_ptr<EventCallbackTable> events,
                                 QObject* parent)
    : QObject(parent),
      items_(items),
      events_(events),
      network_([]() { return new NetworkAccessManager; }),
      sleep_inhibitor_(nullptr) {}

// Responders are children, so they're deleted here too: streams stop when the
// server does, for example when streaming is turned off.
MediaHttpServer::~MediaHttpServer() {
  // Before network_, which their requests are made with.
  qDeleteAll(
      findChildren<StreamResponder*>(QString(), Qt::FindDirectChildrenOnly));
}

int MediaHttpServer::CountResponders(const QByteArray* token,
                                     bool pipelines) const {
  int count = 0;
  for (const StreamResponder* responder :
       findChildren<StreamResponder*>(QString(), Qt::FindDirectChildrenOnly)) {
    if (!responder->active()) continue;
    if (token && responder->token() != *token) continue;
    if (pipelines && responder->kind() != StreamResponder::Pipeline) continue;
    ++count;
  }
  return count;
}

int MediaHttpServer::CountPendingRequests() const {
  int count = 0;
  for (const QTcpSocket* socket :
       findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly)) {
    if (!socket->property(kHandledProperty).toBool()) ++count;
  }
  return count;
}

int MediaHttpServer::CountDirectResponses() const {
  int count = 0;
  for (const QTcpSocket* socket :
       findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly)) {
    if (socket->property(kHandledProperty).toBool()) ++count;
  }
  return count;
}

bool MediaHttpServer::AtResponseLimit() const {
  // ReadyRead sets kHandledProperty on the current socket before Dispatch, so
  // exclude it from the direct response count.
  return qMax(0, CountDirectResponses() - 1) +
             CountResponders(nullptr, false) >=
         kMaxResponses;
}

void MediaHttpServer::HandleConnection(QTcpSocket* socket, bool paired) {
  if (CountPendingRequests() >= kMaxPendingRequests) {
    qLog(Warning) << "Too many incomplete media requests; dropping one from"
                  << socket->peerAddress().toString();
    socket->abort();
    socket->deleteLater();
    return;
  }

  socket->setParent(this);
  socket->setProperty(kPairedProperty, paired);
  connect(socket, SIGNAL(readyRead()), SLOT(ReadyRead()));
  connect(socket, SIGNAL(disconnected()), socket, SLOT(deleteLater()));

  // Don't let a client hold a socket open without finishing its request.
  QTimer::singleShot(kHeadTimeoutMsec, socket, [socket]() {
    if (!socket->property(kHandledProperty).toBool()) socket->abort();
  });

  // The request may already be buffered: the network remote peeked at it to
  // tell it was HTTP.
  QMetaObject::invokeMethod(this, "ReadyRead", Qt::QueuedConnection);
}

void MediaHttpServer::ReadyRead() {
  // Called for one socket from readyRead(), or for every pending socket after
  // HandleConnection.
  QList<QTcpSocket*> sockets;
  if (QTcpSocket* socket = qobject_cast<QTcpSocket*>(sender())) {
    sockets << socket;
  } else {
    sockets = findChildren<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly);
  }

  for (QTcpSocket* socket : sockets) {
    if (socket->property(kHandledProperty).toBool()) continue;

    const QByteArray peeked = socket->peek(kMaxHeadSize + 4);
    const int end = peeked.indexOf("\r\n\r\n");
    if (end == -1) {
      if (peeked.size() > kMaxHeadSize) {
        // Answer once, however much more the client sends.
        socket->setProperty(kHandledProperty, true);
        disconnect(socket, SIGNAL(readyRead()), this, SLOT(ReadyRead()));
        WriteError(socket, HttpStatus::RequestHeaderFieldsTooLarge);
      }
      continue;
    }

    const QByteArray head = socket->read(end + 4).left(end);
    socket->setProperty(kHandledProperty, true);
    disconnect(socket, SIGNAL(readyRead()), this, SLOT(ReadyRead()));

    HttpRequest request;
    if (!HttpRequest::Parse(head, &request)) {
      WriteError(socket, HttpStatus::BadRequest);
      continue;
    }
    socket->setProperty(kHeadRequestProperty, request.method == "HEAD");
    Dispatch(socket, request);
  }
}

bool MediaPath::Parse(const QByteArray& path, MediaPath* media_path) {
  struct Prefix {
    const char* name;
    Kind kind;
    bool has_item;
  };
  static const Prefix kPrefixes[] = {
      {"s", Kind::Stream, true},
      {"a", Kind::Cover, true},
      {"d", Kind::Download, true},
      {"e", Kind::Event, false},
  };

  const QList<QByteArray> parts = path.split('/');
  if (parts.size() < 3 || !parts[0].isEmpty() || parts[2].isEmpty()) {
    return false;
  }
  for (const Prefix& prefix : kPrefixes) {
    if (parts[1] != prefix.name) continue;
    if (parts.size() != (prefix.has_item ? 4 : 3)) return false;
    media_path->kind = prefix.kind;
    media_path->token = parts[2];
    media_path->item_id = 0;
    if (prefix.has_item) {
      bool ok = false;
      media_path->item_id = parts[3].toInt(&ok);
      if (!ok) return false;
    }
    return true;
  }
  return false;
}

QList<MediaHttpServer::ItemSource> MediaHttpServer::Sources(
    MediaPath::Kind kind) const {
  switch (kind) {
    case MediaPath::Kind::Stream:
      return {{items_.get(), ItemSource::Access::OnlyItsPeer}};
    case MediaPath::Kind::Cover:
      // A renderer's covers are shown by whatever controls it too, such as
      // the Sonos app, which fetches them itself, so their URL is enough. A
      // remote's are only for it, like its downloads.
      return {{items_.get(), ItemSource::Access::Anyone},
              {sync_items_.get(), ItemSource::Access::OnlyItsPeer}};
    case MediaPath::Kind::Download:
      return {{sync_items_.get(), ItemSource::Access::OnlyItsPeer}};
    case MediaPath::Kind::Event:
      break;
  }
  return {};
}

void MediaHttpServer::Dispatch(QTcpSocket* socket, const HttpRequest& request) {
  MediaPath path;
  if (!MediaPath::Parse(request.path, &path)) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }

  if (path.kind == MediaPath::Kind::Event) {
    if (request.method != "NOTIFY") {
      WriteError(socket, HttpStatus::MethodNotAllowed, {{"Allow", "NOTIFY"}});
      return;
    }
    if (AtResponseLimit()) {
      WriteError(socket, HttpStatus::ServiceUnavailable);
      return;
    }
    ReadEvent(socket, request, path.token);
    return;
  }

  const bool head_only = request.method == "HEAD";
  if (request.method != "GET" && !head_only) {
    WriteError(socket, HttpStatus::MethodNotAllowed, {{"Allow", "GET, HEAD"}});
    return;
  }

  StreamItem item;
  QHostAddress allowed_peer;
  const ItemSource* found = nullptr;
  const QList<ItemSource> sources = Sources(path.kind);
  for (const ItemSource& source : sources) {
    if (source.table &&
        source.table->Find(path.token, path.item_id, &item, &allowed_peer)) {
      found = &source;
      break;
    }
  }
  if (!found) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }
  // The phones speak HTTP/1.1. Renderers may not: DLNA has servers take
  // HTTP/1.0 too.
  if (found->table == sync_items_.get() && request.version != "HTTP/1.1") {
    WriteError(socket, HttpStatus::HttpVersionNotSupported);
    return;
  }

  // So that everything media sync does is authenticated.
  if (found->table == sync_items_.get() &&
      !socket->property(kPairedProperty).toBool()) {
    WriteError(socket, HttpStatus::Forbidden);
    return;
  }

  // Otherwise the URL is a capability, but only for the renderer or remote it
  // was given to.
  if (found->access == ItemSource::Access::OnlyItsPeer &&
      NormalisedAddress(socket->peerAddress()) !=
          NormalisedAddress(allowed_peer)) {
    qLog(Warning) << "Media request from" << socket->peerAddress() << "for"
                  << allowed_peer;
    WriteError(socket, HttpStatus::Forbidden);
    return;
  }

  if (path.kind == MediaPath::Kind::Cover) {
    if (AtResponseLimit()) {
      WriteError(socket, HttpStatus::ServiceUnavailable);
      return;
    }
    WriteCover(socket, item, head_only);
    return;
  }
  ServeItem(socket, request, path, item, head_only);
}

void MediaHttpServer::ServeItem(QTcpSocket* socket, const HttpRequest& request,
                                const MediaPath& path, const StreamItem& item,
                                bool head_only) {
  const QByteArray& token = path.token;
  const bool download = path.kind == MediaPath::Kind::Download;
  const bool pipeline = item.plan.mode == StreamPlan::Pipeline;
  if (CountResponders(nullptr, false) >= kMaxResponses) {
    WriteError(socket, HttpStatus::ServiceUnavailable);
    return;
  }
  if (CountResponders(&token, false) >= kMaxResponsesPerRenderer ||
      (pipeline && CountResponders(&token, true) >= kMaxPipelinesPerRenderer)) {
    qLog(Warning) << "Too many media requests from" << socket->peerAddress();
    WriteError(socket, HttpStatus::TooManyRequests);
    return;
  }

  qLog(Debug) << "Serving item" << path.item_id << request.method
              << request.headers.value("range");

  // The responder owns the socket from here and deletes itself with it.
  disconnect(socket, SIGNAL(disconnected()), socket, SLOT(deleteLater()));

  if (item.plan.mode == StreamPlan::Convert) {
    // The ETag is the converted file's, so it's checked once there is one.
    StreamResponder* responder = new ConvertResponder(
        socket, token, item, request.headers.value("range"),
        request.headers.value("if-range"), head_only, conversion_waiter_, this);
    if (download) KeepAwake(responder);
    return;
  }

  if (!pipeline) {
    // A download resumes only from the same file: otherwise it starts over.
    QByteArray range = request.headers.value("range");
    if (request.headers.contains("if-range") &&
        (item.etag.isEmpty() ||
         request.headers.value("if-range") != item.etag)) {
      range.clear();
    }
    StreamResponder* responder = nullptr;
    if (item.plan.mode == StreamPlan::Relay) {
      responder = new RelayResponder(socket, token, item, range, head_only,
                                     network_.get(), relay_resolver_, this);
    } else {
      responder = new DirectResponder(socket, token, item, range, head_only,
                                      DlnaHeaders(item, request), this);
    }
    if (download) KeepAwake(responder);
    return;
  }

  // Where to start, for seeking: within the item, or at its start if it has
  // no known length, such as radio.
  bool ok = false;
  qint64 start_ms = QUrlQuery(QString::fromLatin1(request.query))
                        .queryItemValue("t")
                        .toLongLong(&ok);
  const qint64 length_ms = item.plan.length_nanosec / kNsecPerMsec;
  if (!ok || start_ms < 0 || length_ms <= 0) start_ms = 0;
  start_ms = qMin(start_ms, length_ms > 0 ? length_ms : 0);

  StreamResponder* responder =
      new PipelineResponder(socket, token, item, start_ms, head_only,
                            request.version, DlnaHeaders(item, request), this);
  if (download) KeepAwake(responder);
}

// Streams for renderers don't need it: the player keeps the computer awake
// while it's playing on them.
void MediaHttpServer::KeepAwake(StreamResponder* responder) {
  if (!sleep_inhibitor_) return;
  responder->KeepAwake(
      sleep_inhibitor_->Acquire(SleepInhibitor::Activity::RemoteTransfer));
}

void MediaHttpServer::ReadEvent(QTcpSocket* socket, const HttpRequest& request,
                                const QByteArray& token) {
  QHostAddress allowed_peer;
  if (!events_ || !events_->Find(token, &allowed_peer)) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }
  if (NormalisedAddress(socket->peerAddress()) !=
      NormalisedAddress(allowed_peer)) {
    qLog(Warning) << "Event from" << socket->peerAddress()
                  << "for a renderer at" << allowed_peer;
    WriteError(socket, HttpStatus::Forbidden);
    return;
  }

  const qint64 length = request.content_length;
  if (length < 0) {
    WriteError(socket, HttpStatus::LengthRequired);
    return;
  }
  if (length > kMaxEventSize) {
    WriteError(socket, HttpStatus::ContentTooLarge);
    return;
  }

  // The body may still be on its way. Guard with finished and bind readyRead
  // to socket so neither re-entrant reads nor timeouts deliver twice.
  auto body = std::make_shared<QByteArray>();
  auto connection = std::make_shared<QMetaObject::Connection>();
  auto finished = std::make_shared<bool>(false);
  auto read = [this, socket, token, length, body, connection, finished]() {
    if (*finished) return;
    const qint64 remaining = length - body->size();
    if (remaining > 0) *body += socket->read(remaining);
    if (body->size() < length) return;
    *finished = true;
    disconnect(*connection);

    if (!events_->Deliver(token, *body)) {
      WriteError(socket, HttpStatus::NotFound);
      return;
    }
    // Keep an idle timeout on the 200 OK write until disconnect finishes.
    ArmSocketTimeout(socket, kHeadTimeoutMsec);
    socket->write(
        HttpResponseHead(HttpStatus::Ok).Add("Content-Length", 0).Serialize());
    socket->disconnectFromHost();
  };
  *connection = connect(socket, &QTcpSocket::readyRead, socket, read);
  QTimer::singleShot(kHeadTimeoutMsec, socket, [socket, finished]() {
    if (!*finished) socket->abort();
  });
  read();
}

void MediaHttpServer::WriteCover(QTcpSocket* socket, const StreamItem& item,
                                 bool head_only) {
  static constexpr qint64 kCoverChunkSize = 64 * 1024;
  static constexpr qint64 kMaxCoverBuffered = 128 * 1024;

  if (!item.cover.isEmpty()) {
    const QByteArray& data = item.cover;
    qLog(Debug) << "Serving the cover of item" << item.id << "to"
                << socket->peerAddress() << "," << data.size() << "bytes";
    ArmSocketTimeout(socket, kHeadTimeoutMsec);
    socket->write(HttpResponseHead(HttpStatus::Ok)
                      .Add("Content-Type", "image/jpeg")
                      .Add("Content-Length", data.size())
                      .Add("Cache-Control", "no-store")
                      .Serialize());
    if (!head_only) socket->write(data);
    socket->disconnectFromHost();
    return;
  }

  if (item.cover_file.isEmpty()) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }

  // Stream cover files in bounded chunks and sniff the header first so files
  // up to kMaxCoverFileSize never buffer synchronously in RAM or socket
  // queues.
  QFile* file = new QFile(item.cover_file, socket);
  if (!file->open(QIODevice::ReadOnly) || file->size() <= 0 ||
      file->size() > kMaxCoverFileSize) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }

  const QByteArray sniff = file->peek(4096);
  const QByteArray type =
      QMimeDatabase().mimeTypeForData(sniff).name().toLatin1();
  if (!type.startsWith("image/")) {
    WriteError(socket, HttpStatus::NotFound);
    return;
  }

  const qint64 size = file->size();
  qLog(Debug) << "Serving the cover of item" << item.id << "to"
              << socket->peerAddress() << "," << size << "bytes";
  ArmSocketTimeout(socket, kHeadTimeoutMsec);
  socket->write(HttpResponseHead(HttpStatus::Ok)
                    .Add("Content-Type", type)
                    .Add("Content-Length", size)
                    .Add("Cache-Control", "no-store")
                    .Serialize());
  if (head_only) {
    file->close();
    socket->disconnectFromHost();
    return;
  }

  auto pump = [socket, file]() {
    while (file->isOpen() && !file->atEnd() &&
           socket->bytesToWrite() < kMaxCoverBuffered) {
      const QByteArray chunk = file->read(kCoverChunkSize);
      if (chunk.isEmpty()) break;
      socket->write(chunk);
    }
    if (!file->isOpen() || file->atEnd()) {
      file->close();
      socket->disconnectFromHost();
    }
  };
  connect(socket, &QIODevice::bytesWritten, file, pump);
  pump();
}

HttpHeaderList MediaHttpServer::DlnaHeaders(const StreamItem& item,
                                            const HttpRequest& request) {
  HttpHeaderList ret;
  if (item.dlna ||
      request.headers.value("getcontentfeatures.dlna.org") == "1") {
    ret << qMakePair(QByteArray("contentFeatures.dlna.org"),
                     item.DlnaFeatures());
  }
  // What it asked for, which audio can always be.
  QByteArray mode = request.headers.value("transfermode.dlna.org");
  if (mode != "Streaming" && mode != "Background") mode.clear();
  if (item.dlna || !mode.isEmpty()) {
    ret << qMakePair(QByteArray("transferMode.dlna.org"),
                     mode.isEmpty() ? QByteArray("Streaming") : mode);
  }
  return ret;
}

void MediaHttpServer::WriteError(QTcpSocket* socket, HttpStatus status,
                                 const HttpHeaderList& headers) {
  ArmSocketTimeout(socket, kHeadTimeoutMsec);
  socket->write(HttpResponseHead::Error(
      status, headers,
      socket->property(kHeadRequestProperty).toBool() ? HttpErrorBody::Omitted
                                                      : HttpErrorBody::Sent));
  socket->disconnectFromHost();
}
