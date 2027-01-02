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

#ifndef NETWORKREMOTE_STREAMING_DIRECTRESPONDER_H_
#define NETWORKREMOTE_STREAMING_DIRECTRESPONDER_H_

#include <QFile>

#include "core/httpmessage.h"
#include "streamitemtable.h"
#include "streamresponder.h"

// Sends a local file byte for byte, honouring a single Range.
class DirectResponder : public StreamResponder {
  Q_OBJECT

 public:
  // Takes ownership of |socket|.
  DirectResponder(QTcpSocket* socket, const QByteArray& token,
                  const StreamItem& item, const QByteArray& range,
                  bool head_only, const HttpHeaderList& extra_headers,
                  QObject* parent);
  ~DirectResponder();

 protected:
  // For a subclass that has the file to send only later: it calls Serve()
  // once it has.
  DirectResponder(QTcpSocket* socket, const QByteArray& token, QObject* parent);

  // Sends the file at |path| as |content_type|, with |etag| if it's not
  // empty.
  void Serve(const QString& path, const QString& content_type,
             const QByteArray& etag, const QByteArray& range, bool head_only,
             const HttpHeaderList& extra_headers);

 private slots:
  void Pump();

 private:
  QFile file_;
  qint64 remaining_;
};

#endif  // NETWORKREMOTE_STREAMING_DIRECTRESPONDER_H_
