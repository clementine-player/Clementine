/* This file is part of Clementine.
   Copyright 2011, David Sansome <me@davidsansome.com>

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
*/

#include <cxxabi.h>

#include <QtGlobal>

#include "conf_backtrace.h"

#ifdef Backtrace_FOUND
#include <dlfcn.h>
#endif

#include <glib.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QStringList>
#include <QTextStream>
#include <QtMessageHandler>
#include <iostream>
#include <memory>

#include "arraysize.h"
#include "logging.h"

namespace logging {

static Level sDefaultLevel = Level_Debug;
static QMap<QString, Level>* sClassLevels = nullptr;
static QIODevice* sNullDevice = nullptr;

const char* kDefaultLogLevels =
    "GstEnginePipelineCallbacks:2,"
    "NetworkRequests:2,"
    "*:3";

// Everything logged with qLog goes out under this category, so that Qt's
// logging rules (QT_LOGGING_RULES, qtlogging.ini) apply to it by name.
Q_LOGGING_CATEGORY(lcClementine, "clementine")

static const char* kMessageHandlerMagic = "__logging_message__";
static const int kMessageHandlerMagicLength = strlen(kMessageHandlerMagic);
static QtMessageHandler sOriginalMessageHandler = nullptr;

template <class T>
static T CreateLogger(Level level, const QString& class_name, int line,
                      const char* category);

void GLog(const char* domain, int level, const char* message, void* user_data) {
  switch (level) {
    case G_LOG_FLAG_RECURSION:
    case G_LOG_FLAG_FATAL:
    case G_LOG_LEVEL_ERROR:
    case G_LOG_LEVEL_CRITICAL:
      qLogCat(Error, domain) << message;
      break;
    case G_LOG_LEVEL_WARNING:
      qLogCat(Warning, domain) << message;
      break;
    case G_LOG_LEVEL_MESSAGE:
    case G_LOG_LEVEL_INFO:
      qLogCat(Info, domain) << message;
      break;
    case G_LOG_LEVEL_DEBUG:
    default:
      qLogCat(Debug, domain) << message;
      break;
  }
}

template <class T>
class DebugBase : public QDebug {
 public:
  DebugBase() : QDebug(sNullDevice) {}
  DebugBase(QtMsgType t) : QDebug(t) {}
  explicit DebugBase(const QDebug& debug) : QDebug(debug) {}
  T& space() { return static_cast<T&>(QDebug::space()); }
  T& noSpace() { return static_cast<T&>(QDebug::nospace()); }
};

// Debug message will be store in a buffer.
class BufferedDebug : public DebugBase<BufferedDebug> {
 public:
  // Formats Qt's own messages, which Qt's rules have already let through.
  static bool Enabled(QtMsgType) { return true; }
  static BufferedDebug Make(QtMsgType type) { return BufferedDebug(type); }

  BufferedDebug() : DebugBase() {}
  BufferedDebug(QtMsgType t) : DebugBase(), buf_(new QBuffer, later_deleter) {
    buf_->open(QIODevice::WriteOnly);

    // QDebug doesn't have a method to set a new io device, but swap() allows
    // the devices to be swapped between two instances.
    QDebug other(buf_.get());
    swap(other);
  }

  // Delete function for the buffer. Since a base class is holding a reference
  // to the raw pointer, it shouldn't be deleted until after the deletion of
  // this object is complete.
  static void later_deleter(QBuffer* b) { b->deleteLater(); }

  std::shared_ptr<QBuffer> buf_;
};

// Debug message will be logged immediately.
class LoggedDebug : public DebugBase<LoggedDebug> {
 public:
  static bool Enabled(QtMsgType type) {
    return type == QtFatalMsg || lcClementine().isEnabled(type);
  }

  // Sent through a QMessageLogger in our category, so that Qt treats it as
  // ours rather than as the default category's.
  static LoggedDebug Make(QtMsgType type) {
    const QMessageLogger logger(nullptr, 0, nullptr,
                                lcClementine().categoryName());
    switch (type) {
      case QtCriticalMsg:
        return LoggedDebug(logger.critical());
      case QtWarningMsg:
        return LoggedDebug(logger.warning());
      case QtInfoMsg:
        return LoggedDebug(logger.info());
      case QtDebugMsg:
        return LoggedDebug(logger.debug());
      case QtFatalMsg:
      default:
        // QMessageLogger::fatal() only returns a stream from Qt 6.5, and Qt
        // never filters fatal messages anyway.
        return LoggedDebug(QDebug(QtFatalMsg));
    }
  }

