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

#ifndef CORE_SYNCHRONIZED_H_
#define CORE_SYNCHRONIZED_H_

#include <QMutex>
#include <optional>
#include <type_traits>
#include <utility>

// A value shared between threads, with the mutex that guards it, so that it
// can only be reached while the mutex is held:
//
//   Synchronized<QMap<QString, Client>> clients_;
//
//   clients_.Lock()->insert(id, client);
//
//   {
//     auto clients = clients_.Lock();
//     if (clients->contains(id)) Update(clients.get());
//   }
//
// Lock() waits for the mutex, and what it gives back holds it until it's
// destroyed: to the end of the statement, or of the block it's kept in, for
// work that has to see the value stay the same throughout. It works like a
// pointer to the value: ->, *, and get() for a function that takes a pointer.
// A function that works on the value while it's locked takes it as a pointer,
// or a const reference, so it can't be called without the lock.
//
// Like QMutex, it isn't recursive: locking it again on the thread that holds
// it deadlocks. Don't keep a pointer or reference into the value after the
// lock is released.
template <typename T>
class Synchronized {
 public:
  // The value, with the mutex held. U is T, or const T for a const Lock().
  template <typename U>
  class Locked {
   public:
    Locked(Locked&& other) noexcept
        : mutex_(std::exchange(other.mutex_, nullptr)), value_(other.value_) {}
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;
    Locked& operator=(Locked&&) = delete;
    ~Locked() {
      if (mutex_) mutex_->unlock();
    }

    U* get() const { return value_; }
    U* operator->() const { return value_; }
    U& operator*() const { return *value_; }

   private:
    friend class Synchronized;
    // |mutex| is already locked.
    Locked(QMutex* mutex, U* value) : mutex_(mutex), value_(value) {}

    QMutex* mutex_;
    U* value_;
  };

  template <typename... Args>
  explicit Synchronized(Args&&... args) : value_(std::forward<Args>(args)...) {}

  Synchronized(const Synchronized&) = delete;
  Synchronized& operator=(const Synchronized&) = delete;

  Locked<T> Lock() {
    mutex_.lock();
    return Locked<T>(&mutex_, &value_);
  }
  Locked<const T> Lock() const {
    mutex_.lock();
    return Locked<const T>(&mutex_, &value_);
  }

  // As Lock(), but nothing if another thread holds the mutex now.
  std::optional<Locked<T>> TryLock() {
    if (!mutex_.tryLock()) return std::nullopt;
    return Locked<T>(&mutex_, &value_);
  }
  std::optional<Locked<const T>> TryLock() const {
    if (!mutex_.tryLock()) return std::nullopt;
    return Locked<const T>(&mutex_, &value_);
  }

 private:
  mutable QMutex mutex_;
  T value_;
};

#endif  // CORE_SYNCHRONIZED_H_
