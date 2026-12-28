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

#include "messagereply.h"

#include "core/closure.h"

_MessageReplyBase::_MessageReplyBase(QObject* parent)
    : QObject(parent),
      finished_(false),
      success_(false),
      notified_(false),
      abandoned_(false) {}

bool _MessageReplyBase::WaitForFinished() {
  qLog(Debug) << "Waiting on ID" << id();
  semaphore_.acquire();
  qLog(Debug) << "Acquired ID" << id();
  return success_;
}

bool _MessageReplyBase::WaitForFinishedUnlessStopped(std::stop_token stop) {
  qLog(Debug) << "Waiting on ID" << id();
  bool woken_by_stop = false;
  {
    // Runs here and now if |stop| was already requested.
    std::stop_callback wake(stop, [this, &woken_by_stop]() {
      woken_by_stop = true;
      semaphore_.release();
    });
    semaphore_.acquire();
    // Destroying |wake| waits for the callback if it's running, and stops it
    // from running afterwards, so |woken_by_stop| is settled after this.
  }
  if (woken_by_stop) {
    {
      QMutexLocker l(&mutex_);
      if (!notified_) {
        // NotifyFinished will delete it, and won't release the semaphore.
        abandoned_ = true;
        qLog(Debug) << "Abandoned ID" << id();
        return false;
      }
    }
    // It finished too, so the handler releases the semaphore as well, perhaps
    // not yet. One of the two releases has been taken; wait for the other, as
    // releasing it is the last thing the handler does with this object.
    semaphore_.acquire();
  }
  qLog(Debug) << "Acquired ID" << id();
  return true;
}

void _MessageReplyBase::Abort() {
  Q_ASSERT(!finished_);
  finished_ = true;
  success_ = false;

  qLog(Debug) << "Releasing ID" << id() << "(aborted)";
  NotifyFinished();
}

void _MessageReplyBase::Abandon() {
  {
    QMutexLocker l(&mutex_);
    if (!notified_) {
      // NotifyFinished will delete it.
      abandoned_ = true;
      return;
    }
  }
  // It's finished, and releasing the semaphore is the last thing the handler
  // does with it.
  semaphore_.acquire();
  deleteLater();
}

void _MessageReplyBase::NotifyFinished() {
  bool abandoned;
  {
    QMutexLocker l(&mutex_);
    notified_ = true;
    abandoned = abandoned_;
  }
  if (abandoned) {
    // Nobody is waiting or listening, and nothing else touches it now.
    deleteLater();
    return;
  }

  // Whoever is notified may delete this straight away: a WaitForFinished
  // caller as soon as the semaphore is released, and a Finished receiver as
  // soon as it's emitted. So Finished is queued to this object's thread
  // (and dropped if it's deleted first) rather than emitted here, and
  // releasing the semaphore is the last thing done with this object.
  const bool success = success_;
  PostTo(this, &_MessageReplyBase::Finished, success);
  semaphore_.release();
}
