/* This file is part of Clementine.
   Copyright 2026, Clementine Developers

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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPARSER_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPARSER_H_

#include <QString>
#include <QUrl>

#include "core/song.h"

namespace RemoteClementineParser {

extern const char* kScheme;     // "clementine"
extern const char* kArtScheme;  // "clementine-art"

QString SyncSourceIdForSong(const QString& effective_albumartist,
                            const QString& album, const QString& artist,
                            int remote_song_id);
QUrl MakeTrackUrl(const QString& server_id, const QString& remote_url,
                  const QString& sync_source_id, int remote_song_id);
QString ServerIdFromUrl(const QUrl& url);
QString RemoteUrlFromUrl(const QUrl& url);
QString SyncSourceIdFromUrl(const QUrl& url);
int RemoteSongIdFromUrl(const QUrl& url);

QString MakeCoverArtUrl(const QString& server_id, const QString& remote_url,
                        const QString& sync_source_id);
bool ParseCoverArtUrl(const QString& art, QString* server_id,
                      QString* remote_url, QString* sync_source_id);

bool ImportSongsFromSqlite(const QString& sqlite_path, const QString& server_id,
                           SongList* out, QString* error = nullptr);

}  // namespace RemoteClementineParser

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPARSER_H_
