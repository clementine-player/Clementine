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

}  // namespace
