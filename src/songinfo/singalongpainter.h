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

#ifndef SONGINFO_SINGALONGPAINTER_H_
#define SONGINFO_SINGALONGPAINTER_H_

#include <QList>
#include <QString>
#include <QStringList>

class QPainter;
class QRect;

// Draws timed lyrics to sing along to: the line being sung large in the
// middle, filling with colour from left to right as it's sung, the lines
// around it smaller and dimmer, and dots that light up through a long
// instrumental break. The picture depends only on where the song is, so the
// same frames can go to the screen or to a video.
class SingAlongPainter {
 public:
  // Where the song is, in terms of its lines.
  struct State {
    // The line being sung, or -1 before the first.
    int current = -1;
    // How much of it has been sung, from 0 to 1. In a break, how much of the
    // break has gone.
    double sung = 0;
    // The line in the middle of the picture. It moves smoothly to a new
    // line just after the line starts.
    double scroll = -1;
    // Whether the current line is a break long enough to show dots for.
    bool in_break = false;
  };

  // How long the picture takes to move to a new line.
  static const int kScrollMsec;
  // Gaps at least this long get dots.
  static const int kBreakMsec;

  // times and lines are as SyncedLyricsView has them: one time for each
  // line, in order, with an empty line for a gap.
  SingAlongPainter(const QList<qint64>& times, const QStringList& lines);

  void SetSong(const QString& title, const QString& artist, qint64 length_msec);

  State StateAt(qint64 msec) const;

  // Fills rect. Sizes are relative to its height, so any size works.
  void Paint(QPainter* painter, const QRect& rect, qint64 msec) const;

 private:
  // When the line after this one starts.
  qint64 EndOf(int line) const;
  void PaintLines(QPainter* painter, const QRect& rect,
                  const State& state) const;
  void PaintDots(QPainter* painter, const QRect& rect, double y, double scale,
                 double lit) const;

  QList<qint64> times_;
  QStringList lines_;
  QString title_;
  QString artist_;
  qint64 length_msec_;
};

#endif  // SONGINFO_SINGALONGPAINTER_H_
