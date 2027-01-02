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

#include "httpmessage.h"

#include "core/logging.h"

const char kHttpLastChunk[] = "0\r\n\r\n";

namespace {

bool IsTokenChar(char ch) {
  const unsigned char c = static_cast<unsigned char>(ch);
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
      (c >= '0' && c <= '9')) {
    return true;
  }
  switch (c) {
    case '!':
    case '#':
    case '$':
    case '%':
    case '&':
    case '\'':
    case '*':
    case '+':
    case '-':
    case '.':
    case '^':
    case '_':
    case '`':
    case '|':
    case '~':
      return true;
    default:
      return false;
  }
}

bool IsToken(const QByteArray& value) {
  if (value.isEmpty()) return false;
  for (char ch : value) {
    if (!IsTokenChar(ch)) return false;
  }
  return true;
}

// Field values may have tabs, but no other control characters.
bool IsFieldValue(const QByteArray& value) {
  for (char ch : value) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '\t') continue;
    if (c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

// Visible characters only: no spaces or controls.
bool IsRequestTarget(const QByteArray& target) {
  if (target.isEmpty()) return false;
  for (char ch : target) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c <= 0x20 || c == 0x7f) return false;
  }
  return true;
}

// Trims spaces and tabs, the only whitespace allowed around a field value.
QByteArray TrimOws(const QByteArray& value) {
  int first = 0;
  int last = value.size();
  while (first < last && (value[first] == ' ' || value[first] == '\t')) {
    ++first;
  }
  while (last > first && (value[last - 1] == ' ' || value[last - 1] == '\t')) {
    --last;
  }
  return value.mid(first, last - first);
}

// Digits only: no sign or spaces.
bool IsDigits(const QByteArray& value) {
  if (value.isEmpty()) return false;
  for (char ch : value) {
    if (ch < '0' || ch > '9') return false;
  }
  return true;
}

}  // namespace

const char* HttpReasonPhrase(HttpStatus status) {
  switch (status) {
    case HttpStatus::Ok:
      return "OK";
    case HttpStatus::PartialContent:
      return "Partial Content";
    case HttpStatus::BadRequest:
      return "Bad Request";
    case HttpStatus::Forbidden:
      return "Forbidden";
    case HttpStatus::NotFound:
      return "Not Found";
    case HttpStatus::MethodNotAllowed:
      return "Method Not Allowed";
    case HttpStatus::RequestTimeout:
      return "Request Timeout";
    case HttpStatus::LengthRequired:
      return "Length Required";
    case HttpStatus::ContentTooLarge:
      return "Content Too Large";
    case HttpStatus::RangeNotSatisfiable:
      return "Range Not Satisfiable";
    case HttpStatus::TooManyRequests:
      return "Too Many Requests";
    case HttpStatus::RequestHeaderFieldsTooLarge:
      return "Request Header Fields Too Large";
    case HttpStatus::InternalServerError:
      return "Internal Server Error";
    case HttpStatus::BadGateway:
      return "Bad Gateway";
    case HttpStatus::ServiceUnavailable:
      return "Service Unavailable";
    case HttpStatus::GatewayTimeout:
      return "Gateway Timeout";
    case HttpStatus::HttpVersionNotSupported:
      return "HTTP Version Not Supported";
  }
  return "Unknown";
}

bool HttpRequest::Parse(const QByteArray& whole_head, HttpRequest* request) {
  // The blank line, or the last line's CRLF, may be there or not.
  QByteArray head = whole_head;
  if (head.endsWith("\r\n\r\n")) {
    head.chop(4);
  } else if (head.endsWith("\r\n")) {
    head.chop(2);
  }

  // Every line ends in CRLF, so a CR or LF anywhere else is an error.
  QList<QByteArray> lines;
  int pos = 0;
  while (true) {
    const int crlf = head.indexOf("\r\n", pos);
    const QByteArray line = head.mid(pos, crlf == -1 ? -1 : crlf - pos);
    if (line.contains('\r') || line.contains('\n') || line.contains('\0')) {
      return false;
    }
    lines << line;
    if (crlf == -1) break;
    pos = crlf + 2;
  }

  const QList<QByteArray> parts = lines[0].split(' ');
  if (parts.size() != 3 || !IsToken(parts[0]) || !IsRequestTarget(parts[1]) ||
      parts[2].size() != 8 || !parts[2].startsWith("HTTP/1.") ||
      parts[2][7] < '0' || parts[2][7] > '9') {
    return false;
  }

  HttpRequest ret;
  ret.method = parts[0];
  ret.target = parts[1];
  ret.version = parts[2];
  const int question = ret.target.indexOf('?');
  ret.path = question == -1 ? ret.target : ret.target.left(question);
  ret.query = question == -1 ? QByteArray() : ret.target.mid(question + 1);

  for (int i = 1; i < lines.size(); ++i) {
    const QByteArray& line = lines[i];
    // An empty line would have ended the head; a line starting with
    // whitespace is an obsolete folded continuation.
    if (line.isEmpty() || line[0] == ' ' || line[0] == '\t') return false;
    const int colon = line.indexOf(':');
    if (colon <= 0) return false;
    // No whitespace is allowed before the colon.
    const QByteArray name = line.left(colon);
    const QByteArray value = TrimOws(line.mid(colon + 1));
    if (!IsToken(name) || !IsFieldValue(value)) return false;

    const QByteArray lower = name.toLower();
    if (ret.headers.contains(lower)) {
      // Two lengths could mean two different bodies.
      if (lower == "content-length") return false;
      ret.headers[lower] += ", " + value;
    } else {
      ret.headers[lower] = value;
    }
    ret.header_lines << qMakePair(name, value);
  }

  if (ret.headers.contains("transfer-encoding")) return false;
  if (ret.headers.contains("content-length")) {
    const QByteArray length = ret.headers.value("content-length");
    bool ok = false;
    ret.content_length = length.toLongLong(&ok);
    if (!IsDigits(length) || !ok) return false;
  }

  *request = ret;
  return true;
}

