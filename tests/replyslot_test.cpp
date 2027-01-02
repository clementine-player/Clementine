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

#include "core/replyslot.h"

#include <QCoreApplication>
#include <QList>
#include <QThread>
#include <memory>

#include "gtest/gtest.h"

namespace {

class Receiver : public QObject {
 public:
  void Answer(const int& value) {
    answers_ << value;
    threads_ << QThread::currentThread();
  }

  QList<int> answers_;
  QList<QThread*> threads_;
  ReplySlot<int> answer_{this, &Receiver::Answer};
};

// Calls |callback| with |value| on a thread of its own, and waits for it.
void CallOnAnotherThread(const std::function<void(const int&)>& callback,
                         int value) {
  std::unique_ptr<QThread> thread(
      QThread::create([callback, value]() { callback(value); }));
  thread->start();
  thread->wait();
}

TEST(ReplySlotTest, AnswersOnTheReceiversThread) {
  Receiver receiver;
  CallOnAnotherThread(receiver.answer_.Callback(), 42);
  // Queued, not called on the other thread.
  EXPECT_TRUE(receiver.answers_.isEmpty());

  QCoreApplication::processEvents();
  EXPECT_EQ(QList<int>{42}, receiver.answers_);
  EXPECT_EQ(QList<QThread*>{QThread::currentThread()}, receiver.threads_);
}

TEST(ReplySlotTest, QueuesEvenOnTheReceiversThread) {
  Receiver receiver;
  receiver.answer_.Callback()(1);
  EXPECT_TRUE(receiver.answers_.isEmpty());
  QCoreApplication::processEvents();
  EXPECT_EQ(QList<int>{1}, receiver.answers_);
}

TEST(ReplySlotTest, DropsAnswersOnceTheReceiverHasGone) {
  auto receiver = std::make_unique<Receiver>();
  const std::function<void(const int&)> callback = receiver->answer_.Callback();

  // One posted before it went, and one called after.
  CallOnAnotherThread(callback, 1);
  receiver.reset();
  CallOnAnotherThread(callback, 2);
  // Neither reaches it: this would crash, under ASan, if one did.
  QCoreApplication::processEvents();
}

}  // namespace
