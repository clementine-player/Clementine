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

#ifndef CORE_WAYLANDSESSION_H_
#define CORE_WAYLANDSESSION_H_

#include <QByteArray>
#include <QList>
#include <QString>
#include <vector>

// Lets the Wayland compositor put the main window back where it was.
//
// Wayland doesn't let an application place its own windows, so the main
// window's saved position is ignored there. The xdg-session-management
// protocol has the compositor remember it instead: the application joins a
// session, which the compositor names, and each window that has a role
// (QWidget::setWindowRole) is kept in it under that role. Joining the same
// session again on the next launch puts those windows back, and the
// compositor does the same whenever the window is shown again after being
// hidden, such as from the tray, where it takes the window back under the same
// name (KWin does, Mutter doesn't).
//
// Qt 6.12 speaks the protocol, but only takes the session's name from the
// "-session" argument, and doesn't keep it. So this keeps the name in the
// settings, and adds it to the arguments the QApplication is made with.
class WaylandSession {
 public:
  // Before the QApplication is made: the arguments to make it with, which are
  // these with the saved session added.
  WaylandSession(int argc, char** argv);

  int& argc() { return argc_; }
  char** argv() { return argv_.data(); }

  // Once the QApplication is made: keeps the name of the session it joined.
  void Save() const;

  // The role to give the main window each time it's about to be shown, which
  // is the name the compositor keeps its place under.
  static QString MainWindowRole();

  // The arguments with the session added, or as they are if it can't be or
  // they already name one. Public for tests.
  static QList<QByteArray> WithSession(const QList<QByteArray>& arguments,
                                       const QString& session_id);

 private:
  QList<QByteArray> arguments_;
  std::vector<char*> argv_;
  int argc_;
};

#endif  // CORE_WAYLANDSESSION_H_
