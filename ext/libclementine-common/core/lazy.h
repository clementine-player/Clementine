/* This file is part of Clementine.
   Copyright 2016, John Maguire <john.maguire@gmail.com>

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

#ifndef LAZY_H
#define LAZY_H

#include <atomic>
#include <functional>
#include <mutex>
#include <type_traits>
#include <utility>

// Helper for lazy initialisation of objects.
// Usage1:
//    Lazy<Foo> my_lazy_object([]() { return new Foo; });
// Usage2:
//    Lazy<Foo> my_lazy_object([]() { return new Foo; },
//                             [](Foo *foo) { delete foo; });
// An array made with new[] needs a deleter that uses delete[], as the
// default one uses delete.
//
// Thread safety: every method can be called from any thread at once. The
// first call to get(), operator* or operator-> runs the initialisation
// function, once: other threads asking at the same time wait for it and get
// the same object. The initialisation function must not ask the same Lazy for
// its object, because that waits for itself.
//
template <typename T>
class Lazy {
  static_assert(!std::is_array_v<T>,
                "Use Lazy<Foo> with a deleter that uses delete[] for an array");

 public:
  explicit Lazy(std::function<T*()> init,
                std::function<void(T*)> deleter = Lazy::default_deleter)
      : init_(std::move(init)), deleter_(std::move(deleter)) {}

  // Convenience constructor that will lazily default construct the object.
  Lazy() : Lazy([]() { return new T; }) {}

  ~Lazy() { reset(); }

  Lazy(const Lazy&) = delete;
  Lazy& operator=(const Lazy&) = delete;

  // nullptr if the initialisation function gave nullptr, or after reset().
  T* get() const {
    std::call_once(
        once_, [this]() { ptr_.store(init_(), std::memory_order_release); });
    return ptr_.load(std::memory_order_acquire);
  }

  typename std::add_lvalue_reference<T>::type operator*() const {
    return *get();
  }

  T* operator->() const { return get(); }

  // Returns true if the object has been initialised.
  explicit operator bool() const {
    return ptr_.load(std::memory_order_acquire) != nullptr;
  }

  // Deletes the object for good, to delete it before something it uses, at a
  // time of the caller's choosing. The initialisation function isn't run
  // again, so get() gives nullptr from then on. It's up to the caller to make
  // sure nothing still uses a pointer it got earlier.
  void reset() {
    // If the object is being made, waits for it; if it hasn't been, stops it
    // being made later.
    std::call_once(once_, []() {});
    T* ptr = ptr_.exchange(nullptr, std::memory_order_acq_rel);
    if (ptr) deleter_(ptr);
  }

  static void default_deleter(T* obj) { delete obj; }

 private:
  const std::function<T*()> init_;
  const std::function<void(T*)> deleter_;

  mutable std::once_flag once_;
  mutable std::atomic<T*> ptr_{nullptr};
};

#endif  // LAZY_H
