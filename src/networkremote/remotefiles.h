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

#ifndef NETWORKREMOTE_REMOTEFILES_H
#define NETWORKREMOTE_REMOTEFILES_H

#include <QDir>
#include <QString>
#include <QStringList>
#include <functional>
#include <string>

class LibraryBackendInterface;
class Song;
class QFileInfo;
class QUrl;

// The network remote's Files tab shows what's under one root folder, and a
// client may add to the playlist or download only files from there.
namespace RemoteFiles {

enum class DirStatus {
  Ok,
  RootNotSet,
  NotExist,
  NotAccessible,
};

struct DirResult {
  DirStatus status = DirStatus::NotAccessible;
  QDir root;
  QDir dir;
  QString relative_path;

  bool ok() const { return status == DirStatus::Ok; }
};

// Resolves `relative_path` under `files_root`, preventing traversal outside the
// root folder before checking existence on disk.
DirResult ResolveDir(const QString& files_root, const QString& relative_path);

// Parses a URL sent over the remote protobuf wire format, preserving strict
// percent-encoding when valid and falling back gracefully for unencoded
// strings.
QUrl ParseUrl(const std::string& raw);

// Whether `file` is within `root`. The file names a client sends are joined
// to a folder within the root, so a name with "..", or an absolute path,
// could otherwise name any file on the computer. Symbolic links within the
// root are followed, as the Files tab follows them.
bool IsWithin(const QDir& root, const QFileInfo& file);

// Whether a client may add `url` to a playlist. A file on this computer must
// be in the library, or be one the Files tab shows: within `files_root`, its
// root folder (empty when the Files tab is off), with one of `extensions`.
// Clementine plays, streams and sends to remotes whatever is on its playlists,
// so a client that could add any file could read any file.
//
// Other URLs must be streams from the network, CD tracks, or ones an internet
// service of Clementine's handles: GStreamer also takes URLs for cameras,
// among others. A URL without a scheme is refused, since it would be taken as
// a path, as is a Windows path, whose drive letter QUrl takes for a scheme.
//
// `known` says whether a file's URL is in the library, and whether another URL
// is an internet service's.
bool MayAdd(const QUrl& url, const QString& files_root,
            const QStringList& extensions,
            const std::function<bool(const QUrl&)>& known);

// Whether a client may ask for `url` to be loaded and its songs added: one it
// may add, or a folder within `files_root`. The songs found in a folder or a
// playlist file are checked with MayAdd.
bool MayLoad(const QUrl& url, const QString& files_root,
             const QStringList& extensions,
             const std::function<bool(const QUrl&)>& known);

// Whether a file on a playlist may be sent to a client: one in the library, or
// whose name is a music file's. The user can put files on a playlist that a
// client can't, so `extensions`, the Files tab's, are added to the ones
// Clementine plays.
bool MayDownload(const QUrl& url, const QStringList& extensions,
                 const std::function<bool(const QUrl&)>& known);

// Whether a song's cover, as a client describes it, may be loaded: none, the
// image in the song's own file, or one on the web. Clementine loads any
// other value as a file and sends the image to remotes, so a client could
// otherwise read any image on the computer.
bool IsSafeCover(const QString& art);

// Drops the covers of `song` that aren't safe (see IsSafeCover).
void DropUnsafeCovers(Song* song);

// Gives `song` the library's covers when it's in the library, and otherwise
// drops the ones that aren't safe. A playlist file can name a library song
// and still give it any cover, as an XSPF's images do, so a library song's
// covers are read again rather than trusted.
void TrustCovers(LibraryBackendInterface* library, Song* song);

// Whether a client may add `song`, which Clementine loaded from a URL the
// client sent, such as one of a playlist file's entries (see MayAdd). Makes
// its covers safe when it may (see TrustCovers).
bool AcceptSong(LibraryBackendInterface* library, const QString& files_root,
                const QStringList& extensions,
                const std::function<bool(const QUrl&)>& known, Song* song);

}  // namespace RemoteFiles

#endif  // NETWORKREMOTE_REMOTEFILES_H
