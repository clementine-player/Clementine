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

#include "remoteclementineurlhandler.h"

#include "core/logging.h"
#include "internet/remoteclementine/remoteclementineparser.h"
#include "internet/remoteclementine/remoteclementineservice.h"
#include "networkremote/sync/syncsourceid.h"

RemoteClementineUrlHandler::RemoteClementineUrlHandler(
    RemoteClementineService* service, QObject* parent)
    : UrlHandler(parent), service_(service) {}

QString RemoteClementineUrlHandler::scheme() const {
  return RemoteClementineParser::kScheme;
}

QIcon RemoteClementineUrlHandler::icon() const { return QIcon(":/icon.png"); }

UrlHandler::LoadResult RemoteClementineUrlHandler::StartLoading(
    const QUrl& url) {
  return ResolveUrl(url);
}

UrlHandler::LoadResult RemoteClementineUrlHandler::LoadNext(const QUrl& url) {
  // Player::NextInternal() calls LoadNext() with the currently playing item's
  // URL to give radio-style handlers a chance to yield another track from the
  // same playlist entry. Returning NoMoreTracks tells Player to advance to the
  // next playlist item rather than replaying the current track.
  if (service_->IsCurrentPlayingUrl(url)) {
    return LoadResult(url, LoadResult::NoMoreTracks);
  }
  // Otherwise Player::TrackAboutToEnd() is gaplessly preloading the next item.
  return ResolveUrl(url);
}

void RemoteClementineUrlHandler::FinishAsyncLoad(const LoadResult& result) {
  emit AsyncLoadComplete(result);
}

UrlHandler::LoadResult RemoteClementineUrlHandler::ResolveUrl(const QUrl& url) {
  if (!service_->CanStream()) {
    qLog(Warning) << "Cannot play Remote Clementine track" << url
                  << ": server not connected or media sync unavailable";
    return LoadResult(url, LoadResult::Error);
  }

  const QString server_id = RemoteClementineParser::ServerIdFromUrl(url);
  if (server_id.isEmpty() || server_id != service_->server_id()) {
    qLog(Warning) << "Remote Clementine track" << url
                  << "belongs to a different server";
    return LoadResult(url, LoadResult::Error);
  }

  const QString remote_url = RemoteClementineParser::RemoteUrlFromUrl(url);
  if (remote_url.isEmpty()) {
    qLog(Warning) << "Remote Clementine track" << url << "has no remote URL";
    return LoadResult(url, LoadResult::Error);
  }

  const QUrl cached = service_->CachedMediaUrl(remote_url);
  if (cached.isValid()) {
    return LoadResult(url, LoadResult::TrackAvailable, cached);
  }

  QString sync_source_id = RemoteClementineParser::SyncSourceIdFromUrl(url);
  const int remote_song_id = RemoteClementineParser::RemoteSongIdFromUrl(url);
  if (sync_source_id.isEmpty() && remote_song_id > 0) {
    sync_source_id = SyncSourceId::ForSong(remote_song_id).ToString();
  }
  if (sync_source_id.isEmpty()) {
    qLog(Warning) << "Remote Clementine track" << url
                  << "has no sync source or song id";
    return LoadResult(url, LoadResult::Error);
  }

  service_->ResolveTrackAsync(url, remote_url, sync_source_id, remote_song_id);
  return LoadResult(url, LoadResult::WillLoadAsynchronously);
}
