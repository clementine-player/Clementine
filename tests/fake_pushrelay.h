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

#ifndef TESTS_FAKE_PUSHRELAY_H_
#define TESTS_FAKE_PUSHRELAY_H_

#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>

#include "gtest/gtest.h"
#include "mock_networkaccessmanager.h"

// Keeps what's posted, and answers when told to.
class FakePushRelay : public QNetworkAccessManager {
 public:
  struct Posted {
    QNetworkRequest request;
    QByteArray data;
    QJsonObject body;
    MockNetworkReply* reply;
  };

  // Answers the request at |index| with |status|.
  void Answer(int index, int status) {
    posted[index].reply->setAttribute(QNetworkRequest::HttpStatusCodeAttribute,
                                      status);
    posted[index].reply->Done();
  }

  QList<Posted> posted;

 protected:
  QNetworkReply* createRequest(Operation op, const QNetworkRequest& request,
                               QIODevice* data) override {
    EXPECT_EQ(PostOperation, op);
    MockNetworkReply* reply = new MockNetworkReply(QByteArray());
    // As a real one does, so that those nobody answers are deleted too.
    reply->setParent(this);
    const QByteArray bytes = data->readAll();
    posted << Posted{request, bytes, QJsonDocument::fromJson(bytes).object(),
                     reply};
    return reply;
  }
};

#endif  // TESTS_FAKE_PUSHRELAY_H_
