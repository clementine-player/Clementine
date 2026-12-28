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

#include "songinfo/singalongpainter.h"

#include <gtest/gtest.h>

#include <QImage>
#include <QPainter>

#include "test_utils.h"

namespace {

// An intro long enough for dots, two lines, a long break, and a last line.
const QList<qint64> kTimes = {6000, 9000, 12000, 20000};
const QStringList kLines = {"First line", "Second line", "", "Last line"};

TEST(SingAlongPainterTest, BeforeTheFirstLine) {
  SingAlongPainter painter(kTimes, kLines);
  SingAlongPainter::State state = painter.StateAt(3000);
  EXPECT_EQ(-1, state.current);
  EXPECT_TRUE(state.in_break);
  EXPECT_DOUBLE_EQ(0.5, state.sung);
  EXPECT_DOUBLE_EQ(-1, state.scroll);
}

TEST(SingAlongPainterTest, ShortIntroHasNoDots) {
  SingAlongPainter painter({1000, 2000}, {"One", "Two"});
  EXPECT_FALSE(painter.StateAt(500).in_break);
}

TEST(SingAlongPainterTest, FillsAcrossTheLine) {
  SingAlongPainter painter(kTimes, kLines);
  // Sung over 90% of the three seconds to the next line.
  SingAlongPainter::State state = painter.StateAt(6000 + 1350);
  EXPECT_EQ(0, state.current);
  EXPECT_FALSE(state.in_break);
  EXPECT_DOUBLE_EQ(0.5, state.sung);
  EXPECT_DOUBLE_EQ(1, painter.StateAt(8900).sung);
}

TEST(SingAlongPainterTest, ScrollsToANewLine) {
  SingAlongPainter painter(kTimes, kLines);
  // Just as the second line starts, the first is still in the middle.
  EXPECT_DOUBLE_EQ(0, painter.StateAt(9000).scroll);
  // Then it eases over.
  const double halfway =
      painter.StateAt(9000 + SingAlongPainter::kScrollMsec / 2).scroll;
  EXPECT_GT(halfway, 0.5);
  EXPECT_LT(halfway, 1);
  EXPECT_DOUBLE_EQ(
      1, painter.StateAt(9000 + SingAlongPainter::kScrollMsec).scroll);
}

TEST(SingAlongPainterTest, LongGapIsABreak) {
  SingAlongPainter painter(kTimes, kLines);
  SingAlongPainter::State state = painter.StateAt(16000);
  EXPECT_EQ(2, state.current);
  EXPECT_TRUE(state.in_break);
  EXPECT_DOUBLE_EQ(0.5, state.sung);
}

TEST(SingAlongPainterTest, ShortGapIsNotABreak) {
  SingAlongPainter painter({1000, 2000, 3000}, {"One", "", "Two"});
  EXPECT_FALSE(painter.StateAt(2500).in_break);
}

TEST(SingAlongPainterTest, LastLineEndsWithTheSong) {
  SingAlongPainter painter(kTimes, kLines);
  painter.SetSong("Title", "Artist", 30000);
  EXPECT_DOUBLE_EQ(0.5, painter.StateAt(20000 + 4500).sung);
}

TEST(SingAlongPainterTest, NoLines) {
  SingAlongPainter painter({}, {});
  SingAlongPainter::State state = painter.StateAt(1000);
  EXPECT_EQ(-1, state.current);
  EXPECT_FALSE(state.in_break);
}

TEST(SingAlongPainterTest, PaintsTheSungPartInColour) {
  SingAlongPainter painter({0, 100000}, {"WWWWWWWWWWWWWWWW", "Next"});
  painter.SetSong("Title", "Artist", 200000);
  QImage image(1600, 900, QImage::Format_RGB32);
  {
    QPainter p(&image);
    // Halfway through the line.
    painter.Paint(&p, image.rect(), 45000);
  }
  // The current line is centred at 42% of the height. Its left half is sung:
  // look for the fill's orange there and not in the right half.
  const int y = 900 * 42 / 100;
  auto has_orange = [&image, y](int from, int to) {
    for (int x = from; x < to; ++x) {
      for (int dy = -20; dy <= 20; ++dy) {
        const QColor c = image.pixelColor(x, y + dy);
        if (c.red() > 200 && c.green() < 140 && c.blue() < 100) return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(has_orange(500, 780));
  EXPECT_FALSE(has_orange(820, 1100));
}

}  // namespace
