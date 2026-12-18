/* This file is part of Clementine.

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

#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

#include "core/song.h"
#include "gtest/gtest.h"
#include "networkremote/protocolsniffer.h"
#include "networkremote/streaming/mediahttpserver.h"
#include "networkremote/streaming/pipelineresponder.h"
#include "networkremote/streaming/rendererregistry.h"
#include "networkremote/streaming/streamitemtable.h"
#include "networkremote/streaming/streamplanner.h"
#include "remotecontrolmessages.pb.h"
#include "test_utils.h"

// For gtest's messages, which stream the values compared.
std::ostream& operator<<(std::ostream& stream, RendererRegistry::Reach reach) {
  return stream << static_cast<int>(reach);
}

namespace {

Song MakeSong(Song::FileType type, const QUrl& url) {
  Song song;
  song.set_filetype(type);
  song.set_url(url);
  song.set_length_nanosec(180ll * 1000 * 1000 * 1000);
  song.set_bitrate(256);
  song.set_samplerate(44100);
  return song;
}

RendererCaps::Format Format(const QString& mime_type,
                            const QList<int>& sample_rates_hz = {},
                            int max_channels = 0) {
  RendererCaps::Format format;
  format.mime_type = mime_type;
  format.sample_rates_hz = sample_rates_hz;
  format.max_channels = max_channels;
  return format;
}

RendererCaps Caps(const QStringList& mime_types) {
  RendererCaps caps;
  for (const QString& mime_type : mime_types) caps.formats << Format(mime_type);
  return caps;
}

StreamPlan Plan(const Song& song, const RendererCaps& caps,
                const StreamSettings& settings = StreamSettings()) {
  return StreamPlanner::Plan(MediaPlaybackRequest(song.url()), song, caps,
                             settings);
}

const QUrl kLocalMp3 = QUrl::fromLocalFile("/music/a.mp3");
const QUrl kLocalFlac = QUrl::fromLocalFile("/music/a.flac");
const QUrl kRemoteMp3 = QUrl("https://example.com/a.mp3");

}  // namespace

TEST(RendererCapsTest, ContainerWithoutCodecsAcceptsAnyCodec) {
  RendererCaps caps = Caps({"audio/ogg"});
  EXPECT_TRUE(caps.Accepts("audio/ogg; codecs=opus"));
  EXPECT_TRUE(caps.Accepts("audio/ogg; codecs=vorbis"));
  EXPECT_FALSE(caps.Accepts("audio/mpeg"));
}

TEST(RendererCapsTest, FromProtoDropsWhatsOutOfRange) {
  cpb::remote::RendererCapabilities pb;
  for (int i = 0; i < RendererCaps::kMaxFormats + 10; ++i) {
    pb.add_formats()->set_mime_type("audio/mpeg");
  }
  cpb::remote::AudioFormat* first = pb.mutable_formats(0);
  first->add_sample_rates_hz(-44100);
  first->add_sample_rates_hz(0);
  first->add_sample_rates_hz(48000);
  first->add_sample_rates_hz(RendererCaps::kMaxSampleRateHz + 1);
  for (int i = 0; i < RendererCaps::kMaxSampleRates + 10; ++i) {
    first->add_sample_rates_hz(8000 + i);
  }
  first->set_max_channels(-2);
  pb.mutable_formats(1)->set_max_channels(1000);
  pb.set_max_bitrate_kbps(-5);

  RendererCaps caps = RendererCaps::FromProto(pb);
  ASSERT_EQ(RendererCaps::kMaxFormats, caps.formats.size());
  const QList<int>& rates = caps.formats[0].sample_rates_hz;
  EXPECT_EQ(RendererCaps::kMaxSampleRates, rates.size());
  EXPECT_EQ(48000, rates[0]);
  for (int hz : rates) {
    EXPECT_GT(hz, 0);
    EXPECT_LE(hz, RendererCaps::kMaxSampleRateHz);
  }
  EXPECT_EQ(0, caps.formats[0].max_channels);
  EXPECT_EQ(RendererCaps::kMaxChannels, caps.formats[1].max_channels);
  EXPECT_EQ(0, caps.max_bitrate_kbps);
}

TEST(RendererCapsTest, FromProtoDropsFormatsWithOnlyInvalidRates) {
  // An empty list would mean "any rate", which is the opposite of what the
  // renderer sent.
  cpb::remote::RendererCapabilities pb;
  cpb::remote::AudioFormat* bad = pb.add_formats();
  bad->set_mime_type("audio/flac");
  bad->add_sample_rates_hz(-1);
  pb.add_formats()->set_mime_type(std::string(1000, 'x'));
  pb.add_formats()->set_mime_type("audio/mpeg");

  RendererCaps caps = RendererCaps::FromProto(pb);
  ASSERT_EQ(1, caps.formats.size());
  EXPECT_EQ("audio/mpeg", caps.formats[0].mime_type);
}

TEST(RendererCapsTest, FromProtoReadsFeatures) {
  cpb::remote::RendererCapabilities pb;
  EXPECT_FALSE(RendererCaps::FromProto(pb).relative_urls);

  pb.add_features(cpb::remote::RENDERER_FEATURE_RELATIVE_URLS);
  RendererCaps caps = RendererCaps::FromProto(pb);
  EXPECT_TRUE(caps.relative_urls);
  EXPECT_FALSE(caps.gapless);
  EXPECT_FALSE(caps.http_range);
}

TEST(RendererCapsTest, CodecsMustMatch) {
  RendererCaps caps = Caps({"audio/ogg; codecs=\"vorbis\""});
  EXPECT_TRUE(caps.Accepts("audio/ogg; codecs=vorbis"));
  EXPECT_FALSE(caps.Accepts("audio/ogg; codecs=opus"));
}

TEST(StreamPlannerTest, LocalFileTheRendererPlaysIsDirect) {
  StreamPlan plan =
      Plan(MakeSong(Song::Type_Mpeg, kLocalMp3), Caps({"audio/mpeg"}));
  EXPECT_EQ(StreamPlan::Direct, plan.mode);
  EXPECT_EQ("audio/mpeg", plan.mime_type);
}

TEST(StreamPlannerTest, UnsupportedCodecIsEncodedToThePreferredFormat) {
  StreamPlan plan = Plan(MakeSong(Song::Type_Flac, kLocalFlac),
                         Caps({"audio/mpeg", "audio/ogg; codecs=opus"}));
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
  EXPECT_EQ("audio/ogg; codecs=opus", plan.mime_type);
  EXPECT_TRUE(plan.tail.contains("opusenc bitrate=128000"));
}

TEST(StreamPlannerTest, LosslessIsConvertedWhenAsked) {
  StreamSettings settings;
  settings.transcode_lossless = true;
  StreamPlan plan = Plan(MakeSong(Song::Type_Flac, kLocalFlac),
                         Caps({"audio/flac", "audio/mpeg"}), settings);
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
  EXPECT_EQ("audio/mpeg", plan.mime_type);
}

TEST(StreamPlannerTest, CueTrackIsEncoded) {
  Song song = MakeSong(Song::Type_Mpeg, kLocalMp3);
  song.set_beginning_nanosec(60ll * 1000 * 1000 * 1000);
  StreamPlan plan = Plan(song, Caps({"audio/mpeg"}));
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
  EXPECT_EQ(song.beginning_nanosec(), plan.beginning_nanosec);
}

TEST(StreamPlannerTest, RemoteFileTheRendererPlaysIsRemuxed) {
  StreamPlan plan =
      Plan(MakeSong(Song::Type_Mpeg, kRemoteMp3), Caps({"audio/mpeg"}));
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Passthrough, plan.output);
  EXPECT_EQ("audio/mpeg", plan.mime_type);
  EXPECT_TRUE(plan.decode_caps.startsWith("audio/mpeg"));
  EXPECT_EQ("mpegaudioparse", plan.tail);
}

TEST(StreamPlannerTest, UnknownStreamIsEncoded) {
  StreamPlan plan =
      Plan(MakeSong(Song::Type_Stream, QUrl("http://radio.example/live")),
           Caps({"audio/mpeg"}));
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
}

TEST(StreamPlannerTest, BitrateCapLimitsTheEncoder) {
  RendererCaps caps = Caps({"audio/ogg; codecs=opus"});
  caps.max_bitrate_kbps = 96;
  StreamPlan plan = Plan(MakeSong(Song::Type_OggOpus, kLocalMp3), caps);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
  EXPECT_TRUE(plan.tail.contains("bitrate=96000")) << plan.tail;
}

TEST(StreamPlannerTest, UnlistedSampleRateIsResampled) {
  // Plays FLAC, but not at 96 kHz.
  RendererCaps caps;
  caps.formats << Format("audio/flac", {44100, 48000})
               << Format("audio/mpeg", {44100, 48000}, 2);
  Song song = MakeSong(Song::Type_Flac, kLocalFlac);
  song.set_samplerate(96000);

  StreamPlan plan = Plan(song, caps);
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
  EXPECT_EQ("audio/mpeg", plan.mime_type);
  EXPECT_TRUE(plan.tail.contains("rate=(int){ 44100, 48000 }")) << plan.tail;
  EXPECT_TRUE(plan.tail.contains("channels=(int)[1,2]")) << plan.tail;
}

TEST(StreamPlannerTest, ListedSampleRateIsDirect) {
  RendererCaps caps;
  caps.formats << Format("audio/flac", {44100, 48000});
  StreamPlan plan = Plan(MakeSong(Song::Type_Flac, kLocalFlac), caps);
  EXPECT_EQ(StreamPlan::Direct, plan.mode);
}

TEST(StreamPlannerTest, UnknownSampleRateIsAccepted) {
  RendererCaps caps;
  caps.formats << Format("audio/flac", {48000});
  Song song = MakeSong(Song::Type_Flac, kLocalFlac);
  song.set_samplerate(0);
  EXPECT_EQ(StreamPlan::Direct, Plan(song, caps).mode);
}

TEST(StreamPlannerTest, LimitsAreChosenPerFormat) {
  // Opus is preferred, but it's the MP3 entry's limits that don't apply.
  RendererCaps caps;
  caps.formats << Format("audio/mpeg", {44100}, 1)
               << Format("audio/ogg; codecs=opus", {48000});
  StreamPlan plan = Plan(MakeSong(Song::Type_Flac, kLocalFlac), caps);
  EXPECT_EQ("audio/ogg; codecs=opus", plan.mime_type);
  EXPECT_TRUE(plan.tail.contains("rate=(int){ 48000 }")) << plan.tail;
  EXPECT_FALSE(plan.tail.contains("channels")) << plan.tail;
}

TEST(StreamPlannerTest, ForceEncodeSkipsDirect) {
  StreamSettings settings;
  settings.force_encode = true;
  StreamPlan plan = Plan(MakeSong(Song::Type_Mpeg, kLocalMp3),
                         Caps({"audio/mpeg"}), settings);
  EXPECT_EQ(StreamPlan::Pipeline, plan.mode);
  EXPECT_EQ(StreamPlan::Encode, plan.output);
}

TEST(StreamPlannerTest, NothingWeCanProduceIsUnplayable) {
  StreamPlan plan =
      Plan(MakeSong(Song::Type_Mpeg, kLocalMp3), Caps({"audio/flac"}));
  EXPECT_EQ(StreamPlan::Unplayable, plan.mode);
}

TEST(PipelineResponderTest, DescriptionEndsInAnAppsink) {
  StreamPlan plan =
      Plan(MakeSong(Song::Type_Mpeg, kRemoteMp3), Caps({"audio/mpeg"}));
  const QString description = PipelineResponder::Description(plan);
  EXPECT_TRUE(description.startsWith(
      "uridecodebin name=decode caps=\"audio/mpeg, mpegversion=(int)1\" ! "
      "mpegaudioparse ! appsink name=sink"))
      << description;
}

TEST(ProtocolSnifferTest, RemoteLengthPrefix) {
  EXPECT_EQ(ProtocolSniffer::Remote, ProtocolSniffer::Classify(0x00));
  EXPECT_EQ(ProtocolSniffer::Remote, ProtocolSniffer::Classify(0x08));
}

TEST(ProtocolSnifferTest, HttpMethods) {
  EXPECT_EQ(ProtocolSniffer::Http, ProtocolSniffer::Classify('G'));
  EXPECT_EQ(ProtocolSniffer::Http, ProtocolSniffer::Classify('H'));
  // The h2c preface ("PRI * HTTP/2.0") is left to the HTTP handler.
  EXPECT_EQ(ProtocolSniffer::Http, ProtocolSniffer::Classify('P'));
}

TEST(ProtocolSnifferTest, TlsHandshakeRecord) {
  EXPECT_EQ(ProtocolSniffer::Tls, ProtocolSniffer::Classify(0x16));
}

TEST(ProtocolSnifferTest, EverythingElseIsUnknown) {
  EXPECT_EQ(ProtocolSniffer::Unknown, ProtocolSniffer::Classify(0x09));
  // TLS alerts and application data never start a connection.
  EXPECT_EQ(ProtocolSniffer::Unknown, ProtocolSniffer::Classify(0x15));
  EXPECT_EQ(ProtocolSniffer::Unknown, ProtocolSniffer::Classify(0x17));
  EXPECT_EQ(ProtocolSniffer::Unknown, ProtocolSniffer::Classify('g'));
  EXPECT_EQ(ProtocolSniffer::Unknown, ProtocolSniffer::Classify(0xff));
}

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

TEST(MediaPathTest, ParsesEachKind) {
  MediaPath path;
  ASSERT_TRUE(MediaPath::Parse("/s/abc/3", &path));
  EXPECT_EQ(MediaPath::Kind::Stream, path.kind);
  EXPECT_EQ("abc", QString(path.token));
  EXPECT_EQ(3, path.item_id);

  ASSERT_TRUE(MediaPath::Parse("/a/abc/4", &path));
  EXPECT_EQ(MediaPath::Kind::Cover, path.kind);
  EXPECT_EQ(4, path.item_id);

  ASSERT_TRUE(MediaPath::Parse("/d/abc/5", &path));
  EXPECT_EQ(MediaPath::Kind::Download, path.kind);
  EXPECT_EQ(5, path.item_id);

  ASSERT_TRUE(MediaPath::Parse("/e/abc", &path));
  EXPECT_EQ(MediaPath::Kind::Event, path.kind);
  EXPECT_EQ("abc", QString(path.token));
  EXPECT_EQ(0, path.item_id);
}

TEST(MediaPathTest, RejectsOtherPaths) {
  MediaPath path;
  for (const char* bad :
       {"", "/", "/s", "/s/abc", "/s/abc/x", "/s/abc/3/4", "/s//3", "s/abc/3",
        "/x/abc/3", "/e/abc/3", "/e/", "/index.html"}) {
    EXPECT_FALSE(MediaPath::Parse(bad, &path)) << bad;
  }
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

namespace {

QNetworkAddressEntry Entry(const QString& ip, int prefix_length) {
  QNetworkAddressEntry entry;
  entry.setIp(QHostAddress(ip));
  entry.setPrefixLength(prefix_length);
  return entry;
}

}  // namespace

TEST(StreamItemTableTest, TokensAreRandomHex) {
  const QString token = QString::fromLatin1(StreamItemTable::NewToken());
  EXPECT_EQ(32, token.size());
  EXPECT_EQ(token,
            QString::fromLatin1(QByteArray::fromHex(token.toLatin1()).toHex()));
  EXPECT_NE(token, QString::fromLatin1(StreamItemTable::NewToken()));
}

TEST(StreamItemTest, ContentType) {
  StreamItem item;
  item.plan.mime_type = "audio/ogg; codecs=vorbis";
  EXPECT_EQ("audio/ogg; codecs=vorbis", item.ContentType());
  item.content_type = "application/ogg";
  EXPECT_EQ("application/ogg", item.ContentType());
}

// Fetches |path| from |server|, as a renderer at 127.0.0.1 would.
QByteArray Fetch(MediaHttpServer* server, const QByteArray& method,
                 const QByteArray& path) {
  QTcpServer listener;
  if (!listener.listen(QHostAddress::LocalHost)) return QByteArray();
  QObject::connect(&listener, &QTcpServer::newConnection, [&]() {
    while (listener.hasPendingConnections()) {
      server->HandleConnection(listener.nextPendingConnection());
    }
  });

  QTcpSocket socket;
  QByteArray response;
  QObject::connect(&socket, &QTcpSocket::readyRead,
                   [&]() { response += socket.readAll(); });
  socket.connectToHost(QHostAddress::LocalHost, listener.serverPort());
  if (!QTest::qWaitFor(
          [&]() { return socket.state() == QAbstractSocket::ConnectedState; },
          5000)) {
    return QByteArray();
  }
  socket.write(method + " " + path + " HTTP/1.1\r\nHost: x\r\n\r\n");
  QTest::qWaitFor(
      [&]() { return socket.state() == QAbstractSocket::UnconnectedState; },
      5000);
  return response + socket.readAll();
}

TEST(StreamItemTest, DlnaFeatures) {
  StreamItem item;
  item.plan.mode = StreamPlan::Direct;
  item.plan.mime_type = "audio/mpeg";
  EXPECT_EQ(
      "DLNA.ORG_PN=MP3;DLNA.ORG_OP=01;DLNA.ORG_CI=0;"
      "DLNA.ORG_FLAGS=01700000000000000000000000000000",
      item.DlnaFeatures().toStdString());

  // Made as it's sent: converted, and no seeking.
  item.plan.mode = StreamPlan::Pipeline;
  item.plan.mime_type = "audio/flac";
  EXPECT_EQ(
      "DLNA.ORG_OP=00;DLNA.ORG_CI=1;"
      "DLNA.ORG_FLAGS=01700000000000000000000000000000",
      item.DlnaFeatures().toStdString());
}

TEST(MediaHttpServerTest, DlnaHeaders) {
  StreamItem item;
  item.plan.mode = StreamPlan::Direct;
  item.plan.mime_type = "audio/flac";
  HttpRequest plain;
  ASSERT_TRUE(HttpRequest::Parse("GET /s/t/1 HTTP/1.1\r\nHost: x", &plain));
  EXPECT_TRUE(MediaHttpServer::DlnaHeaders(item, plain).isEmpty());

  // Asked for, as Rygel does.
  HttpRequest asking;
  ASSERT_TRUE(HttpRequest::Parse(
      "HEAD /s/t/1 HTTP/1.1\r\nHost: x\r\ngetContentFeatures.dlna.org: 1",
      &asking));
  EXPECT_EQ(
      "contentFeatures.dlna.org: DLNA.ORG_OP=01;DLNA.ORG_CI=0;"
      "DLNA.ORG_FLAGS=01700000000000000000000000000000\r\n",
      MediaHttpServer::DlnaHeaders(item, asking).toStdString());
  HttpRequest mode;
  ASSERT_TRUE(HttpRequest::Parse(
      "GET /s/t/1 HTTP/1.1\r\ntransferMode.dlna.org: Background", &mode));
  EXPECT_EQ("transferMode.dlna.org: Background\r\n",
            MediaHttpServer::DlnaHeaders(item, mode).toStdString());
  // Not one audio can be.
  ASSERT_TRUE(HttpRequest::Parse(
      "GET /s/t/1 HTTP/1.1\r\ntransferMode.dlna.org: Interactive", &mode));
  EXPECT_TRUE(MediaHttpServer::DlnaHeaders(item, mode).isEmpty());

  // Always, for a DLNA renderer's.
  item.dlna = true;
  const QByteArray headers = MediaHttpServer::DlnaHeaders(item, plain);
  EXPECT_TRUE(headers.contains("contentFeatures.dlna.org: DLNA.ORG_OP=01"));
  EXPECT_TRUE(headers.contains("transferMode.dlna.org: Streaming\r\n"));
}

TEST(MediaHttpServerTest, ServesDlnaHeaders) {
  QTemporaryDir dir;
  const QString path = dir.filePath("song.flac");
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(QByteArray(1000, 'x'));
  file.close();

  auto items = std::make_shared<StreamItemTable>();
  MediaHttpServer server(items);
  StreamItem item;
  item.id = 1;
  item.req = MediaPlaybackRequest(QUrl::fromLocalFile(path));
  item.plan.mode = StreamPlan::Direct;
  item.plan.mime_type = "audio/flac";
  item.dlna = true;
  items->Set("token", QHostAddress::LocalHost, {item});

  const QByteArray head = Fetch(&server, "HEAD", "/s/token/1");
  EXPECT_TRUE(head.startsWith("HTTP/1.1 200 OK\r\n")) << head.data();
  EXPECT_TRUE(head.contains("Content-Length: 1000\r\n"));
  EXPECT_TRUE(head.contains("contentFeatures.dlna.org: DLNA.ORG_OP=01;"));
  EXPECT_TRUE(head.contains("transferMode.dlna.org: Streaming\r\n"));
}

TEST(MediaHttpServerTest, ServesCovers) {
  auto items = std::make_shared<StreamItemTable>();
  MediaHttpServer server(items);
  StreamItem with_cover;
  with_cover.id = 1;
  with_cover.cover = QByteArray("\xff\xd8 a cover", 10);
  StreamItem without_cover;
  without_cover.id = 2;
  items->Set("token", QHostAddress::LocalHost, {with_cover, without_cover});

  const QByteArray cover = Fetch(&server, "GET", "/a/token/1");
  EXPECT_TRUE(cover.startsWith("HTTP/1.1 200 OK\r\n")) << cover.data();
  EXPECT_TRUE(cover.contains("Content-Type: image/jpeg\r\n"));
  EXPECT_TRUE(cover.contains("Content-Length: 10\r\n"));
  EXPECT_TRUE(cover.endsWith(with_cover.cover));

  const QByteArray head = Fetch(&server, "HEAD", "/a/token/1");
  EXPECT_TRUE(head.startsWith("HTTP/1.1 200 OK\r\n"));
  EXPECT_TRUE(head.endsWith("\r\n\r\n"));

  EXPECT_TRUE(Fetch(&server, "GET", "/a/token/2").startsWith("HTTP/1.1 404"));
  EXPECT_TRUE(Fetch(&server, "GET", "/a/other/1").startsWith("HTTP/1.1 404"));
  EXPECT_TRUE(Fetch(&server, "GET", "/b/token/1").startsWith("HTTP/1.1 404"));

  // Not only for the renderer it's for, as its media is: apps that control
  // the renderer show the cover too.
  StreamItem media = with_cover;
  media.plan.mode = StreamPlan::Direct;
  items->Set("token", QHostAddress("10.0.0.9"), {media});
  EXPECT_TRUE(Fetch(&server, "GET", "/a/token/1").startsWith("HTTP/1.1 200"));
  EXPECT_TRUE(Fetch(&server, "GET", "/s/token/1").startsWith("HTTP/1.1 403"));
}

TEST(RendererRegistryTest, MediaComesFromTheDevicesNetwork) {
  const QList<QNetworkAddressEntry> interfaces = {
      Entry("127.0.0.1", 8), Entry("100.65.55.75", 32),
      Entry("192.168.86.178", 24), Entry("fd22::1", 64)};

  EXPECT_EQ(QHostAddress("192.168.86.178"),
            RendererRegistry::LocalAddressFor(QHostAddress("192.168.86.162"),
                                              {}, interfaces));
  // As a dual-stack socket reports it.
  EXPECT_EQ(QHostAddress("192.168.86.178"),
            RendererRegistry::LocalAddressFor(
                QHostAddress("::ffff:192.168.86.162"), {}, interfaces));
  EXPECT_EQ(QHostAddress("fd22::1"),
            RendererRegistry::LocalAddressFor(QHostAddress("fd22::5"), {},
                                              interfaces));
  // Not on any of our networks.
  EXPECT_TRUE(RendererRegistry::LocalAddressFor(QHostAddress("10.1.2.3"), {},
                                                interfaces)
                  .isNull());
}

TEST(RendererRegistryTest, MediaOnlyComesFromAddressesTheRemoteListensOn) {
  const QList<QNetworkAddressEntry> interfaces = {Entry("192.168.86.178", 24),
                                                  Entry("192.168.86.179", 24)};

  EXPECT_EQ(QHostAddress("192.168.86.179"),
            RendererRegistry::LocalAddressFor(
                QHostAddress("192.168.86.162"),
                {QHostAddress("127.0.0.1"), QHostAddress("192.168.86.179")},
                interfaces));
  // The remote only listens on loopback.
  EXPECT_TRUE(RendererRegistry::LocalAddressFor(QHostAddress("192.168.86.162"),
                                                {QHostAddress("127.0.0.1")},
                                                interfaces)
                  .isNull());
}

TEST(RendererRegistryTest, DevicesReachTheRemoteOnlyAsItsSettingsAllow) {
  typedef RendererRegistry::Reach Reach;
  const QList<QNetworkAddressEntry> interfaces = {Entry("192.168.86.178", 24),
                                                  Entry("100.65.55.75", 10),
                                                  Entry("203.0.113.5", 24)};
  const QHostAddress speaker("192.168.86.162");

  RendererRegistry::Serving serving;
  EXPECT_EQ(Reach::RemoteOff,
            RendererRegistry::ReachFor(speaker, serving, interfaces));

  // On, but nothing could be bound, such as when the port's taken.
  serving.enabled = true;
  EXPECT_EQ(Reach::NotListening,
            RendererRegistry::ReachFor(speaker, serving, interfaces));

  serving.port = 5500;
  QHostAddress local;
  EXPECT_EQ(Reach::Reachable,
            RendererRegistry::ReachFor(speaker, serving, interfaces, &local));
  EXPECT_EQ(QHostAddress("192.168.86.178"), local);

  // Only listening on the Tailscale address.
  serving.addresses = {QHostAddress("100.65.55.75")};
  EXPECT_EQ(Reach::NotOnNetwork,
            RendererRegistry::ReachFor(speaker, serving, interfaces));
  // Which makes the rest of Tailscale local.
  EXPECT_EQ(Reach::Reachable,
            RendererRegistry::ReachFor(QHostAddress("100.100.1.2"), serving,
                                       interfaces));

  // A device on a network with public addresses.
  serving.addresses.clear();
  const QHostAddress public_speaker("203.0.113.9");
  EXPECT_EQ(Reach::NotLocal,
            RendererRegistry::ReachFor(public_speaker, serving, interfaces));
  serving.only_local = false;
  EXPECT_EQ(Reach::Reachable,
            RendererRegistry::ReachFor(public_speaker, serving, interfaces));
}
