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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEURLHANDLER_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEURLHANDLER_H_

#include "core/urlhandler.h"

class RemoteClementineService;

// Resolves clementine://<server_id>/track?url=...&source=...&id=... into a
// loopback proxy URL backed by the remote Clementine's
// MediaSync/MediaHttpServer.
class RemoteClementineUrlHandler : public UrlHandler {
  Q_OBJECT

 public:
  RemoteClementineUrlHandler(RemoteClementineService* service, QObject* parent);

  QString scheme() const override;
  QIcon icon() const override;
  LoadResult StartLoading(const QUrl& url) override;
  LoadResult LoadNext(const QUrl& url) override;

  // Called by RemoteClementineService when an asynchronous track resolution
  // finishes or fails.
  void FinishAsyncLoad(const LoadResult& result);

 private:
  LoadResult ResolveUrl(const QUrl& url);

  RemoteClementineService* service_;
};

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEURLHANDLER_H_
