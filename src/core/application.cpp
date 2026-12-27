/* This file is part of Clementine.
   Copyright 2012-2013, Andreas <asfa194@gmail.com>
   Copyright 2012, David Sansome <me@davidsansome.com>
   Copyright 2012, Marti Raudsepp <marti@juffo.org>
   Copyright 2012, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2013, Arnaud Bienner <arnaud.bienner@gmail.com>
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

#include "application.h"

#include <QSemaphore>
#include <QSettings>
#include <QTimer>
#include <memory>

#include "config.h"
#include "core/appearance.h"
#include "core/database.h"
#include "core/lazy.h"
#include "core/player.h"
#include "core/sleepinhibitor.h"
#include "core/tagreaderclient.h"
#include "core/taskmanager.h"
#include "covers/albumcoverloader.h"
#include "covers/coverproviders.h"
#include "covers/currentartloader.h"
#include "covers/discogscoverprovider.h"
#include "covers/lastfmcoverprovider.h"
#include "covers/musicbrainzcoverprovider.h"
#include "devices/devicemanager.h"
#include "engines/enginerouter.h"
#include "globalsearch/globalsearch.h"
#include "internet/core/internetmodel.h"
#include "internet/core/scrobbler.h"
#include "internet/lastfm/lastfmservice.h"
#include "internet/listenbrainz/listenbrainzservice.h"
#include "internet/podcasts/gpoddersync.h"
#include "internet/podcasts/podcastbackend.h"
#include "internet/podcasts/podcastdeleter.h"
#include "internet/podcasts/podcastdownloader.h"
#include "internet/podcasts/podcastupdater.h"
#include "library/library.h"
#include "library/librarybackend.h"
#include "moodbar/moodbarcontroller.h"
#include "moodbar/moodbarloader.h"
#include "networkremote/networkremote.h"
#include "networkremote/networkremotehelper.h"
#include "networkremote/streaming/rendererregistry.h"
#include "playlist/asyncsongloads.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistmanager.h"
#include "ui/splash.h"

#ifdef HAVE_MOODBAR
#include "moodbar/moodbarcontroller.h"
#include "moodbar/moodbarloader.h"
#endif

bool Application::kIsPortable = false;
const char* Application::kLegacyPortableDataDir = "data";
const char* Application::kDefaultPortableDataDir = "clementine-data";
const char* Application::kPortableDataDir = nullptr;
const char* Application::kDebugFeaturesKey = "CLEMENTINE_DEBUG";
const QStringList Application::kDefaultMusicExtensionsAllowedRemotely = {
    "aac", "alac", "flac", "m3u", "m4a", "mp3", "ogg", "wav", "wmv"};

// Use CLEMENTINE_DEBUG=1 to enable debug features.
bool Application::DebugFeaturesEnabled() {
  QString showConsole =
      QProcessEnvironment::systemEnvironment().value(kDebugFeaturesKey, "0");
  return (showConsole == "1");
}

class ApplicationImpl {
 public:
  ApplicationImpl(Application* app)
      : settings_timer_(app),
        tag_reader_client_([=]() {
          TagReaderClient* client = new TagReaderClient(app);
          app->MoveToNewThread(client);
          // Deliberately not Start()ed here - that spawns the worker
          // processes, and they must not be forked while gstreamer is
          // spawning gst-plugin-scanner. Player::Init() starts them once
          // gstreamer says it's done.
          return client;
        }),
        database_([=]() {
          Database* db = new Database(app, app);
          app->MoveToNewThread(db);
          DoInAMinuteOrSo(db, SLOT(DoBackup()));
          return db;
        }),
        album_cover_loader_([=]() {
          AlbumCoverLoader* loader = new AlbumCoverLoader(app);
          app->MoveToNewThread(loader);
          return loader;
        }),
        playlist_backend_([=, this]() {
          PlaylistBackend* backend = new PlaylistBackend(app, app);
          app->MoveToThread(backend, database_->thread());
          return backend;
        }),
        podcast_backend_([=, this]() {
          PodcastBackend* backend = new PodcastBackend(app, app);
          app->MoveToThread(backend, database_->thread());
          return backend;
        }),
        appearance_([=]() { return new Appearance(app); }),
        cover_providers_([=]() {
          CoverProviders* cover_providers = new CoverProviders(app);
          // Initialize the repository of cover providers.
          cover_providers->AddProvider(new MusicbrainzCoverProvider);
          cover_providers->AddProvider(new DiscogsCoverProvider);
          cover_providers->AddProvider(new LastFmCoverProvider(app));
          return cover_providers;
        }),
        task_manager_([=]() { return new TaskManager(app); }),
        sleep_inhibitor_([=]() {
          SleepInhibitor* inhibitor = new SleepInhibitor(app);
          QObject::connect(app, SIGNAL(SettingsChanged()), inhibitor,
                           SLOT(ReloadSettings()));
          return inhibitor;
        }),
        player_([=]() { return new Player(app, app); }),
        playlist_manager_([=]() { return new PlaylistManager(app); }),
        current_art_loader_([=]() { return new CurrentArtLoader(app, app); }),
        global_search_([=]() { return new GlobalSearch(app, app); }),
        internet_model_([=]() { return new InternetModel(app, app); }),
        library_([=]() { return new Library(app, app); }),
        device_manager_([=]() { return new DeviceManager(app, app); }),
        podcast_updater_([=]() { return new PodcastUpdater(app, app); }),
        podcast_deleter_([=]() {
          PodcastDeleter* deleter = new PodcastDeleter(app, app);
          app->MoveToNewThread(deleter);
          return deleter;
        }),
        podcast_downloader_([=]() { return new PodcastDownloader(app, app); }),
        gpodder_sync_([=]() { return new GPodderSync(app, app); }),
        moodbar_loader_([=]() {
#ifdef HAVE_MOODBAR
          return new MoodbarLoader(app, app);
#else
          return nullptr;
#endif
        }),
        moodbar_controller_([=]() {
#ifdef HAVE_MOODBAR
          return new MoodbarController(app, app);
#else
          return nullptr;
#endif
        }),
        // Since NetworkRemote is moved to a different thread and creates
        // timers there, it should also be deleted on that thread.
        network_remote_(
            [=]() {
              NetworkRemote* remote = new NetworkRemote(app);
              app->MoveToNewThread(remote);
              return remote;
            },
            [=](NetworkRemote* remote) { remote->deleteLater(); }),
        network_remote_helper_([=]() { return new NetworkRemoteHelper(app); }),
        renderer_registry_([=]() -> RendererRegistry* {
          EngineRouter* router =
              qobject_cast<EngineRouter*>(app->player()->engine());
          if (!router) return nullptr;
          return new RendererRegistry(app, router);
        }),
        scrobbler_([=]() { return new LastFMService(app, app); }),
        listenbrainz_([=]() { return new ListenBrainzService(app, app); }) {
  }

  QTimer settings_timer_;
  QSettings settings_;

  Lazy<TagReaderClient> tag_reader_client_;
  Lazy<Database> database_;
  Lazy<AlbumCoverLoader> album_cover_loader_;
  Lazy<PlaylistBackend> playlist_backend_;
  Lazy<PodcastBackend> podcast_backend_;
  Lazy<Appearance> appearance_;
  Lazy<CoverProviders> cover_providers_;
  Lazy<TaskManager> task_manager_;
  // Before everything that takes a hold on it, so it's deleted after them:
  // a hold released after the inhibitor has gone uses it after it's freed.
  Lazy<SleepInhibitor> sleep_inhibitor_;
  Lazy<Player> player_;
  Lazy<PlaylistManager> playlist_manager_;
  Lazy<CurrentArtLoader> current_art_loader_;
  Lazy<GlobalSearch> global_search_;
  Lazy<InternetModel> internet_model_;
  Lazy<Library> library_;
  Lazy<DeviceManager> device_manager_;
  Lazy<PodcastUpdater> podcast_updater_;
  Lazy<PodcastDeleter> podcast_deleter_;
  Lazy<PodcastDownloader> podcast_downloader_;
  Lazy<GPodderSync> gpodder_sync_;
  Lazy<MoodbarLoader> moodbar_loader_;
  Lazy<MoodbarController> moodbar_controller_;
  Lazy<NetworkRemote> network_remote_;
  Lazy<NetworkRemoteHelper> network_remote_helper_;
  // After the Player, so it's deleted first: its outputs are the router's.
  Lazy<RendererRegistry> renderer_registry_;
  Lazy<Scrobbler> scrobbler_;
  Lazy<ListenBrainzService> listenbrainz_;
  // Last, so it's deleted first, before the library and the tag reader that
  // the loads use.
  AsyncSongLoads async_song_loads_;
};

Application::Application(QObject* parent)
    : QObject(parent), p_(new ApplicationImpl(this)) {
  setObjectName("Clementine Application");

  // Show the splash
  splash_.reset(new Splash());
  splash_->show();
  QCoreApplication::processEvents();

  // This must be before library_->Init();
  // In the constructor the helper waits for the signal
  // PlaylistManagerInitialized
  // to start the remote. Without the playlist manager clementine can
  // crash when a client connects before the manager is initialized!
  network_remote_helper();
  library()->Init();

  // TODO(John Maguire): Make this not a weird singleton.
  tag_reader_client();

  // Now rather than when something first needs it, so "While Clementine is
  // open" keeps the computer awake from the start.
  sleep_inhibitor();

  p_->settings_timer_.setInterval(1000);
  p_->settings_timer_.setSingleShot(true);
  connect(&(p_->settings_timer_), SIGNAL(timeout()), SLOT(SaveSettings_()));
}

Application::~Application() {
  // Loads adding songs to playlists read the library and tags on other
  // threads; stop them before anything they use is torn down.
  p_->async_song_loads_.StopAndWait();

  // It's important that the device manager is deleted before the database.
  // Deleting the database deletes all objects that have been created in its
  // thread, including some device library backends.
  p_->device_manager_.reset();

  // A library scan waits for the tag reader, which can't answer once its
  // thread has stopped, so the scan has to stop first.
  if (p_->library_) p_->library_->StopWatcher();

  // NetworkRemote lives on its own thread and its Lazy deleter uses
  // deleteLater(); destroy it while that thread's event loop is still running.
  if (p_->network_remote_) {
    NetworkRemote* remote = p_->network_remote_.get();
    QThread* remote_thread = remote->thread();
    if (remote_thread && remote_thread != QThread::currentThread()) {
      auto destroyed = std::make_shared<QSemaphore>(0);
      // Connect with DirectConnection because this thread blocks in tryAcquire.
      // Watch both destroyed and finished so an early thread exit cannot hang.
      QObject::connect(
          remote, &QObject::destroyed, remote,
          [destroyed]() { destroyed->release(); }, Qt::DirectConnection);
      QObject::connect(
          remote_thread, &QThread::finished, remote_thread,
          [destroyed]() { destroyed->release(); }, Qt::DirectConnection);
      if (remote_thread->isRunning()) {
        p_->network_remote_.reset();
        // Wait until NetworkRemote is destroyed (or its thread exits) before
        // quitting threads and destroying Application members like
        // renderer_registry_.
        while (!destroyed->tryAcquire(1, 5000)) {
          if (!remote_thread->isRunning()) break;
          qLog(Warning) << "Still waiting for NetworkRemote thread shutdown";
        }
      } else {
        p_->network_remote_.reset();
      }
      // NetworkRemote's queued Shutdown() calls (and their deleteLater())
      // cannot run on the main loop during ~Application(); delete the
      // bridges directly now that NetworkRemote has stopped posting to them.
      const QList<RemoteBridge*> bridges =
          findChildren<RemoteBridge*>(QString(), Qt::FindDirectChildrenOnly);
      for (RemoteBridge* bridge : bridges) {
        delete bridge;
      }
    } else {
      p_->network_remote_.reset();
    }
  }

  for (QThread* thread : threads_) {
    thread->quit();
  }

  for (QThread* thread : threads_) {
    thread->wait();
  }

  // ApplicationImpl's members are deleted in the reverse of the order they're
  // declared in, so that each one can still use those declared before it,
  // through Application's accessors, while it's deleted. unique_ptr clears p_
  // before it deletes what p_ points to, which would make those accessors read
  // through nullptr. So delete the members while p_ still points to them.
  delete p_.get();
  (void)p_.release();
}

void Application::MoveToNewThread(QObject* object) {
  QThread* thread = new QThread(this);
  const QString name = object->objectName().isEmpty()
                           ? object->metaObject()->className()
                           : object->objectName();
  thread->setObjectName(name + " thread");

  MoveToThread(object, thread);

  thread->start();
  threads_ << thread;
}

void Application::MoveToThread(QObject* object, QThread* thread) {
  object->setParent(nullptr);
  object->moveToThread(thread);
}

void Application::AddError(const QString& message) { emit ErrorAdded(message); }

void Application::Starting() {
  qLog(Debug) << "Application starting";

  // Hide the splash
  if (splash_) {
    splash_.reset();
  }
}

QString Application::language_without_region() const {
  const int underscore = language_name_.indexOf('_');
  if (underscore != -1) {
    return language_name_.left(underscore);
  }
  return language_name_;
}

void Application::SaveSettings_() { emit SaveSettings(&(p_->settings_)); }

void Application::ReloadSettings() { emit SettingsChanged(); }

void Application::OpenSettingsDialogAtPage(SettingsDialog::Page page) {
  emit SettingsDialogRequested(page);
}

AlbumCoverLoader* Application::album_cover_loader() const {
  return p_->album_cover_loader_.get();
}

Appearance* Application::appearance() const { return p_->appearance_.get(); }

CoverProviders* Application::cover_providers() const {
  return p_->cover_providers_.get();
}

CurrentArtLoader* Application::current_art_loader() const {
  return p_->current_art_loader_.get();
}

Database* Application::database() const { return p_->database_.get(); }

DeviceManager* Application::device_manager() const {
  return p_->device_manager_.get();
}

GlobalSearch* Application::global_search() const {
  return p_->global_search_.get();
}

GPodderSync* Application::gpodder_sync() const {
  return p_->gpodder_sync_.get();
}

InternetModel* Application::internet_model() const {
  return p_->internet_model_.get();
}

Library* Application::library() const { return p_->library_.get(); }

LibraryBackend* Application::library_backend() const {
  return library()->backend();
}

LibraryDirectoryModel* Application::directory_model() const {
  return library()->directory_model();
}

LibraryModel* Application::library_model() const { return library()->model(); }

MoodbarController* Application::moodbar_controller() const {
  return p_->moodbar_controller_.get();
}

MoodbarLoader* Application::moodbar_loader() const {
  return p_->moodbar_loader_.get();
}

NetworkRemoteHelper* Application::network_remote_helper() const {
  return p_->network_remote_helper_.get();
}

NetworkRemote* Application::network_remote() const {
  return p_->network_remote_.get();
}

Player* Application::player() const { return p_->player_.get(); }

RendererRegistry* Application::renderer_registry() const {
  return p_->renderer_registry_.get();
}

PlaylistBackend* Application::playlist_backend() const {
  return p_->playlist_backend_.get();
}

PlaylistManager* Application::playlist_manager() const {
  return p_->playlist_manager_.get();
}

PodcastBackend* Application::podcast_backend() const {
  return p_->podcast_backend_.get();
}

PodcastDeleter* Application::podcast_deleter() const {
  return p_->podcast_deleter_.get();
}

PodcastDownloader* Application::podcast_downloader() const {
  return p_->podcast_downloader_.get();
}

PodcastUpdater* Application::podcast_updater() const {
  return p_->podcast_updater_.get();
}

ListenBrainzService* Application::listenbrainz() const {
  return p_->listenbrainz_.get();
}
Scrobbler* Application::scrobbler() const { return p_->scrobbler_.get(); }

SleepInhibitor* Application::sleep_inhibitor() const {
  return p_->sleep_inhibitor_.get();
}

TagReaderClient* Application::tag_reader_client() const {
  return p_->tag_reader_client_.get();
}

AsyncSongLoads* Application::async_song_loads() const {
  return &p_->async_song_loads_;
}

TaskManager* Application::task_manager() const {
  return p_->task_manager_.get();
}

void Application::DirtySettings() { p_->settings_timer_.start(); }
