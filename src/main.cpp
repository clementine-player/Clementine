/* This file is part of Clementine.
   Copyright 2010, David Sansome <me@davidsansome.com>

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

#include <QtGlobal>
#include <memory>

#ifdef Q_OS_WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>

#include <iostream>
#endif  // Q_OS_WIN32

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif  // Q_OS_UNIX

#include <glib-object.h>
#include <glib.h>
#include <gst/gst.h>

#include <QDir>
#include <QEventLoop>
#include <QFont>
#include <QLibraryInfo>
#include <QNetworkProxyFactory>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSslSocket>
#include <QSurfaceFormat>
#include <QSysInfo>
#include <QTextCodec>
#include <QThreadPool>
#include <QTimer>
#include <QTranslator>
#include <QtConcurrentRun>
#include <QtDebug>

#include "config.h"
#include "core/appearance.h"
#include "core/application.h"
#include "core/commandlineoptions.h"
#include "core/crashreporting.h"
#include "core/database.h"
#include "core/logging.h"
#include "core/mac_startup.h"
#include "core/metatypes.h"
#include "core/network.h"
#include "core/networkproxyfactory.h"
#include "core/player.h"
#include "core/potranslator.h"
#include "core/song.h"
#include "core/strictmode.h"
#include "core/ubuntuunityhack.h"
#include "core/utilities.h"
#include "core/waylandsession.h"
#include "engines/enginebase.h"
#include "networkremote/networkremote.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "qtsingleapplication.h"
#include "qtsinglecoreapplication.h"
#include "smartplaylists/generator.h"
#include "songinfo/syncedlyricsview.h"
#include "tagreadermessages.pb.h"
#include "ui/iconloader.h"
#include "ui/mainwindow.h"
#include "ui/screenshottaker.h"
#include "ui/systemtrayicon.h"
#include "version.h"
#include "widgets/osd.h"

#ifdef Q_OS_DARWIN
#include <sys/resource.h>
#include <sys/sysctl.h>
#endif

#include "internet/lastfm/lastfmservice.h"
#include "internet/lastfm/lastfmws.h"

#ifdef HAVE_DBUS
#include <QDBusArgument>
#include <QImage>

#include "core/mpris.h"
#include "core/mpris2.h"

QDBusArgument& operator<<(QDBusArgument& arg, const QImage& image);
const QDBusArgument& operator>>(const QDBusArgument& arg, QImage& image);
#endif

#ifdef Q_OS_WIN32
#include "core/windowsmediacontrols.h"
#endif

#ifdef Q_OS_DARWIN
#include "core/macmediacontrols.h"
#endif

namespace {

void LoadTranslation(const QString& prefix, const QString& path,
                     const QString& language) {
  QTranslator* t = new PoTranslator;
  if (t->load(prefix + "_" + language, path))
    QCoreApplication::installTranslator(t);
  else
    delete t;
}

void IncreaseFDLimit() {
#ifdef Q_OS_DARWIN
  // Bump the soft limit for the number of file descriptors from the default of
  // 256 to
  // the maximum (usually 10240).
  struct rlimit limit;
  getrlimit(RLIMIT_NOFILE, &limit);

  // getrlimit() lies about the hard limit so we have to check sysctl.
  int max_fd = 0;
  size_t len = sizeof(max_fd);
  sysctlbyname("kern.maxfilesperproc", &max_fd, &len, nullptr, 0);

  limit.rlim_cur = max_fd;
  int ret = setrlimit(RLIMIT_NOFILE, &limit);

  if (ret == 0) {
    qLog(Debug) << "Max fd:" << max_fd;
  }
#endif
}

void SetEnv(const char* key, const QString& value) {
#ifdef Q_OS_WIN32
  putenv(QString("%1=%2").arg(key, value).toLocal8Bit().constData());
#else
  setenv(key, value.toLocal8Bit().constData(), 1);
#endif
}

// This must be done early, so that the processes we start (eg. the tag
// readers) also pick up these environment variables.
void SetGstreamerEnvironment() {
  QString scanner_path;
  QString plugin_path;
  QString registry_filename;

// On windows and mac we bundle the gstreamer plugins with clementine
#ifdef USE_BUNDLE
#if defined(Q_OS_DARWIN)
  scanner_path = QCoreApplication::applicationDirPath() + "/" + USE_BUNDLE_DIR +
                 "/gst-plugin-scanner";
  plugin_path = QCoreApplication::applicationDirPath() + "/" + USE_BUNDLE_DIR +
                "/gstreamer";
#elif defined(Q_OS_WIN32)
  plugin_path = QCoreApplication::applicationDirPath() + "/gstreamer-plugins";
#endif
#endif

#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN)
  registry_filename =
      Utilities::GetConfigPath(Utilities::Path_GstreamerRegistry);
#endif

  if (!scanner_path.isEmpty()) SetEnv("GST_PLUGIN_SCANNER", scanner_path);

  if (!plugin_path.isEmpty()) {
    SetEnv("GST_PLUGIN_PATH", plugin_path);
    // Never load plugins from anywhere else.
    SetEnv("GST_PLUGIN_SYSTEM_PATH", plugin_path);
  }

  if (!registry_filename.isEmpty()) {
    SetEnv("GST_REGISTRY", registry_filename);
  }

// GLib resolves its GIO module directory relative to wherever libgio itself
// was loaded from. With a bundled copy sitting next to the exe that comes out
// as <appdir>/../lib/gio/modules, which exists in neither bundle, so GLib
// finds no TLS backend at all and every https:// stream fails inside
// souphttpsrc with "TLS support is not available" - internet radio and
// podcasts included. A dev machine hides this, because there GLib resolves to
// a real MSYS2/Homebrew module directory that does have the backend.
//
// This has to stay the only way the bundled modules get registered. Pointing
// g_io_modules_scan_all_in_directory() at the same directory as well makes
// GLib build a second GIOModule per file, and the duplicate type registration
// then fails outright - "Two different plugins tried to register
// 'GTlsBackendGnutls'" - leaving no usable backend, exactly as if the modules
// were missing.
#if defined(Q_OS_DARWIN) && defined(USE_BUNDLE)
  SetEnv("GIO_EXTRA_MODULES", QCoreApplication::applicationDirPath() + "/" +
                                  USE_BUNDLE_DIR + "/gio-modules");
#elif defined(Q_OS_WIN32)
  SetEnv("GIO_EXTRA_MODULES",
         QCoreApplication::applicationDirPath() + "/gio-modules");
#endif

  SetEnv("PULSE_PROP_media.role", "music");
}

void ParseAProto() {
  const QByteArray data = QByteArray::fromHex(
      "08001a8b010a8801b2014566696c653a2f2f2f453a2f4d7573696b2f28414c42554d2"
      "9253230476f74616e25323050726f6a6563742532302d253230416d6269656e742532"
      "304c6f756e67652e6d786dba012a28414c42554d2920476f74616e2050726f6a65637"
      "4202d20416d6269656e74204c6f756e67652e6d786dc001c7a7efd104c801bad685e4"
      "04d001eeca32");
  cpb::tagreader::Message message;
  if (!message.ParseFromArray(data.constData(), data.size())) {
    qLog(Warning) << "Failed to parse the warm-up protobuf message";
  }
}

void CheckPortable() {
  QDir appDir(QApplication::applicationDirPath());
  // First look for legacy data location.
  QDir d(appDir.filePath(Application::kLegacyPortableDataDir));
  // Key off of database file since config name may vary depending on platform.
  if (d.exists("clementine.db")) {
    // We are portable. Set the bool and change the qsettings path
    qLog(Info) << "Using legacy portable data location:" << d.path();
    Application::kIsPortable = true;
    Application::kPortableDataDir = Application::kLegacyPortableDataDir;

    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, d.path());
    return;
  }

  d = appDir.filePath(Application::kDefaultPortableDataDir);
  if (d.exists()) {
    // We are portable. Set the bool and change the qsettings path
    qLog(Info) << "Using portable data location:" << d.path();
    Application::kIsPortable = true;
    Application::kPortableDataDir = Application::kDefaultPortableDataDir;

    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, d.path());
    return;
  }
  qLog(Info) << "Using default config locations.";
}

// Loads and plays a single URL headlessly (no window), then returns once
// playback either starts successfully or fails - for CI smoke-testing that
// the packaged app's bundled GStreamer plugins actually resolve at runtime.
// See --play-and-exit in commandlineoptions.cpp. Exit codes: 0 = playback
// started (and didn't immediately error); 1 = a playback error was reported;
// 2 = timed out before playback ever started.
int RunPlayAndExit(Application* app, const CommandlineOptions& options) {
  if (options.urls().isEmpty()) {
    qLog(Error) << "--play-and-exit requires a file or URL argument";
    return 2;
  }

  // Avoid a real audio device being the difference between pass and fail -
  // this is checking that the plugins bundled for the packaged app resolve
  // and run, not that a CI runner has working audio hardware.
  {
    QSettings s;
    s.beginGroup("GstEngine");
    s.setValue("sink", "fakesink");
  }

  app->player()->Init();
  // PlaylistManager::Init() unconditionally dereferences both of these (eg.
  // Playlist::set_sequence() reads the PlaylistSequence's shuffle mode) -
  // nullptr crashes immediately. Neither is ever shown, so real (if
  // headless) instances are enough to satisfy that without needing a real
  // window.
  PlaylistSequence sequence;
  PlaylistContainer container;
  app->playlist_manager()->Init(app->library_backend(), app->playlist_backend(),
                                &sequence, &container);

  // InsertUrls(..., play_now=true) below only emits PlayRequested(index) -
  // MainWindow::PlayIndex() is normally what turns that into an actual
  // Player::PlayAt() call, but there's no MainWindow here, so do the same
  // directly.
  QObject::connect(
      app->playlist_manager(), &PlaylistManagerInterface::PlayRequested,
      [app](const QModelIndex& index) {
        const int row = app->playlist_manager()->SetActiveToPlaylistOf(index);
        if (row == -1) return;
        app->player()->PlayAt(row, Engine::Manual, true);
      });

  QEventLoop loop;
  int result = 2;

  QTimer overall_timeout;
  overall_timeout.setSingleShot(true);
  QObject::connect(&overall_timeout, &QTimer::timeout, [&]() {
    qLog(Error) << "Timed out waiting for playback to start";
    loop.quit();
  });
  overall_timeout.start(options.play_and_exit_timeout_secs() * 1000);

  QTimer grace_period;
  grace_period.setSingleShot(true);
  QObject::connect(&grace_period, &QTimer::timeout, [&]() {
    result = 0;
    loop.quit();
  });

  QObject::connect(app->player(), &PlayerInterface::Playing, [&]() {
    qLog(Info) << "Playback started, waiting to confirm it doesn't "
                  "immediately error out";
    grace_period.start(3000);
  });
  QObject::connect(app->player(), &PlayerInterface::Error,
                   [&](const QString& message) {
                     qLog(Error) << "Playback error:" << message;
                     result = 1;
                     loop.quit();
                   });

  // Failures before playback ever starts - an unreachable URL, a missing TLS
  // backend, an unparseable stream - surface as PlaylistManager::Error rather
  // than PlayerInterface::Error, which only ever fires once the engine is
  // running. Without this the harness sat out its whole timeout and reported a
  // misleading "timed out" for what was really an immediate load error.
  QObject::connect(app->playlist_manager(), &PlaylistManagerInterface::Error,
                   [&](const QString& message) {
                     qLog(Error) << "Load error:" << message;
                     result = 1;
                     loop.quit();
                   });

  app->playlist_manager()->InsertUrls(app->playlist_manager()->current_id(),
                                      options.urls(), -1,
                                      /*play_now=*/true, /*enqueue=*/false);

  loop.exec();
  return result;
}

}  // namespace

