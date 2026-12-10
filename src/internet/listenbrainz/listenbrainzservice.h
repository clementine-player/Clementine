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

#ifndef INTERNET_LISTENBRAINZ_LISTENBRAINZSERVICE_H_
#define INTERNET_LISTENBRAINZ_LISTENBRAINZSERVICE_H_

#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <memory>

#include "listenbrainztrack.h"

class Application;
class NetworkAccessManager;
class QNetworkReply;
class Song;

class ListenBrainzService : public QObject {
  Q_OBJECT

 public:
  explicit ListenBrainzService(Application* app, QObject* parent = nullptr);
  ~ListenBrainzService() override;

  static const char* kSettingsGroup;

  void ReloadSettings();

  bool IsAuthenticated() const;
  bool IsScrobblingEnabled() const { return scrobbling_enabled_; }
  bool PreferAlbumArtist() const { return prefer_albumartist_; }
  QString username() const { return username_; }

  void Authenticate(const QString& user_token);
  void SignOut();

 public slots:
  void NowPlaying(const Song& song);
  void CacheSong(int scrobble_point);
  void Scrobble();
  void ShowConfig();

 signals:
  void AuthenticationComplete(bool success, const QString& error_message);
  void ScrobbleSubmitted();
  void ScrobbleError(const QString& message);

 private slots:
  void AuthenticateReplyFinished(QNetworkReply* reply,
                                 const QString& user_token);
  void NowPlayingReplyFinished(QNetworkReply* reply);
  void ScrobbleReplyFinished(QNetworkReply* reply, int submitted_count);

 private:
  ListenBrainzTrack TrackFromSong(const Song& song) const;
  QJsonObject BuildTrackMetadata(const ListenBrainzTrack& track) const;

  ListenBrainzTrack last_track_;
  bool already_cached_to_scrobble_ = false;
  bool scrobbling_in_flight_ = false;
  bool scrobbling_enabled_ = false;
  bool prefer_albumartist_ = false;
  QString username_;
  QString user_token_;

  Application* app_;
  std::unique_ptr<NetworkAccessManager> network_;
  QTimer retry_timer_;
};

#endif  // INTERNET_LISTENBRAINZ_LISTENBRAINZSERVICE_H_
