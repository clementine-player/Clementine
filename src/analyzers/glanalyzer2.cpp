/* This file is part of Clementine.
   Copyright 2004, Enrico Ros <eros.kde@email.it>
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

/* Original Author:  Enrico Ros  <eros.kde@email.it>  2004
 * Ported from Amarok 1.4.10's src/analyzers/glanalyzer2.cpp (OpenGL) to
 * QPainter.
 */

// Its motion runs on elapsed time, so it is the same at any framerate.
#include "glanalyzer2.h"

#include <QTransform>
#include <algorithm>

using GlPort::Blend;
using GlPort::Rgba;

const char* GLAnalyzer2::kName =
    QT_TRANSLATE_NOOP("AnalyzerContainer", "Swirls (Amarok)");

// The swirl textures are 4x upscales (Remacri ESRGAN) of the 128 px originals;
// a 960 px canvas shows their detail without costing much.
GLAnalyzer2::GLAnalyzer2(QWidget* parent) : GLBase(parent, 960) {
  const QImage dot = GlPort::texture("dot");
  w1_ = GlPort::texture("wirl1");
  w2_ = GlPort::texture("wirl2");
  green_ = GlPort::tinted(dot, {0.0f, 1.0f, 0.0f, 1.0f});
  red_ = GlPort::tinted(dot, {1.0f, 0.0f, 0.0f, 1.0f});
  blue_ = GlPort::tinted(dot, {0.0f, 0.4f, 1.0f, 1.0f});
  pause_ = GlPort::tinted(dot, {0.0f, 0.4f, 0.8f, 1.0f});
}

void GLAnalyzer2::resized(const QSize& px) {
  canvas_.projection.setToIdentity();
  canvas_.projection.ortho(-10.0f, 10.0f, -10.0f, 10.0f, -5.0f, 5.0f);
  // Get the aspect ratio of the screen to draw 'circular' particles.
  const float ratio = float(px.width()) / float(px.height()), eqPixH = 60,
              eqPixW = 80;
  if (ratio >= (4.0 / 3.0)) {
    unitX = 10.0 / (eqPixH * ratio);
    unitY = 10.0 / eqPixH;
  } else {
    unitX = 10.0 / eqPixW;
    unitY = 10.0 / (eqPixW / ratio);
  }
  tick();
}

void GLAnalyzer2::demo(QPainter& p) {
  analyze(p, Analyzer::Scope(), new_frame_);
}

void GLAnalyzer2::frame(const Analyzer::Scope& s) {
  // --- analyze() ---
  const bool haveNoData = s.empty();
  // if we're going into pause mode, clear timers.
  if (!show.paused && haveNoData) show.pauseTimer = 0.0;
  if (!(show.paused = haveNoData)) {
    const int bands = s.size();
    float currentEnergy = 0, currentMeanBand = 0;
    for (int i = 0; i < bands; i++) {
      currentEnergy += s[i];
      currentMeanBand += float(i) * s[i];
    }
    frame_.silence = currentEnergy < 0.001;
    if (!frame_.silence) {
      frame_.meanBand = 100.0 * currentMeanBand / (currentEnergy * bands);
      currentEnergy = 100.0 * currentEnergy / float(bands);
      frame_.dEnergy = currentEnergy - frame_.energy;
      frame_.energy = currentEnergy;
    } else {
      frame_.energy = 0.0;
    }
  }

  // --- paintGL() ---
  show.dT = tick();
  canvas_.clear();
  canvas_.modelview.setToIdentity();

  float alphaN = show.paused ? 0.2 : (frame_.energy / 10.0),
        alphaP = show.paused ? 1.0 : (1 - frame_.energy / 20.0);
  alphaN = std::min(alphaN, 1.0f);
  alphaP = std::max(alphaP, 0.1f);
  drawSwirl(w2_, show.rotDegrees, 0.707 * alphaP, 1.0);
  drawSwirl(w1_, -show.rotDegrees * 2, 0.707, alphaN);

  // Here begins the real draw loop; some updates to the show.
  show.rotDegrees += 40.0 * show.dT;
  frame_.rotDegrees += 80.0 * show.dT;

  // handle the 'pause' status
  if (show.paused) {
    if (show.pauseTimer > 0.5) {
      if (show.pauseTimer > 0.6) show.pauseTimer -= 0.6;
      drawFullDot(pause_);
      drawFullDot(pause_);
    }
    show.pauseTimer += show.dT;
    return;
  }

  drawDot(0, 0, std::max(10.0, (10.0 * frame_.energy)), green_);
  drawDot(6, 0, std::max(10.0, (5.0 * frame_.energy)), red_);
  drawDot(-6, 0, std::max(10.0, (5.0 * frame_.energy)), blue_);
}

// A swirl texture over the whole view, sampled through the original's texture
// matrix: translate(.5,.5) rotate(rot) scale(scale) translate(-.5,-.5).
void GLAnalyzer2::drawSwirl(const QImage& tex, float rot, float scale,
                            qreal opacity) {
  if (opacity <= 0 || scale <= 0) return;
  const QSize c = canvas_.size();
  // Texture coordinates t = 0.5 + R(rot) S(scale) (u - 0.5), u in the quad; so
  // the image goes on screen through the inverse. (Y runs down on screen, so
  // GL's counter-clockwise texture rotation shows the image turning
  // clockwise, which QTransform::rotate() does for positive angles.)
  QTransform t = QTransform::fromScale(1.0 / tex.width(), 1.0 / tex.height());
  t *= QTransform::fromTranslate(-0.5, -0.5);
  t *= QTransform().rotate(rot);
  t *= QTransform::fromScale(1.0 / scale, 1.0 / scale);
  t *= QTransform::fromTranslate(0.5, 0.5);
  t *= QTransform::fromScale(c.width(), c.height());
  canvas_.image(tex, t, Blend::Alpha, opacity);
}

void GLAnalyzer2::drawDot(float x, float y, float size, const QImage& dot) {
  const float sizeX = size * unitX, sizeY = size * unitY;
  canvas_.texturedQuad(dot, {x - sizeX, y + sizeY, 0},
                       {x + sizeX, y + sizeY, 0}, {x + sizeX, y - sizeY, 0},
                       {x - sizeX, y - sizeY, 0}, Blend::Additive, 1, false);
}

void GLAnalyzer2::drawFullDot(const QImage& dot) {
  canvas_.texturedQuad(dot, {-10, 10, 0}, {10, 10, 0}, {10, -10, 0},
                       {-10, -10, 0}, Blend::Additive, 1, false);
}
