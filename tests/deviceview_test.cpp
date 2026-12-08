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

#include "devices/deviceview.h"

#include <gtest/gtest.h>

#include <QImage>
#include <QStandardItemModel>

#include "test_utils.h"

namespace {

// Whether any pixel of the view's viewport, from row `top` down, differs from
// the viewport's background.
bool DrawsBelow(DeviceView* view, int top) {
  const QImage image = view->viewport()->grab().toImage();
  const QColor background = view->palette().color(QPalette::Base);
  // grab() scales by the device pixel ratio.
  const qreal ratio = image.devicePixelRatio();
  for (int y = qRound(top * ratio); y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (image.pixelColor(x, y).rgb() != background.rgb()) return true;
    }
  }
  return false;
}

class DeviceViewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    view_.setModel(&model_);
    view_.resize(300, 300);
  }

  QStandardItemModel model_;
  DeviceView view_;
};

TEST_F(DeviceViewTest, EmptyStateWithoutDevices) {
  EXPECT_TRUE(DrawsBelow(&view_, 0));
}

TEST_F(DeviceViewTest, NoEmptyStateWithDevices) {
  model_.appendRow(new QStandardItem);
  const int rows_bottom = view_.visualRect(model_.index(0, 0)).bottom() + 1;
  EXPECT_FALSE(DrawsBelow(&view_, rows_bottom));

  // The empty state would have drawn there.
  model_.removeRow(0);
  EXPECT_TRUE(DrawsBelow(&view_, rows_bottom));
}

}  // namespace
