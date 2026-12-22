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

#ifndef NETWORKREMOTE_PUSH_PUSHNUDGE_H_
#define NETWORKREMOTE_PUSH_PUSHNUDGE_H_

#include <QByteArray>

#include "remotecontrolmessages.pb.h"

// The message a push carries to a paired remote, which the relay and push
// services in between can neither read nor make. See "Waking a phone" in
// docs/remote-protocol.md.
namespace pushnudge {

// ChaCha20-Poly1305's nonce, which starts a sealed nudge.
constexpr int kNonceSize = 12;

// |nudge| sealed with |key|, a remotekeys::PushKey, under a new random nonce.
QByteArray Seal(const QByteArray& key, const cpb::remote::PushNudge& nudge);
// The same with a given |nonce|, for tests. Never use one twice with a key.
QByteArray Seal(const QByteArray& key, const QByteArray& nonce,
                const cpb::remote::PushNudge& nudge);

// Opens a sealed nudge as a remote does. False if it wasn't sealed with |key|.
bool Open(const QByteArray& key, const QByteArray& sealed,
          cpb::remote::PushNudge* nudge);

}  // namespace pushnudge

#endif  // NETWORKREMOTE_PUSH_PUSHNUDGE_H_
