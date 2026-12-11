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

// Just enough of the fixed-function OpenGL pipeline for the three Amarok 1.4
// OpenGL analyzers to run on QPainter: model-view and projection matrices,
// near-plane clipping, flat and shaded polygons, textured quads (with
// perspective) and the two blend modes they used. Drawing goes into a QImage
// canvas that is then scaled into the analyzer widget.
#ifndef ANALYZERS_GLPORT_H_
#define ANALYZERS_GLPORT_H_

#include <QColor>
#include <QImage>
#include <QMatrix4x4>
#include <QPainter>
#include <QVector3D>
#include <QVector4D>
#include <vector>

namespace GlPort {

// RGBA as glColor4f takes it.
struct Rgba {
  float r = 0, g = 0, b = 0, a = 1;
  QColor color() const { return QColor::fromRgbF(r, g, b, a); }
  static Rgba lerp(const Rgba& x, const Rgba& y, float t) {
    return {x.r + (y.r - x.r) * t, x.g + (y.g - x.g) * t, x.b + (y.b - x.b) * t,
            x.a + (y.a - x.a) * t};
  }
};

enum class Blend {
  Opaque,    // GL_BLEND off
  Alpha,     // glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
  Additive,  // glBlendFunc(GL_SRC_ALPHA, GL_ONE)
};

// A texture from the resources (":/amarok/<name>.png"), premultiplied.
QImage texture(const char* name);
// The texture modulated by a colour, as GL_MODULATE does, premultiplied.
QImage tinted(const QImage& tex, const Rgba& c);

class Canvas {
 public:
  // Size in device pixels; the canvas is cleared (to black) when it changes.
  void resize(const QSize& px);
  const QImage& image() const { return image_; }
  QSize size() const { return image_.size(); }

  QMatrix4x4 projection;
  QMatrix4x4 modelview;
  // Perspective scenes: eye-space z past which (towards the camera) is clipped.
  float near_plane = 1e9f;

  QPainter& begin();  // starts painting on the canvas
  void end();
  void clear(const QColor& c = Qt::black);
  // A rectangle over the whole canvas in a colour, blended (the fade quads).
  void fillAll(const Rgba& c, Blend blend);

  // A flat-coloured polygon (model coordinates).
  void polygon(const std::vector<QVector3D>& v, const Rgba& c, Blend blend);
  // A quad shaded from colour c0 along edge (a0, a1) to c1 along (b0, b1),
  // drawn as `strips` flat strips: smooth shading, near enough.
  void shadedQuad(const QVector3D& a0, const QVector3D& a1, const Rgba& c0,
                  const QVector3D& b0, const QVector3D& b1, const Rgba& c1,
                  Blend blend, int strips = 16);
  // A line in a colour.
  void line(const QVector3D& a, const QVector3D& b, const Rgba& c);
  // An image on a quad given by its top-left, top-right, bottom-right and
  // bottom-left corners (model coordinates), with perspective.
  // With perspective false, an affine fit through three corners (much faster;
  // fine for small quads such as particles).
  void texturedQuad(const QImage& img, const QVector3D& tl, const QVector3D& tr,
                    const QVector3D& br, const QVector3D& bl, Blend blend,
                    qreal opacity = 1, bool perspective = true);
  // Perspective done as `strips` affine strips across the image's height:
  // much faster than a projective transform, and exact along each strip.
  void texturedQuadStrips(const QImage& img, const QVector3D& tl,
                          const QVector3D& tr, const QVector3D& br,
                          const QVector3D& bl, Blend blend, int strips);
  // Draws an image over the canvas with a 2D transform from image pixels to
  // canvas pixels (the texture-matrix tricks).
  void image(const QImage& img, const QTransform& to_canvas, Blend blend,
             qreal opacity = 1);

  QPointF project(const QVector3D& eye) const;
  QVector3D eye(const QVector3D& model) const { return modelview.map(model); }

 private:
  void setBlend(Blend blend);
  std::vector<QVector3D> clip(const std::vector<QVector3D>& eye_poly) const;

  QImage image_;
  QPainter painter_;
};

}  // namespace GlPort

#endif  // ANALYZERS_GLPORT_H_
