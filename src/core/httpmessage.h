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

// The HTTP/1.x that Clementine's own small servers speak: the media server,
// the Remote Clementine proxy and the OAuth callback. Each answers one request
// per connection and closes it, on a socket it was handed, so this only reads
// request heads and writes response heads; bodies are the caller's.

#ifndef CORE_HTTPMESSAGE_H_
#define CORE_HTTPMESSAGE_H_

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QPair>

// The statuses we send, so that each has one reason phrase.
enum class HttpStatus {
  Ok = 200,
  PartialContent = 206,
  BadRequest = 400,
  Forbidden = 403,
  NotFound = 404,
  MethodNotAllowed = 405,
  RequestTimeout = 408,
  LengthRequired = 411,
  ContentTooLarge = 413,
  RangeNotSatisfiable = 416,
  TooManyRequests = 429,
  RequestHeaderFieldsTooLarge = 431,
  InternalServerError = 500,
  BadGateway = 502,
  ServiceUnavailable = 503,
  GatewayTimeout = 504,
  HttpVersionNotSupported = 505,
};

// Header lines, in order: name and value.
using HttpHeaderList = QList<QPair<QByteArray, QByteArray>>;

// Whether a response has its body. A response to HEAD doesn't, though its
// head says what the body would be.
enum class HttpErrorBody { Sent, Omitted };

// "Not Found" for HttpStatus::NotFound.
const char* HttpReasonPhrase(HttpStatus status);

// A parsed HTTP/1.x request head.
struct HttpRequest {
  QByteArray method;
  // As sent, with any query.
  QByteArray target;
  QByteArray path;
  QByteArray query;
  // "HTTP/1.1".
  QByteArray version;
  // Every header line in order, with its name as sent.
  HttpHeaderList header_lines;
  // By lower-case name. A repeated header's values are joined with ", ", as
  // RFC 9110 allows for list values; anything else sent twice is ambiguous
  // enough that its value shouldn't be used.
  QMap<QByteArray, QByteArray> headers;
  // The body's length from Content-Length, or -1 without one.
  qint64 content_length = -1;

  // Parses a request head, with or without the blank line that ends it.
  // Strict, so that nothing between a client and us can read the request
  // differently: lines end in CRLF, with no bare CR or LF, no folded lines,
  // header names are tokens, values have no control characters, and the body
  // can only be framed one way: Content-Length, sent at most once and all
  // digits, and no Transfer-Encoding, which none of our servers take.
  static bool Parse(const QByteArray& head, HttpRequest* request);
};

// A single byte range from a Range header.
struct ByteRange {
  enum Result {
    // No usable Range header: send the whole file.
    Whole,
    // Send [first, last].
    Partial,
    // 416 Range Not Satisfiable.
    Unsatisfiable,
  };

  static Result Parse(const QByteArray& header, qint64 size, qint64* first,
                      qint64* last);
};

// A response's status line and headers. Every response says Connection:
// close, as the connection ends with it.
class HttpResponseHead {
 public:
  explicit HttpResponseHead(HttpStatus status);

  // Adds a header. A name that isn't a token, a value with a CR, LF or other
  // control character, or a Connection header (it's always close) can't be
  // sent, so that nothing a value came from can add headers or end the head
  // early. Since leaving a header out could change what the response means,
  // such as a 206 without its Content-Range, a head that was given one is
  // serialized as a 500 instead, and it's logged.
  HttpResponseHead& Add(const QByteArray& name, const QByteArray& value);
  HttpResponseHead& Add(const QByteArray& name, qint64 value);
  HttpResponseHead& Add(const HttpHeaderList& headers);
  // For 206: "Content-Range: bytes first-last/size".
  HttpResponseHead& AddContentRange(qint64 first, qint64 last, qint64 size);
  // For 416: "Content-Range: bytes */size".
  HttpResponseHead& AddUnsatisfiedRange(qint64 size);

  // The head, ending with the blank line.
  QByteArray Serialize() const;

  // A whole response for an error: the status, |headers| (such as Allow for
  // a 405), and its reason as a plain text body unless it's omitted.
  static QByteArray Error(HttpStatus status,
                          const HttpHeaderList& headers = HttpHeaderList(),
                          HttpErrorBody body = HttpErrorBody::Sent);

 private:
  HttpStatus status_;
  QByteArray headers_;
  // A header was refused.
  bool refused_ = false;
};

// Frames one piece of a chunked body. Empty |data| is ignored, since an empty
// chunk ends the body: that's kHttpLastChunk.
QByteArray HttpChunk(const QByteArray& data);
QByteArray HttpChunk(const char* data, qint64 size);
extern const char kHttpLastChunk[];

#endif  // CORE_HTTPMESSAGE_H_
