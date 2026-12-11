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

// Its motion runs on elapsed time, so it is the same at any framerate.
#include "glanalyzer3.h"

#include <QPainter>
#include <QRandomGenerator>
#include <cmath>

using GlPort::Blend;
using GlPort::Rgba;

const char* GLAnalyzer3::kName =
    QT_TRANSLATE_NOOP("AnalyzerContainer", "Bouncing Balls (Amarok)");

namespace {
double drand48_() { return QRandomGenerator::global()->generateDouble(); }
}  // namespace

struct GLAnalyzer3::Ball {
  Ball()
      : x(drand48_() - drand48_()),
        y(1 - 2.0 * drand48_()),
        z(drand48_()),
        vx(0.0),
        vy(0.0),
        vz(0.0),
        mass(0.01 + drand48_() / 10.0) {
    color[0] = 0.0;
    color[1] = drand48_() * 0.5;
    color[2] = 0.7 + drand48_() * 0.3;
  }
  float x, y, z, vx, vy, vz, mass;
  float color[3];
  void updatePhysics(float dT) {
    x += vx * dT;  // position
    y += vy * dT;
    z += vz * dT;
    if (y < -0.8) vy = std::fabs(vy);
    if (y > 0.8) vy = -std::fabs(vy);
    if (z < 0.1) vz = std::fabs(vz);
    if (z > 0.9) vz = -std::fabs(vz);
    vx += ((x > 0) ? 4.94 : -4.94) * dT;  // G-force
    vx *= (1 - 2.9 * dT);                 // air friction
    vy *= (1 - 2.9 * dT);
    vz *= (1 - 2.9 * dT);
  }
};

struct GLAnalyzer3::Paddle {
  explicit Paddle(float xPos)
      : onLeft(xPos < 0), mass(1.0), X(xPos), x(xPos), vx(0.0) {}
  void updatePhysics(float dT) {
    x += vx * dT;                        // position
    vx += (1300 * (X - x) / mass) * dT;  // elasticity
    vx *= (1 - 4.0 * dT);                // air friction
  }
  void bounce(Ball* ball) {
    if (onLeft && ball->x < x) {
      ball->vx = vx * mass / (mass + ball->mass) + std::fabs(ball->vx);
      ball->vy = (drand48_() - drand48_()) * 1.8;
      ball->vz = (drand48_() - drand48_()) * 0.9;
      ball->x = x;
    } else if (!onLeft && ball->x > x) {
      ball->vx = vx * mass / (mass + ball->mass) - std::fabs(ball->vx);
      ball->vy = (drand48_() - drand48_()) * 1.8;
      ball->vz = (drand48_() - drand48_()) * 0.9;
      ball->x = x;
    }
  }
  void impulse(float strength) {
    if ((onLeft && strength > vx) || (!onLeft && strength < vx)) vx += strength;
  }
  bool onLeft;
  float mass, X, x, vx;
};

GLAnalyzer3::GLAnalyzer3(QWidget* parent) : GLBase(parent, 960) {
  ballTexture_ = GlPort::texture("ball");
  gridTexture_ = GlPort::texture("grid");
  leftPaddle = new Paddle(-1.0);
  rightPaddle = new Paddle(1.0);
  for (int i = 0; i < NUMBER_OF_BALLS; i++) balls.push_back(new Ball());
}

GLAnalyzer3::~GLAnalyzer3() {
  delete leftPaddle;
  delete rightPaddle;
  qDeleteAll(balls);
}

void GLAnalyzer3::resized(const QSize& px) {
  canvas_.projection.setToIdentity();
  canvas_.projection.frustum(-0.5f, 0.5f, -0.5f, 0.5f, 0.5f, 4.5f);
  canvas_.near_plane = -0.5f;
  // Get the aspect ratio of the screen to draw 'circular' particles.
  const float ratio = float(px.width()) / float(px.height());
  if (ratio >= 1.0) {
    unitX = 0.34 / ratio;
    unitY = 0.34;
  } else {
    unitX = 0.34;
    unitY = 0.34 * ratio;
  }
  tick();
}

void GLAnalyzer3::demo(QPainter& p) {
  analyze(p, Analyzer::Scope(), new_frame_);
}

