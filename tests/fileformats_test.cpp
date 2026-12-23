/* This file is part of Clementine.
   Copyright 2010, David Sansome <me@davidsansome.com>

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

// Reads the tags of a short file in each format Clementine plays, with real
// tag reader workers.

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include "core/song.h"
#include "core/tagreaderclient.h"
#include "gtest/gtest.h"
#include "tagreader_env.h"
#include "test_utils.h"

namespace {

::testing::Environment* const kTagReader =
    ::testing::AddGlobalTestEnvironment(new TagReaderEnvironment);

// A size as an ID3v2.4 tag has it, 7 bits to a byte.
QByteArray SyncSafe(int size) {
  const char bytes[] = {char((size >> 21) & 0x7f), char((size >> 14) & 0x7f),
                        char((size >> 7) & 0x7f), char(size & 0x7f)};
  return QByteArray(bytes, 4);
}

class FileformatsTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() {
    format_ = GetParam();
    resource_filename_ = ":/testdata/beep." + format_;
  }

  QString format_;
  QString resource_filename_;
};

TEST_P(FileformatsTest, Exists) {
  EXPECT_TRUE(QFile::exists(resource_filename_));
}

TEST_P(FileformatsTest, LoadsTags) {
  // With the format's extension, which the tag reader goes by.
  TemporaryResource temp(resource_filename_);

  Song song;
  TagReaderClient::Instance()->ReadFileBlocking(temp.fileName(), &song);
  ASSERT_TRUE(song.is_valid());

  // WAV files have no tags.
  if (format_ != "wav") {
    EXPECT_EQ("Beep " + format_, song.title());
  }
}

// An ID3v2.4 frame with a cover, `width` pixels wide.
QByteArray CoverFrame(int width, bool encrypted) {
  QByteArray png;
  QBuffer buffer(&png);
  buffer.open(QIODevice::WriteOnly);
  QImage image(width, 1, QImage::Format_RGB32);
  image.fill(Qt::red);
  image.save(&buffer, "PNG");

  // The encoding, MIME type, picture type and description, then the picture.
  const QByteArray body = QByteArray("\0image/png\0\3\0", 13) + png;
  const char flags[] = {0, encrypted ? char(4) : char(0)};
  return "APIC" + SyncSafe(body.size()) + QByteArray(flags, 2) + body;
}

QImage CoverOfMp3With(const QByteArray& frames) {
  QTemporaryDir dir;
  const QString filename = dir.filePath("cover.mp3");
  QFile mp3(":/testdata/beep.mp3");
  QFile file(filename);
  if (!mp3.open(QIODevice::ReadOnly) || !file.open(QIODevice::WriteOnly)) {
    return QImage();
  }
  // Its own tag goes after this one, where it's ignored.
  file.write(QByteArray("ID3\4\0\0", 6) + SyncSafe(frames.size()) + frames +
             mp3.readAll());
  file.close();
  return TagReaderClient::Instance()->LoadEmbeddedArtBlocking(filename);
}

TEST(EmbeddedArtTest, LoadsAnMp3sCover) {
  EXPECT_EQ(3, CoverOfMp3With(CoverFrame(3, false)).width());
}

// TagLib doesn't make a picture of an encrypted cover's frame, and treating it
// as one read outside its memory.
TEST(EmbeddedArtTest, SkipsAnEncryptedCover) {
  EXPECT_TRUE(CoverOfMp3With(CoverFrame(3, true)).isNull());
  EXPECT_EQ(5,
            CoverOfMp3With(CoverFrame(3, true) + CoverFrame(5, false)).width());
}

INSTANTIATE_TEST_CASE_P(Formats, FileformatsTest,
                        ::testing::Values("flac", "mp3", "ogg", "spx", "wav",
                                          "wma", "m4a"));

}  // namespace
