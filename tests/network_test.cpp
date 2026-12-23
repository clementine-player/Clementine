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

#include "core/network.h"

#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <memory>

#include "gtest/gtest.h"
#include "test_utils.h"

namespace {

// Answers every request with `head`, then `body`.
void Serve(QTcpServer* server, const QByteArray& head, const QByteArray& body) {
  server->listen(QHostAddress::LocalHost);
  QObject::connect(server, &QTcpServer::newConnection, [server, head, body]() {
    QTcpSocket* socket = server->nextPendingConnection();
    QObject::connect(socket, &QTcpSocket::readyRead, [socket, head, body]() {
      socket->readAll();
      socket->write("HTTP/1.1 " + head + "\r\nConnection: close\r\n\r\n" +
                    body);
      // A server that promises more keeps the connection open.
      if (!head.contains("Content-Length")) socket->disconnectFromHost();
    });
  });
}

QUrl UrlOf(const QTcpServer& server) {
  return QUrl(QString("http://127.0.0.1:%1/").arg(server.serverPort()));
}

QNetworkReply::NetworkError Fetch(const QByteArray& head, int size,
                                  qint64 limit) {
  QTcpServer server;
  Serve(&server, head, QByteArray(size, 'a'));
  QNetworkAccessManager network;
  std::unique_ptr<QNetworkReply> reply(
      network.get(QNetworkRequest(UrlOf(server))));
  LimitReplySize(reply.get(), limit);
  QSignalSpy finished(reply.get(), &QNetworkReply::finished);
  EXPECT_TRUE(finished.wait(5000));
  return reply->error();
}

TEST(NetworkTest, StopsRepliesThatAreTooBig) {
  EXPECT_EQ(QNetworkReply::NoError, Fetch("200 OK", 1000, 1000));
  EXPECT_EQ(QNetworkReply::OperationCanceledError, Fetch("200 OK", 1001, 1000));
  // Without waiting for it all.
  EXPECT_EQ(QNetworkReply::OperationCanceledError,
            Fetch("200 OK\r\nContent-Length: 2000000000", 10, 1000));
}

TEST(NetworkTest, DoesntFollowRedirectsToFiles) {
  QTcpServer server;
  Serve(&server, "302 Found\r\nLocation: file:///etc/hosts", QByteArray());
  QNetworkAccessManager network;
  QNetworkRequest request(UrlOf(server));
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::ManualRedirectPolicy);
  RedirectFollower follower(network.get(request));
  QSignalSpy finished(&follower, &RedirectFollower::finished);
  ASSERT_TRUE(finished.wait(5000));
  EXPECT_TRUE(follower.hit_redirect_limit());
  EXPECT_FALSE(follower.url().isLocalFile());
}

}  // namespace
