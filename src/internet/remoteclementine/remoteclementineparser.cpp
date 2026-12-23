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

#include "remoteclementineparser.h"

#include <QFileInfo>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrlQuery>
#include <atomic>

#include "core/logging.h"
#include "library/sqlrow.h"
#include "networkremote/sync/syncsourceid.h"

namespace RemoteClementineParser {

const char* kScheme = "clementine";
const char* kArtScheme = "clementine-art";

namespace {

std::atomic<int> gNextSqliteConnectionId{1};

QString EncodeQueryValue(const QString& value) {
  return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

}  // namespace

QString SyncSourceIdForSong(const QString& effective_albumartist,
                            const QString& album, const QString& artist,
                            int remote_song_id) {
  const QString album_artist =
      effective_albumartist.isEmpty() ? artist : effective_albumartist;
  if (!album_artist.isEmpty() && !album.isEmpty()) {
    return SyncSourceId::ForAlbum(album_artist, album).ToString();
  }
  if (remote_song_id > 0) {
    return SyncSourceId::ForSong(remote_song_id).ToString();
  }
  if (!artist.isEmpty()) {
    return SyncSourceId::ForArtist(artist).ToString();
  }
  return QString();
}

QUrl MakeTrackUrl(const QString& server_id, const QString& remote_url,
                  const QString& sync_source_id, int remote_song_id) {
  if (server_id.isEmpty() || remote_url.isEmpty()) return QUrl();

  QUrl url;
  url.setScheme(kScheme);
  url.setHost(QStringLiteral(""));
  url.setPath("/track");

  QUrlQuery query;
  query.addQueryItem("server", EncodeQueryValue(server_id));
  query.addQueryItem("url", EncodeQueryValue(remote_url));
  if (!sync_source_id.isEmpty()) {
    query.addQueryItem("source", EncodeQueryValue(sync_source_id));
  }
  if (remote_song_id > 0) {
    query.addQueryItem("id", QString::number(remote_song_id));
  }
  url.setQuery(query);
  return url;
}

QString ServerIdFromUrl(const QUrl& url) {
  if (url.scheme() != kScheme) return QString();
  const QString from_query =
      QUrlQuery(url).queryItemValue("server", QUrl::FullyDecoded);
  return from_query.isEmpty() ? url.host() : from_query;
}

QString RemoteUrlFromUrl(const QUrl& url) {
  if (url.scheme() != kScheme) return QString();
  return QUrlQuery(url).queryItemValue("url", QUrl::FullyDecoded);
}

QString SyncSourceIdFromUrl(const QUrl& url) {
  if (url.scheme() != kScheme) return QString();
  return QUrlQuery(url).queryItemValue("source", QUrl::FullyDecoded);
}

int RemoteSongIdFromUrl(const QUrl& url) {
  if (url.scheme() != kScheme) return -1;
  bool ok = false;
  const int id = QUrlQuery(url).queryItemValue("id").toInt(&ok);
  return (ok && id > 0) ? id : -1;
}

QString MakeCoverArtUrl(const QString& server_id, const QString& remote_url,
                        const QString& sync_source_id) {
  if (server_id.isEmpty() || remote_url.isEmpty()) return QString();

  QUrl url;
  url.setScheme(kArtScheme);
  url.setHost(QStringLiteral(""));
  url.setPath("/cover");

  QUrlQuery query;
  query.addQueryItem("server", EncodeQueryValue(server_id));
  query.addQueryItem("url", EncodeQueryValue(remote_url));
  if (!sync_source_id.isEmpty()) {
    query.addQueryItem("source", EncodeQueryValue(sync_source_id));
  }
  url.setQuery(query);
  return url.toString();
}

bool ParseCoverArtUrl(const QString& art, QString* server_id,
                      QString* remote_url, QString* sync_source_id) {
  const QUrl url(art);
  if (!url.isValid() || url.scheme() != kArtScheme || url.path() != "/cover") {
    return false;
  }

  const QUrlQuery query(url);
  QString parsed_server_id = query.queryItemValue("server", QUrl::FullyDecoded);
  if (parsed_server_id.isEmpty()) {
    parsed_server_id = url.host();
  }
  const QString parsed_remote_url =
      query.queryItemValue("url", QUrl::FullyDecoded);
  if (parsed_server_id.isEmpty() || parsed_remote_url.isEmpty()) {
    return false;
  }

  if (server_id) *server_id = parsed_server_id;
  if (remote_url) *remote_url = parsed_remote_url;
  if (sync_source_id) {
    *sync_source_id = query.queryItemValue("source", QUrl::FullyDecoded);
  }
  return true;
}

bool ImportSongsFromSqlite(const QString& sqlite_path, const QString& server_id,
                           SongList* out, QString* error) {
  if (!out) {
    if (error) *error = QStringLiteral("Output song list is null.");
    return false;
  }
  out->clear();

  if (sqlite_path.isEmpty() || server_id.isEmpty()) {
    if (error) *error = QStringLiteral("Missing SQLite path or server ID.");
    return false;
  }
  if (!QFileInfo::exists(sqlite_path)) {
    if (error) {
      *error =
          QStringLiteral("SQLite file does not exist: %1").arg(sqlite_path);
    }
    return false;
  }

  const QString connection_name =
      QStringLiteral("remote_clementine_import_%1")
          .arg(gNextSqliteConnectionId.fetch_add(1));

  bool ok = false;
  {
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", connection_name);
    db.setDatabaseName(sqlite_path);
    db.setConnectOptions("QSQLITE_OPEN_READONLY");

    if (!db.open()) {
      const QString msg = db.lastError().text();
      qLog(Warning) << "Failed to open remote library SQLite:" << msg;
      if (error) *error = msg;
    } else {
      QSet<QString> existing_columns;
      bool schema_ok = false;
      {
        QSqlQuery info_query(db);
        if (!info_query.exec(QStringLiteral("PRAGMA table_info(songs)"))) {
          const QString msg = info_query.lastError().text();
          qLog(Warning) << "Failed to inspect remote library schema:" << msg;
          if (error) *error = msg;
        } else {
          while (info_query.next()) {
            existing_columns.insert(info_query.value(1).toString().toLower());
          }
          if (existing_columns.isEmpty()) {
            const QString msg =
                QStringLiteral("Remote library SQLite has no songs table.");
            qLog(Warning) << msg;
            if (error) *error = msg;
          } else {
            schema_ok = true;
          }
        }
      }

      if (schema_ok) {
        QStringList select_columns;
        select_columns.reserve(Song::kColumns.size());
        for (const QString& col : Song::kColumns) {
          if (existing_columns.contains(col.toLower())) {
            select_columns.append(col);
          } else {
            select_columns.append(QStringLiteral("NULL AS %1").arg(col));
          }
        }

        const int art_automatic_idx =
            Song::kColumns.indexOf(QStringLiteral("art_automatic"));
        const int art_manual_idx =
            Song::kColumns.indexOf(QStringLiteral("art_manual"));
        const int art_automatic_col =
            art_automatic_idx >= 0 ? art_automatic_idx + 1 : -1;
        const int art_manual_col =
            art_manual_idx >= 0 ? art_manual_idx + 1 : -1;

        QString sql = QStringLiteral("SELECT rowid, %1 FROM songs")
                          .arg(select_columns.join(QStringLiteral(", ")));
        if (existing_columns.contains(QStringLiteral("unavailable"))) {
          sql +=
              QStringLiteral(" WHERE unavailable = 0 OR unavailable IS NULL");
        }

        QSqlQuery q(db);
        if (!q.exec(sql)) {
          const QString msg = q.lastError().text();
          qLog(Warning) << "Failed to query remote library SQLite:" << msg;
          if (error) *error = msg;
        } else {
          while (q.next()) {
            Song song;
            // SELECT rowid, <Song::kColumns> matches col = 0 in
            // Song::InitFromQuery (col+0 is rowid/id, col+1..col+N are
            // Song::kColumns).
            song.InitFromQuery(SqlRow(q), false, 0);
            if (song.is_unavailable()) continue;
            if (song.url().scheme() != QLatin1String("file")) continue;

            const int remote_song_id = song.id();
            const QString remote_url = song.url().toString();
            const QString sync_source_id =
                SyncSourceIdForSong(song.effective_albumartist(), song.album(),
                                    song.artist(), remote_song_id);

            // Read cover columns directly from the row so
            // Song::InitArtManual()'s local cache lookup cannot fabricate cover
            // art for a remote track.
            const QString raw_art_automatic =
                art_automatic_col >= 0 ? q.value(art_automatic_col).toString()
                                       : QString();
            const QString raw_art_manual =
                art_manual_col >= 0 ? q.value(art_manual_col).toString()
                                    : QString();
            const bool has_cover =
                raw_art_manual != Song::kManuallyUnsetCover &&
                (!raw_art_manual.isEmpty() ||
                 (!raw_art_automatic.isEmpty() &&
                  raw_art_automatic != Song::kManuallyUnsetCover));

            song.set_url(MakeTrackUrl(server_id, remote_url, sync_source_id,
                                      remote_song_id));
            song.set_art_automatic(
                has_cover
                    ? MakeCoverArtUrl(server_id, remote_url, sync_source_id)
                    : QString());
            // Always clear art_manual so local Clementine never probes remote
            // filesystem paths.
            song.set_art_manual(QString());
            // Reset row id to -1 so LibraryBackend::AddOrUpdateSongs inserts
            // new rows; set directory_id to 0 (matching PlexParser) because
            // Song::BindToQuery binds -1 as SQL NULL against a NOT NULL column.
            song.set_id(-1);
            song.set_directory_id(0);
            if (song.mtime() < 0) song.set_mtime(0);
            if (song.ctime() < 0) song.set_ctime(0);
            if (song.filesize() < 0) song.set_filesize(0);
            out->append(song);
          }
          ok = true;
        }
      }
      db.close();
    }
  }

  QSqlDatabase::removeDatabase(connection_name);
  return ok;
}

}  // namespace RemoteClementineParser
