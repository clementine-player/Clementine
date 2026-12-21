/* This file is part of Clementine.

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

#include "core/strictmode.h"

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QMetaEnum>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <atomic>
#include <cstdlib>
#include <typeinfo>

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#endif

#include "core/logging.h"

namespace strict_mode {

namespace {

constexpr qint64 kDefaultThresholdMs = 100;

std::atomic<bool> sEnabled{false};

QString Demangle(const char* name) {
#if __has_include(<cxxabi.h>)
  int status = 0;
  char* demangled = abi::__cxa_demangle(name, nullptr, nullptr, &status);
  if (status == 0) {
    QString ret = QString::fromLatin1(demangled);
    std::free(demangled);
    return ret;
  }
#endif
  return QString::fromLatin1(name);
}

QString EventTypeName(int type) {
  const QMetaEnum types = QEvent::staticMetaObject.enumerator(
      QEvent::staticMetaObject.indexOfEnumerator("Type"));
  const char* key = types.valueToKey(type);
  return key ? QString::fromLatin1(key) : QString::number(type);
}

// Finds where the GUI thread is busy for too long.  The application's event
// filter sees every event on the GUI thread just before it's delivered, and
// aboutToBlock() says when the event loop goes back to waiting.  So an
// event's handler runs from when the filter sees it until the next event
// starts or the loop waits, and a busy span runs from the first event after
// a wait until the next wait.  awake() can't mark the start of a span: the
// GLib dispatcher emits it only after it has dispatched.
//
// What it gets wrong: when a handler sends an event synchronously and then
// keeps working, the time after is blamed on the event it sent.  Work in
// GLib callbacks that deliver no Qt event isn't seen at all.
class StallDetector : public QObject {
 public:
  explicit StallDetector(qint64 threshold_ms)
      : QObject(QCoreApplication::instance()),
        threshold_ns_(threshold_ms * 1000000) {
    clock_.start();
    connect(QAbstractEventDispatcher::instance(thread()),
            &QAbstractEventDispatcher::aboutToBlock, this,
            &StallDetector::AboutToBlock, Qt::DirectConnection);
    QCoreApplication::instance()->installEventFilter(this);
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (QThread::currentThread() != thread()) return false;
    const qint64 now = clock_.nsecsElapsed();
    EndCurrentEvent(now);
    if (!busy_) {
      busy_ = true;
      busy_start_ns_ = now;
    }
    // Only what's cheap to keep: the receiver might be gone by the time the
    // event ends, and typeid() names are static strings.  typeid() also
    // names classes without Q_OBJECT.
    in_event_ = true;
    event_start_ns_ = now;
    event_class_ = typeid(*watched).name();
    QObject* parent = watched->parent();
    // A QTimer's own class says little, so say whose it is.
    event_parent_class_ = parent ? typeid(*parent).name() : nullptr;
    event_type_ = event->type();
    return false;
  }

 private:
  void AboutToBlock() {
    const qint64 now = clock_.nsecsElapsed();
    EndCurrentEvent(now);
    if (busy_ && now - busy_start_ns_ > threshold_ns_) {
      qLog(Warning) << "Strict mode: GUI thread busy for"
                    << (now - busy_start_ns_) / 1000000
                    << "ms before waiting for events again";
    }
    busy_ = false;
  }

  void EndCurrentEvent(qint64 now_ns) {
    if (!in_event_) return;
    in_event_ = false;
    const qint64 duration_ns = now_ns - event_start_ns_;
    if (duration_ns <= threshold_ns_) return;

    QString receiver = Demangle(event_class_);
    if (event_parent_class_) {
      receiver += QString(" (child of %1)").arg(Demangle(event_parent_class_));
    }
    qLog(Warning) << "Strict mode:" << duration_ns / 1000000 << "ms handling"
                  << EventTypeName(event_type_) << "event for"
                  << receiver.toUtf8().constData();
  }

  const qint64 threshold_ns_;
  QElapsedTimer clock_;

  bool busy_ = false;
  qint64 busy_start_ns_ = 0;

  bool in_event_ = false;
  qint64 event_start_ns_ = 0;
  const char* event_class_ = nullptr;
  const char* event_parent_class_ = nullptr;
  int event_type_ = 0;
};

}  // namespace

void StartIfEnabled() {
  const QByteArray value = qgetenv("CLEMENTINE_STRICT_MODE");
  if (value.isEmpty() || value == "0") return;

  bool ok = false;
  qint64 threshold_ms = value.toLongLong(&ok);
  if (!ok || threshold_ms <= 1) threshold_ms = kDefaultThresholdMs;

  qLog(Info) << "Strict mode on, logging GUI thread stalls over" << threshold_ms
             << "ms";
  new StallDetector(threshold_ms);
  sEnabled = true;
}

bool IsEnabled() { return sEnabled; }

void CheckNotOnGuiThread(const char* what, const void* caller) {
  if (!sEnabled) return;
  QCoreApplication* app = QCoreApplication::instance();
  if (!app || QThread::currentThread() != app->thread()) return;

  static QMutex mutex;
  static QSet<const void*> logged;
  {
    QMutexLocker l(&mutex);
    if (logged.contains(caller)) return;
    logged.insert(caller);
  }
  qLog(Warning) << "Strict mode:" << what << "on the GUI thread, from:";
  logging::DumpStackTrace();
}

}  // namespace strict_mode
