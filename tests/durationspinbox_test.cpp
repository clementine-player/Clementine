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
#include "widgets/durationspinbox.h"

#include <QLineEdit>
#include <QSignalSpy>
#include <QTest>

#include "gtest/gtest.h"
#include "test_utils.h"

namespace {

class DurationSpinBoxTest : public ::testing::Test {
 protected:
  void SetUp() override {
    spin_box_.show();
    spin_box_.setFocus();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&spin_box_));
    edit_ = spin_box_.findChild<QLineEdit*>();
    ASSERT_NE(nullptr, edit_);
  }

  // Replaces the text with what the user types, then presses Return.
  void Type(const QString& text) {
    edit_->selectAll();
    QTest::keyClicks(&spin_box_, text);
    QTest::keyClick(&spin_box_, Qt::Key_Return);
  }

  DurationSpinBox spin_box_;
  QLineEdit* edit_ = nullptr;
};

TEST_F(DurationSpinBoxTest, ShowsMinutesAndSeconds) {
  spin_box_.setValue(4 * 60 + 30);
  EXPECT_EQ("4:30", edit_->text());

  spin_box_.setValue(0);
  EXPECT_EQ("0:00", edit_->text());
}

TEST_F(DurationSpinBoxTest, ShowsHours) {
  spin_box_.setValue(60 * 60 + 2 * 60 + 3);
  EXPECT_EQ("1:02:03", edit_->text());
}

TEST_F(DurationSpinBoxTest, TypesMinutesAndSeconds) {
  Type("4:30");
  EXPECT_EQ(4 * 60 + 30, spin_box_.value());
}

TEST_F(DurationSpinBoxTest, TypesHours) {
  Type("1:15:00");
  EXPECT_EQ(75 * 60, spin_box_.value());
}

TEST_F(DurationSpinBoxTest, TypesMoreThanAnHourOfMinutes) {
  Type("90:00");
  EXPECT_EQ(90 * 60, spin_box_.value());
  EXPECT_EQ("1:30:00", edit_->text());
}

TEST_F(DurationSpinBoxTest, TypesSeconds) {
  Type("270");
  EXPECT_EQ(270, spin_box_.value());
  EXPECT_EQ("4:30", edit_->text());
}

TEST_F(DurationSpinBoxTest, DeletesAndRetypesSeconds) {
  // The issue: the seconds couldn't be deleted to type new ones.
  edit_->end(false);
  QTest::keyClick(&spin_box_, Qt::Key_Backspace);
  QTest::keyClick(&spin_box_, Qt::Key_Backspace);
  EXPECT_EQ("0:", edit_->text());

  QTest::keyClicks(&spin_box_, "45");
  EXPECT_EQ("0:45", edit_->text());
  EXPECT_EQ(45, spin_box_.value());
}

TEST_F(DurationSpinBoxTest, DeletesEverything) {
  edit_->selectAll();
  QTest::keyClick(&spin_box_, Qt::Key_Backspace);
  EXPECT_EQ("", edit_->text());

  QTest::keyClicks(&spin_box_, "3:05");
  EXPECT_EQ(3 * 60 + 5, spin_box_.value());
}

TEST_F(DurationSpinBoxTest, RejectsWhatIsNotADuration) {
  Type("4:30");

  edit_->end(false);
  QTest::keyClicks(&spin_box_, "x");
  EXPECT_EQ("4:30", edit_->text());

  // Seconds over 59.
  edit_->end(false);
  QTest::keyClick(&spin_box_, Qt::Key_Backspace);
  QTest::keyClick(&spin_box_, Qt::Key_Backspace);
  QTest::keyClicks(&spin_box_, "75");
  EXPECT_EQ("4:7", edit_->text());

  // A fourth part.
  Type("1:02:03");
  edit_->end(false);
  QTest::keyClicks(&spin_box_, ":");
  EXPECT_EQ("1:02:03", edit_->text());
}

TEST_F(DurationSpinBoxTest, EmitsValueChangedWhileTyping) {
  QSignalSpy spy(&spin_box_, SIGNAL(valueChanged(int)));

  edit_->selectAll();
  QTest::keyClicks(&spin_box_, "2:15");

  ASSERT_FALSE(spy.isEmpty());
  EXPECT_EQ(2 * 60 + 15, spy.last().at(0).toInt());
}

TEST_F(DurationSpinBoxTest, StepsThePartTheCursorIsIn) {
  spin_box_.setValue(4 * 60 + 30);

  edit_->setCursorPosition(1);  // In the minutes.
  QTest::keyClick(&spin_box_, Qt::Key_Up);
  EXPECT_EQ(5 * 60 + 30, spin_box_.value());
  EXPECT_EQ(1, edit_->cursorPosition());

  edit_->end(false);  // In the seconds.
  QTest::keyClick(&spin_box_, Qt::Key_Down);
  EXPECT_EQ(5 * 60 + 29, spin_box_.value());
}

TEST_F(DurationSpinBoxTest, StepsMinutesIntoHours) {
  spin_box_.setValue(59 * 60);

  edit_->setCursorPosition(1);
  QTest::keyClick(&spin_box_, Qt::Key_Up);
  EXPECT_EQ(60 * 60, spin_box_.value());
  EXPECT_EQ("1:00:00", edit_->text());
}

}  // namespace
