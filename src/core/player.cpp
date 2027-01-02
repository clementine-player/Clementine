/* This file is part of Clementine.
   Copyright 2009-2012, David Sansome <me@davidsansome.com>
   Copyright 2010-2011, 2014, Arnaud Bienner <arnaud.bienner@gmail.com>
   Copyright 2010-2012, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2011, Paweł Bara <keirangtp@gmail.com>
   Copyright 2011, Andrea Decorte <adecorte@gmail.com>
   Copyright 2012, Anand <anandtp@live.in>
   Copyright 2012, Arash Abedinzadeh <arash.abedinzadeh@gmail.com>
   Copyright 2013, Andreas <asfa194@gmail.com>
   Copyright 2013, Kevin Cox <kevincox.ca@gmail.com>
   Copyright 2014, Mark Furneaux <mark@romaco.ca>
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

#include "player.h"

#include <QSettings>
#include <QSortFilterProxyModel>
#include <QtConcurrentRun>
#include <QtDebug>
#include <memory>

#include "config.h"
#include "core/application.h"
#include "core/breadcrumbs.h"
#include "core/logging.h"
#include "core/tagreaderclient.h"
#include "core/urlhandler.h"
#include "engines/enginebase.h"
#include "engines/enginerouter.h"
#include "engines/gstengine.h"
#include "internet/lastfm/lastfmservice.h"
#include "internet/listenbrainz/listenbrainzservice.h"
#include "library/librarybackend.h"
#include "playlist/playlist.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"

using std::shared_ptr;

const char* Player::kSettingsGroup = "Player";

namespace {

EngineBase* CreateEngine(Application* app) {
  // Remote playback routes the engine between outputs; see EngineRouter.
  return new EngineRouter(new GstEngine(app));
}

}  // namespace

Player::Player(Application* app, QObject* parent)
    : PlayerInterface(parent),
      app_(app),
      lastfm_(nullptr),
      listenbrainz_(nullptr),
      engine_(CreateEngine(app_)),
      stream_change_type_(Engine::First),
      last_state_(Engine::Empty),
      nb_errors_received_(0),
      sleep_hold_activity_(SleepInhibitor::Activity::LocalPlayback),
      volume_before_mute_(50),
      last_pressed_previous_(QDateTime::currentDateTime()),
      menu_previousmode_(PreviousBehaviour_DontRestart),
      seek_step_sec_(10) {
  settings_.beginGroup("Player");

  SetVolume(settings_.value("volume", 50).toInt());

  connect(engine_.get(), SIGNAL(Error(QString)), SIGNAL(Error(QString)));

  connect(engine_.get(), SIGNAL(ValidMediaRequested(MediaPlaybackRequest)),
          SLOT(ValidMediaRequested(MediaPlaybackRequest)));
  connect(engine_.get(), SIGNAL(InvalidMediaRequested(MediaPlaybackRequest)),
          SLOT(InvalidMediaRequested(MediaPlaybackRequest)));
}

Player::~Player() {}

GstEngine* Player::gst_engine() const {
  if (EngineRouter* router = qobject_cast<EngineRouter*>(engine_.get())) {
    return router->local_engine();
  }
  return qobject_cast<GstEngine*>(engine_.get());
}

void Player::EngineInitialised() {
  // Starting the tagreader pool forks a worker process per thread. Doing that
  // while gstreamer is spawning gst-plugin-scanner lets a worker inherit the
  // scanner's status pipe, which isn't close-on-exec; because the workers are
  // long-lived the parent's read() on that pipe then never reaches EOF and
  // gst_init() never returns. Waiting until gstreamer has finished means the
  // two spawning phases can't overlap. Messages queue in WorkerPool until the
  // workers connect, so nothing is lost by starting late.
  app_->tag_reader_client()->Start();
}

void Player::Init() {
  // Connect before Init() starts the asynchronous initialisation, otherwise a
  // fast init could finish before we are listening and the tagreader workers
  // would never be started at all.
  connect(engine_.get(), SIGNAL(Initialised()), SLOT(EngineInitialised()));

  if (!engine_->Init()) qFatal("Error initialising audio engine");

  connect(engine_.get(), SIGNAL(StateChanged(Engine::State)),
          SLOT(EngineStateChanged(Engine::State)));
  connect(engine_.get(), SIGNAL(TrackAboutToEnd()), SLOT(TrackAboutToEnd()));
  connect(engine_.get(), SIGNAL(TrackEnded()), SLOT(TrackEnded()));
  // Such as a Sonos's, from its own app: the slider follows.
  connect(engine_.get(), SIGNAL(OutputVolumeChanged(int)),
          SLOT(SetVolume(int)));
  connect(engine_.get(), SIGNAL(MetaData(Engine::SimpleMetaBundle)),
          SLOT(EngineMetadataReceived(Engine::SimpleMetaBundle)));
  if (EngineRouter* router = qobject_cast<EngineRouter*>(engine_.get())) {
    // Moving to another output can change which setting applies.
    connect(router, SIGNAL(OutputsChanged()), SLOT(UpdateSleepHold()));
  }

  engine_->SetVolume(settings_.value("volume", 50).toInt());

  ReloadSettings();

  lastfm_ = app_->scrobbler();
  listenbrainz_ = app_->listenbrainz();
}

void Player::ReloadSettings() {
  QSettings s;
  s.beginGroup(kSettingsGroup);

  menu_previousmode_ = PreviousBehaviour(
      s.value("menu_previousmode", PreviousBehaviour_DontRestart).toInt());

  seek_step_sec_ = s.value("seek_step_sec", 10).toInt();

  s.endGroup();

  engine_->ReloadSettings();
}

void Player::HandleLoadResult(const UrlHandler::LoadResult& result) {
  // Empty URLs could otherwise match a cleared loading_async_ or
  // preloading_async_.
  if (result.original_url_.isEmpty()) return;

  // Might've been an async load, so check we're still on the same item
  shared_ptr<PlaylistItem> item =
      app_->playlist_manager()->active()->current_item();
  if (item && item->Url() == result.original_url_) {
    // If this track became current before its preload callback arrived, clear
    // the preload marker so it isn't handled again below.
    if (result.original_url_ == preloading_async_) {
      preloading_async_ = QUrl();
    }

    switch (result.type_) {
      case UrlHandler::LoadResult::NoMoreTracks:
        qLog(Debug) << "URL handler for" << result.original_url_
                    << "said no more tracks";

        loading_async_ = QUrl();
        NextItem(stream_change_type_);
        break;

      case UrlHandler::LoadResult::TrackAvailable: {
        // The media URL may contain an auth token.
        qLog(Debug) << "URL handler for" << result.original_url_ << "returned"
                    << result.media_url_.toString(QUrl::RemoveQuery)
                    << "(query removed)";

        // If there was no length info in song's metadata, use the one provided
        // by URL handler, if there is one
        if (item->Metadata().length_nanosec() <= 0 &&
            result.length_nanosec_ != -1) {
          Song song = item->Metadata();
          song.set_length_nanosec(result.length_nanosec_);
          item->SetTemporaryMetadata(song);
          app_->playlist_manager()->active()->InformOfCurrentSongChange();
        }
        MediaPlaybackRequest req(result.original_url_, result.media_url_);
        if (!result.auth_header_.isEmpty())
          req.headers_["Authorization"] = result.auth_header_;
        engine_->Play(req, stream_change_type_, item->Metadata().has_cue(),
                      item->Metadata().beginning_nanosec(),
                      item->Metadata().end_nanosec());

        current_item_ = item;
        loading_async_ = QUrl();
        break;
      }

      case UrlHandler::LoadResult::WillLoadAsynchronously:
        qLog(Debug) << "URL handler for" << result.original_url_
                    << "is loading asynchronously";

        // We'll get called again later with either NoMoreTracks or
        // TrackAvailable
        loading_async_ = result.original_url_;
        break;

      case UrlHandler::LoadResult::Error:
        qLog(Debug) << "URL handler error for" << result.original_url_;
        nb_errors_received_++;
        loading_async_ = QUrl();
        HandleInvalidItem(result.original_url_);
        break;
    }
    return;
  }

  if (result.original_url_ == preloading_async_) {
    // Result arrived while the previous track is still playing; forward it to
    // StartPreloading only if next_row still points to the same URL.
    preloading_async_ = QUrl();
    if (result.type_ == UrlHandler::LoadResult::TrackAvailable) {
      const int next_row = app_->playlist_manager()->active()->next_row();
      if (next_row != -1) {
        PlaylistItemPtr next_item =
            app_->playlist_manager()->active()->item_at(next_row);
        if (next_item && next_item->Url() == result.original_url_) {
          MediaPlaybackRequest req(result.original_url_, result.media_url_);
          // Preserve auth headers for gapless playback of authenticated URLs.
          if (!result.auth_header_.isEmpty())
            req.headers_["Authorization"] = result.auth_header_;
          engine_->StartPreloading(req, next_item->Metadata().has_cue(),
                                   next_item->Metadata().beginning_nanosec(),
                                   next_item->Metadata().end_nanosec());
        }
      }
    }
    return;
  }

  if (!item) {
    // Clear stale async state if playback stopped while loading.
    loading_async_ = QUrl();
  }
}

void Player::Next() { NextInternal(Engine::Manual); }

void Player::NextAlbum() {
  NextInternal(Engine::Manual, NextTrackOrAlbumSelected::SelectNextAlbum);
}

void Player::NextInternal(Engine::TrackChangeFlags change,
                          NextTrackOrAlbumSelected NextTrackOrAlbum) {
  if (HandleStopAfter()) return;

  if (app_->playlist_manager()->active()->current_item()) {
    const QUrl url = app_->playlist_manager()->active()->current_item()->Url();

    if (url_handlers_.contains(url.scheme())) {
      // The next track is already being loaded
      if (url == loading_async_) return;

      stream_change_type_ = change;
      HandleLoadResult(url_handlers_[url.scheme()]->LoadNext(url));
      return;
    }
  }

  NextItem(change, NextTrackOrAlbum);
}

void Player::NextItem(Engine::TrackChangeFlags change,
                      NextTrackOrAlbumSelected NextTrackOrAlbum) {
  Playlist* active_playlist = app_->playlist_manager()->active();

  // If we received too many errors in auto change, with repeat enabled, we stop
  if (change == Engine::Auto) {
    const PlaylistSequence::RepeatMode repeat_mode =
        active_playlist->sequence()->repeat_mode();
    if (repeat_mode != PlaylistSequence::Repeat_Off) {
      if ((repeat_mode == PlaylistSequence::Repeat_Track &&
           nb_errors_received_ >= 3) ||
          (nb_errors_received_ >=
           app_->playlist_manager()->active()->proxy()->rowCount())) {
        // We received too many "Error" state changes: probably looping over a
        // playlist which contains only unavailable elements: stop now.
        nb_errors_received_ = 0;
        Stop();
        return;
      }
    }
  }

  // Manual track changes override "Repeat track"
  const bool ignore_repeat_track = change & Engine::Manual;

  int i = active_playlist->current_row();
  if (NextTrackOrAlbum == SelectNextAlbum && i != -1) {
    if (active_playlist->sequence()->repeat_mode() !=
        PlaylistSequence::Repeat_Track) {
      int original_index = i;
      QString album = active_playlist->current_item_metadata().album();

      i = active_playlist->next_row(ignore_repeat_track);
      while (i != -1 &&
             active_playlist->item_at(i)->Metadata().album() == album &&
             i != original_index) {
        active_playlist->set_current_row(i, true);
        i = active_playlist->next_row(ignore_repeat_track);
      }
    }
  } else {
    i = active_playlist->next_row(ignore_repeat_track);
  }

  if (i == -1) {
    app_->playlist_manager()->active()->set_current_row(i);
    emit PlaylistFinished();
    Stop();
    return;
  }

  PlayAt(i, change, false);
}

void Player::PlayPlaylist(const QString& playlistName) {
  PlayPlaylistInternal(Engine::Manual, playlistName);
}

void Player::PlayPlaylistInternal(Engine::TrackChangeFlags change,
                                  const QString& playlistName) {
  Playlist* playlist = nullptr;
  for (Playlist* p : app_->playlist_manager()->GetAllPlaylists()) {
    if (playlistName == app_->playlist_manager()->GetPlaylistName(p->id())) {
      playlist = p;
      break;
    }
  }

  if (playlist == NULL) {
    qLog(Warning) << "Playlist '" << playlistName << "' not found.";
    return;
  }

  app_->playlist_manager()->SetActivePlaylist(playlist->id());
  app_->playlist_manager()->SetCurrentPlaylist(playlist->id());
  if (playlist->rowCount() == 0) return;

  int i = app_->playlist_manager()->active()->current_row();
  if (i == -1) i = app_->playlist_manager()->active()->last_played_row();
  if (i == -1) i = 0;

  PlayAt(i, Engine::First, true);
}

bool Player::HandleStopAfter() {
  if (app_->playlist_manager()->active()->stop_after_current()) {
    // Find what the next track would've been, and mark that one as current
    // so it plays next time the user presses Play.
    const int next_row = app_->playlist_manager()->active()->next_row();
    if (next_row != -1) {
      app_->playlist_manager()->active()->set_current_row(next_row, true);
    }

    app_->playlist_manager()->active()->StopAfter(-1);

    Stop(true);
    return true;
  }
  return false;
}

void Player::TrackEnded() {
  if (HandleStopAfter()) return;

  if (current_item_ && current_item_->IsLocalLibraryItem() &&
      current_item_->Metadata().id() != -1 &&
      !app_->playlist_manager()->active()->have_incremented_playcount() &&
      app_->playlist_manager()->active()->get_lastfm_status() !=
          Playlist::LastFM_Seeked) {
    // The track finished before its scrobble point (30 seconds), so increment
    // the play count now.
    app_->playlist_manager()->library_backend()->IncrementPlayCountAsync(
        current_item_->Metadata().id());
  }

  NextInternal(Engine::Auto);
}

void Player::PlayPause() {
  switch (engine_->state()) {
    case Engine::Paused:
      engine_->Unpause();
      break;

    case Engine::Playing: {
      // We really shouldn't pause last.fm streams
      // Stopping seems like a reasonable thing to do (especially on mac where
      // there
      // is no media key for stop).
      // Check current_item_ since the engine can still report Playing briefly
      // while current_item_ is cleared during transitions/stop.
      if (current_item_ &&
          (current_item_->options() & PlaylistItem::PauseDisabled)) {
        Stop();
      } else {
        engine_->Pause();
      }
      break;
    }

    case Engine::Empty:
    case Engine::Error:
    case Engine::Idle: {
      app_->playlist_manager()->SetActivePlaylist(
          app_->playlist_manager()->current_id());
      if (app_->playlist_manager()->active()->rowCount() == 0) break;

      int i = app_->playlist_manager()->active()->current_row();
      if (i == -1) i = app_->playlist_manager()->active()->last_played_row();
      if (i == -1) i = 0;

      PlayAt(i, Engine::First, true);
      break;
    }
  }
}

void Player::RestartOrPrevious() {
  if (engine_->position_nanosec() < 8 * kNsecPerSec) return Previous();

  SeekTo(0);
}

void Player::Stop(bool stop_after) {
  lastfm_->Scrobble();
  listenbrainz_->Scrobble();

  engine_->Stop(stop_after);
  app_->playlist_manager()->active()->set_current_row(-1);
  current_item_.reset();
  // Drop in-flight async markers so late handler results won't start playback
  // or preload after stopping.
  loading_async_ = QUrl();
  preloading_async_ = QUrl();
}

void Player::StopAfterCurrent() {
  app_->playlist_manager()->active()->StopAfter(
      app_->playlist_manager()->active()->current_row());
}

bool Player::PreviousWouldRestartTrack() const {
  // Check if it has been over two seconds since previous button was pressed
  return menu_previousmode_ == PreviousBehaviour_Restart &&
         last_pressed_previous_.isValid() &&
         last_pressed_previous_.secsTo(QDateTime::currentDateTime()) >= 2;
}

void Player::Previous() { PreviousItem(Engine::Manual); }

void Player::PreviousItem(Engine::TrackChangeFlags change) {
  const bool ignore_repeat_track = change & Engine::Manual;

  if (menu_previousmode_ == PreviousBehaviour_Restart) {
    // Check if it has been over two seconds since previous button was pressed
    QDateTime now = QDateTime::currentDateTime();
    if (last_pressed_previous_.isValid() &&
        last_pressed_previous_.secsTo(now) >= 2) {
      last_pressed_previous_ = now;
      PlayAt(app_->playlist_manager()->active()->current_row(), change, false);
      return;
    }
    last_pressed_previous_ = now;
  }

  int i = app_->playlist_manager()->active()->previous_row(ignore_repeat_track);
  app_->playlist_manager()->active()->set_current_row(i);
  if (i == -1) {
    Stop();
    PlayAt(i, change, true);
    return;
  }

  PlayAt(i, change, false);
}

void Player::EngineStateChanged(Engine::State state) {
  if (Engine::Error == state) {
    nb_errors_received_++;
  } else {
    nb_errors_received_ = 0;
  }

  switch (state) {
    case Engine::Paused:
      breadcrumbs::Add(breadcrumbs::Category::kPlayback, "Paused");
      emit Paused();
      break;
    case Engine::Playing:
      breadcrumbs::Add(breadcrumbs::Category::kPlayback, "Playing");
      emit Playing();
      break;
    case Engine::Error:
      breadcrumbs::Add(breadcrumbs::Category::kPlayback, "Playback failed");
      emit Stopped();
      break;
    case Engine::Empty:
    case Engine::Idle:
      breadcrumbs::Add(breadcrumbs::Category::kPlayback, "Stopped");
      emit Stopped();
      break;
  }
  last_state_ = state;
  UpdateSleepHold();
}

void Player::UpdateSleepHold() {
  if (last_state_ != Engine::Playing) {
    sleep_hold_.reset();
    return;
  }

  EngineRouter* router = qobject_cast<EngineRouter*>(engine_.get());
  const SleepInhibitor::Activity activity =
      router && !router->is_local()
          ? SleepInhibitor::Activity::PlaybackOnOtherDevice
          : SleepInhibitor::Activity::LocalPlayback;
  if (sleep_hold_ && sleep_hold_activity_ == activity) return;

  // The new hold is taken before the old one goes, so there's no gap.
  sleep_hold_ = app_->sleep_inhibitor()->Acquire(activity);
  sleep_hold_activity_ = activity;
}

void Player::SetVolume(int value) {
  int old_volume = engine_->volume();

  int volume = qBound(0, value, 100);
  settings_.setValue("volume", volume);
  engine_->SetVolume(volume);

  if (volume != old_volume) {
    emit VolumeChanged(volume);
  }
}

int Player::GetVolume() const { return engine_->volume(); }

void Player::PlayAt(int index, Engine::TrackChangeFlags change,
                    bool reshuffle) {
  breadcrumbs::Add(breadcrumbs::Category::kPlayback, "Changing song");
  // Without a current item there's nothing being skipped, even if the engine
  // reports a position.
  if (change == Engine::Manual && current_item_ &&
      engine_->position_nanosec() != engine_->length_nanosec()) {
    emit TrackSkipped(current_item_);
    const QUrl& url = current_item_->Url();
    if (url_handlers_.contains(url.scheme())) {
      url_handlers_[url.scheme()]->TrackSkipped();
    }
  }

  if (current_item_ && app_->playlist_manager()->active()->has_item_at(index) &&
      current_item_->Metadata().IsOnSameAlbum(
          app_->playlist_manager()->active()->item_at(index)->Metadata())) {
    change |= Engine::SameAlbum;
  }

  if (reshuffle) app_->playlist_manager()->active()->ReshuffleIndices();
  app_->playlist_manager()->active()->set_current_row(index);

  if (app_->playlist_manager()->active()->current_row() == -1) {
    // Maybe index didn't exist in the playlist.
    return;
  }

  current_item_ = app_->playlist_manager()->active()->current_item();
  if (!current_item_) return;
  const QUrl url = current_item_->Url();

  if (url_handlers_.contains(url.scheme())) {
    // It's already loading
    if (url == loading_async_) return;
    if (url == preloading_async_) {
      // Promote the already-in-flight preload instead of calling StartLoading()
      // twice; HandleLoadResult will start Play() when it arrives.
      loading_async_ = url;
      preloading_async_ = QUrl();
      stream_change_type_ = change;
      return;
    }

    stream_change_type_ = change;
    HandleLoadResult(url_handlers_[url.scheme()]->StartLoading(url));
  } else {
    loading_async_ = QUrl();
    preloading_async_ = QUrl();
    MediaPlaybackRequest req(current_item_->Url());
    engine_->Play(req, change, current_item_->Metadata().has_cue(),
                  current_item_->Metadata().beginning_nanosec(),
                  current_item_->Metadata().end_nanosec());

    if (lastfm_->IsScrobblingEnabled())
      lastfm_->NowPlaying(current_item_->Metadata());
    if (listenbrainz_->IsScrobblingEnabled())
      listenbrainz_->NowPlaying(current_item_->Metadata());
  }
}

void Player::CurrentMetadataChanged(const Song& metadata) {
  // those things might have changed (especially when a previously invalid
  // song was reloaded) so we push the latest version into Engine
  engine_->RefreshMarkers(metadata.beginning_nanosec(), metadata.end_nanosec());

  lastfm_->Scrobble();
  lastfm_->NowPlaying(metadata);
  listenbrainz_->Scrobble();
  listenbrainz_->NowPlaying(metadata);
}

void Player::SeekTo(int seconds) {
  const qint64 length_nanosec = engine_->length_nanosec();

  // If the length is 0 then either there is no song playing, or the song isn't
  // seekable.
  if (length_nanosec <= 0) {
    return;
  }

  const qint64 nanosec =
      qBound(0ll, qint64(seconds) * kNsecPerSec, length_nanosec);
  engine_->Seek(nanosec);

  // If we seek the track we need to move the scrobble point
  qLog(Info) << "Track seeked to" << nanosec << "ns - updating scrobble point";
  app_->playlist_manager()->active()->UpdateScrobblePoint(nanosec);

  emit Seeked(nanosec / 1000);
}

void Player::SeekForward() {
  SeekTo(engine()->position_nanosec() / kNsecPerSec + seek_step_sec_);
}

void Player::SeekBackward() {
  SeekTo(engine()->position_nanosec() / kNsecPerSec - seek_step_sec_);
}

void Player::EngineMetadataReceived(const Engine::SimpleMetaBundle& bundle) {
  PlaylistItemPtr item = app_->playlist_manager()->active()->current_item();
  if (!item) return;

  Engine::SimpleMetaBundle bundle_copy = bundle;

  // Maybe the metadata is from icycast and has "Artist - Title" shoved
  // together in the title field.
  const int dash_pos = bundle_copy.title.indexOf('-');
  if (dash_pos != -1 && bundle_copy.artist.isEmpty()) {
    // Split on " - " if it exists, otherwise split on "-".
    const int space_dash_pos = bundle_copy.title.indexOf(" - ");
    if (space_dash_pos != -1) {
      bundle_copy.artist = bundle_copy.title.left(space_dash_pos).trimmed();
      bundle_copy.title = bundle_copy.title.mid(space_dash_pos + 3).trimmed();
    } else {
      bundle_copy.artist = bundle_copy.title.left(dash_pos).trimmed();
      bundle_copy.title = bundle_copy.title.mid(dash_pos + 1).trimmed();
    }
  }

  Song song = item->Metadata();
  song.MergeFromSimpleMetaBundle(bundle_copy);

  // Ignore useless metadata
  if (song.title().isEmpty() && song.artist().isEmpty()) return;

  app_->playlist_manager()->active()->SetStreamMetadata(item->Url(), song);
}

PlaylistItemPtr Player::GetItemAt(int pos) const {
  if (pos < 0 || pos >= app_->playlist_manager()->active()->rowCount())
    return PlaylistItemPtr();
  return app_->playlist_manager()->active()->item_at(pos);
}

void Player::Mute() {
  const int current_volume = engine_->volume();

  if (current_volume == 0) {
    SetVolume(volume_before_mute_);
  } else {
    volume_before_mute_ = current_volume;
    SetVolume(0);
  }
}

void Player::Pause() { engine_->Pause(); }

void Player::Play() {
  switch (GetState()) {
    case Engine::Playing:
      SeekTo(0);
      break;
    case Engine::Paused:
      engine_->Unpause();
      break;
    default:
      PlayPause();
      break;
  }
}

void Player::ShowOSD() {
  if (current_item_) emit ForceShowOSD(current_item_->Metadata(), false);
}

void Player::TogglePrettyOSD() {
  if (current_item_) emit ForceShowOSD(current_item_->Metadata(), true);
}

void Player::TrackAboutToEnd() {
  // If the current track was from a URL handler then it might have special
  // behaviour to queue up a subsequent track.  We don't want to preload (and
  // scrobble) the next item in the playlist if it's just going to be stopped
  // again immediately after.
  if (app_->playlist_manager()->active()->current_item()) {
    const QUrl url = app_->playlist_manager()->active()->current_item()->Url();
    if (url_handlers_.contains(url.scheme())) {
      url_handlers_[url.scheme()]->TrackAboutToEnd();
      return;
    }
  }

  const bool has_next_row =
      app_->playlist_manager()->active()->next_row() != -1;
  PlaylistItemPtr next_item;

  if (has_next_row) {
    next_item = app_->playlist_manager()->active()->item_at(
        app_->playlist_manager()->active()->next_row());
  }

  if (engine_->is_autocrossfade_enabled()) {
    // Crossfade is on, so just start playing the next track.  The current one
    // will fade out, and the new one will fade in

    // But, if there's no next track and we don't want to fade out, then do
    // nothing and just let the track finish to completion.
    if (!engine_->is_fadeout_enabled() && !has_next_row) return;

    // If the next track is on the same album (or same cue file), and the
    // user doesn't want to crossfade between tracks on the same album, then
    // don't do this automatic crossfading.
    // Guard current_item_ in case TrackAboutToEnd fires after Stop() or an
    // invalid track cleared it.
    if (engine_->crossfade_same_album() || !has_next_row || !next_item ||
        !current_item_ ||
        !current_item_->Metadata().IsOnSameAlbum(next_item->Metadata())) {
      TrackEnded();
      return;
    }
  }

  // Crossfade is off, so start preloading the next track so we don't get a
  // gap between songs.
  if (!has_next_row || !next_item) return;

  MediaPlaybackRequest req(next_item->Url());

  // Get the actual track URL rather than the stream URL.
  UrlHandler* handler = url_handlers_.value(req.RequestUrl().scheme(), nullptr);
  if (handler != nullptr) {
    UrlHandler::LoadResult result = handler->LoadNext(req.RequestUrl());
    switch (result.type_) {
      case UrlHandler::LoadResult::NoMoreTracks:
      case UrlHandler::LoadResult::Error:
        return;

      case UrlHandler::LoadResult::WillLoadAsynchronously:
        // Track as preloading_async_ (not loading_async_) so the response can
        // still be routed to StartPreloading while the current song plays.
        preloading_async_ = req.RequestUrl();
        return;

      case UrlHandler::LoadResult::TrackAvailable:
        req.SetMediaUrl(result.media_url_);
        // Forward auth headers so gaplessly preloaded streams authenticate.
        if (!result.auth_header_.isEmpty())
          req.headers_["Authorization"] = result.auth_header_;
        break;
    }
  }
  engine_->StartPreloading(req, next_item->Metadata().has_cue(),
                           next_item->Metadata().beginning_nanosec(),
                           next_item->Metadata().end_nanosec());
}

void Player::IntroPointReached() { NextInternal(Engine::Intro); }

void Player::ValidMediaRequested(const MediaPlaybackRequest& req) {
  emit SongChangeRequestProcessed(req.RequestUrl(), true);
}

void Player::InvalidMediaRequested(const MediaPlaybackRequest& req) {
  HandleInvalidItem(req.RequestUrl());
}

void Player::HandleInvalidItem(const QUrl& url) {
  // first send the notification to others...
  emit SongChangeRequestProcessed(url, false);
  // ... and now when our listeners have completed their processing of the
  // current item we can change the current item by skipping to the next song

  QSettings s;
  s.beginGroup(kSettingsGroup);

  bool stop_playback = s.value("stop_play_if_fail", 0).toBool();
  s.endGroup();

  if (stop_playback) {
    Stop();
  } else {
    NextItem(Engine::Auto);
  }
}

void Player::RegisterUrlHandler(UrlHandler* handler) {
  const QString scheme = handler->scheme();

  if (url_handlers_.contains(scheme)) {
    qLog(Warning) << "Tried to register a URL handler for" << scheme
                  << "but one was already registered";
    return;
  }

  qLog(Info) << "Registered URL handler for" << scheme;
  url_handlers_.insert(scheme, handler);
  connect(handler, SIGNAL(destroyed(QObject*)),
          SLOT(UrlHandlerDestroyed(QObject*)));
  connect(handler, SIGNAL(AsyncLoadComplete(UrlHandler::LoadResult)),
          SLOT(HandleLoadResult(UrlHandler::LoadResult)));
}

void Player::UnregisterUrlHandler(UrlHandler* handler) {
  const QString scheme = url_handlers_.key(handler);
  if (scheme.isEmpty()) {
    qLog(Warning) << "Tried to unregister a URL handler for"
                  << handler->scheme() << "that wasn't registered";
    return;
  }

  qLog(Info) << "Unregistered URL handler for" << scheme;
  url_handlers_.remove(scheme);
  disconnect(handler, SIGNAL(destroyed(QObject*)), this,
             SLOT(UrlHandlerDestroyed(QObject*)));
  disconnect(handler, SIGNAL(AsyncLoadComplete(UrlHandler::LoadResult)), this,
             SLOT(HandleLoadResult(UrlHandler::LoadResult)));
}

UrlHandler* Player::HandlerForUrl(const QUrl& url) {
  return url_handlers_.value(url.scheme(), nullptr);
}

const UrlHandler* Player::HandlerForUrl(const QUrl& url) const {
  QMap<QString, UrlHandler*>::const_iterator it =
      url_handlers_.constFind(url.scheme());
  if (it == url_handlers_.constEnd()) {
    return nullptr;
  }
  return *it;
}

void Player::UrlHandlerDestroyed(QObject* object) {
  UrlHandler* handler = static_cast<UrlHandler*>(object);
  const QString scheme = url_handlers_.key(handler);
  if (!scheme.isEmpty()) {
    url_handlers_.remove(scheme);
  }
}
