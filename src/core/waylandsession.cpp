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

#include "core/waylandsession.h"

#include <QGuiApplication>
#include <QSettings>
#include <QUuid>
#include <QtGlobal>

#include "core/logging.h"

// Qt joins compositors' sessions from 6.12.
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0) && !defined(QT_NO_SESSIONMANAGER)
#define HAVE_WAYLAND_SESSIONS
#endif

namespace {

const char* kDefaultWindowRole = "main_window";

}  // namespace

#ifdef HAVE_WAYLAND_SESSIONS
namespace {

const char* kSettingsGroup = "MainWindow";
const char* kSessionIdKey = "wayland_session_id";
const char* kWindowRoleKey = "wayland_window_role";

// Whether the compositor takes a window back under the name it had before
// it was hidden. Mutter only takes each name once in a session, even after
// the window that had it is gone.
bool CanReuseWindowNames() {
  return !qEnvironmentVariable("XDG_CURRENT_DESKTOP")
              .split(':')
              .contains("GNOME");
}

// Whether the QApplication about to be made will use Wayland. Qt picks the
// platform from these too.
bool WillUseWayland() {
  const QByteArray platform = qgetenv("QT_QPA_PLATFORM");
  if (!platform.isEmpty()) return platform.startsWith("wayland");
  return qEnvironmentVariableIsSet("WAYLAND_DISPLAY") ||
         qgetenv("XDG_SESSION_TYPE") == "wayland";
}

}  // namespace
#endif  // HAVE_WAYLAND_SESSIONS

WaylandSession::WaylandSession(int argc, char** argv) {
  for (int i = 0; i < argc; ++i) arguments_ << QByteArray(argv[i]);

#ifdef HAVE_WAYLAND_SESSIONS
  if (WillUseWayland()) {
    // Qt leaves the protocol out on GNOME unless asked, because Mutter
    // closes the connection when a window comes back under a name it already
    // had in the session (QTBUG-151374). MainWindowRole() gives the main
    // window a new name each time there instead.
    if (!qEnvironmentVariableIsSet("QT_WAYLAND_ENABLE_XDG_SESSION_MANAGER")) {
      qputenv("QT_WAYLAND_ENABLE_XDG_SESSION_MANAGER", "1");
    }

    QSettings s;
    s.beginGroup(kSettingsGroup);
    arguments_ = WithSession(arguments_, s.value(kSessionIdKey).toString());
  }
#endif

  for (QByteArray& argument : arguments_) argv_.push_back(argument.data());
  argc_ = static_cast<int>(argv_.size());
  // Qt, like main(), expects argv[argc] to be null.
  argv_.push_back(nullptr);
}

void WaylandSession::Save() const {
#ifdef HAVE_WAYLAND_SESSIONS
  if (!QGuiApplication::platformName().startsWith("wayland")) return;

  // Qt has joined the session by now. Empty if the compositor doesn't have
  // the protocol, and then there's nothing to restore next time either.
  const QString session_id = qGuiApp->sessionId();
  qLog(Debug) << "Wayland session" << session_id;

  QSettings s;
  s.beginGroup(kSettingsGroup);
  if (session_id.isEmpty()) {
    s.remove(kSessionIdKey);
  } else {
    s.setValue(kSessionIdKey, session_id);
  }
#endif
}

QString WaylandSession::MainWindowRole() {
#ifdef HAVE_WAYLAND_SESSIONS
  static bool shown_before = false;
  const bool first_show = !shown_before;
  shown_before = true;

  if (QGuiApplication::platformName().startsWith("wayland")) {
    QSettings s;
    s.beginGroup(kSettingsGroup);
    // The first time, the name it had when Clementine last ran, so the
    // compositor puts it back there.
    if (first_show || CanReuseWindowNames()) {
      return s.value(kWindowRoleKey, kDefaultWindowRole).toString();
    }
    // Then a new one, which the compositor places afresh, and which is kept
    // for the next launch.
    const QString role = QString("main_window-") +
                         QUuid::createUuid().toString(QUuid::WithoutBraces);
    s.setValue(kWindowRoleKey, role);
    return role;
  }
#endif
  return kDefaultWindowRole;
}

QList<QByteArray> WaylandSession::WithSession(
    const QList<QByteArray>& arguments, const QString& session_id) {
  // Qt takes what follows an underscore as the session's key, so a name with
  // one wouldn't come back whole.
  if (session_id.isEmpty() || session_id.contains('_')) return arguments;
  // A session manager restoring Clementine names its own.
  if (arguments.contains("-session")) return arguments;

  QList<QByteArray> ret = arguments;
  // After the program's name, so the arguments that follow keep their order.
  const int at = ret.isEmpty() ? 0 : 1;
  ret.insert(at, "-session");
  ret.insert(at + 1, session_id.toLatin1());
  return ret;
}