ByteRange::Result ByteRange::Parse(const QByteArray& header, qint64 size,
                                   qint64* first_out, qint64* last_out) {
  // The unit is case-insensitive.
  if (!header.toLower().startsWith("bytes=")) return Whole;
  const QByteArray spec = header.mid(6).trimmed();
  // Multiple ranges are allowed to be answered with the whole file.
  if (spec.contains(',')) return Whole;

  const int dash = spec.indexOf('-');
  if (dash == -1) return Whole;
  const QByteArray start = spec.left(dash).trimmed();
  const QByteArray end = spec.mid(dash + 1).trimmed();

  // Set only for a range that's sent, so a header that's ignored leaves the
  // caller's whole-file range alone.
  qint64 first = 0;
  qint64 last = size - 1;
  if (start.isEmpty()) {
    // bytes=-N: the last N bytes, or the whole file if it's shorter.
    if (!IsDigits(end)) return Whole;
    bool ok = false;
    const qint64 suffix = end.toLongLong(&ok);
    if (ok && suffix == 0) return Unsatisfiable;
    if (ok) first = qMax(0ll, size - suffix);
  } else {
    if (!IsDigits(start)) return Whole;
    bool ok = false;
    first = start.toLongLong(&ok);
    if (!ok) return Unsatisfiable;
    if (!end.isEmpty()) {
      if (!IsDigits(end)) return Whole;
      // Past the end, however far, is to the end.
      const qint64 end_pos = end.toLongLong(&ok);
      if (ok) last = qMin(end_pos, size - 1);
    }
  }

  if (size == 0 || first >= size || first > last) return Unsatisfiable;
  *first_out = first;
  *last_out = last;
  return Partial;
}

HttpResponseHead::HttpResponseHead(HttpStatus status) : status_(status) {}

HttpResponseHead& HttpResponseHead::Add(const QByteArray& name,
                                        const QByteArray& value) {
  if (!IsToken(name) || !IsFieldValue(value) ||
      name.toLower() == "connection") {
    qLog(Warning) << "An HTTP header can't be sent:" << name;
    refused_ = true;
    return *this;
  }
  headers_ += name + ": " + value + "\r\n";
  return *this;
}

HttpResponseHead& HttpResponseHead::Add(const QByteArray& name, qint64 value) {
  return Add(name, QByteArray::number(value));
}

HttpResponseHead& HttpResponseHead::Add(const HttpHeaderList& headers) {
  for (const auto& header : headers) Add(header.first, header.second);
  return *this;
}

HttpResponseHead& HttpResponseHead::AddContentRange(qint64 first, qint64 last,
                                                    qint64 size) {
  return Add("Content-Range", "bytes " + QByteArray::number(first) + '-' +
                                  QByteArray::number(last) + '/' +
                                  QByteArray::number(size));
}

HttpResponseHead& HttpResponseHead::AddUnsatisfiedRange(qint64 size) {
  return Add("Content-Range", "bytes */" + QByteArray::number(size));
}

QByteArray HttpResponseHead::Serialize() const {
  if (refused_) return Error(HttpStatus::InternalServerError);
  return "HTTP/1.1 " + QByteArray::number(static_cast<int>(status_)) + ' ' +
         HttpReasonPhrase(status_) + "\r\n" + headers_ +
         "Connection: close\r\n\r\n";
}

QByteArray HttpResponseHead::Error(HttpStatus status,
                                   const HttpHeaderList& headers,
                                   HttpErrorBody body) {
  const QByteArray reason = QByteArray(HttpReasonPhrase(status)) + "\n";
  const QByteArray head = HttpResponseHead(status)
                              .Add(headers)
                              .Add("Content-Type", "text/plain")
                              .Add("Content-Length", reason.size())
                              .Serialize();
  return body == HttpErrorBody::Sent ? head + reason : head;
}

QByteArray HttpChunk(const char* data, qint64 size) {
  if (size <= 0) return QByteArray();
  return QByteArray::number(size, 16) + "\r\n" + QByteArray(data, size) +
         "\r\n";
}

QByteArray HttpChunk(const QByteArray& data) {
  return HttpChunk(data.constData(), data.size());
}
