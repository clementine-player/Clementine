/* This file is part of Clementine.
   Copyright 2027, John Maguire <john.maguire@gmail.com>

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

#ifndef NETWORKREMOTE_STREAMING_CONVERTRESPONDER_H_
#define NETWORKREMOTE_STREAMING_CONVERTRESPONDER_H_

#include <QByteArray>
#include <QString>
#include <functional>

#include "core/replyslot.h"
#include "directresponder.h"
#include "streamitemtable.h"

class QTimer;

// Converts |item| if it isn't already, and calls |done| once, from any
// thread, with the converted file's path, or an empty path if it can't be
// converted. See SyncConverter.
using ConversionWaiter = std::function<void(
    const StreamItem& item, std::function<void(const QString& path)> done)>;

// Sends a song converted for a remote that syncs, once it's converted, as
// DirectResponder sends a file.
class ConvertResponder : public DirectResponder {
  Q_OBJECT

 public:
  // How long a song may take to convert before the remote is told to come
  // back later. Under the remotes' own timeout, 30 seconds.
  static const int kWaitMsec;

  // Takes ownership of |socket|. |if_range| is the request's If-Range, if
  // it had one: the range is sent only if it's the converted file's ETag.
  ConvertResponder(QTcpSocket* socket, const QByteArray& token,
                   const StreamItem& item, const QByteArray& range,
                   const QByteArray& if_range, bool head_only,
                   const ConversionWaiter& waiter, QObject* parent);
  ~ConvertResponder();

  // The ETag of the file at |path|, converted for |item|. It's converted
  // again, not always to the same bytes, if it was removed from the cache, so
  // the ETag says which conversion it is.
  static QByteArray FileETag(const StreamItem& item, const QString& path);

 private:
  void Converted(const QString& path);
  void TimedOut();

  StreamItem item_;
  QByteArray range_;
  QByteArray if_range_;
  bool head_only_;
  QTimer* timeout_;
  bool answered_ = false;
  // The waiter's answer, dropped if this has gone by then.
  ReplySlot<QString> converted_{this, &ConvertResponder::Converted};
};

#endif  // NETWORKREMOTE_STREAMING_CONVERTRESPONDER_H_
