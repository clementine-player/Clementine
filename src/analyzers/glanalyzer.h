/* This file is part of Clementine.
   Copyright 2004, Adam Pigg <adam@piggz.co.uk>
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

/* Original Author:  Adam Pigg  <adam@piggz.co.uk>  2004
 * Ported from Amarok 1.4.10's src/analyzers/glanalyzer.cpp (OpenGL) to
 * QPainter.
 */

#ifndef ANALYZERS_GLANALYZER_H_
#define ANALYZERS_GLANALYZER_H_

#include <vector>

#include "glbase.h"

// Amarok's "3D bars": 32 bars and red peak blocks on a floor, in a slowly
// tumbling orthographic scene that leaves fading trails.
class GLAnalyzer : public GLBase {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit GLAnalyzer(QWidget* parent);
  static const char* kName;

 protected:
  void resized(const QSize& px) override;
  void frame(const Analyzer::Scope& s) override;

 private:
  struct Peak {
    float level = 0;
    int delay = 0;
  };
  struct Face {
    float depth;
    std::vector<QVector3D> eye;
    GlPort::Rgba color;
  };

  void step(const Analyzer::Scope& s);  // one of the original 15 ms frames
  void cube(const QMatrix4x4& m, const GlPort::Rgba& c);
  void drawBar(float x, float height);
  void drawPeak(float x, float y);
  void drawFloor();

  std::vector<float> oldy_;
  std::vector<Peak> peaks_;
  std::vector<Face> faces_;  // this step's cubes, drawn back to front
  std::vector<std::pair<QVector3D, QVector3D>> lines_;
  QMatrix4x4 scene_;  // the accumulated rotation
  float peak_ = 0;
  int drawcount_ = 0;
  double pending_ = 0;  // seconds not yet stepped
};

#endif  // ANALYZERS_GLANALYZER_H_