void GLAnalyzer3::frame(const Analyzer::Scope& s) {
  // --- analyze() ---
  show.dT = tick();
  if (!s.empty()) {
    const int bands = s.size();
    float currentEnergy = 0;
    for (int i = 0; i < bands; i++)
      currentEnergy += s[i];  // integrate spectrum -> energy
    currentEnergy *= 100.0 / float(bands);
    // emulate a peak detector: currentEnergy -> peakEnergy (3tau = 30 seconds)
    show.peakEnergy = 1.0 + (show.peakEnergy - 1.0) * std::exp(-show.dT / 10.0);
    if (currentEnergy > show.peakEnergy) show.peakEnergy = currentEnergy;
    frame_.silence = currentEnergy < 0.001;  // check for silence
    // normalize frame energy against peak energy and compute frame stats
    currentEnergy /= show.peakEnergy;
    frame_.dEnergy = currentEnergy - frame_.energy;
    frame_.energy = currentEnergy;
  } else {
    frame_.silence = true;
  }

  // --- paintGL() ---
  // limit max dT to 0.05 and update color and scroll constants
  if (show.dT > 0.05) show.dT = 0.05;
  show.colorK += show.dT * 0.4;
  if (show.colorK > 3.0) show.colorK -= 3.0;
  show.gridScrollK += 0.2 * show.peakEnergy * show.dT;

  canvas_.modelview.setToIdentity();
  canvas_.clear();

  // Draw scrolling grid
  if ((show.gridEnergyK > 0.05) || (!frame_.silence && frame_.dEnergy < -0.3)) {
    show.gridEnergyK *= std::exp(-show.dT / 0.1);
    if (-frame_.dEnergy > show.gridEnergyK)
      show.gridEnergyK = -frame_.dEnergy * 2.0;
    const float gridColor[4] = {0.0, 1.0, 0.6, show.gridEnergyK};
    drawScrollGrid(show.gridScrollK, gridColor);
  }

  // Roll camera up/down handling the beat
  show.camRot += show.camRoll * show.dT;        // position
  show.camRoll -= 400 * show.camRot * show.dT;  // elasticity
  show.camRoll *= (1 - 2.0 * show.dT);          // friction
  if (!frame_.silence && frame_.dEnergy > 0.4)
    show.camRoll += show.peakEnergy * 2.0;
  canvas_.modelview.rotate(show.camRoll / 2.0, 1, 0, 0);

  // Translate the drawing plane
  canvas_.modelview.translate(0.0f, 0.0f, -1.8f);

  // Draw upper/lower planes and paddles
  drawHFace(-1.0);
  drawHFace(1.0);
  renderPaddle(*leftPaddle);
  renderPaddle(*rightPaddle);

  // Draw Balls
  for (Ball* ball : balls) {
    float color[3], angle = show.colorK;
    // Rotate the color based on 'angle' value [0,3)
    if (angle < 1.0) {
      color[0] = ball->color[0] * (1 - angle) + ball->color[1] * angle;
      color[1] = ball->color[1] * (1 - angle) + ball->color[2] * angle;
      color[2] = ball->color[2] * (1 - angle) + ball->color[0] * angle;
    } else if (angle < 2.0) {
      angle -= 1.0;
      color[0] = ball->color[1] * (1 - angle) + ball->color[2] * angle;
      color[1] = ball->color[2] * (1 - angle) + ball->color[0] * angle;
      color[2] = ball->color[0] * (1 - angle) + ball->color[1] * angle;
    } else {
      angle -= 2.0;
      color[0] = ball->color[2] * (1 - angle) + ball->color[0] * angle;
      color[1] = ball->color[0] * (1 - angle) + ball->color[1] * angle;
      color[2] = ball->color[1] * (1 - angle) + ball->color[2] * angle;
    }
    // Draw the dot and update its physics also checking at bounces
    drawDot3s(ball->x, ball->y, ball->z, 1.0, color);
    ball->updatePhysics(show.dT);
    if (ball->x < 0)
      leftPaddle->bounce(ball);
    else
      rightPaddle->bounce(ball);
  }

  // Update physics of paddles
  leftPaddle->updatePhysics(show.dT);
  rightPaddle->updatePhysics(show.dT);
  if (!frame_.silence) {
    leftPaddle->impulse(frame_.energy * 3.0 + frame_.dEnergy * 6.0);
    rightPaddle->impulse(-frame_.energy * 3.0 - frame_.dEnergy * 6.0);
  }
}

