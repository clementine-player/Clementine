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

#ifndef ANALYZERS_GLBASE_H_
#define ANALYZERS_GLBASE_H_

#include <QElapsedTimer>

#include "analyzerbase.h"
#include "glport.h"

// Base for the Amarok 1.4 OpenGL analyzers as Clementine analyzers: each
// new frame is drawn into a canvas (capped at max_width device pixels; the
// soft ones need no more), which is then scaled into the widget.
class GLBase : public Analyzer::Base {
  Q_OBJECT

 protected:
  GLBase(QWidget* parent, int max_width);

  // The canvas was (re)sized, in pixels: the old resizeGL().
  virtual void resized(const QSize& px) = 0;
  // Draw one new frame on the canvas (already begun).
  virtual void frame(const Analyzer::Scope& s) = 0;

  void analyze(QPainter& p, const Analyzer::Scope& s, bool new_frame) final;
  // Seconds since the last call (the originals used gettimeofday()).
  double tick();

  GlPort::Canvas canvas_;

 private:
  int max_width_;
  QElapsedTimer clock_;
};

#endif  // ANALYZERS_GLBASE_H_
