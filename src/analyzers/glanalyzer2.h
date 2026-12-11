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

#ifndef ANALYZERS_GLANALYZER2_H_
#define ANALYZERS_GLANALYZER2_H_

#include "glbase.h"

// Amarok's swirls: two counter-rotating swirl textures and three glowing dots
// that swell with the music's energy; in silence a slow blue pulse.
class GLAnalyzer2 : public GLBase {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit GLAnalyzer2(QWidget* parent);
  static const char* kName;

 protected:
  void resized(const QSize& px) override;
  void frame(const Analyzer::Scope& s) override;
  void demo(QPainter& p) override;  // the original's paused()

 private:
  void drawDot(float x, float y, float size, const QImage& tinted_dot);
  void drawFullDot(const QImage& tinted_dot);
  void drawSwirl(const QImage& tex, float rot, float scale, qreal opacity);

  struct ShowProperties {
    bool paused = true;
    double dT = 0;
    double pauseTimer = 0;
    float rotDegrees = 0;
  } show;
  struct FrameProperties {
    float energy = 0;
    float dEnergy = 0;
    float meanBand = 0;
    float rotDegrees = 0;
    bool silence = true;
  } frame_;

  QImage w1_, w2_;
  QImage green_, red_, blue_, pause_;  // the dot texture in each colour
  float unitX = 0, unitY = 0;
};

#endif  // ANALYZERS_GLANALYZER2_H_
