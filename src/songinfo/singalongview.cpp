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

#include "songinfo/singalongview.h"

#include <QFontMetricsF>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QPainter>
#include <QScreen>
#include <QTimer>

#include "core/player.h"
#include "core/song.h"
#include "core/timeconstants.h"
#include "engines/enginebase.h"
#include "playlist/playlistitem.h"

namespace {
// About 60 frames a second, for a smooth fill.
const int kFrameMsec = 16;
// How long the hint and the pointer stay after the mouse stops.
const int kHintMsec = 3000;
}  // namespace

SingAlongView::SingAlongView(const QList<qint64>& times,
                             const QStringList& lines, Player* player,
                             QWidget* parent)
    : QWidget(parent, Qt::Window),
      painter_(times, lines),
      player_(player),
      frame_timer_(new QTimer(this)) {
  setAttribute(Qt::WA_DeleteOnClose);
  setAttribute(Qt::WA_OpaquePaintEvent);
  setMouseTracking(true);
  setWindowTitle(tr("Sing along"));

  if (PlaylistItemPtr item = player_->GetCurrentItem()) {
    const Song song = item->Metadata();
    painter_.SetSong(song.PrettyTitle(), song.artist(),
                     song.length_nanosec() / kNsecPerMsec);
  }

  frame_timer_->setInterval(kFrameMsec);
  connect(frame_timer_, &QTimer::timeout, this, [this] {
    if (hint_shown_.isValid() && hint_shown_.elapsed() > kHintMsec) {
      hint_shown_.invalidate();
      setCursor(Qt::BlankCursor);
    }
    update();
  });
  frame_timer_->start();
  ShowHint();
}

void SingAlongView::ShowFullScreen(QWidget* near) {
  if (near && near->screen()) setScreen(near->screen());
  showFullScreen();
  raise();
  activateWindow();
}

qint64 SingAlongView::PositionMsec() const {
  return player_->engine()->position_nanosec() / kNsecPerMsec;
}

void SingAlongView::ShowHint() {
  hint_shown_.start();
  unsetCursor();
}

void SingAlongView::paintEvent(QPaintEvent*) {
  QPainter p(this);
  painter_.Paint(&p, rect(), PositionMsec());

  if (hint_shown_.isValid()) {
    QFont font = QGuiApplication::font();
    font.setPixelSize(std::max(1, height() * 14 / 900));
    p.setFont(font);
    p.setPen(QColor(0xde, 0xc0, 0xb6));
    const QString hint = tr("Press Esc to leave full screen");
    const QFontMetricsF metrics(font);
    const double margin = height() * 48.0 / 900;
    p.drawText(QPointF(width() - margin - metrics.horizontalAdvance(hint),
                       height() * 40.0 / 900 + metrics.ascent()),
               hint);
  }
}

void SingAlongView::keyPressEvent(QKeyEvent* e) {
  if (e->key() == Qt::Key_Escape) {
    close();
    return;
  }
  QWidget::keyPressEvent(e);
}

void SingAlongView::mouseMoveEvent(QMouseEvent* e) {
  ShowHint();
  QWidget::mouseMoveEvent(e);
}

void SingAlongView::mouseDoubleClickEvent(QMouseEvent*) { close(); }
