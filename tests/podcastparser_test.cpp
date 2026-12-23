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

#include "internet/podcasts/podcastparser.h"

#include <QBuffer>
#include <QUrl>
#include <QVariant>

#include "gtest/gtest.h"
#include "internet/podcasts/opmlcontainer.h"
#include "test_utils.h"

namespace {

// Parses an OPML file with a feed inside `depth` containers, beside another at
// the top.
OpmlContainer ParseNested(int depth) {
  QByteArray opml =
      "<opml><body><outline type='rss' text='top' xmlUrl='http://a.example'/>";
  for (int i = 0; i < depth; ++i) opml += "<outline text='folder'>";
  opml += "<outline type='rss' text='deep' xmlUrl='http://b.example'/>";
  for (int i = 0; i < depth; ++i) opml += "</outline>";
  opml +=
      "<outline type='rss' text='last' xmlUrl='http://c.example'/>"
      "</body></opml>";

  QBuffer buffer(&opml);
  buffer.open(QIODevice::ReadOnly);
  return PodcastParser().Load(&buffer, QUrl()).value<OpmlContainer>();
}

// The number of containers inside each other.
int Depth(const OpmlContainer& container) {
  int depth = 0;
  for (const OpmlContainer* c = &container; !c->containers.isEmpty();
       c = &c->containers[0]) {
    ++depth;
  }
  return depth;
}

TEST(PodcastParserTest, KeepsNestedOutlines) {
  const OpmlContainer opml = ParseNested(3);
  ASSERT_EQ(3, Depth(opml));
  const OpmlContainer& deepest = opml.containers[0].containers[0].containers[0];
  ASSERT_EQ(1, deepest.feeds.count());
  EXPECT_EQ("deep", deepest.feeds[0].title());
}

// Each container is parsed inside the last, which overflowed the stack.
TEST(PodcastParserTest, LeavesOutOutlinesNestedTooDeep) {
  const OpmlContainer opml = ParseNested(100000);
  EXPECT_EQ(PodcastParser::kMaxOutlineDepth, Depth(opml));
  // What follows them is still read.
  ASSERT_EQ(2, opml.feeds.count());
  EXPECT_EQ("last", opml.feeds[1].title());
}

// A feed comes from the web, and mustn't name files on this computer.
TEST(PodcastParserTest, OnlyTakesEpisodesAndImagesFromTheWeb) {
  const auto episode = [](const QByteArray& url) {
    return "<item><title>" + url +
           "</title><enclosure type='audio/mpeg' url='" + url + "'/></item>";
  };
  const auto parse = [&episode](const QByteArray& image) {
    QByteArray rss = "<rss><channel><title>Feed</title><image><url>" + image +
                     "</url></image>" + episode("file:///home/me/song.mp3") +
                     episode("//server/share/song.mp3") +
                     episode("https://a.example/song.mp3") + "</channel></rss>";
    QBuffer buffer(&rss);
    buffer.open(QIODevice::ReadOnly);
    return PodcastParser()
        .Load(&buffer, QUrl("https://a.example/feed"))
        .value<Podcast>();
  };

  const Podcast podcast = parse("https://a.example/a.png");
  ASSERT_EQ(1, podcast.episodes().count());
  EXPECT_EQ(QUrl("https://a.example/song.mp3"), podcast.episodes()[0].url());
  EXPECT_EQ(QUrl("https://a.example/a.png"), podcast.ImageUrlLarge());
  EXPECT_TRUE(parse("//server/share/a.png").ImageUrlLarge().isEmpty());
}

TEST(PodcastParserTest, OnlyTakesFeedsFromTheWeb) {
  QByteArray opml =
      "<opml><body><outline type='rss' text='a' xmlUrl='file:///a.xml'/>"
      "<outline type='rss' text='b' xmlUrl='feed://b.example/feed' "
      "imageHref='//server/share/b.png'/></body></opml>";
  QBuffer buffer(&opml);
  buffer.open(QIODevice::ReadOnly);
  const OpmlContainer container =
      PodcastParser().Load(&buffer, QUrl()).value<OpmlContainer>();
  ASSERT_EQ(1, container.feeds.count());
  EXPECT_EQ(QUrl("http://b.example/feed"), container.feeds[0].url());
  EXPECT_TRUE(container.feeds[0].ImageUrlLarge().isEmpty());
}

// One saved before feeds were checked.
TEST(PodcastParserTest, AnEpisodeThatIsntOnTheWebCantBePlayed) {
  PodcastEpisode episode;
  episode.set_url(QUrl("file:///home/me/song.mp3"));
  EXPECT_TRUE(episode.ToSong(Podcast()).url().isEmpty());
  Podcast podcast;
  podcast.set_image_url_large(QUrl("file:///home/me/a.png"));
  EXPECT_EQ("", episode.ToSong(podcast).art_automatic());
  episode.set_url(QUrl("http://a.example/song.mp3"));
  EXPECT_EQ(episode.url(), episode.ToSong(Podcast()).url());
}

}  // namespace
