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

#include "core/synchronized.h"

#include <QMap>
#include <QString>
#include <future>
#include <optional>
#include <type_traits>
#include <utility>

#include "gtest/gtest.h"

namespace {

// Whether another thread could lock |s| now.
template <typename T>
bool LockableFromAnotherThread(const Synchronized<T>* s) {
  return std::async(std::launch::async,
                    [s]() { return s->TryLock().has_value(); })
      .get();
}

TEST(SynchronizedTest, ConstructsTheValueFromItsArguments) {
  Synchronized<QString> s(3, QChar('x'));
  EXPECT_EQ("xxx", *s.Lock());
}

TEST(SynchronizedTest, ChangesMadeThroughALockStay) {
  Synchronized<QMap<int, QString>> s;
  s.Lock()->insert(1, "one");
  {
    auto map = s.Lock();
    map->insert(2, "two");
    map->remove(1);
  }
  EXPECT_EQ(QList<int>{2}, s.Lock()->keys());
}

TEST(SynchronizedTest, ConstLockGivesAConstValue) {
  const Synchronized<int> s(42);
  static_assert(std::is_same_v<decltype(s.Lock().get()), const int*>);
  static_assert(std::is_same_v<decltype(s.TryLock()->get()), const int*>);
  EXPECT_EQ(42, *s.Lock());
}

TEST(SynchronizedTest, HoldsTheMutexUntilTheLockIsDestroyed) {
  Synchronized<int> s(0);
  {
    auto value = s.Lock();
    EXPECT_FALSE(LockableFromAnotherThread(&s));
  }
  EXPECT_TRUE(LockableFromAnotherThread(&s));
}

TEST(SynchronizedTest, TryLockGetsTheValueWhenFree) {
  Synchronized<int> s(1);
  {
    std::optional<Synchronized<int>::Locked<int>> value = s.TryLock();
    ASSERT_TRUE(value.has_value());
    *value->get() = 2;
    EXPECT_FALSE(LockableFromAnotherThread(&s));
  }
  EXPECT_EQ(2, *s.Lock());
}

TEST(SynchronizedTest, AMovedLockIsReleasedOnceByItsNewOwner) {
  Synchronized<int> s(0);
  std::optional<Synchronized<int>::Locked<int>> moved;
  {
    auto value = s.Lock();
    moved.emplace(std::move(value));
  }
  // The moved-from lock was destroyed without releasing the mutex.
  EXPECT_FALSE(LockableFromAnotherThread(&s));
  moved.reset();
  EXPECT_TRUE(LockableFromAnotherThread(&s));
}

}  // namespace
