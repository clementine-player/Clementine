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
 * Ported from Amarok 1.4.10's src/analyzers/glanalyzer3.cpp (OpenGL) to
 * QPainter.
 */

#ifndef ANALYZERS_GLANALYZER3_H_
#define ANALYZERS_GLANALYZER3_H_

#include <random>
#include <vector>

#include "glbase.h"

// Amarok's bouncing balls: sixteen balls bounce between two paddles that the
// music kicks, between a floor and ceiling; the camera rolls on the beat and
// a grid flashes past when the energy drops.
class GLAnalyzer3 : public GLBase {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit GLAnalyzer3(QWidget* parent);
  ~GLAnalyzer3() override;
  static const char* kName;

 protected:
  void resized(const QSize& px) override;
  void frame(const Analyzer::Scope& s) override;
  void demo(QPainter& p) override;  // the original's paused()

 private:
  struct Ball;
  struct Paddle;

  void drawDot3s(float x, float y, float z, float size, const float color[3]);
  void drawHFace(float y);
  void drawScrollGrid(float scroll, const float color[4]);
  void renderPaddle(const Paddle& p);

  struct ShowProperties {
    double dT = 0;
    float colorK = 0;
    float gridScrollK = 0;
    float gridEnergyK = 0;
    float camRot = 0;
    float camRoll = 0;
    float peakEnergy = 1;
  } show;
  struct FrameProperties {
    bool silence = true;
    float energy = 0;
    float dEnergy = 0;
  } frame_;

  static const int NUMBER_OF_BALLS = 16;
  std::vector<Ball*> balls;
  Paddle *leftPaddle, *rightPaddle;
  float unitX = 0, unitY = 0;
  QImage ballTexture_, gridTexture_;
};

#endif  // ANALYZERS_GLANALYZER3_H_
