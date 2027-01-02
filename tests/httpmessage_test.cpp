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

#include "core/httpmessage.h"

#include "gtest/gtest.h"

TEST(HttpRequestTest, ParsesRequestLineAndHeaders) {
  HttpRequest request;
  ASSERT_TRUE(HttpRequest::Parse(
      "GET /s/abc/3?t=1500 HTTP/1.1\r\nHost: x\r\nRange: bytes=0-\r\n",
      &request));
  EXPECT_EQ("GET", QString(request.method));
  EXPECT_EQ("/s/abc/3", QString(request.path));
  EXPECT_EQ("t=1500", QString(request.query));
  EXPECT_EQ("bytes=0-", QString(request.headers.value("range")));
  EXPECT_EQ("x", QString(request.headers.value("host")));
}

TEST(HttpRequestTest, RejectsGarbage) {
  HttpRequest request;
  EXPECT_FALSE(HttpRequest::Parse("GET /\r\n", &request));
  EXPECT_FALSE(HttpRequest::Parse("GET / HTTP/1.1\r\nNoColon\r\n", &request));
  EXPECT_FALSE(HttpRequest::Parse("PRI * HTTP/2.0\r\n", &request));
}

TEST(ByteRangeTest, NoHeaderMeansWholeFile) {
  qint64 first, last;
  EXPECT_EQ(ByteRange::Whole, ByteRange::Parse("", 100, &first, &last));
  EXPECT_EQ(ByteRange::Whole,
            ByteRange::Parse("bytes=0-1,5-6", 100, &first, &last));
}

TEST(ByteRangeTest, OpenAndClosedRanges) {
  qint64 first, last;
  ASSERT_EQ(ByteRange::Partial,
            ByteRange::Parse("bytes=0-", 100, &first, &last));
  EXPECT_EQ(0, first);
  EXPECT_EQ(99, last);

  ASSERT_EQ(ByteRange::Partial,
            ByteRange::Parse("bytes=10-19", 100, &first, &last));
  EXPECT_EQ(10, first);
  EXPECT_EQ(19, last);

  // Past the end is clamped.
  ASSERT_EQ(ByteRange::Partial,
            ByteRange::Parse("bytes=90-500", 100, &first, &last));
  EXPECT_EQ(99, last);
}

TEST(ByteRangeTest, IgnoredHeadersLeaveTheWholeFile) {
  for (const char* ignored :
       {"bytes=5-abc", "bytes=abc-5", "bytes=+5-", "bytes=-+5", "items=0-5"}) {
    qint64 first = 0, last = 99;
    EXPECT_EQ(ByteRange::Whole, ByteRange::Parse(ignored, 100, &first, &last))
        << ignored;
    EXPECT_EQ(0, first) << ignored;
    EXPECT_EQ(99, last) << ignored;
  }
}

TEST(ByteRangeTest, HugeNumbers) {
  qint64 first, last;
  // However far past the end, it's to the end.
  ASSERT_EQ(
      ByteRange::Partial,
      ByteRange::Parse("bytes=50-99999999999999999999", 100, &first, &last));
  EXPECT_EQ(50, first);
  EXPECT_EQ(99, last);
  // A suffix longer than the file is the whole file.
  ASSERT_EQ(ByteRange::Partial, ByteRange::Parse("bytes=-99999999999999999999",
                                                 100, &first, &last));
  EXPECT_EQ(0, first);
  EXPECT_EQ(99, last);
  // A start that far is past the end.
  EXPECT_EQ(
      ByteRange::Unsatisfiable,
      ByteRange::Parse("bytes=99999999999999999999-", 100, &first, &last));
}

TEST(ByteRangeTest, UnitIsCaseInsensitive) {
  qint64 first, last;
  ASSERT_EQ(ByteRange::Partial,
            ByteRange::Parse("Bytes=0-9", 100, &first, &last));
  EXPECT_EQ(9, last);
}

TEST(ByteRangeTest, SuffixRange) {
  qint64 first, last;
  ASSERT_EQ(ByteRange::Partial,
            ByteRange::Parse("bytes=-10", 100, &first, &last));
  EXPECT_EQ(90, first);
  EXPECT_EQ(99, last);
}

