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

#include "core/lazy.h"

#include <future>
#include <thread>

#include "gtest/gtest.h"

namespace {

TEST(LazyTest, IsTrueOnceInitialised) {
  int made = 0;
  Lazy<int> lazy([&made]() {
    ++made;
    return new int(42);
  });

  // Asking whether it's initialised doesn't initialise it.
  EXPECT_FALSE(lazy);
  EXPECT_EQ(0, made);

  EXPECT_EQ(42, *lazy);
  EXPECT_TRUE(lazy);
  EXPECT_EQ(1, made);

  lazy.reset();
  EXPECT_FALSE(lazy);
}

TEST(LazyTest, StaysDeletedAfterReset) {
  int made = 0;
  int deleted = 0;
  Lazy<int> lazy(
      [&made]() {
        ++made;
        return new int(42);
      },
      [&deleted](int* value) {
        ++deleted;
        delete value;
      });

  EXPECT_EQ(42, *lazy);
  lazy.reset();
  EXPECT_EQ(1, deleted);
  EXPECT_EQ(nullptr, lazy.get());
  EXPECT_EQ(1, made);
}

TEST(LazyTest, IsNeverMadeAfterResetBeforeUse) {
  int made = 0;
  Lazy<int> lazy([&made]() {
    ++made;
    return new int(42);
  });

  lazy.reset();
  EXPECT_EQ(nullptr, lazy.get());
  EXPECT_EQ(0, made);
}

TEST(LazyTest, RunsTheInitialisationFunctionOnceEvenIfItGivesNothing) {
  int made = 0;
  Lazy<int> lazy([&made]() -> int* {
    ++made;
    return nullptr;
  });

  EXPECT_EQ(nullptr, lazy.get());
  EXPECT_EQ(nullptr, lazy.get());
  EXPECT_FALSE(lazy);
  EXPECT_EQ(1, made);
}

TEST(LazyTest, DeletesTheObjectWithItsDeleter) {
  int deleted = 0;
  {
    Lazy<int> lazy([]() { return new int(42); },
                   [&deleted](int* value) {
                     ++deleted;
                     delete value;
                   });
    lazy.get();
  }
  EXPECT_EQ(1, deleted);
}

// A thread that asks while another thread is making the object gets the same
// object, which is made once. The other thread either waits for the lock or,
// if it gets there after the object is made, finds it without the lock; both
// give the same result, and a ThreadSanitizer build checks both are
// synchronised.
TEST(LazyTest, ThreadsAskingAtOnceGetOneObject) {
  std::atomic<int> made = 0;
  std::promise<void> making;
  std::promise<void> finish;
  std::shared_future<void> finished = finish.get_future().share();

  Lazy<int> lazy([&made, &making, finished]() {
    // Only the first time, so a second call fails the test below rather
    // than throwing.
    if (made++ == 0) making.set_value();
    finished.wait();
    return new int(42);
  });

  int* first = nullptr;
  std::thread first_thread([&lazy, &first]() { first = lazy.get(); });
  // The first thread is inside the initialisation function now.
  making.get_future().wait();

  int* second = nullptr;
  std::thread second_thread([&lazy, &second]() { second = lazy.get(); });
  finish.set_value();

  first_thread.join();
  second_thread.join();

  EXPECT_EQ(1, made);
  ASSERT_NE(nullptr, first);
  EXPECT_EQ(first, second);
  EXPECT_EQ(42, *first);
}

}  // namespace
