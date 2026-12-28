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

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <QRect>
#include <algorithm>
#include <cmath>

const int SingAlongPainter::kScrollMsec = 450;
const int SingAlongPainter::kBreakMsec = 5000;

namespace {

// The design was laid out at this height; everything scales with it.
const double kDesignHeight = 900.0;
// The space each line takes.
const double kRowHeight = 92.0;
const double kCurrentPixelSize = 64.0;
const double kOtherPixelSize = 40.0;
// The last line has no next line to end at.
const int kLastLineMsec = 5000;
// A line is sung over this much of the time until the next one, so the fill
// finishes before the line moves away.
const double kSungPart = 0.9;

// Clementine's colours, dark theme.
const QColor kBackground(0x1b, 0x11, 0x0d);
const QColor kText(0xf3, 0xde, 0xd7);
const QColor kSung(0xe4, 0x6f, 0x3b);
const QColor kArtist(0xff, 0xb5, 0x98);
const QColor kTrack(0x3f, 0x32, 0x2d);
const QColor kUnlitDot(0x57, 0x42, 0x3a);

// The lines around the current one, by how far away they are.
QColor ColourAt(int distance) {
  switch (distance) {
    case 0:
      return kText;
    case 1:
      return QColor(0xde, 0xc0, 0xb6);
    case 2:
      return QColor(0xc4, 0xaa, 0xa0);
    default:
      return QColor(0xa5, 0x8b, 0x81);
  }
}

double Clamp01(double value) { return std::min(1.0, std::max(0.0, value)); }

}  // namespace

SingAlongPainter::SingAlongPainter(const QList<qint64>& times,
                                   const QStringList& lines)
    : times_(times), lines_(lines), length_msec_(0) {
  // Each line needs a time.
  while (lines_.size() > times_.size()) lines_.removeLast();
  while (times_.size() > lines_.size()) times_.removeLast();
}

void SingAlongPainter::SetSong(const QString& title, const QString& artist,
                               qint64 length_msec) {
  title_ = title;
  artist_ = artist;
  length_msec_ = length_msec;
}

qint64 SingAlongPainter::EndOf(int line) const {
  if (line + 1 < times_.size()) return times_[line + 1];
  if (length_msec_ > times_[line]) return length_msec_;
  return times_[line] + kLastLineMsec;
}

SingAlongPainter::State SingAlongPainter::StateAt(qint64 msec) const {
  State state;
  if (times_.isEmpty()) return state;

  // The last line that's started.
  state.current = int(std::upper_bound(times_.begin(), times_.end(), msec) -
                      times_.begin()) -
                  1;

  if (state.current < 0) {
    // Before the first line: a long intro counts down like a break.
    state.in_break = times_[0] >= kBreakMsec;
    state.sung = times_[0] > 0 ? Clamp01(double(msec) / times_[0]) : 0;
    return state;
  }

  const qint64 start = times_[state.current];
  const qint64 length = EndOf(state.current) - start;
  const bool gap = lines_[state.current].isEmpty();
  state.in_break = gap && length >= kBreakMsec;
  state.sung =
      length > 0 ? Clamp01((msec - start) / (length * (gap ? 1.0 : kSungPart)))
                 : 1;

  // Ease out of the move from the previous line.
  const double t = Clamp01(double(msec - start) / kScrollMsec);
  state.scroll = state.current - 1 + (1 - std::pow(1 - t, 3));
  return state;
}

