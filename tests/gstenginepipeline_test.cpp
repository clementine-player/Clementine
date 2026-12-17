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

#include "engines/gstenginepipeline.h"

#include <gst/gst.h>

#include <QSignalSpy>
#include <QTimeLine>

#include "gtest/gtest.h"

namespace {

class GstEnginePipelineTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { gst_init(nullptr, nullptr); }
};

// A fade's timeline must outlive its finished() signal: QTimeLine still uses
// itself after emitting it, and Qt doesn't call the rest of a signal's slots
// once its sender is deleted.
TEST_F(GstEnginePipelineTest, FaderOutlivesItsFinishedSignal) {
  GstEnginePipeline pipeline(nullptr);
  QSignalSpy fader_finished(&pipeline, &GstEnginePipeline::FaderFinished);

  pipeline.StartFader(1, QTimeLine::Forward, QEasingCurve::Linear, false);
  QTimeLine* fader = pipeline.findChild<QTimeLine*>();
  ASSERT_NE(nullptr, fader);
  bool finished = false;
  QObject::connect(fader, &QTimeLine::finished,
                   [&finished] { finished = true; });

  ASSERT_TRUE(fader_finished.wait(5000));
  EXPECT_TRUE(finished);
  EXPECT_EQ(nullptr, pipeline.findChild<QTimeLine*>());
}

}  // namespace
