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
#include "syncsong.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QUrl>
#include <memory>

#include "core/closure.h"

namespace {

const char kLibraryPrefix[] = "library/";
const char kUrlPrefix[] = "url/";

RelaySource SourceOf(const UrlHandler::LoadResult& result) {
  RelaySource source;
  if (result.type_ == UrlHandler::LoadResult::TrackAvailable) {
    source.url = result.media_url_;
    source.authorization = result.auth_header_;
  }
  return source;
}

struct Extension {
  const char* extension;
  Song::FileType type;
};

// The kinds of file a remote can be sent as they are.
const Extension kExtensions[] = {
    {"mp3", Song::Type_Mpeg},      {"flac", Song::Type_Flac},
    {"ogg", Song::Type_OggVorbis}, {"oga", Song::Type_OggVorbis},
    {"opus", Song::Type_OggOpus},  {"m4a", Song::Type_Mp4},
    {"mp4", Song::Type_Mp4},       {"wav", Song::Type_Wav},
    {"aif", Song::Type_Aiff},      {"aiff", Song::Type_Aiff},
};

}  // namespace

namespace SyncSong {

UrlHandler::Downloadability Downloadability(const Song& song,
                                            const UrlHandler* handler) {
  // The same test InternetBrowser uses to call a node a stream rather than
  // a track.
  if (song.is_stream() ||
      (song.url().scheme() != "file" && song.length_nanosec() <= 0)) {
    return UrlHandler::Downloadability::NotDownloadable;
  }
  if (handler) return handler->downloadability(song);
  return UrlHandler::Downloadability::Downloadable;
}

QString ItemKey(const Song& song) {
  if (song.is_library_song() && song.url().isLocalFile())
    return kLibraryPrefix + QString::number(song.id());
  if (song.url().isEmpty()) return QString();
  return kUrlPrefix + QString::fromLatin1(QUrl::toPercentEncoding(
                          song.url().toString(QUrl::FullyEncoded)));
}

int LibraryIdFromItemKey(const QString& item_key) {
  if (!item_key.startsWith(kLibraryPrefix)) return -1;
  bool ok = false;
  const int id = item_key.mid(int(sizeof(kLibraryPrefix)) - 1).toInt(&ok);
  return ok ? id : -1;
}

QUrl UrlFromItemKey(const QString& item_key) {
  if (!item_key.startsWith(kUrlPrefix)) return QUrl();
  return QUrl::fromEncoded(QByteArray::fromPercentEncoding(
      item_key.mid(int(sizeof(kUrlPrefix)) - 1).toLatin1()));
}

Song::FileType FileType(const Song& song) {
  if (song.filetype() != Song::Type_Unknown) return song.filetype();
  QString extension = QFileInfo(song.basefilename()).suffix();
  if (extension.isEmpty()) extension = QFileInfo(song.url().path()).suffix();
  extension = extension.toLower();
  for (const Extension& known : kExtensions) {
    if (extension == QLatin1String(known.extension)) return known.type;
  }
  return Song::Type_Unknown;
}

QString ItemVersion(const Song& song, const QString& preset) {
  QString version =
      QString::number(song.mtime()) + '-' + QString::number(song.filesize());
  if (!preset.isEmpty()) version += '-' + preset;
  return version;
}

QString ConversionName(const StreamPlan& plan) {
  const QByteArray hash = QCryptographicHash::hash(
      (plan.mime_type + '\n' + plan.tail).toUtf8(), QCryptographicHash::Sha1);
  return plan.extension + QString::fromLatin1(hash.toHex().left(8));
}

RelayResolver Resolver(QObject* context,
                       std::function<UrlHandler*(const QUrl&)> handler_for) {
  return [context, handler_for](const Song& song,
                                std::function<void(const RelaySource&)> done) {
    PostTo(context, [handler_for, song, done]() {
      const QUrl url = song.url();
      UrlHandler* handler = handler_for(url);
      if (!handler) {
        RelaySource source;
        source.url = url;
        done(source);
        return;
      }

      const UrlHandler::LoadResult result = handler->StartLoading(url);
      if (result.type_ != UrlHandler::LoadResult::WillLoadAsynchronously) {
        done(SourceOf(result));
        return;
      }
      // The handler says later, for this URL. If it never does, the
      // responder gives up waiting.
      auto connection = std::make_shared<QMetaObject::Connection>();
      *connection = QObject::connect(
          handler, &UrlHandler::AsyncLoadComplete, handler,
          [connection, url, done](const UrlHandler::LoadResult& result) {
            if (result.original_url_ != url) return;
            QObject::disconnect(*connection);
            done(SourceOf(result));
          });
    });
  };
}

}  // namespace SyncSong
