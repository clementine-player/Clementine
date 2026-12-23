/* This file is part of Clementine.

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

#include "networkremote/remotefiles.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QUrl>

#include "core/song.h"
#include "library/librarybackend.h"
#include "widgets/fileview.h"

namespace RemoteFiles {

DirResult ResolveDir(const QString& files_root, const QString& relative_path) {
  DirResult result;
  if (files_root.isEmpty()) {
    result.status = DirStatus::RootNotSet;
    return result;
  }

  const QDir raw_root(files_root);
  if (!raw_root.exists()) {
    result.status = DirStatus::RootNotSet;
    return result;
  }

  const QDir root(QDir::cleanPath(raw_root.absolutePath()));
  QString rel = relative_path;
  // Strip remote leading '/' (relative to root), then block drive/UNC paths.
  while (rel.startsWith('/')) rel.remove(0, 1);
  if (QDir::isAbsolutePath(rel)) {
    result.status = DirStatus::NotAccessible;
    return result;
  }

  const QString target_path =
      rel.isEmpty() ? root.absolutePath() : QDir::cleanPath(root.filePath(rel));
  const QString normalized_rel = root.relativeFilePath(target_path);
  // Check normalized_rel == ".." explicitly: "/.." resolves to ".." without
  // a trailing slash, and reject paths jumping to another drive.
  if (normalized_rel == ".." || normalized_rel.startsWith("../") ||
      QDir::isAbsolutePath(normalized_rel)) {
    result.status = DirStatus::NotAccessible;
    return result;
  }

  const QFileInfo fi_folder(target_path);
  if (!fi_folder.exists() || !fi_folder.isDir()) {
    result.status = DirStatus::NotExist;
    return result;
  }

  result.status = DirStatus::Ok;
  result.root = root;
  // Keep absoluteFilePath() rather than canonicalFilePath() so symlinks under
  // files_root follow consistently with IsWithin() and MayAdd() (containment
  // is checked on the unresolved path).
  result.dir = QDir(fi_folder.absoluteFilePath());
  result.relative_path = normalized_rel;
  return result;
}

QUrl ParseUrl(const std::string& raw) {
  if (raw.empty()) return QUrl();
  const QByteArray encoded = QByteArray::fromStdString(raw);
  // Preserve strict percent-encoding (e.g. %23/%3F in filenames) first, then
  // fall back to relaxed parsing for legacy unencoded client strings.
  QUrl url = QUrl::fromEncoded(encoded, QUrl::StrictMode);
  if (!url.isValid() || url.scheme().isEmpty()) {
    url = QUrl::fromEncoded(encoded);
  }
  if (!url.isValid()) {
    url = QUrl(QString::fromStdString(raw));
  }
  return url;
}

bool IsWithin(const QDir& root, const QFileInfo& file) {
  // Relative to the root, a path outside it starts with "..", or stays
  // absolute when it's on another drive.
  const QString relative =
      root.relativeFilePath(QDir::cleanPath(file.absoluteFilePath()));
  return !relative.isEmpty() && relative != "." && relative != ".." &&
         !relative.startsWith("../") && !QDir::isAbsolutePath(relative);
}

namespace {

bool HasExtension(const QUrl& url, const QStringList& extensions) {
  const QString suffix = QFileInfo(url.toLocalFile()).suffix();
  return !suffix.isEmpty() && extensions.contains(suffix, Qt::CaseInsensitive);
}

bool IsStream(const QUrl& url) {
  static const QSet<QString> kSchemes = {
      "http", "https", "icy", "icyx", "mms", "mmsh", "mmst", "mmsu", "rtmp",
      "rtmps", "rtsp", "rtspu", "rtspt", "rtsph", "udp", "cdda",
      // Podcasts, which are fetched by http.
      "feed", "itpc"};
  return kSchemes.contains(url.scheme());
}

// Whether `url` is a file within the Files tab's folder. Doesn't touch the
// file.
bool IsInFilesRoot(const QUrl& url, const QString& files_root) {
  if (files_root.isEmpty()) return false;
  const QDir root(files_root);
  return root.exists() && IsWithin(root, QFileInfo(url.toLocalFile()));
}

}  // namespace

bool MayAdd(const QUrl& url, const QString& files_root,
            const QStringList& extensions,
            const std::function<bool(const QUrl&)>& known) {
  // A path, not a URL. QUrl takes a Windows path's drive letter for the
  // scheme, and no real scheme has one letter.
  if (url.scheme().size() <= 1) return false;
  if (!url.isLocalFile()) return IsStream(url) || known(url);

  if (HasExtension(url, extensions) && IsInFilesRoot(url, files_root))
    return true;
  return known(url);
}

bool MayLoad(const QUrl& url, const QString& files_root,
             const QStringList& extensions,
             const std::function<bool(const QUrl&)>& known) {
  if (MayAdd(url, files_root, extensions, known)) return true;
  return url.isLocalFile() && IsInFilesRoot(url, files_root) &&
         QFileInfo(url.toLocalFile()).isDir();
}

bool MayDownload(const QUrl& url, const QStringList& extensions,
                 const std::function<bool(const QUrl&)>& known) {
  if (url.scheme() != "file") return false;
  if (HasExtension(url, extensions)) return true;
  const QString name = QFileInfo(url.toLocalFile()).fileName();
  if (QDir::match(QString(FileView::kFileFilter).split(' '), name)) return true;
  return known(url);
}

bool IsSafeCover(const QString& art) {
  const QString lower = art.toLower();
  return art.isEmpty() || art == Song::kManuallyUnsetCover ||
         art == Song::kEmbeddedCover || lower.startsWith("http://") ||
         lower.startsWith("https://");
}

void DropUnsafeCovers(Song* song) {
  if (!IsSafeCover(song->art_automatic())) song->set_art_automatic(QString());
  if (!IsSafeCover(song->art_manual())) song->set_art_manual(QString());
}

void TrustCovers(LibraryBackendInterface* library, Song* song) {
  if (song->url().isLocalFile()) {
    const SongList library_songs = library->GetSongsByUrl(song->url());
    if (!library_songs.isEmpty()) {
      // A file can hold several songs, as a cue sheet's do.
      const Song* found = &library_songs.first();
      for (const Song& library_song : library_songs) {
        if (library_song.beginning_nanosec() == song->beginning_nanosec())
          found = &library_song;
      }
      song->set_art_automatic(found->art_automatic());
      song->set_art_manual(found->art_manual());
      return;
    }
  }
  DropUnsafeCovers(song);
}

bool AcceptSong(LibraryBackendInterface* library, const QString& files_root,
                const QStringList& extensions,
                const std::function<bool(const QUrl&)>& known, Song* song) {
  if (!MayAdd(song->url(), files_root, extensions, known)) return false;
  TrustCovers(library, song);
  return true;
}

}  // namespace RemoteFiles
