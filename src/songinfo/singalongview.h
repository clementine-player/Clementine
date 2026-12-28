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

#ifndef SONGINFO_SINGALONGVIEW_H_
#define SONGINFO_SINGALONGVIEW_H_

#include <QElapsedTimer>
#include <QWidget>

#include "songinfo/singalongpainter.h"

class Player;
class QTimer;

// Timed lyrics full screen, to sing along to. It follows the player until
// it's closed, with Esc or a double click.
class SingAlongView : public QWidget {
  Q_OBJECT

 public:
  SingAlongView(const QList<qint64>& times, const QStringList& lines,
                Player* player, QWidget* parent = nullptr);

  // Full screen on the screen that near is on.
  void ShowFullScreen(QWidget* near);

 protected:
  void paintEvent(QPaintEvent* e) override;
  void keyPressEvent(QKeyEvent* e) override;
  void mouseMoveEvent(QMouseEvent* e) override;
  void mouseDoubleClickEvent(QMouseEvent* e) override;

 private:
  void ShowHint();
  qint64 PositionMsec() const;

  SingAlongPainter painter_;
  Player* player_;
  QTimer* frame_timer_;
  // Since the mouse last moved: the hint and the pointer show for a while.
  QElapsedTimer hint_shown_;
};

#endif  // SONGINFO_SINGALONGVIEW_H_