int main(int argc, char* argv[]) {
#ifdef Q_OS_DARWIN
  // Do Mac specific startup to get media keys working.
  // This must go before QApplication initialisation.
  mac::MacMain();
#endif

  // Name the threads crash reports show.  On Linux the main thread already
  // carries the program's name, which tools like pkill and top look for.
#ifndef Q_OS_LINUX
  Utilities::SetCurrentThreadName("Main");
#endif
  QThreadPool::globalInstance()->setObjectName("Global pool");

  QCoreApplication::setApplicationName("Clementine");
  QCoreApplication::setApplicationVersion(CLEMENTINE_VERSION_DISPLAY);
  QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
  QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
  QCoreApplication::setOrganizationName("Clementine");
  QCoreApplication::setOrganizationDomain("clementine-player.org");

// This makes us show up nicely in gnome-volume-control
#if !GLIB_CHECK_VERSION(2, 36, 0)
  g_type_init();  // Deprecated in glib 2.36.0
#endif
  g_set_application_name(QCoreApplication::applicationName().toLocal8Bit());

  RegisterMetaTypes();

  // Initialise logging.  Log levels are set after the commandline options are
  // parsed below.
  logging::Init();
  g_log_set_default_handler(reinterpret_cast<GLogFunc>(&logging::GLog),
                            nullptr);

  CommandlineOptions options(argc, argv);

  {
    // Only start a core application now so we can check if there's another
    // Clementine running without needing an X server.
    // This MUST be done before parsing the commandline options so QTextCodec
    // gets the right system locale for filenames.
    QtSingleCoreApplication a(argc, argv);
    CheckPortable();

    // Parse commandline options - need to do this before starting the
    // full QApplication so it works without an X server
    if (!options.Parse()) return 1;
    logging::SetLevels(options.log_levels());
    NetworkRemote::SetRemoteName(options.remote_name());
    NetworkRemote::SetMediaSyncEnabled(options.media_sync());
    NetworkRemote::SetEncryptionEnabled(options.remote_encryption());
    SyncedLyricsView::SetKaraokeEnabled(options.karaoke());

    if (a.isRunning()) {
      // Its options would go to the running one, which ignores them.
      if (!options.screenshots_dir().isEmpty()) {
        qLog(Error) << "Can't take screenshots while Clementine is running";
        return 1;
      }
      if (options.is_empty()) {
        qLog(Info)
            << "Clementine is already running - activating existing window";
      }

      QByteArray serializedOptions = options.Serialize();
      if (a.sendMessage(serializedOptions, 5000)) {
        qLog(Info) << "Options found, sent message to running instance";
        return 0;
      }
      // Couldn't send the message so start anyway
    }
  }

  // Started once we know this is the only instance, and after CheckPortable()
  // so reports go in the right directory.
  CrashReporting crash_reporting;

  // Output the version, so when people attach log output to bug reports they
  // don't have to tell us which version they're using.
  qLog(Info) << "Clementine" << CLEMENTINE_VERSION_DISPLAY;

  // Seed the random number generators.
  time_t t = time(nullptr);
  // rand is still used in 3rdParty
  srand(t);
#if (QT_VERSION < QT_VERSION_CHECK(5, 10, 0))
  // Deprecated in 1.15. Starting in 5.10, QRandomGenerator::global provides a
  // securely seeded PRNG.
  qsrand(t);
#endif

  IncreaseFDLimit();

  // Qt builds the top-level window's backing store from the default surface
  // format; left unset it picks the platform default, which on EGL is OpenGL
  // ES, and a QOpenGLWidget is then never composited into the window. Setting
  // the format on the widget alone isn't enough, and this must happen before
  // QApplication exists. No alpha, or the desktop shows through.
  QSurfaceFormat surface_format;
  surface_format.setRenderableType(QSurfaceFormat::OpenGL);
  surface_format.setVersion(3, 3);
  surface_format.setProfile(QSurfaceFormat::CoreProfile);
  surface_format.setAlphaBufferSize(0);
  QSurfaceFormat::setDefaultFormat(surface_format);

  // Set the name of the app desktop file as per the freedesktop specifications
  // This is needed on Wayland for the main window to show the correct icon.
  // Before the application is made: Qt registers the app with the desktop
  // portal under this name then, and the portal only takes one name per
  // connection, so setting it later fails ("Connection already associated
  // with an application ID").
  QGuiApplication::setDesktopFileName("org.clementine_player.Clementine");

  WaylandSession wayland_session(argc, argv);
  QtSingleApplication a(wayland_session.argc(), wayland_session.argv());
  wayland_session.Save();

  // Now that Qt has read its logging rules.
  logging::MentionDisabledDebug();

  strict_mode::StartIfEnabled();

  LastFmWs::api_key = LastFMService::kApiKey;
  LastFmWs::shared_secret = LastFMService::kSecret;
  LastFmWs::SetNetworkAccessManager(new NetworkAccessManager);

  // A bug in Qt means the wheel_scroll_lines setting gets ignored and replaced
  // with the default value of 3 in QApplicationPrivate::initialize.
  {
    QSettings qt_settings(QSettings::UserScope, "Trolltech");
    qt_settings.beginGroup("Qt");
    QApplication::setWheelScrollLines(
        qt_settings.value("wheelScrollLines", QApplication::wheelScrollLines())
            .toInt());
  }

#if defined(Q_OS_DARWIN) && defined(USE_BUNDLE)
  qLog(Debug) << "Looking for resources in" +
                     QCoreApplication::applicationDirPath() + "/" +
                     USE_BUNDLE_DIR;
  QCoreApplication::setLibraryPaths(QStringList()
                                    << QCoreApplication::applicationDirPath() +
                                           "/" + USE_BUNDLE_DIR);
#endif

  a.setQuitOnLastWindowClosed(false);
  // Do this check again because another instance might have started by now
  if (a.isRunning() &&
      a.sendMessage(QString::fromLatin1(options.Serialize()), 5000)) {
    return 0;
  }

#ifndef Q_OS_DARWIN
  // Gnome on Ubuntu has menu icons disabled by default.  I think that's a bad
  // idea, and makes some menus in Clementine look confusing.
  QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, false);
