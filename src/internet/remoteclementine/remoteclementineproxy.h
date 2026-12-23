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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPROXY_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPROXY_H_

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

class QTcpServer;

// Loopback-only HTTP/1.x-to-TLS-1.3-PSK proxy so local consumers that cannot
// speak TLS 1.3 external PSK (GStreamer souphttpsrc, QNetworkAccessManager)
// can fetch allowlisted /d/ and /a/ media paths from a paired remote
// Clementine server.
//
// Each Start() generates a fresh 16-byte random base64url session nonce prefix
// (/<nonce><server_path>). Only GET and HEAD requests matching the active
// nonce and an allowlisted path are forwarded, each over a fresh TlsPskSocket
// with a new d1: device identity.
class RemoteClementineProxy : public QObject {
  Q_OBJECT

 public:
  explicit RemoteClementineProxy(QObject* parent = nullptr);
  ~RemoteClementineProxy() override;

  bool Start();
  void Stop();
  bool IsRunning() const;
  quint16 port() const;

  void SetUpstream(const QString& host, quint16 port,
                   const QByteArray& device_secret);
  void ClearUpstream();

  void AllowPath(const QString& server_path);
  void ClearAllowedPaths();

  // Returns http://127.0.0.1:<port>/<session_nonce><server_path>, or an
  // invalid QUrl if not running or |server_path| is empty / does not start
  // with '/'. Thread-safe (may be called from AlbumCoverLoader threads).
  QUrl UrlForPath(const QString& server_path) const;

 private:
  class ProxySession;

  void OnNewConnection();
  void CloseAllSessions();

  QTcpServer* server_;

  // Protects running_, port_, and session_nonce_ for thread-safe reads in
  // IsRunning(), port(), and UrlForPath().
  mutable QMutex state_mutex_;
  bool running_ = false;
  quint16 port_ = 0;
  QString session_nonce_;

  QString upstream_host_;
  quint16 upstream_port_ = 0;
  QByteArray device_secret_;
  QSet<QString> allowed_paths_;
  QSet<ProxySession*> sessions_;
};

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINEPROXY_H_
