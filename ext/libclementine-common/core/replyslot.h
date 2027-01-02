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

#ifndef CORE_REPLYSLOT_H_
#define CORE_REPLYSLOT_H_

#include <QObject>
#include <functional>
#include <memory>

#include "core/closure.h"
#include "core/synchronized.h"

// Lets work on any thread answer an object on the object's own thread, and
// drops the answer if the object has gone by then:
//
//   class Responder : public QObject {
//     ...
//     void Found(const RelaySource& source);
//     ReplySlot<RelaySource> found_{this, &Responder::Found};
//   };
//
//   resolver(song, found_.Callback());
//
// The object keeps the ReplySlot as a member. Callback() can be copied
// anywhere and called from any thread, as often as the work likes: each call
// queues the slot on the object's thread, as PostTo does. Once the ReplySlot
// is destroyed, with the object, calls do nothing, so the object's
// destructor needs no part in it.
template <typename T>
class ReplySlot {
 public:
  template <typename Receiver>
  ReplySlot(Receiver* receiver, void (Receiver::*slot)(const T&))
      : shared_(std::make_shared<Shared>(
            receiver,
            [receiver, slot](const T& value) { (receiver->*slot)(value); })) {}

  ReplySlot(const ReplySlot&) = delete;
  ReplySlot& operator=(const ReplySlot&) = delete;

  // Waits for a call that's posting the slot now, so none can after this.
  ~ReplySlot() { *shared_->receiver.Lock() = nullptr; }

  std::function<void(const T&)> Callback() const {
    std::shared_ptr<Shared> shared = shared_;
    return [shared](const T& value) {
      // Posted with the lock held, so the receiver can't go in between. If it
      // goes before the slot runs, Qt drops what was posted to it.
      auto receiver = shared->receiver.Lock();
      if (!*receiver) return;
      std::function<void(const T&)> slot = shared->slot;
      PostTo(*receiver, [slot, value]() { slot(value); });
    };
  }

 private:
  struct Shared {
    Shared(QObject* receiver, std::function<void(const T&)> slot)
        : receiver(receiver), slot(std::move(slot)) {}

    // Null once the ReplySlot has gone.
    Synchronized<QObject*> receiver;
    const std::function<void(const T&)> slot;
  };

  const std::shared_ptr<Shared> shared_;
};

#endif  // CORE_REPLYSLOT_H_