#else
  QCoreApplication::setAttribute(Qt::AA_DontShowIconsInMenus, true);
#endif

  SetGstreamerEnvironment();

// Set the permissions on the config file on Unix - it can contain passwords
// for internet services so it's important that other users can't read it.
// On Windows these are stored in the registry instead.
#ifdef Q_OS_UNIX
  {
    QSettings s;

    // Create the file if it doesn't exist already
    if (!QFile::exists(s.fileName())) {
      QFile file(s.fileName());
      (void)file.open(QIODevice::WriteOnly);
    }

    // Set -rw-------
    QFile::setPermissions(s.fileName(), QFile::ReadOwner | QFile::WriteOwner);
  }
#endif

  // Resources
  Q_INIT_RESOURCE(data);
#ifdef HAVE_TRANSLATIONS
  Q_INIT_RESOURCE(translations);
#endif

  // Has the user forced a different language?
  QString override_language = options.language();
  if (override_language.isEmpty()) {
    QSettings s;
    s.beginGroup("General");
    override_language = s.value("language").toString();
  }

  const QString language = override_language.isEmpty()
                               ? Utilities::SystemLanguageName()
                               : override_language;

  // Translations
  LoadTranslation("qt", QLibraryInfo::location(QLibraryInfo::TranslationsPath),
                  language);
  LoadTranslation("clementine", ":/translations", language);
  LoadTranslation("clementine", a.applicationDirPath(), language);
  LoadTranslation("clementine", QDir::currentPath(), language);

  // Icons
  IconLoader::Init();

  // This is a nasty hack to ensure that everything in libprotobuf is
  // initialised in the main thread.  It fixes issue 3265 but nobody knows why.
  // Don't remove this unless you can reproduce the error that it fixes.
  ParseAProto();
  (void)QtConcurrent::run(&ParseAProto);

  Application app;
  QObject::connect(&a, SIGNAL(aboutToQuit()), &app, SLOT(SaveSettings_()));
  app.set_language_name(language);

  // Apply the theme before any widgets exist. Qt bakes the palette into
  // stylesheet-styled widgets when it polishes them, and a widget that isn't
  // in the main window's hierarchy never gets re-polished when the application
  // palette changes later - the library and icecast filter boxes are built as
  // top-level widgets, so doing this after they were constructed left them
  // with black-on-dark text. The system palette has to be recorded first,
  // while it's still what Qt handed us, so Appearance can go back to it.
  const_cast<QPalette&>(Appearance::kDefaultPalette) = QApplication::palette();
  const bool screenshots = !options.screenshots_dir().isEmpty();
  if (screenshots) {
    // Each theme from the start, as people see it, rather than switching.
    app.appearance()->SetThemeMode(options.screenshot_theme() == "dark"
                                       ? Appearance::ThemeMode_Dark
                                       : Appearance::ThemeMode_Light);
  } else {
    app.appearance()->LoadUserTheme();
  }

  if (options.play_and_exit_timeout_secs() > 0) {
    return RunPlayAndExit(&app, options);
  }

  // Network proxy
  QNetworkProxyFactory::setApplicationProxyFactory(
      NetworkProxyFactory::Instance());