TEST(ByteRangeTest, Unsatisfiable) {
  qint64 first, last;
  EXPECT_EQ(ByteRange::Unsatisfiable,
            ByteRange::Parse("bytes=100-", 100, &first, &last));
  EXPECT_EQ(ByteRange::Unsatisfiable,
            ByteRange::Parse("bytes=20-10", 100, &first, &last));
  EXPECT_EQ(ByteRange::Unsatisfiable,
            ByteRange::Parse("bytes=-0", 100, &first, &last));
}

TEST(HttpRequestTest, KeepsHeaderLinesAsSent) {
  HttpRequest request;
  ASSERT_TRUE(HttpRequest::Parse(
      "GET /a?b=c HTTP/1.0\r\nX-Thing:  value \t\r\nAccept: x", &request));
  EXPECT_EQ("/a?b=c", request.target.toStdString());
  EXPECT_EQ("HTTP/1.0", request.version.toStdString());
  ASSERT_EQ(2, request.header_lines.size());
  EXPECT_EQ("X-Thing", request.header_lines[0].first.toStdString());
  EXPECT_EQ("value", request.header_lines[0].second.toStdString());
  EXPECT_EQ("value", request.headers.value("x-thing").toStdString());
}

TEST(HttpRequestTest, ContentLength) {
  HttpRequest request;
  ASSERT_TRUE(HttpRequest::Parse("GET / HTTP/1.1\r\nHost: x", &request));
  EXPECT_EQ(-1, request.content_length);
  ASSERT_TRUE(HttpRequest::Parse("NOTIFY /e/t HTTP/1.1\r\ncontent-length: 42",
                                 &request));
  EXPECT_EQ(42, request.content_length);
}

TEST(HttpRequestTest, TakesTheBlankLine) {
  HttpRequest request;
  ASSERT_TRUE(
      HttpRequest::Parse("GET / HTTP/1.1\r\nHost: x\r\n\r\n", &request));
  EXPECT_EQ("x", request.headers.value("host").toStdString());
  // But only one.
  EXPECT_FALSE(
      HttpRequest::Parse("GET / HTTP/1.1\r\nHost: x\r\n\r\n\r\n", &request));
}

TEST(HttpRequestTest, JoinsRepeatedHeaders) {
  HttpRequest request;
  ASSERT_TRUE(
      HttpRequest::Parse("GET / HTTP/1.1\r\nAccept: a\r\naccept: b", &request));
  EXPECT_EQ("a, b", request.headers.value("accept").toStdString());
  EXPECT_EQ(2, request.header_lines.size());
}

TEST(HttpRequestTest, RejectsWhatCouldBeReadTwoWays) {
  HttpRequest request;
  for (const char* bad : {
           // Bare LF or CR.
           "GET / HTTP/1.1\nHost: x",
           "GET / HTTP/1.1\r\nHost: x\nRange: bytes=0-",
           "GET / HTTP/1.1\r\nHost: x\rRange: bytes=0-",
           // A folded line.
           "GET / HTTP/1.1\r\nHost: x\r\n y",
           // Whitespace before the colon, or a name that isn't a token.
           "GET / HTTP/1.1\r\nHost : x",
           "GET / HTTP/1.1\r\nHo(st: x",
           // Control characters in a value.
           "GET / HTTP/1.1\r\nHost: x\x01y",
           // Two lengths.
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2",
           // A blank line inside the head.
           "GET / HTTP/1.1\r\n\r\nHost: x",
           // A malformed request line.
           "GET  / HTTP/1.1",
           "GET / HTTP/1.1 ",
           "GET / HTTP/11",
           "G\x01T / HTTP/1.1",
           "",
           // A length that isn't all digits, or another way to frame a body.
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: +5",
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: -0",
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: 5, 5",
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: abc",
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: 99999999999999999999",
           "NOTIFY /e/t HTTP/1.1\r\nTransfer-Encoding: chunked",
           "NOTIFY /e/t HTTP/1.1\r\nContent-Length: 5\r\n"
           "Transfer-Encoding: chunked",
       }) {
    EXPECT_FALSE(HttpRequest::Parse(bad, &request)) << bad;
  }
}

