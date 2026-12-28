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

#include "widgets/forcescrollperpixel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QListView>
#include <QScrollBar>
#include <QStyle>

#include "gtest/gtest.h"

namespace {

TEST(ForceScrollPerPixelTest, SetsScrollPerPixelWhenPolished) {
  QListView view;
  view.setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  new ForceScrollPerPixel(&view, &view);

  view.ensurePolished();
  EXPECT_EQ(QAbstractItemView::ScrollPerPixel, view.verticalScrollMode());
  EXPECT_EQ(20, view.verticalScrollBar()->singleStep());
}

TEST(ForceScrollPerPixelTest, PutsItBackAfterAStyleChange) {
  QListView view;
  new ForceScrollPerPixel(&view, &view);
  view.ensurePolished();

  // What KDE styles do when they polish an item view.
  view.setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  view.setStyle(view.style());
  EXPECT_EQ(QAbstractItemView::ScrollPerPixel, view.verticalScrollMode());
}

TEST(ForceScrollPerPixelTest, OnlyActsAfterAPolish) {
  // CLEMENTINE-15: the filter acted on every event, including those a view
  // gets while it's being deleted, after its scroll bars have gone, and set
  // the step of the deleted scroll bar.
  QListView view;
  new ForceScrollPerPixel(&view, &view);
  view.ensurePolished();

  view.setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  for (QEvent::Type type :
       {QEvent::Hide, QEvent::PlatformSurface, QEvent::Resize, QEvent::Leave}) {
    QEvent event(type);
    QCoreApplication::sendEvent(&view, &event);
  }
  EXPECT_EQ(QAbstractItemView::ScrollPerItem, view.verticalScrollMode());
}

}  // namespace
