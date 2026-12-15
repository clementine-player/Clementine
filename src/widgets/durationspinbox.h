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

#ifndef WIDGETS_DURATIONSPINBOX_H_
#define WIDGETS_DURATIONSPINBOX_H_

#include <QSpinBox>

// A spin box for a length of time, in seconds, written as m:ss or h:mm:ss.
//
// It's edited as ordinary text: "4:30", "1:02:00", or a plain number of
// seconds such as "270", which is shown as 4:30 once editing finishes. The
// arrow keys and buttons step the part the cursor is in: seconds, minutes or
// hours.
class DurationSpinBox : public QSpinBox {
  Q_OBJECT

 public:
  explicit DurationSpinBox(QWidget* parent = nullptr);

  void stepBy(int steps) override;

 protected:
  QString textFromValue(int value) const override;
  int valueFromText(const QString& text) const override;
  QValidator::State validate(QString& input, int& pos) const override;

 private:
  // The number of seconds in text, or -1 if it isn't a whole duration.
  // Sets *intermediate if text could become one with more typing.
  static qint64 Parse(const QString& text, bool* intermediate);
};

#endif  // WIDGETS_DURATIONSPINBOX_H_