TEST(HttpResponseHeadTest, SerializesStatusAndHeaders) {
  EXPECT_EQ(
      "HTTP/1.1 206 Partial Content\r\n"
      "Content-Range: bytes 5-9/10\r\n"
      "Content-Length: 5\r\n"
      "Connection: close\r\n\r\n",
      HttpResponseHead(HttpStatus::PartialContent)
          .AddContentRange(5, 9, 10)
          .Add("Content-Length", 5)
          .Serialize()
          .toStdString());
  EXPECT_EQ(
      "HTTP/1.1 416 Range Not Satisfiable\r\n"
      "Content-Range: bytes */10\r\n"
      "Connection: close\r\n\r\n",
      HttpResponseHead(HttpStatus::RangeNotSatisfiable)
          .AddUnsatisfiedRange(10)
          .Serialize()
          .toStdString());
}

TEST(HttpResponseHeadTest, TakesTabsInValues) {
  EXPECT_EQ(
      "HTTP/1.1 200 OK\r\n"
      "ETag: \"a\tb\"\r\n"
      "Connection: close\r\n\r\n",
      HttpResponseHead(HttpStatus::Ok)
          .Add("ETag", "\"a\tb\"")
          .Serialize()
          .toStdString());
}

TEST(HttpResponseHeadTest, HeadersThatCantBeSentMakeA500) {
  const std::string error =
      HttpResponseHead::Error(HttpStatus::InternalServerError).toStdString();
  // A 206 without its Content-Range would be a wrong answer.
  EXPECT_EQ(error, HttpResponseHead(HttpStatus::PartialContent)
                       .Add("Content-Range", "bytes 0-1/2\r\nSet-Cookie: b")
                       .Serialize()
                       .toStdString());
  EXPECT_EQ(error, HttpResponseHead(HttpStatus::Ok)
                       .Add("Bad Name", "x")
                       .Serialize()
                       .toStdString());
  EXPECT_EQ(
      error,
      HttpResponseHead(HttpStatus::Ok).Add("", "x").Serialize().toStdString());
  // It's always close.
  EXPECT_EQ(error, HttpResponseHead(HttpStatus::Ok)
                       .Add("connection", "keep-alive")
                       .Serialize()
                       .toStdString());
}

TEST(HttpResponseHeadTest, Error) {
  EXPECT_EQ(
      "HTTP/1.1 404 Not Found\r\n"
      "Content-Type: text/plain\r\n"
      "Content-Length: 10\r\n"
      "Connection: close\r\n\r\n"
      "Not Found\n",
      HttpResponseHead::Error(HttpStatus::NotFound).toStdString());
  EXPECT_EQ(
      "HTTP/1.1 405 Method Not Allowed\r\n"
      "Allow: GET, HEAD\r\n"
      "Content-Type: text/plain\r\n"
      "Content-Length: 19\r\n"
      "Connection: close\r\n\r\n"
      "Method Not Allowed\n",
      HttpResponseHead::Error(HttpStatus::MethodNotAllowed,
                              {{"Allow", "GET, HEAD"}})
          .toStdString());
}

TEST(HttpResponseHeadTest, ErrorToHead) {
  EXPECT_EQ(
      "HTTP/1.1 505 HTTP Version Not Supported\r\n"
      "Content-Type: text/plain\r\n"
      "Content-Length: 27\r\n"
      "Connection: close\r\n\r\n",
      HttpResponseHead::Error(HttpStatus::HttpVersionNotSupported, {},
                              HttpErrorBody::Omitted)
          .toStdString());
}

TEST(HttpChunkTest, FramesChunks) {
  EXPECT_EQ("b\r\nhello world\r\n", HttpChunk("hello world").toStdString());
  // An empty chunk would end the body.
  EXPECT_TRUE(HttpChunk(QByteArray()).isEmpty());
  EXPECT_EQ("0\r\n\r\n", std::string(kHttpLastChunk));
}