void GLAnalyzer3::renderPaddle(const Paddle& p) {
  const float x = p.x;
  canvas_.shadedQuad({x, -1.0f, 0.0f}, {x, 1.0f, 0.0f}, {0.0f, 0.1f, 0.3f},
                     {x, -1.0f, 1.0f}, {x, 1.0f, 1.0f}, {0.1f, 0.2f, 0.6f},
                     Blend::Opaque, 8);
}

void GLAnalyzer3::drawDot3s(float x, float y, float z, float size,
                            const float color[3]) {
  // Circular XY dot drawing functions
  const float sizeX = size * unitX, sizeY = size * unitY, pXm = x - sizeX,
              pXM = x + sizeX, pYm = y - sizeY, pYM = y + sizeY;
  const QImage dot =
      GlPort::tinted(ballTexture_, {color[0], color[1], color[2], 1.0f});
  canvas_.texturedQuad(dot, {pXm, pYM, z}, {pXM, pYM, z}, {pXM, pYm, z},
                       {pXm, pYm, z}, Blend::Additive, 1, false);

  // Shadow XZ drawing functions
  const float sizeZ = size / 10.0, pZm = z - sizeZ, pZM = z + sizeZ,
              alpha = 1.0, topSide = (y + 1) / 4, bottomSide = (1 - y) / 4;
  // Draw the top shadow
  canvas_.texturedQuad(dot, {pXm, 1, pZM}, {pXM, 1, pZM}, {pXM, 1, pZm},
                       {pXm, 1, pZm}, Blend::Additive,
                       topSide * topSide * alpha, false);
  // Draw the bottom shadow
  canvas_.texturedQuad(dot, {pXm, -1, pZM}, {pXM, -1, pZM}, {pXM, -1, pZm},
                       {pXm, -1, pZm}, Blend::Additive,
                       bottomSide * bottomSide * alpha, false);
}

void GLAnalyzer3::drawHFace(float y) {
  canvas_.shadedQuad({-1.0f, y, 0.0f}, {1.0f, y, 0.0f}, {0.0f, 0.1f, 0.2f},
                     {-1.0f, y, 2.0f}, {1.0f, y, 2.0f}, {0.1f, 0.6f, 0.5f},
                     Blend::Opaque, 24);
}

void GLAnalyzer3::drawScrollGrid(float scroll, const float color[4]) {
  if (gridTexture_.isNull()) return;
  // The texture scrolls (texture matrix translate(0, -scroll), GL_REPEAT), and
  // its alpha fades from the outer edges (t = 1) to the centre line (t = 0),
  // linearly in t, which is image rows here: bake both into one image.
  const int w = gridTexture_.width(), h = gridTexture_.height();
  QImage img(w, h, QImage::Format_ARGB32_Premultiplied);
  img.fill(Qt::transparent);
  {
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const double off = std::fmod(double(scroll) * h, double(h));
    p.drawImage(QPointF(0, -off), gridTexture_);
    p.drawImage(QPointF(0, h - off), gridTexture_);
  }
  // GL_MODULATE by the vertex colour: rgb, and alpha ramping with t.
  img = GlPort::tinted(img, {color[0], color[1], color[2], 1.0f});
  {
    QPainter p(&img);
    p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
    QLinearGradient ramp(0, 0, 0, h);
    const float a = std::clamp(color[3], 0.0f, 1.0f);
    ramp.setColorAt(0, QColor::fromRgbF(0, 0, 0, a));  // t = 1
    ramp.setColorAt(1, QColor::fromRgbF(0, 0, 0, 0));  // t = 0
    p.fillRect(img.rect(), ramp);
  }
  // Two quads of a strip: outer edge (t = 1) at the top/bottom of the view,
  // meeting at the centre line (t = 0) further back.
  canvas_.texturedQuadStrips(img, {-1.0f, 1.0f, -1.0f}, {1.0f, 1.0f, -1.0f},
                             {1.0f, 0.0f, -3.0f}, {-1.0f, 0.0f, -3.0f},
                             Blend::Additive, 16);
  canvas_.texturedQuadStrips(img, {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f},
                             {1.0f, 0.0f, -3.0f}, {-1.0f, 0.0f, -3.0f},
                             Blend::Additive, 16);
}
