/* This file is part of Clementine.
   Copyright 2011, David Sansome <davidsansome@gmail.com>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2014, John Maguire <john.maguire@gmail.com>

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

#ifndef CORE_CRASHREPORTING_H_
#define CORE_CRASHREPORTING_H_

#include <QByteArray>
#include <QString>
#include <QStringList>

class QWidget;

// Sends crash reports to Sentry, but only one at a time and only when the user
// says so.
//
// While an instance of this class is alive, crashes are caught by
// sentry-native's Crashpad handler, which runs in a process of its own and
// saves a minidump, along with the event Sentry keeps up to date as the run
// goes on: its release, tags and so on. Sentry is started with user consent
// required and consent is never left given, so the handler doesn't upload
// anything itself. On the next start, sentry_init() hands over the crashed
// run's report, its event and minidump together, which is kept as it is, and
// AskToSendPendingReports() asks the user whether to send it.
//
// So a report says what the crashed run knew, not the run that sends it:
// the version that crashed, and tags such as kCrashTypeTag that it set.
//
// Builds without ENABLE_SENTRY, or with an empty SENTRY_DSN, get no-op stubs.
class CrashReporting {
 public:
  static const char* kSettingsGroup;
  static const char* kAskAfterCrash;

  // The Sentry tag, and its value, that crashes made with --crash have.
  static const char* kCrashTypeTag;
  static const char* kCrashTypeForced;

  CrashReporting();
  ~CrashReporting();

  // True if this build can send crash reports at all.
  static bool IsAvailable();
  // True while crashes are being caught, so a report would be offered.
  static bool IsRunning() { return sInitialised; }

  // If Clementine crashed since the user was last asked, asks whether to send
  // the reports, and sends or deletes them.
  static void AskToSendPendingReports(QWidget* parent);

  // Whether to catch crashes and offer to send a report afterwards. Changing
  // it takes effect the next time Clementine starts.
  static bool IsEnabled();
  static void SetEnabled(bool enabled);

  // Crashes Clementine on purpose, for --crash. It always crashes here, with a
  // write to a null pointer, and the report is tagged as forced (see
  // kCrashTypeTag), so the reports it makes can be told apart in Sentry.
  [[noreturn]] static void CrashForTesting();

  // The steps that keep reports in database_path, the directory given to
  // Crashpad, for the user to be asked about. Public for tests.
  //
  // Keeps a crashed run's report, a serialized Sentry envelope, under name.
  static bool KeepReport(const QString& database_path, const QString& name,
                         const QByteArray& envelope);
  // The files of the reports that KeepReport() has kept so far.
  static QStringList PendingReports(const QString& database_path);
  // Removes what versions before KeepReport() left: minidumps kept without
  // their events, which can't be sent as the crashed run would have.
  static void RemoveOldReports(const QString& database_path);

 private:
  Q_DISABLE_COPY(CrashReporting)

  static QString DatabasePath();

  static bool sInitialised;
};

#endif  // CORE_CRASHREPORTING_H_
