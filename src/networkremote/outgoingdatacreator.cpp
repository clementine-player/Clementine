/* This file is part of Clementine.
   Copyright 2012, Andreas Muttscheller <asfa194@gmail.com>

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

#include "outgoingdatacreator.h"

#include <QDir>
#include <QFile>
#include <QMutexLocker>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <memory>
#include <cmath>

#include "core/database.h"
#include "core/logging.h"
#include "core/timeconstants.h"
#include "core/utilities.h"
#include "globalsearch/librarysearchprovider.h"
#include "internet/core/internetmodel.h"
#include "internet/internetradio/savedradio.h"
#include "library/librarybackend.h"
#include "networkremote.h"
#include "networkremote/remotefiles.h"
#include "networkremote/sync/serverid.h"
#include "networkremote/sync/syncsong.h"
#include "ui/iconloader.h"

const quint32 OutgoingDataCreator::kFileChunkSize = 100000;  // in Bytes

namespace {

constexpr qint64 kMaxLibraryBufferedBytes = 512 * 1024;

// Detaches songs_export on scope exit after QSqlQuery completes so SQL errors
// cannot leave the temp database attached (risking SQLITE_BUSY or crashes).
struct ScopedDetach {
  explicit ScopedDetach(QSqlDatabase* database) : db(database), active(false) {}
  ~ScopedDetach() {
    if (!active) return;
    QSqlQuery detach(*db);
    if (!detach.exec("DETACH DATABASE songs_export;")) {
      qLog(Warning) << "Failed to detach songs_export:"
                    << detach.lastError().text();
    }
  }
  QSqlDatabase* db;
  bool active;
};

}  // namespace

OutgoingDataCreator::OutgoingDataCreator(Application* app)
    : app_(app), aww_(false), lyrics_fetcher_(nullptr) {
  // Create Keep Alive Timer
  keep_alive_timer_ = new QTimer(this);
  connect(keep_alive_timer_, SIGNAL(timeout()), this, SLOT(SendKeepAlive()));
  keep_alive_timeout_ = 10000;
}

OutgoingDataCreator::~OutgoingDataCreator() {}

void OutgoingDataCreator::SetClients(QList<RemoteClient*>* clients) {
  clients_ = clients;
  // After we got some clients, start the keep alive timer
  // Default: every 10 seconds
  keep_alive_timer_->start(keep_alive_timeout_);

  // Create the song position timer
  track_position_timer_ = new QTimer(this);
  connect(track_position_timer_, SIGNAL(timeout()), this,
          SLOT(UpdateTrackPosition()));

  // Created here, in the remote's thread, where its replies arrive.
  if (!lyrics_fetcher_) {
    lyrics_fetcher_ = new LyricsFetcher(this);
    connect(lyrics_fetcher_, &LyricsFetcher::Finished, this,
            &OutgoingDataCreator::SendLyrics);
  }

  // Setup global search
  app_->global_search()->ReloadSettings();

  connect(app_->global_search(),
          SIGNAL(ResultsAvailable(int, SearchProvider::ResultList)),
          SLOT(ResultsAvailable(int, SearchProvider::ResultList)),
          Qt::QueuedConnection);

  connect(app_->global_search(), SIGNAL(SearchFinished(int)),
          SLOT(SearchFinished(int)), Qt::QueuedConnection);
}

void OutgoingDataCreator::SendDataToClients(cpb::remote::Message* msg) {
  // Check if we have clients to send data to
  if (clients_->empty()) {
    return;
  }

  for (RemoteClient* client : *clients_) {
    // Do not send data to downloaders
    if (client->isDownloader()) {
      if (client->State() != QTcpSocket::ConnectedState) {
        clients_->removeAt(clients_->indexOf(client));
        delete client;
      }
      continue;
    }

    // Check if the client is still active
    if (client->State() == QTcpSocket::ConnectedState) {
      client->SendData(msg);
    } else {
      clients_->removeAt(clients_->indexOf(client));
      delete client;
    }
  }
}

void OutgoingDataCreator::SendClementineInfo() {
  // Create the general message and set the message type
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::INFO);

  // Now add the message specific data
  cpb::remote::ResponseClementineInfo* info =
      msg.mutable_response_clementine_info();
  SetEngineState(info);

  // allowed extensions for REQUEST_FILES and LIST_FILES
  for (const QString& ext : files_music_extensions_)
    info->add_files_music_extensions(ext.toStdString());

  QString version =
      QString("%1 %2").arg(QCoreApplication::applicationName(),
                           QCoreApplication::applicationVersion());
  info->set_version(version.toLatin1().toStdString());
  info->set_allow_downloads(allow_downloads_);
  info->add_features(cpb::remote::SERVER_FEATURE_BROWSE);
  info->add_features(cpb::remote::SERVER_FEATURE_ENQUEUE_NEXT);
  info->add_features(cpb::remote::SERVER_FEATURE_SMART_PLAYLISTS);
  if (streaming_enabled_) {
    info->add_features(cpb::remote::SERVER_FEATURE_RENDERING);
  }
  info->set_server_id(NetworkRemoteServerId().toStdString());
  if (sync_enabled_) {
    info->add_features(cpb::remote::SERVER_FEATURE_SYNC);
  }
  SendDataToClients(&msg);
}

void OutgoingDataCreator::SetEngineState(
    cpb::remote::ResponseClementineInfo* msg) {
  switch (app_->player()->GetState()) {
    case Engine::Idle:
      msg->set_state(cpb::remote::Idle);
      break;
    case Engine::Error:
    case Engine::Empty:
      msg->set_state(cpb::remote::Empty);
      break;
    case Engine::Playing:
      msg->set_state(cpb::remote::Playing);
      break;
    case Engine::Paused:
      msg->set_state(cpb::remote::Paused);
      break;
  }
}

void OutgoingDataCreator::SendAllPlaylists() {
  // Get all Playlists
  PlaylistManager* playlist_manager = app_->playlist_manager();
  int active_playlist = playlist_manager->active_id();

  // Create message
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::PLAYLISTS);

  cpb::remote::ResponsePlaylists* playlists = msg.mutable_response_playlists();
  playlists->set_include_closed(true);

  // Get all playlists, even ones that are hidden in the UI.
  for (const PlaylistBackend::Playlist& p :
       app_->playlist_backend()->GetAllPlaylists()) {
    bool playlist_open = playlist_manager->IsPlaylistOpen(p.id);
    int item_count =
        playlist_open ? playlist_manager->playlist(p.id)->rowCount() : 0;

    // Create a new playlist
    cpb::remote::Playlist* playlist = playlists->add_playlist();
    playlist->set_name(DataCommaSizeFromQString(p.name));
    playlist->set_id(p.id);
    playlist->set_active((p.id == active_playlist));
    playlist->set_item_count(item_count);
    playlist->set_closed(!playlist_open);
    playlist->set_favorite(p.favorite);
  }

  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendAllActivePlaylists() {
  // Get all Playlists
  QList<Playlist*> app_playlists = app_->playlist_manager()->GetAllPlaylists();
  int active_playlist = app_->playlist_manager()->active_id();

  // Create message
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::PLAYLISTS);

  cpb::remote::ResponsePlaylists* playlists = msg.mutable_response_playlists();

  QListIterator<Playlist*> it(app_playlists);
  while (it.hasNext()) {
    // Get the next Playlist
    Playlist* p = it.next();
    QString playlist_name = app_->playlist_manager()->GetPlaylistName(p->id());

    // Create a new playlist
    cpb::remote::Playlist* playlist = playlists->add_playlist();
    playlist->set_name(DataCommaSizeFromQString(playlist_name));
    playlist->set_id(p->id());
    playlist->set_active((p->id() == active_playlist));
    playlist->set_item_count(p->rowCount());
    playlist->set_closed(false);
    playlist->set_favorite(p->is_favorite());
  }

  SendDataToClients(&msg);
}

void OutgoingDataCreator::ActiveChanged(Playlist* playlist) {
  // Send the tracks of the active playlist
  SendPlaylistSongs(playlist->id());

  // Send the changed message after sending the playlist songs
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::ACTIVE_PLAYLIST_CHANGED);
  msg.mutable_response_active_changed()->set_id(playlist->id());
  SendDataToClients(&msg);
}

void OutgoingDataCreator::PlaylistAdded(int id, const QString& name,
                                        bool favorite) {
  SendAllActivePlaylists();
}

void OutgoingDataCreator::PlaylistDeleted(int id) { SendAllActivePlaylists(); }

void OutgoingDataCreator::PlaylistClosed(int id) { SendAllActivePlaylists(); }

void OutgoingDataCreator::PlaylistRenamed(int id, const QString& new_name) {
  SendAllActivePlaylists();
}

void OutgoingDataCreator::SendFirstData(bool send_playlist_songs) {
  Player* player = app_->player();
  // First Send the current song
  PlaylistItemPtr item = player->GetCurrentItem();
  if (!item) {
    qLog(Info) << "No current item found!";
  }

  CurrentSongChanged(current_song_, current_uri_, current_image_);

  // then the current volume
  VolumeChanged(player->GetVolume());

  // Check if we need to start the track position timer
  if (!track_position_timer_->isActive() &&
      player->engine()->state() == Engine::Playing) {
    track_position_timer_->start(1000);
  }

  // And the current track position
  UpdateTrackPosition();

  // And the current playlists
  SendAllActivePlaylists();

  // Send the tracks of the active playlist
  if (send_playlist_songs) {
    SendPlaylistSongs(app_->playlist_manager()->active_id());
  }

  // Send the current random and repeat mode
  SendShuffleMode(app_->playlist_manager()->sequence()->shuffle_mode());
  SendRepeatMode(app_->playlist_manager()->sequence()->repeat_mode());

  // We send all first data
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::FIRST_DATA_SENT_COMPLETE);
  SendDataToClients(&msg);
}

void OutgoingDataCreator::CurrentSongChanged(const Song& song,
                                             const QString& uri,
                                             const QImage& img) {
  current_song_ = song;
  current_uri_ = uri;

  if (!aww_) {
    current_image_ = img;
  }

  SendSongMetadata();
}

void OutgoingDataCreator::SendSongMetadata() {
  // Create the message
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::CURRENT_METAINFO);

  // If there is no song, create an empty node, otherwise fill it with data
  int i = app_->playlist_manager()->active()->current_row();
  CreateSongForSync(
      current_song_, current_image_, i,
      msg.mutable_response_current_metadata()->mutable_song_metadata());

  SendDataToClients(&msg);
}

cpb::remote::Downloadability OutgoingDataCreator::DownloadabilityOf(
    const Song& song, const UrlHandler* handler) {
  switch (SyncSong::Downloadability(song, handler)) {
    case UrlHandler::Downloadability::Downloadable:
      return cpb::remote::DOWNLOADABILITY_DOWNLOADABLE;
    case UrlHandler::Downloadability::NotDownloadable:
      return cpb::remote::DOWNLOADABILITY_NOT_DOWNLOADABLE;
  }
  return cpb::remote::DOWNLOADABILITY_UNSPECIFIED;
}

void OutgoingDataCreator::CreateSongForSync(
    const Song& song, const QImage& art, int index,
    cpb::remote::SongMetadata* song_metadata) const {
  CreateSong(song, art, index, song_metadata);
  if (NetworkRemote::MediaSyncEnabled() && song_metadata->has_id()) {
    song_metadata->set_downloadable(
        DownloadabilityOf(song, app_->player()->HandlerForUrl(song.url())));
  }
}

void OutgoingDataCreator::CreateSong(const Song& song, const QImage& art,
                                     const int index,
                                     cpb::remote::SongMetadata* song_metadata) {
  // Even for a song that isn't valid (one whose file can't be read, say): the
  // remotes tell a playlist's songs apart, and pick one to play, by its index.
  song_metadata->set_index(index);
  // A song that isn't valid still has what the playlist shows of it, so the
  // remotes get that too. Only an empty song (none playing) has no fields: the
  // remotes take a song without an id for no song.
  if (song.is_valid() || !song.url().isEmpty()) {
    song_metadata->set_id(song.id());
    song_metadata->set_title(DataCommaSizeFromQString(song.PrettyTitle()));
    song_metadata->set_artist(DataCommaSizeFromQString(song.artist()));
    song_metadata->set_album(DataCommaSizeFromQString(song.album()));
    song_metadata->set_albumartist(
        DataCommaSizeFromQString(song.albumartist()));
    song_metadata->set_length(song.length_nanosec() / kNsecPerSec);
    song_metadata->set_pretty_length(
        DataCommaSizeFromQString(song.PrettyLength()));
    song_metadata->set_genre(DataCommaSizeFromQString(song.genre()));
    song_metadata->set_pretty_year(DataCommaSizeFromQString(song.PrettyYear()));
    song_metadata->set_track(song.track());
    song_metadata->set_disc(song.disc());
    song_metadata->set_playcount(song.playcount());
    song_metadata->set_is_local(song.url().scheme() == "file");
    song_metadata->set_filename(DataCommaSizeFromQString(song.basefilename()));
    song_metadata->set_file_size(song.filesize());
    song_metadata->set_rating(song.rating());
    song_metadata->set_url(DataCommaSizeFromQString(song.url().toString()));
    song_metadata->set_art_automatic(
        DataCommaSizeFromQString(song.art_automatic()));
    song_metadata->set_art_manual(DataCommaSizeFromQString(song.art_manual()));
    song_metadata->set_type(
        static_cast<::cpb::remote::SongMetadata_Type>(song.filetype()));

    // Append coverart
    if (!art.isNull()) {
      QImage small;
      // Check if we resize the image
      if (art.width() > 1000 || art.height() > 1000) {
        small = art.scaled(1000, 1000, Qt::KeepAspectRatio);
      } else {
        small = art;
      }

      // Read the image in a buffer and compress it
      QByteArray data;
      QBuffer buf(&data);
      buf.open(QIODevice::WriteOnly);
      small.save(&buf, "JPG");

      // Append the Data in the protocol buffer
      song_metadata->set_art(data.constData(), data.size());
    }
  }
}

void OutgoingDataCreator::VolumeChanged(int volume) {
  // Create the message
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::SET_VOLUME);
  msg.mutable_request_set_volume()->set_volume(volume);
  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendPlaylistSongs(int id) {
  // Get the PlaylistQByteArray(data.data(), data.size()
  Playlist* playlist = app_->playlist_manager()->playlist(id);
  if (!playlist) {
    qLog(Info) << "Could not find playlist with id = " << id;
    return;
  }

  // Create the message and the playlist
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::PLAYLIST_SONGS);

  // Create the Response message
  cpb::remote::ResponsePlaylistSongs* pb_response_playlist_songs =
      msg.mutable_response_playlist_songs();

  // Create a new playlist
  cpb::remote::Playlist* pb_playlist =
      pb_response_playlist_songs->mutable_requested_playlist();
  pb_playlist->set_id(id);

  // Send all songs
  int index = 0;
  SongList song_list = playlist->GetAllSongs();
  QListIterator<Song> it(song_list);
  QImage null_img;
  while (it.hasNext()) {
    Song song = it.next();
    cpb::remote::SongMetadata* pb_song =
        pb_response_playlist_songs->add_songs();
    CreateSongForSync(song, null_img, index, pb_song);
    ++index;
  }
  SendDataToClients(&msg);
}

void OutgoingDataCreator::PlaylistChanged(Playlist* playlist) {
  // If a playlist changed, then send the new songs to the client
  SendPlaylistSongs(playlist->id());
}

void OutgoingDataCreator::StateChanged(Engine::State state) {
  // Send state only if it changed
  // When selecting next song, StateChanged is emitted, but we already know
  // that we are playing
  if (state == last_state_) {
    return;
  }
  last_state_ = state;

  cpb::remote::Message msg;

  switch (state) {
    case Engine::Playing:
      msg.set_type(cpb::remote::PLAY);
      track_position_timer_->start(1000);
      break;
    case Engine::Paused:
      msg.set_type(cpb::remote::PAUSE);
      track_position_timer_->stop();
      break;
    case Engine::Empty:
      msg.set_type(cpb::remote::STOP);  // Empty is called when player stopped
      track_position_timer_->stop();
      break;
    default:
      msg.set_type(cpb::remote::STOP);
      track_position_timer_->stop();
      break;
  };

  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendRepeatMode(PlaylistSequence::RepeatMode mode) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REPEAT);

  switch (mode) {
    case PlaylistSequence::Repeat_Off:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_Off);
      break;
    case PlaylistSequence::Repeat_Track:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_Track);
      break;
    case PlaylistSequence::Repeat_Album:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_Album);
      break;
    case PlaylistSequence::Repeat_Playlist:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_Playlist);
      break;
    case PlaylistSequence::Repeat_OneByOne:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_OneByOne);
      break;
    case PlaylistSequence::Repeat_Intro:
      msg.mutable_repeat()->set_repeat_mode(cpb::remote::Repeat_Intro);
      break;
  }

  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendShuffleMode(PlaylistSequence::ShuffleMode mode) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::SHUFFLE);

  switch (mode) {
    case PlaylistSequence::Shuffle_Off:
      msg.mutable_shuffle()->set_shuffle_mode(cpb::remote::Shuffle_Off);
      break;
    case PlaylistSequence::Shuffle_All:
      msg.mutable_shuffle()->set_shuffle_mode(cpb::remote::Shuffle_All);
      break;
    case PlaylistSequence::Shuffle_InsideAlbum:
      msg.mutable_shuffle()->set_shuffle_mode(cpb::remote::Shuffle_InsideAlbum);
      break;
    case PlaylistSequence::Shuffle_Albums:
      msg.mutable_shuffle()->set_shuffle_mode(cpb::remote::Shuffle_Albums);
      break;
  }

  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendKeepAlive() {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::KEEP_ALIVE);
  SendDataToClients(&msg);
}

void OutgoingDataCreator::UpdateTrackPosition() {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::UPDATE_TRACK_POSITION);

  qint64 position_nanosec = app_->player()->engine()->position_nanosec();
  int position = static_cast<int>(
      std::floor(static_cast<double>(position_nanosec) / kNsecPerSec + 0.5));

  if (position_nanosec > current_song_.length_nanosec())
    position = last_track_position_;

  msg.mutable_response_update_track_position()->set_position(position);

  last_track_position_ = position;

  SendDataToClients(&msg);
}

void OutgoingDataCreator::DisconnectAllClients() {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::DISCONNECT);
  msg.mutable_response_disconnect()->set_reason_disconnect(
      cpb::remote::Server_Shutdown);
  SendDataToClients(&msg);
}

void OutgoingDataCreator::GetLyrics() {
  if (lyrics_fetcher_) lyrics_fetcher_->Fetch(current_song_);
}

void OutgoingDataCreator::SendLyrics(int, const Lyrics& lyrics) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::LYRICS);
  cpb::remote::ResponseLyrics* response = msg.mutable_response_lyrics();

  // No lyrics is an empty list.
  if (!lyrics.IsEmpty()) {
    const QString lyrics_id = "lyrics";
    const QString content =
        lyrics.instrumental ? tr("Instrumental") : lyrics.plain;
    cpb::remote::Lyric* lyric = response->mutable_lyrics()->Add();
    lyric->set_id(DataCommaSizeFromQString(lyrics_id));
    lyric->set_title(DataCommaSizeFromQString(lyrics.title));
    lyric->set_content(DataCommaSizeFromQString(content));
  }
  SendDataToClients(&msg);
}

void OutgoingDataCreator::SendLibrary(RemoteClient* client) {
  if (!client || client->is_closing()) return;

  // Get a temporary file name
  const QString temp_file_name = Utilities::GetTemporaryFileName();
  bool export_ok = false;

  {
    // Serialize access to the shared DB connection across attach/export/detach.
    QMutexLocker l(app_->database()->Mutex());
    QSqlDatabase db(app_->database()->Connect());
    ScopedDetach detach_guard(&db);

    QSqlQuery attach(db);
    attach.prepare("ATTACH DATABASE :filename AS songs_export");
    attach.bindValue(":filename", temp_file_name);
    if (!attach.exec()) {
      qLog(Warning) << "Failed to attach songs_export database:"
                    << attach.lastError().text();
    } else {
      detach_guard.active = true;
      QSqlQuery q(db);
      if (!q.exec("CREATE TABLE songs_export.songs AS SELECT * FROM songs "
                  "WHERE unavailable = 0;")) {
        qLog(Warning) << "Failed to export songs table:"
                      << q.lastError().text();
      } else {
        export_ok = true;
      }
    }
  }

  if (!export_ok) {
    QFile::remove(temp_file_name);
    // Disconnect instead of returning silently so mobile downloaders don't
    // hang waiting for chunks.
    client->DisconnectClient(cpb::remote::Server_Shutdown);
    return;
  }

  // Compute sha1 while file is closed (Sha1File opens and closes it).
  QFile sha_file(temp_file_name);
  const QByteArray sha1 = Utilities::Sha1File(sha_file).toHex();
  qLog(Debug) << "Library sha1" << sha1;

  // Tie temp-file cleanup to file destruction so disconnects free it.
  QFile* file = new QFile(temp_file_name, client);
  connect(file, &QObject::destroyed,
          [temp_file_name]() { QFile::remove(temp_file_name); });

  if (!file->open(QIODevice::ReadOnly) || file->size() <= 0) {
    qLog(Warning) << "Failed to open exported library file" << temp_file_name;
    file->close();
    file->deleteLater();
    client->DisconnectClient(cpb::remote::Server_Shutdown);
    return;
  }

  const qint64 file_size = file->size();
  // Round up with integer division; exact kFileChunkSize multiples must not
  // emit an extra phantom chunk.
  const int chunk_count =
      static_cast<int>((file_size + kFileChunkSize - 1) / kFileChunkSize);
  auto chunk_number = std::make_shared<int>(1);

  // Stream chunks via BytesWritten with bounded buffering instead of
  // queuing the entire SQLite export synchronously in socket memory.
  auto pump = [client, file, sha1, file_size, chunk_count, chunk_number]() {
    if (!file->isOpen()) return;
    if (client->is_closing() || client->State() != QTcpSocket::ConnectedState) {
      file->close();
      file->deleteLater();
      return;
    }

    cpb::remote::Message msg;
    cpb::remote::ResponseLibraryChunk* chunk =
        msg.mutable_response_library_chunk();
    msg.set_type(cpb::remote::LIBRARY_CHUNK);

    while (file->isOpen() && !file->atEnd() &&
           client->bytesToWrite() < kMaxLibraryBufferedBytes) {
      const QByteArray data = file->read(kFileChunkSize);
      if (data.isEmpty()) break;

      chunk->set_chunk_count(chunk_count);
      chunk->set_chunk_number(*chunk_number);
      chunk->set_size(file_size);
      chunk->set_data(data.data(), data.size());
      chunk->set_file_hash(sha1.data(), sha1.size());

      client->SendData(&msg);
      chunk->Clear();
      (*chunk_number)++;
    }

    if (!file->isOpen() || file->atEnd() || file->error() != QFile::NoError) {
      file->close();
      file->deleteLater();
    }
  };

  connect(client, &RemoteClient::BytesWritten, file, pump);
  pump();
}

void OutgoingDataCreator::EnableKittens(bool aww) { aww_ = aww; }

void OutgoingDataCreator::SendKitten(const QImage& kitten) {
  if (aww_) {
    current_image_ = kitten;
    SendSongMetadata();
  }
}

void OutgoingDataCreator::DoGlobalSearch(const QString& query,
                                         RemoteClient* client) {
  int id = app_->global_search()->SearchAsync(query);

  GlobalSearchRequest request(id, query, client);
  global_search_result_map_.insert(id, request);

  // Send status message
  cpb::remote::Message msg;
  cpb::remote::ResponseGlobalSearchStatus* status =
      msg.mutable_response_global_search_status();

  msg.set_type(cpb::remote::GLOBAL_SEARCH_STATUS);
  status->set_id(id);
  status->set_query(DataCommaSizeFromQString(query));
  status->set_status(cpb::remote::GlobalSearchStarted);

  client->SendData(&msg);

  qLog(Debug) << "DoGlobalSearch" << id << query;
}

void OutgoingDataCreator::ResultsAvailable(
    int id, const SearchProvider::ResultList& results) {
  if (!global_search_result_map_.contains(id)) return;

  GlobalSearchRequest search_request = global_search_result_map_.value(id);
  RemoteClient* client = search_request.client_;
  if (!client) {
    // The client disconnected while the search was running.
    global_search_result_map_.remove(id);
    return;
  }
  QImage null_img;

  cpb::remote::Message msg;
  cpb::remote::ResponseGlobalSearch* response =
      msg.mutable_response_global_search();

  msg.set_type(cpb::remote::GLOBAL_SEARCH_RESULT);
  response->set_id(search_request.id_);
  response->set_query(DataCommaSizeFromQString(search_request.query_));
  response->set_search_provider(
      DataCommaSizeFromQString(results.first().provider_->name()));

  // Append the icon
  QImage icon_image(results.first().provider_->icon_as_image());
  QByteArray byte_array;
  QBuffer buf(&byte_array);
  buf.open(QIODevice::WriteOnly);
  icon_image.save(&buf, "PNG");
  response->set_search_provider_icon(byte_array.constData(), byte_array.size());

  for (const SearchProvider::Result& result : results) {
    cpb::remote::SongMetadata* pb_song = response->add_song_metadata();
    CreateSongForSync(result.metadata_, null_img, 0, pb_song);
  }

  client->SendData(&msg);

  qLog(Debug) << "ResultsAvailable" << id << results.first().provider_->name()
              << results.size();
}

void OutgoingDataCreator::SearchFinished(int id) {
  if (!global_search_result_map_.contains(id)) return;

  GlobalSearchRequest req = global_search_result_map_.take(id);
  if (!req.client_) return;

  // Send status message
  cpb::remote::Message msg;
  cpb::remote::ResponseGlobalSearchStatus* status =
      msg.mutable_response_global_search_status();

  msg.set_type(cpb::remote::GLOBAL_SEARCH_STATUS);
  status->set_id(req.id_);
  status->set_query(DataCommaSizeFromQString(req.query_));
  status->set_status(cpb::remote::GlobalSearchFinished);

  req.client_->SendData(&msg);

  qLog(Debug) << "SearchFinished" << req.id_ << req.query_;
}

void OutgoingDataCreator::SendListFiles(QString relative_path,
                                        RemoteClient* client) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::LIST_FILES);
  cpb::remote::ResponseListFiles* files = msg.mutable_response_list_files();

  const RemoteFiles::DirResult result =
      RemoteFiles::ResolveDir(files_root_folder_, relative_path);
  switch (result.status) {
    case RemoteFiles::DirStatus::RootNotSet:
      files->set_error(cpb::remote::ResponseListFiles::ROOT_DIR_NOT_SET);
      break;
    case RemoteFiles::DirStatus::NotAccessible:
      files->set_error(cpb::remote::ResponseListFiles::DIR_NOT_ACCESSIBLE);
      break;
    case RemoteFiles::DirStatus::NotExist:
      files->set_error(cpb::remote::ResponseListFiles::DIR_NOT_EXIST);
      break;
    case RemoteFiles::DirStatus::Ok: {
      files->set_relative_path(result.relative_path.toStdString());
      QDir dir(result.dir);
      dir.setFilter(QDir::NoDotAndDotDot | QDir::AllEntries);
      dir.setSorting(QDir::Name | QDir::DirsFirst);

      for (const QFileInfo& fi : dir.entryInfoList()) {
        if (fi.isDir() || files_music_extensions_.contains(
                              fi.suffix(), Qt::CaseInsensitive)) {
          cpb::remote::FileMetadata* pb_file = files->add_files();
          pb_file->set_is_dir(fi.isDir());
          pb_file->set_filename(fi.fileName().toStdString());
        }
      }
      break;
    }
  }
  client->SendData(&msg);
}

void OutgoingDataCreator::SendSavedRadios(RemoteClient* client) {
  cpb::remote::Message msg;
  msg.set_type(cpb::remote::REQUEST_SAVED_RADIOS);

  SavedRadio* radio_service = static_cast<SavedRadio*>(
      InternetModel::ServiceByName(SavedRadio::kServiceName));
  if (radio_service) {
    cpb::remote::ResponseSavedRadios* radios =
        msg.mutable_response_saved_radios();
    for (const auto& stream : radio_service->Streams()) {
      cpb::remote::Stream* pb_stream = radios->add_streams();
      pb_stream->set_name(stream.name_.toStdString());
      pb_stream->set_url(stream.url_.toString().toStdString());
      if (!stream.url_logo_.isEmpty())
        pb_stream->set_url_logo(stream.url_logo_.toString().toStdString());
    }
  }
  client->SendData(&msg);
}
