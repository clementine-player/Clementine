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

#include "glport.h"

#include <QPolygonF>
#include <QTransform>
#include <cmath>

namespace GlPort {

QImage texture(const char* name) {
  QImage img(QStringLiteral(":/amarok/%1.png").arg(QLatin1String(name)));
  return img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

QImage tinted(const QImage& tex, const Rgba& c) {
  QImage out(tex.size(), QImage::Format_ARGB32_Premultiplied);
  const auto clamp1 = [](float v) { return v < 0 ? 0.f : v > 1 ? 1.f : v; };
  const float r = clamp1(c.r), g = clamp1(c.g), b = clamp1(c.b),
              a = clamp1(c.a);
  for (int y = 0; y < tex.height(); ++y) {
    const QRgb* in = reinterpret_cast<const QRgb*>(tex.constScanLine(y));
    QRgb* o = reinterpret_cast<QRgb*>(out.scanLine(y));
    for (int x = 0; x < tex.width(); ++x) {
      // Premultiplied in, premultiplied out: every channel scales by a too.
      o[x] = qRgba(qRound(qRed(in[x]) * r * a), qRound(qGreen(in[x]) * g * a),
                   qRound(qBlue(in[x]) * b * a), qRound(qAlpha(in[x]) * a));
    }
  }
  return out;
}

void Canvas::resize(const QSize& px) {
  if (image_.size() == px) return;
  image_ = QImage(px, QImage::Format_ARGB32_Premultiplied);
  image_.fill(Qt::black);
}

QPainter& Canvas::begin() {
  painter_.begin(&image_);
  // No antialiasing: the 2004 originals had none, and it is costly here.
  painter_.setRenderHint(QPainter::Antialiasing, false);
  painter_.setRenderHint(QPainter::SmoothPixmapTransform, true);
  painter_.setPen(Qt::NoPen);
  return painter_;
}

void Canvas::end() { painter_.end(); }

void Canvas::clear(const QColor& c) {
  painter_.setCompositionMode(QPainter::CompositionMode_Source);
  painter_.fillRect(image_.rect(), c);
}

void Canvas::setBlend(Blend blend) {
  painter_.setCompositionMode(
      blend == Blend::Additive ? QPainter::CompositionMode_Plus
      : blend == Blend::Opaque ? QPainter::CompositionMode_Source
                               : QPainter::CompositionMode_SourceOver);
}

void Canvas::fillAll(const Rgba& c, Blend blend) {
  setBlend(blend);
  painter_.fillRect(image_.rect(), c.color());
}

QPointF Canvas::project(const QVector3D& eye) const {
  const QVector4D clip = projection.map(QVector4D(eye, 1));
  const float w = std::abs(clip.w()) < 1e-6f ? 1e-6f : clip.w();
  const float nx = clip.x() / w, ny = clip.y() / w;
  return QPointF((nx + 1) * 0.5 * image_.width(),
                 (1 - ny) * 0.5 * image_.height());
}

std::vector<QVector3D> Canvas::clip(const std::vector<QVector3D>& in) const {
  // Sutherland-Hodgman against the near plane z = near_plane (keep z <= it).
  std::vector<QVector3D> out;
  const size_t n = in.size();
  for (size_t i = 0; i < n; ++i) {
    const QVector3D& a = in[i];
    const QVector3D& b = in[(i + 1) % n];
    const bool ain = a.z() <= near_plane, bin = b.z() <= near_plane;
    if (ain) out.push_back(a);
    if (ain != bin) {
      const float t = (near_plane - a.z()) / (b.z() - a.z());
      out.push_back(a + (b - a) * t);
    }
  }
  return out;
}

void Canvas::polygon(const std::vector<QVector3D>& v, const Rgba& c,
                     Blend blend) {
  std::vector<QVector3D> e;
  e.reserve(v.size());
  for (const QVector3D& p : v) e.push_back(eye(p));
  e = clip(e);
  if (e.size() < 3) return;
  QPolygonF poly;
  for (const QVector3D& p : e) poly << project(p);
  setBlend(blend);
  painter_.setBrush(c.color());
  painter_.drawPolygon(poly);
}

void Canvas::shadedQuad(const QVector3D& a0, const QVector3D& a1,
                        const Rgba& c0, const QVector3D& b0,
                        const QVector3D& b1, const Rgba& c1, Blend blend,
                        int strips) {
  // Overlap the strips by a hair so no seams show between them.
  for (int i = 0; i < strips; ++i) {
    const float t0 = float(i) / strips, t1 = float(i + 1) / strips;
    const float o = i + 1 < strips ? 0.02f / strips : 0;
    const QVector3D p0 = a0 + (b0 - a0) * t0, p1 = a1 + (b1 - a1) * t0;
    const QVector3D q0 = a0 + (b0 - a0) * (t1 + o),
                    q1 = a1 + (b1 - a1) * (t1 + o);
    polygon({p0, p1, q1, q0}, Rgba::lerp(c0, c1, (t0 + t1) / 2), blend);
  }
}

void Canvas::line(const QVector3D& a, const QVector3D& b, const Rgba& c) {
  std::vector<QVector3D> e = {eye(a), eye(b)};
  if (e[0].z() > near_plane || e[1].z() > near_plane) return;
  setBlend(Blend::Opaque);
  painter_.setPen(QPen(c.color(), 1));
  painter_.drawLine(project(e[0]), project(e[1]));
  painter_.setPen(Qt::NoPen);
}

void Canvas::texturedQuad(const QImage& img, const QVector3D& tl,
                          const QVector3D& tr, const QVector3D& br,
                          const QVector3D& bl, Blend blend, qreal opacity,
                          bool perspective) {
  const QVector3D e[4] = {eye(tl), eye(tr), eye(br), eye(bl)};
  for (const QVector3D& p : e)
    if (p.z() > near_plane) return;  // never needed by these analyzers
  const QPolygonF to = {project(e[0]), project(e[1]), project(e[2]),
                        project(e[3])};
  const QPolygonF from = {QPointF(0, 0), QPointF(img.width(), 0),
                          QPointF(img.width(), img.height()),
                          QPointF(0, img.height())};
  QTransform t;
  if (perspective) {
    if (!QTransform::quadToQuad(from, to, t)) return;
  } else {
    // Affine: image x axis along tl->tr, y axis along tl->bl.
    const QPointF o = to[0], ux = (to[1] - o) / img.width(),
                  uy = (to[3] - o) / img.height();
    t = QTransform(ux.x(), ux.y(), uy.x(), uy.y(), o.x(), o.y());
  }
  image(img, t, blend, opacity);
}

void Canvas::texturedQuadStrips(const QImage& img, const QVector3D& tl,
                                const QVector3D& tr, const QVector3D& br,
                                const QVector3D& bl, Blend blend, int strips) {
  const int h = img.height();
  for (int i = 0; i < strips; ++i) {
    const int r0 = i * h / strips, r1 = (i + 1) * h / strips;
    if (r1 <= r0) continue;
    const float t0 = float(r0) / h, t1 = float(r1) / h;
    // Texture coordinates are linear in model space along the quad's edges.
    texturedQuad(img.copy(0, r0, img.width(), r1 - r0), tl + (bl - tl) * t0,
                 tr + (br - tr) * t0, tr + (br - tr) * t1, tl + (bl - tl) * t1,
                 blend, 1, false);
  }
}

void Canvas::image(const QImage& img, const QTransform& to_canvas, Blend blend,
                   qreal opacity) {
  setBlend(blend);
  painter_.save();
  painter_.setOpacity(opacity);
  painter_.setTransform(to_canvas);
  painter_.drawImage(QPointF(0, 0), img);
  painter_.restore();
}

}  // namespace GlPort
