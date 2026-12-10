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

#include "durationspinbox.h"

#include <QLineEdit>
#include <QStringList>

#include "core/utilities.h"

namespace {

// 99:59:59, which keeps the text a sensible width.
const int kMaximumSeconds = 100 * 60 * 60 - 1;

}  // namespace

DurationSpinBox::DurationSpinBox(QWidget* parent) : QSpinBox(parent) {
  setRange(0, kMaximumSeconds);
}

QString DurationSpinBox::textFromValue(int value) const {
  return Utilities::PrettyTime(value);
}

int DurationSpinBox::valueFromText(const QString& text) const {
  // Only called for text that validate() accepted.
  bool intermediate = false;
  const qint64 seconds = Parse(text, &intermediate);
  return seconds < 0 ? 0 : static_cast<int>(seconds);
}

QValidator::State DurationSpinBox::validate(QString& input, int& pos) const {
  Q_UNUSED(pos);

  bool intermediate = false;
  const qint64 seconds = Parse(input, &intermediate);
  if (seconds > maximum()) return QValidator::Invalid;
  if (seconds >= 0) return QValidator::Acceptable;
  return intermediate ? QValidator::Intermediate : QValidator::Invalid;
}

qint64 DurationSpinBox::Parse(const QString& text, bool* intermediate) {
  *intermediate = false;

  const QStringList parts = text.trimmed().split(':');
  if (parts.size() > 3) return -1;

  // Each part is digits; all but the first are less than 60. A part that's
  // still empty may yet be filled in.
  bool complete = true;
  qint64 seconds = 0;
  for (int i = 0; i < parts.size(); ++i) {
    const QString& part = parts[i];
    for (const QChar& c : part) {
      if (c < QLatin1Char('0') || c > QLatin1Char('9')) return -1;
    }
    if (part.isEmpty()) {
      complete = false;
      continue;
    }
    // Too many digits to be under the maximum.
    if ((i > 0 && part.size() > 2) || part.size() > 6) return -1;

    const int number = part.toInt();
    if (i > 0 && number >= 60) return -1;
    seconds = seconds * 60 + number;
  }

  if (!complete) {
    *intermediate = true;
    return -1;
  }
  return seconds;
}

void DurationSpinBox::stepBy(int steps) {
  // Step the part the cursor is in: the number of colons after the cursor
  // says which.
  const QString text = lineEdit()->text();
  const int colons_after =
      text.mid(lineEdit()->cursorPosition()).count(QLatin1Char(':'));
  int unit = 1;
  for (int i = 0; i < colons_after; ++i) unit *= 60;

  const int before = text.size() - lineEdit()->cursorPosition();
  setValue(value() + steps * unit);

  // Keep the cursor in the same part, counting from the end, since the text
  // can get longer or shorter at the front.
  const QString after = lineEdit()->text();
  lineEdit()->setCursorPosition(qMax(0, after.size() - before));
}