void SingAlongPainter::Paint(QPainter* painter, const QRect& rect,
                             qint64 msec) const {
  const double scale = rect.height() / kDesignHeight;
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing);
  painter->setRenderHint(QPainter::TextAntialiasing);
  painter->fillRect(rect, kBackground);

  // The song, at the top left.
  QFont font = QGuiApplication::font();
  const double margin = 48 * scale;
  font.setPixelSize(std::max(1, int(18 * scale)));
  font.setWeight(QFont::Medium);
  painter->setFont(font);
  painter->setPen(kText);
  const QFontMetricsF title_metrics(font);
  QPointF point(rect.left() + margin,
                rect.top() + 40 * scale + title_metrics.ascent());
  painter->drawText(point, title_);
  font.setPixelSize(std::max(1, int(14 * scale)));
  font.setWeight(QFont::Normal);
  painter->setFont(font);
  painter->setPen(kArtist);
  point.ry() += 24 * scale;
  painter->drawText(point, artist_);

  PaintLines(painter, rect, StateAt(msec));

  // How far through the song, along the bottom.
  if (length_msec_ > 0) {
    const double height = std::max(1.0, 4 * scale);
    const QRectF track(rect.left(), rect.bottom() + 1 - height, rect.width(),
                       height);
    painter->fillRect(track, kTrack);
    QRectF done = track;
    done.setWidth(track.width() * Clamp01(double(msec) / length_msec_));
    painter->fillRect(done, kSung);
  }
  painter->restore();
}

void SingAlongPainter::PaintLines(QPainter* painter, const QRect& rect,
                                  const State& state) const {
  const double scale = rect.height() / kDesignHeight;
  const double row = kRowHeight * scale;
  // The current line sits a little above the middle, leaving room for the
  // lines coming up.
  const double centre = rect.top() + rect.height() * 0.42;
  const double max_width = rect.width() - 160 * scale;

  if (state.current < 0 && state.in_break) {
    // The dots take the place of the first line until it starts.
    PaintDots(painter, rect, centre, scale, state.sung);
  }

  for (int i = 0; i < lines_.size(); ++i) {
    const double offset = i - state.scroll;
    if (offset < -1.5 || offset > 3.5) continue;
    const double y = centre + offset * row;
    const int distance = state.current < 0 ? i + 1 : i - state.current;
    const bool current = distance == 0;

    if (lines_[i].isEmpty()) {
      if (current && state.in_break) {
        PaintDots(painter, rect, y, scale, state.sung);
      }
      continue;
    }

    // Grow towards the middle.
    const double nearness = Clamp01(1 - std::abs(offset));
    double pixel_size =
        (kOtherPixelSize + (kCurrentPixelSize - kOtherPixelSize) * nearness) *
        scale;
    QFont font = QGuiApplication::font();
    font.setWeight(QFont::Bold);
    font.setPixelSize(std::max(1, int(pixel_size)));
    double width = QFontMetricsF(font).horizontalAdvance(lines_[i]);
    if (width > max_width) {
      // Too long: smaller, to fit on one line.
      pixel_size *= max_width / width;
      font.setPixelSize(std::max(1, int(pixel_size)));
      width = QFontMetricsF(font).horizontalAdvance(lines_[i]);
    }
    const QFontMetricsF metrics(font);
    painter->setFont(font);
    const QPointF origin(rect.left() + (rect.width() - width) / 2,
                         y + (metrics.ascent() - metrics.descent()) / 2);

    painter->setPen(ColourAt(std::abs(distance)));
    painter->drawText(origin, lines_[i]);

    if (current && state.sung > 0) {
      // The sung part again, in colour.
      painter->save();
      painter->setClipRect(
          QRectF(origin.x(), y - row / 2, width * state.sung, row));
      painter->setPen(kSung);
      painter->drawText(origin, lines_[i]);
      painter->restore();
    }
  }
}

void SingAlongPainter::PaintDots(QPainter* painter, const QRect& rect, double y,
                                 double scale, double lit) const {
  const double radius = 13 * scale;
  const double spacing = 54 * scale;
  const double middle = rect.left() + rect.width() / 2.0;
  painter->setPen(Qt::NoPen);
  for (int i = 0; i < 3; ++i) {
    painter->setBrush(lit >= i / 3.0 ? kSung : kUnlitDot);
    painter->drawEllipse(QPointF(middle + (i - 1) * spacing, y), radius,
                         radius);
  }
}
