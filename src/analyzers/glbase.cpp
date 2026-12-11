/* This file is part of Clementine.
   Copyright 2026, Jonathan Dilks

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

#include "glbase.h"

GLBase::GLBase(QWidget* parent, int max_width)
    : Analyzer::Base(parent, 7), max_width_(max_width) {
  clock_.start();
}

double GLBase::tick() { return clock_.restart() / 1000.0; }

void GLBase::analyze(QPainter& p, const Analyzer::Scope& s, bool new_frame) {
  QSize px = (QSizeF(size()) * devicePixelRatioF()).toSize();
  if (px.width() > max_width_)
    px = QSize(max_width_, qMax(1, px.height() * max_width_ / px.width()));
  if (px.isEmpty()) return;
  if (canvas_.size() != px) {
    canvas_.resize(px);
    resized(px);
  }
  if (new_frame) {
    canvas_.begin();
    frame(s);
    canvas_.end();
  }
  p.setRenderHint(QPainter::SmoothPixmapTransform, true);
  p.setCompositionMode(QPainter::CompositionMode_Source);
  p.drawImage(rect(), canvas_.image());
}