#ifdef Q_OS_LINUX
  // In 11.04 Ubuntu decided that the system tray should be reserved for certain
  // whitelisted applications.  Clementine will override this setting and insert
  // itself into the list of whitelisted apps.
  UbuntuUnityHack hack;
#endif  // Q_OS_LINUX

  // Create the tray icon and OSD
  std::unique_ptr<SystemTrayIcon> tray_icon(
      SystemTrayIcon::CreateSystemTrayIcon());
  OSD osd(tray_icon.get(), &app);

#ifdef HAVE_DBUS
  mpris::Mpris mpris(&app);
#endif
#ifdef Q_OS_WIN32
  WindowsMediaControls media_controls(&app);
#endif
#ifdef Q_OS_DARWIN
  MacMediaControls media_controls(&app);
#endif

  if (screenshots) ScreenshotTaker::UseSilentSink();

  // Window
  MainWindow w(&app, tray_icon.get(), &osd, options);
#ifdef Q_OS_DARWIN
  mac::EnableFullScreen(w);
#endif  // Q_OS_DARWIN
#ifdef HAVE_DBUS
  QObject::connect(&mpris, SIGNAL(RaiseMainWindow()), &w, SLOT(Raise()));
#endif
  QObject::connect(&a, SIGNAL(messageReceived(QString)), &w,
                   SLOT(CommandlineOptionsReceived(QString)));

  // Use a queued connection so the invokation occurs after the application
  // loop starts.
  QMetaObject::invokeMethod(&app, "Starting", Qt::QueuedConnection);

  std::unique_ptr<ScreenshotTaker> screenshot_taker;
  if (screenshots) {
    screenshot_taker.reset(new ScreenshotTaker(
        &app, &w, options.screenshots_dir(), options.urls()));
    QMetaObject::invokeMethod(screenshot_taker.get(), "Run",
                              Qt::QueuedConnection);
  }

  if (!screenshots) {
    const bool crash = options.crash();
    QTimer::singleShot(0, &w, [&w, crash]() {
      CrashReporting::AskToSendPendingReports(&w);
      // After asking, so the crash doesn't happen with the question still open.
      if (crash) CrashReporting::CrashForTesting();
    });
  }

  int ret = a.exec();

  return ret;
}
