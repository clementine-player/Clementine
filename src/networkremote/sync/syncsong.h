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
#ifndef NETWORKREMOTE_SYNC_SYNCSONG_H_
#define NETWORKREMOTE_SYNC_SYNCSONG_H_

#include <QString>
#include <QUrl>
#include <functional>

#include "core/song.h"
#include "core/urlhandler.h"
#include "networkremote/streaming/relayresponder.h"

class QObject;

// What syncing to a network remote needs to know about one song.
namespace SyncSong {

// Whether the song can be downloaded. Anything with an end can be, from
// whichever service: only streams, and songs |handler| refuses, can't.
// |handler| is the UrlHandler for the song's scheme, or null for none.
UrlHandler::Downloadability Downloadability(const Song& song,
                                            const UrlHandler* handler);

// The song's identity across manifests: "library/<id>" for a song in the
// library, otherwise its percent-encoded URL. Songs of services that keep their
// own library, such as Plex, have ids too, but in another table, so they go
// by URL. Empty for songs that can't be synced.
QString ItemKey(const Song& song);

// The library song an item key is for, or -1 if it's for another kind.
int LibraryIdFromItemKey(const QString& item_key);

// The URL of the song an item key is for, if it isn't a library song's.
QUrl UrlFromItemKey(const QString& item_key);

// What kind of file the song is. Songs on services often don't say, so it's
// taken from the file name's extension then, or the URL's.
Song::FileType FileType(const Song& song);

// Changes when the bytes a remote would get change: when the file changes,
// or when it's to be converted with another |preset| (empty for the
// original file).
QString ItemVersion(const Song& song, const QString& preset = QString());

// A short name for how |plan| converts, for ItemVersion: the same for the
// same conversion, and different for another.
QString ConversionName(const StreamPlan& plan);

// Finds where songs on Internet services are fetched from, as the player does
// before it plays one: with the UrlHandler |handler_for| gives for the song's
// URL, or at the URL itself if there's none. Runs on |context|'s thread, where
// the handlers are.
RelayResolver Resolver(QObject* context,
                       std::function<UrlHandler*(const QUrl&)> handler_for);

}  // namespace SyncSong

#endif  // NETWORKREMOTE_SYNC_SYNCSONG_H_