  LoggedDebug() : DebugBase() {}
  explicit LoggedDebug(const QDebug& debug) : DebugBase(debug) {
    nospace() << kMessageHandlerMagic;
  }
};

static void MessageHandler(QtMsgType type, const QMessageLogContext& context,
                           const QString& message) {
  if (strncmp(kMessageHandlerMagic, message.toLocal8Bit().data(),
              kMessageHandlerMagicLength) == 0) {
    fprintf(stderr, "%s\n",
            message.toLocal8Bit().data() + kMessageHandlerMagicLength);
    return;
  }

  Level level = Level_Debug;
  switch (type) {
    case QtFatalMsg:
    case QtCriticalMsg:
      level = Level_Error;
      break;
    case QtWarningMsg:
      level = Level_Warning;
      break;
    case QtInfoMsg:
      level = Level_Info;
      break;
    case QtDebugMsg:
    default:
      level = Level_Debug;
      break;
  }

  for (const QString& line : message.split('\n')) {
    BufferedDebug d =
        CreateLogger<BufferedDebug>(level, "unknown", -1, nullptr);
    d << line.toLocal8Bit().constData();
    if (d.buf_) {
      d.buf_->close();
      fprintf(stderr, "%s\n", d.buf_->buffer().data());
    }
  }

  if (type == QtFatalMsg) {
    abort();
  }
}

void Init() {
  delete sClassLevels;
  delete sNullDevice;

  sClassLevels = new QMap<QString, Level>();
  sNullDevice = new NullDevice;
  sNullDevice->open(QIODevice::ReadWrite);

  // Catch other messages from Qt
  if (!sOriginalMessageHandler) {
    sOriginalMessageHandler = qInstallMessageHandler(MessageHandler);
  }
}

void MentionDisabledDebug() {
#ifndef QT_NO_DEBUG_OUTPUT
  if (!lcClementine().isDebugEnabled()) {
    qLog(Info) << "Debug messages are turned off by Qt's logging rules. To "
                  "see them, run with QT_LOGGING_RULES=clementine.debug=true";
  }
#endif
}

void SetLevels(const QString& levels) {
  if (!sClassLevels) return;

  for (const QString& item : levels.split(',')) {
    const QStringList class_level = item.split(':');

    QString class_name;
    bool ok = false;
    int level = Level_Error;

    if (class_level.count() == 1) {
      level = class_level.last().toInt(&ok);
    } else if (class_level.count() == 2) {
      class_name = class_level.first();
      level = class_level.last().toInt(&ok);
    }

    if (!ok || level < Level_Error || level > Level_Debug) {
      continue;
    }

    if (class_name.isEmpty() || class_name == "*") {
      sDefaultLevel = (Level)level;
    } else {
      sClassLevels->insert(class_name, (Level)level);
    }
  }
}

static QString ExtractFunctionName(const QString& pretty_function) {
  // https://gcc.gnu.org/onlinedocs/gcc/Function-Names.html
  // For example "void a::sub(int)", this returns "a::sub".

  const int end = pretty_function.indexOf('(');
  // If end is -1, then this will search from end of the string.
  const int start = pretty_function.lastIndexOf(' ', end) + 1;
  return pretty_function.mid(start, end == -1 ? -1 : end - start);
}

static QString ParsePrettyFunction(const char* pretty_function) {
  // Get the class name out of the function name.
  const QString name = ExtractFunctionName(pretty_function);

  const int colons = name.lastIndexOf("::");
  if (colons != -1) {
    if (!name.startsWith("{anonymous}")) {
      return name.left(colons);
    } else {
      return name.mid(colons + 2);
    }
  } else {
    return name;
  }
}

template <class T>
static T CreateLogger(Level level, const QString& class_name, int line,
                      const char* category) {
  // Map the level to a string
  const char* level_name = nullptr;
  switch (level) {
    case Level_Debug:
      level_name = " DEBUG ";
      break;
    case Level_Info:
      level_name = " INFO  ";
      break;
    case Level_Warning:
      level_name = " WARN  ";
      break;
    case Level_Error:
      level_name = " ERROR ";
      break;
    case Level_Fatal:
      level_name = " FATAL ";
      break;
  }

  QString filter_category = (category != nullptr) ? category : class_name;
  // Check the settings to see if we're meant to show or hide this message.
  Level threshold_level = sDefaultLevel;
  if (sClassLevels && sClassLevels->contains(filter_category)) {
    threshold_level = sClassLevels->value(filter_category);
  }

  if (level > threshold_level) {
    return T();
  }

  QString function_line = class_name;
  if (line != -1) {
    function_line += ":" + QString::number(line);
  }
  if (category) {
    function_line += "(" + QString(category) + ")";
  }

  QtMsgType type = QtDebugMsg;
  switch (level) {
    case Level_Fatal:
      type = QtFatalMsg;
      break;
    case Level_Error:
      type = QtCriticalMsg;
      break;
    case Level_Warning:
      type = QtWarningMsg;
      break;
    case Level_Info:
      type = QtInfoMsg;
      break;
    case Level_Debug:
      type = QtDebugMsg;
      break;
  }
  if (!T::Enabled(type)) {
    return T();
  }

  T ret = T::Make(type);
  ret.nospace() << QDateTime::currentDateTime()
                       .toString("hh:mm:ss.zzz")
                       .toLatin1()
                       .constData()
                << level_name
                << function_line.leftJustified(32).toLatin1().constData();

  return ret.space();
}

QString CXXDemangle(const char* mangled_function) {
  int status;
  char* demangled_function =
      abi::__cxa_demangle(mangled_function, nullptr, nullptr, &status);
  if (status == 0) {
    QString ret = QString::fromLatin1(demangled_function);
    free(demangled_function);
    return ret;
  }
  return QString::fromLatin1(mangled_function);  // Probably not C++.
}

void DumpStackTrace() {
#ifdef Backtrace_FOUND
  void* callstack[128];
  const int callstack_size = backtrace(callstack, arraysize(callstack));
  // Start from 1 to skip ourself.
  for (int i = 1; i < callstack_size; ++i) {
    // Each frame is printed with the file it's in and its offset there, such
    // as "clementine+0x90ec4d", even when the function's name is known.
    // Clementine's own functions often aren't: on Linux the executable
    // doesn't export its symbols, and dladdr() only sees exported ones.  The
    // offset is what addr2line takes to find the function and line from the
    // debug symbols:
    //
    //   addr2line -Cfipe path/to/clementine 0x90ec4d
    //
    // Frames are return addresses, so the offset is one byte back, inside
    // the call instruction, to give the line of the call rather than the
    // line after it.
    const uintptr_t address = reinterpret_cast<uintptr_t>(callstack[i]) - 1;
    QString line = QString("#%1  ").arg(i - 1, -2);

    Dl_info info;
    if (dladdr(callstack[i], &info) && info.dli_fname) {
      if (info.dli_sname) {
        line += CXXDemangle(info.dli_sname) + "  ";
      }
      const uintptr_t base = reinterpret_cast<uintptr_t>(info.dli_fbase);
      line += QString("(%1+0x%2)")
                  .arg(QFileInfo(QFile::decodeName(info.dli_fname)).fileName())
                  .arg(address - base, 0, 16);
    } else {
      line += QString("0x%1").arg(address, 0, 16);
    }
    std::cerr << line.toStdString() << std::endl;
  }
#else
  qLog(Debug) << "FIXME: Implement printing stack traces on this platform";
#endif
}

// These are the functions that create loggers for the rest of Clementine.
// It's okay that the LoggedDebug instance is copied to a QDebug in these. It
// doesn't override any behavior that should be needed after return.
#define qCreateLogger(line, pretty_function, category, level)                \
  logging::CreateLogger<LoggedDebug>(                                        \
      logging::Level_##level, logging::ParsePrettyFunction(pretty_function), \
      line, category)

QDebug CreateLoggerFatal(int line, const char* pretty_function,
                         const char* category) {
  return qCreateLogger(line, pretty_function, category, Fatal);
}
QDebug CreateLoggerError(int line, const char* pretty_function,
                         const char* category) {
  return qCreateLogger(line, pretty_function, category, Error);
}

#ifdef QT_NO_WARNING_OUTPUT
QNoDebug CreateLoggerWarning(int, const char*, const char*) {
  return QNoDebug();
}
#else
QDebug CreateLoggerWarning(int line, const char* pretty_function,
                           const char* category) {
  return qCreateLogger(line, pretty_function, category, Warning);
}
#endif  // QT_NO_WARNING_OUTPUT

#ifdef QT_NO_DEBUG_OUTPUT
QNoDebug CreateLoggerInfo(int, const char*, const char*) { return QNoDebug(); }
QNoDebug CreateLoggerDebug(int, const char*, const char*) { return QNoDebug(); }
#else
QDebug CreateLoggerInfo(int line, const char* pretty_function,
                        const char* category) {
  return qCreateLogger(line, pretty_function, category, Info);
}
QDebug CreateLoggerDebug(int line, const char* pretty_function,
                         const char* category) {
  return qCreateLogger(line, pretty_function, category, Debug);
}
#endif  // QT_NO_DEBUG_OUTPUT

}  // namespace logging

namespace {

template <typename T>
QString print_duration(T duration, const std::string& unit) {
  return QString("%1%2").arg(duration.count()).arg(unit.c_str());
}

}  // namespace

QDebug operator<<(QDebug dbg, std::chrono::seconds secs) {
  dbg.nospace() << print_duration(secs, "s");
  return dbg.space();
}
