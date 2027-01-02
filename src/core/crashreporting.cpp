/* This file is part of Clementine.
   Copyright 2011, David Sansome <davidsansome@gmail.com>
   Copyright 2011, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>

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

#include "crashreporting.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QUuid>
#include <cstdlib>

#include "config.h"
#include "core/logging.h"
#include "core/machinedefaults.h"
#include "core/utilities.h"

#ifdef HAVE_SENTRY
#include <sentry.h>
#endif

const char* CrashReporting::kSettingsGroup = "CrashReporting";
const char* CrashReporting::kAskAfterCrash = "ask_after_crash";
const char* CrashReporting::kCrashTypeTag = "crash_type";
const char* CrashReporting::kCrashTypeForced = "forced";
bool CrashReporting::sInitialised = false;

namespace {

// Reports waiting for the user to be asked about them.
QString UnsentPath(const QString& database_path) {
  return database_path + "/unsent";
}

}  // namespace

bool CrashReporting::KeepReport(const QString& database_path,
                                const QString& name,
                                const QByteArray& envelope) {
  QDir unsent(UnsentPath(database_path));
  QFile file(unsent.filePath(name + ".envelope"));
  if (!unsent.mkpath(".") || !file.open(QIODevice::WriteOnly) ||
      file.write(envelope) != envelope.size()) {
    qLog(Warning) << "Couldn't keep crash report" << name << ":"
                  << file.errorString();
    file.remove();
    return false;
  }
  return true;
}

QStringList CrashReporting::PendingReports(const QString& database_path) {
  QStringList reports;
  for (const QFileInfo& info : QDir(UnsentPath(database_path))
                                   .entryInfoList(QStringList() << "*.envelope",
                                                  QDir::Files, QDir::Name)) {
    reports << info.absoluteFilePath();
  }
  return reports;
}

void CrashReporting::RemoveOldReports(const QString& database_path) {
  QDir unsent(UnsentPath(database_path));
  for (const QString& minidump :
       unsent.entryList(QStringList() << "*.dmp", QDir::Files)) {
    unsent.remove(minidump);
  }
  QDir(unsent.filePath("forced")).removeRecursively();
  QFile::remove(database_path + "/next-crash-forced");
}

QString CrashReporting::DatabasePath() {
  // With the rest of Clementine's files, so portable installs keep it in their
  // own directory.
  return Utilities::GetConfigPath(Utilities::Path_Root) + "/crashreports";
}

#ifdef HAVE_SENTRY

namespace {

#ifdef Q_OS_WIN32
void SetDatabasePath(sentry_options_t* options, const QString& path) {
  sentry_options_set_database_pathw(
      options, reinterpret_cast<const wchar_t*>(path.utf16()));
}

void SetHandlerPath(sentry_options_t* options, const QString& path) {
  sentry_options_set_handler_pathw(
      options, reinterpret_cast<const wchar_t*>(path.utf16()));
}
#else
void SetDatabasePath(sentry_options_t* options, const QString& path) {
  sentry_options_set_database_path(options,
                                   QFile::encodeName(path).constData());
}

void SetHandlerPath(sentry_options_t* options, const QString& path) {
  sentry_options_set_handler_path(options, QFile::encodeName(path).constData());
}
#endif

// Called by sentry_init() with the report of each run that crashed: that run's
// event, breadcrumbs and minidump together. It's kept as it is, to be sent if
// the user agrees; Crashpad's own copy is deleted after a while.
void KeepCrashedRunReport(const sentry_envelope_t* envelope,
                          void* database_path) {
  size_t size = 0;
  char* serialized = sentry_envelope_serialize(envelope, &size);
  if (!serialized) {
    qLog(Warning) << "Couldn't read a crash report";
    return;
  }
  // Named after the event, so the same crash is never kept twice.
  QString name =
      QString::fromUtf8(sentry_value_as_string(sentry_value_get_by_key(
          sentry_envelope_get_event(envelope), "event_id")));
  if (name.isEmpty()) {
    name = QUuid::createUuid().toString(QUuid::WithoutBraces);
  }
  CrashReporting::KeepReport(*static_cast<const QString*>(database_path), name,
                             QByteArray(serialized, size));
  sentry_free(serialized);
}

}  // namespace

CrashReporting::CrashReporting() {
  if (!IsAvailable()) return;

  if (!IsEnabled()) {
    // Don't leave reports from before it was turned off lying around.
    QDir(DatabasePath()).removeRecursively();
    return;
  }

  sentry_options_t* options = sentry_options_new();
  sentry_options_set_dsn(options, CLEMENTINE_SENTRY_DSN);
  sentry_options_set_release(options,
                             QString("clementine@%1")
                                 .arg(QCoreApplication::applicationVersion())
                                 .toUtf8()
                                 .constData());

  // Consent is only ever given while queueing a report the user agreed to
  // send, so the Crashpad handler never uploads anything itself: it marks
  // each report as skipped and leaves the minidump in its database.
  sentry_options_set_require_user_consent(options, 1);

  // Only crashes, no usage data.
  sentry_options_set_auto_session_tracking(options, 0);
  sentry_options_set_send_client_reports(options, 0);

  QString database_path = DatabasePath();
  RemoveOldReports(database_path);
  SetDatabasePath(options, database_path);
  // Only called during sentry_init(), which database_path outlives.
  sentry_options_set_on_crashed_last_run(options, KeepCrashedRunReport,
                                         &database_path);

  // The macOS and Windows packages put crashpad_handler next to the
  // executable, which is where sentry-native looks by default. Linux installs
  // it in libexec: found from the executable, since a package's install prefix
  // may only have existed while it was built, or else where it was installed.
  // A build that's run from its build directory falls back to the one it was
  // built against.
  const QDir executable_dir(QCoreApplication::applicationDirPath());
  if (!QFile::exists(executable_dir.filePath(
          "crashpad_handler" CMAKE_EXECUTABLE_SUFFIX))) {
    QStringList handlers;
    if (qstrlen(CLEMENTINE_RELATIVE_CRASHPAD_HANDLER) != 0) {
      handlers << executable_dir.filePath(CLEMENTINE_RELATIVE_CRASHPAD_HANDLER);
    }
    handlers << CLEMENTINE_INSTALLED_CRASHPAD_HANDLER
             << CLEMENTINE_CRASHPAD_HANDLER;
    for (const QString& handler : handlers) {
      if (!handler.isEmpty() && QFile::exists(handler)) {
        SetHandlerPath(options, handler);
        break;
      }
    }
  }

  if (sentry_init(options) != 0) {
    qLog(Warning) << "Failed to start crash reporting";
    return;
  }
  sInitialised = true;

  // Sentry remembers consent across runs, so take back any that was left
  // given, by a run that crashed while sending a report for instance.
  sentry_user_consent_revoke();
}

CrashReporting::~CrashReporting() {
  if (sInitialised) {
    sentry_close();
    sInitialised = false;
  }
}

bool CrashReporting::IsAvailable() {
  return qstrlen(CLEMENTINE_SENTRY_DSN) != 0;
}

void CrashReporting::AskToSendPendingReports(QWidget* parent) {
  if (!sInitialised) return;

  const QStringList reports = PendingReports(DatabasePath());
  if (reports.isEmpty()) return;

  QMessageBox box(QMessageBox::Question,
                  QObject::tr("Clementine quit unexpectedly"),
                  QObject::tr("Clementine crashed last time it was running. "
                              "Send a crash report to the developers so they "
                              "can fix the problem?"),
                  QMessageBox::NoButton, parent);
  box.setInformativeText(
      QObject::tr("The report says what Clementine was doing when it crashed. "
                  "It can include file names and the titles of songs you "
                  "were playing. You'll be asked again each time Clementine "
                  "crashes, and you can turn this off in Preferences."));
  QPushButton* send =
      box.addButton(QObject::tr("Send report"), QMessageBox::AcceptRole);
  box.addButton(QObject::tr("Don't send"), QMessageBox::RejectRole);
  box.setDefaultButton(send);
  box.exec();

  if (box.clickedButton() == send) {
    // Consent is checked when a report is queued, not when it's uploaded, so
    // it's only given for long enough to queue these ones.
    sentry_user_consent_give();
    for (const QString& report : reports) {
      QFile file(report);
      if (!file.open(QIODevice::ReadOnly)) {
        qLog(Warning) << "Couldn't read crash report" << report;
        continue;
      }
      const QByteArray envelope = file.readAll();
      // Takes ownership of the envelope, and ignores a null one.
      sentry_capture_envelope(
          sentry_envelope_deserialize(envelope.constData(), envelope.size()));
    }
    sentry_user_consent_revoke();
  }

  for (const QString& report : reports) {
    QFile::remove(report);
  }
}

#else  // HAVE_SENTRY

CrashReporting::CrashReporting() {}

CrashReporting::~CrashReporting() {}

bool CrashReporting::IsAvailable() { return false; }

void CrashReporting::AskToSendPendingReports(QWidget*) {}

#endif  // HAVE_SENTRY

__attribute__((noinline)) void CrashReporting::CrashForTesting() {
  qLog(Error) << "Crashing on purpose because of --crash";
#ifdef HAVE_SENTRY
  // Saved with the crashed run's event, so its report has the tag.
  if (sInitialised) sentry_set_tag(kCrashTypeTag, kCrashTypeForced);
#endif
  // Both volatile: the pointer so the compiler can't tell it's null, and what
  // it points to so the write isn't dropped as dead before the abort() below.
  volatile int* volatile null_pointer = nullptr;
  *null_pointer = 0;
  // Not reached.
  std::abort();
}

bool CrashReporting::IsEnabled() {
  QSettings s;
  s.beginGroup(kSettingsGroup);
  return s
      .value(kAskAfterCrash,
             MachineDefaults::Value(kSettingsGroup, kAskAfterCrash, true))
      .toBool();
}

void CrashReporting::SetEnabled(bool enabled) {
  QSettings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kAskAfterCrash, enabled);
}
