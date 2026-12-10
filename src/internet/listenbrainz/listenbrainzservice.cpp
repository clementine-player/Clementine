/* This file is part of Clementine.
   Copyright 2026, Clementine contributors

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

#include "listenbrainzservice.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSettings>
#include <QUrl>

#include "core/application.h"
#include "core/logging.h"
#include "core/network.h"
#include "core/song.h"
#include "core/timeconstants.h"
#include "listenbrainzscrobblecache.h"
#include "ui/settingsdialog.h"
#include "version.h"

namespace {
constexpr char kApiBaseUrl[] = "https://api.listenbrainz.org";
constexpr int kScrobbleTimeMinSecs = 31;
constexpr int kMaxScrobblesPerRequest = 50;
}  // namespace

const char* ListenBrainzService::kSettingsGroup = "ListenBrainz";

ListenBrainzService::ListenBrainzService(Application* app, QObject* parent)
    : QObject(parent), app_(app), network_(new NetworkAccessManager) {
  retry_timer_.setSingleShot(true);
  connect(&retry_timer_, &QTimer::timeout, this,
          &ListenBrainzService::Scrobble);

  ReloadSettings();

  if (IsAuthenticated() && IsScrobblingEnabled() &&
      !ListenBrainzScrobbleCache(username_).isEmpty()) {
    retry_timer_.start(5000);
  }
}

ListenBrainzService::~ListenBrainzService() = default;

void ListenBrainzService::ReloadSettings() {
  QSettings settings;
  settings.beginGroup(kSettingsGroup);
  username_ = settings.value("Username").toString();
  user_token_ = settings.value("UserToken").toString().trimmed();
  scrobbling_enabled_ = settings.value("ScrobblingEnabled", true).toBool();
  prefer_albumartist_ = settings.value("PreferAlbumArtist", false).toBool();
  settings.endGroup();
}

void ListenBrainzService::ShowConfig() {
  app_->OpenSettingsDialogAtPage(SettingsDialog::Page_ListenBrainz);
}

bool ListenBrainzService::IsAuthenticated() const {
  return !user_token_.isEmpty();
}

void ListenBrainzService::Authenticate(const QString& user_token) {
  const QString trimmed = user_token.trimmed();
  if (trimmed.isEmpty()) {
    emit AuthenticationComplete(false, tr("User token cannot be empty."));
    return;
  }

  QNetworkRequest req(QUrl(QString("%1/1/validate-token").arg(kApiBaseUrl)));
  req.setRawHeader("Authorization", QString("Token %1").arg(trimmed).toUtf8());

  QNetworkReply* reply = network_->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply, trimmed]() {
    AuthenticateReplyFinished(reply, trimmed);
  });
}

void ListenBrainzService::AuthenticateReplyFinished(QNetworkReply* reply,
                                                    const QString& user_token) {
  reply->deleteLater();
  if (reply->error() != QNetworkReply::NoError) {
    emit AuthenticationComplete(false, reply->errorString());
    return;
  }

  const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonObject obj = doc.object();
  if (!obj.value("valid").toBool(false)) {
    emit AuthenticationComplete(false, obj.value("message").toString(
                                           tr("Invalid ListenBrainz token.")));
    return;
  }

  username_ = obj.value("user_name").toString();
  user_token_ = user_token;

  QSettings settings;
  settings.beginGroup(kSettingsGroup);
  settings.setValue("Username", username_);
  settings.setValue("UserToken", user_token_);
  settings.endGroup();

  emit AuthenticationComplete(true, QString());
}

void ListenBrainzService::SignOut() {
  username_.clear();
  user_token_.clear();

  QSettings settings;
  settings.beginGroup(kSettingsGroup);
  settings.setValue("Username", QString());
  settings.setValue("UserToken", QString());
  settings.endGroup();
}

ListenBrainzTrack ListenBrainzService::TrackFromSong(const Song& song) const {
  if (song.title() == last_track_.title &&
      song.artist() == last_track_.artist &&
      song.album() == last_track_.album) {
    return last_track_;
  }

  ListenBrainzTrack track;
  if (prefer_albumartist_ && !song.albumartist().isEmpty()) {
    track.artist = song.albumartist();
  } else {
    track.artist = song.artist();
  }
  track.album_artist = song.albumartist();
  track.album = song.album();
  track.title = song.title();
  track.track_number = song.track();
  track.disc_number = song.disc();
  track.duration_ms =
      song.length_nanosec() > 0 ? song.length_nanosec() / kNsecPerMsec : 0;
  track.source =
      (song.filetype() == Song::Type_Stream && song.end_nanosec() == -1)
          ? ListenBrainzTrack::NonPersonalisedBroadcast
          : ListenBrainzTrack::Player;
  return track;
}

QJsonObject ListenBrainzService::BuildTrackMetadata(
    const ListenBrainzTrack& track) const {
  QJsonObject metadata;
  metadata["artist_name"] = track.artist;
  metadata["track_name"] = track.title;
  if (!track.album.isEmpty()) {
    metadata["release_name"] = track.album;
  }

  QJsonObject additional_info;
  additional_info["submission_client"] = QStringLiteral("Clementine");
  additional_info["submission_client_version"] =
      QStringLiteral(CLEMENTINE_VERSION_DISPLAY);
  additional_info["media_player"] = QStringLiteral("Clementine");
  if (track.duration_ms > 0) {
    additional_info["duration_ms"] = track.duration_ms;
  }
  if (track.track_number > 0) {
    additional_info["tracknumber"] = track.track_number;
  }
  if (track.disc_number > 0) {
    additional_info["discnumber"] = track.disc_number;
  }
  metadata["additional_info"] = additional_info;
  return metadata;
}

void ListenBrainzService::NowPlaying(const Song& song) {
  if (!IsAuthenticated() || !IsScrobblingEnabled()) return;

  if (last_track_.is_valid() &&
      last_track_.source == ListenBrainzTrack::NonPersonalisedBroadcast) {
    const qint64 duration_secs =
        last_track_.timestamp.secsTo(QDateTime::currentDateTime());
    if (duration_secs >= kScrobbleTimeMinSecs) {
      ListenBrainzTrack finished_track = last_track_;
      finished_track.duration_ms = duration_secs * 1000;
      qLog(Info) << "Scrobbling ListenBrainz stream track"
                 << finished_track.title << "length" << duration_secs;
      ListenBrainzScrobbleCache(username_).Add(finished_track);
      Scrobble();
    }
  }

  ListenBrainzTrack track = TrackFromSong(song);
  track.timestamp = QDateTime::currentDateTime();
  already_cached_to_scrobble_ = false;
  last_track_ = track;

  if (!track.is_valid()) return;

  QJsonObject item;
  item["track_metadata"] = BuildTrackMetadata(track);

  QJsonObject body;
  body["listen_type"] = QStringLiteral("playing_now");
  body["payload"] = QJsonArray{item};

  QNetworkRequest req(QUrl(QString("%1/1/submit-listens").arg(kApiBaseUrl)));
  req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  req.setRawHeader("Authorization",
                   QString("Token %1").arg(user_token_).toUtf8());

  QNetworkReply* reply =
      network_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
  connect(reply, &QNetworkReply::finished, this,
          [this, reply]() { NowPlayingReplyFinished(reply); });
}

void ListenBrainzService::NowPlayingReplyFinished(QNetworkReply* reply) {
  reply->deleteLater();
  if (reply->error() != QNetworkReply::NoError) {
    qLog(Warning) << "ListenBrainz playing_now failed:" << reply->errorString();
  }
}

void ListenBrainzService::CacheSong(int scrobble_point) {
  if (!IsAuthenticated() || !IsScrobblingEnabled()) return;
  if (!already_cached_to_scrobble_ && scrobble_point &&
      last_track_.is_valid()) {
    qLog(Info) << "Caching song for ListenBrainz at" << scrobble_point;
    ListenBrainzScrobbleCache(username_).Add(last_track_);
    already_cached_to_scrobble_ = true;
  }
}

void ListenBrainzService::Scrobble() {
  if (!IsAuthenticated() || !IsScrobblingEnabled()) return;
  if (scrobbling_in_flight_) return;

  ListenBrainzScrobbleCache cache(username_);
  qLog(Debug) << "There are" << cache.tracks().count()
              << "tracks in the ListenBrainz cache before submit request.";
  if (cache.isEmpty()) return;

  const QList<ListenBrainzTrack> tracks = cache.tracks();
  const int batch_size = qMin(tracks.count(), kMaxScrobblesPerRequest);

  QJsonArray payload;
  for (int i = 0; i < batch_size; ++i) {
    const ListenBrainzTrack& track = tracks.at(i);
    QJsonObject entry;
    entry["listened_at"] = track.timestamp.toSecsSinceEpoch();
    entry["track_metadata"] = BuildTrackMetadata(track);
    payload.append(entry);
  }

  QJsonObject body;
  body["listen_type"] =
      (batch_size == 1) ? QStringLiteral("single") : QStringLiteral("import");
  body["payload"] = payload;

  QNetworkRequest req(QUrl(QString("%1/1/submit-listens").arg(kApiBaseUrl)));
  req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  req.setRawHeader("Authorization",
                   QString("Token %1").arg(user_token_).toUtf8());

  scrobbling_in_flight_ = true;
  QNetworkReply* reply =
      network_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
  connect(reply, &QNetworkReply::finished, this, [this, reply, batch_size]() {
    ScrobbleReplyFinished(reply, batch_size);
  });
}

void ListenBrainzService::ScrobbleReplyFinished(QNetworkReply* reply,
                                                int submitted_count) {
  reply->deleteLater();
  scrobbling_in_flight_ = false;

  const int status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

  if (reply->error() == QNetworkReply::NoError && status == 200) {
    ListenBrainzScrobbleCache cache(username_);
    cache.RemoveFirst(submitted_count);
    emit ScrobbleSubmitted();
    if (!cache.isEmpty() && !retry_timer_.isActive()) {
      const int remaining = reply->rawHeader("X-RateLimit-Remaining").toInt();
      const int reset_in = reply->rawHeader("X-RateLimit-Reset-In").toInt();
      retry_timer_.start((remaining <= 1 && reset_in > 0) ? reset_in * 1000
                                                          : 1100);
    }
    return;
  }

  if (status == 401) {
    qLog(Warning) << "ListenBrainz authentication failed (HTTP 401).";
    emit ScrobbleError(tr("ListenBrainz token is invalid or unauthorized."));
    return;
  }

  if (status == 429) {
    const int reset_in = reply->rawHeader("X-RateLimit-Reset-In").toInt();
    if (!retry_timer_.isActive()) {
      retry_timer_.start((reset_in > 0 ? reset_in : 5) * 1000);
    }
    return;
  }

  qLog(Warning) << "ListenBrainz scrobble failed (" << status
                << "):" << reply->errorString() << reply->readAll();
  emit ScrobbleError(reply->errorString());
}
