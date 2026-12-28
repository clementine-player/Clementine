/* This file is part of Clementine.
   Copyright 2011, David Sansome <me@davidsansome.com>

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

#ifndef MESSAGEREPLY_H
#define MESSAGEREPLY_H

#include <QMutex>
#include <QObject>
#include <QSemaphore>
#include <stop_token>

#include "core/logging.h"

// Base QObject for a reply future class that is returned immediately for
// requests that will occur in the background.  Similar to QNetworkReply.
// Use MessageReply instead.
class _MessageReplyBase : public QObject {
  Q_OBJECT

 public:
  _MessageReplyBase(QObject* parent = nullptr);

  virtual int id() const = 0;
  bool is_finished() const { return finished_; }
  bool is_successful() const { return success_; }

  // Waits for the reply to finish by waiting on a semaphore.  Never call this
  // from the MessageHandler's thread or it will block forever.
  // Returns true if the call was successful.
  bool WaitForFinished();

  // Like WaitForFinished, but gives up as soon as |stop| is requested, for a
  // caller that may have to stop while the handler is still busy. Returns true
  // once the reply is finished: then check is_successful(). Returns false if
  // it was stopped first, and then the reply has been abandoned (see Abandon):
  // don't use it again.
  bool WaitForFinishedUnlessStopped(std::stop_token stop);

  void Abort();

  // For a caller that no longer wants the result, instead of deleting it: a
  // handler may still hold an unfinished reply, and would set the reply on
  // freed memory. The reply deletes itself (later, on its own thread) once
  // it's finished, or now if it already is. Don't use it afterwards, don't
  // call this after WaitForFinished, and don't count on Finished.
  void Abandon();

 signals:
  // Emitted on this object's own thread, which needs an event loop.
  void Finished(bool success);

 protected:
  // Called on the handler's thread once finished_ and success_ are set.
  void NotifyFinished();

  bool finished_;
  bool success_;

  // Guards notified_ and abandoned_, which NotifyFinished on the handler's
  // thread and Abandon on the caller's both use.
  QMutex mutex_;
  bool notified_;
  bool abandoned_;

  QSemaphore semaphore_;
};

// A reply future class that is returned immediately for requests that will
// occur in the background.  Similar to QNetworkReply.
template <typename MessageType>
class MessageReply : public _MessageReplyBase {
 public:
  MessageReply(const MessageType& request_message, QObject* parent = nullptr);

  int id() const { return request_message_.id(); }
  const MessageType& request_message() const { return request_message_; }
  const MessageType& message() const { return reply_message_; }

  void SetReply(const MessageType& message);

 private:
  MessageType request_message_;
  MessageType reply_message_;
};

template <typename MessageType>
MessageReply<MessageType>::MessageReply(const MessageType& request_message,
                                        QObject* parent)
    : _MessageReplyBase(parent) {
  request_message_.MergeFrom(request_message);
}

template <typename MessageType>
void MessageReply<MessageType>::SetReply(const MessageType& message) {
  Q_ASSERT(!finished_);

  reply_message_.MergeFrom(message);
  finished_ = true;
  success_ = true;

  qLog(Debug) << "Releasing ID" << id() << "(finished)";
  NotifyFinished();
}

#endif  // MESSAGEREPLY_H
