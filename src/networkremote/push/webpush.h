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

#ifndef NETWORKREMOTE_PUSH_WEBPUSH_H_
#define NETWORKREMOTE_PUSH_WEBPUSH_H_

#include <QByteArray>
#include <QDateTime>
#include <QUrl>

// What a Web Push message needs from its sender: encryption that only the
// subscriber can undo (RFC 8291), and a signature that says who sent it
// (VAPID, RFC 8292). Keys are on the curve P-256.
namespace webpush {

// A private key, a public key in uncompressed form, and the subscriber's
// authentication secret.
constexpr int kPrivateKeySize = 32;
constexpr int kPublicKeySize = 65;
constexpr int kAuthSize = 16;

// A new random private key, or empty if OpenSSL couldn't make one.
QByteArray NewPrivateKey();
// The public key of |private_key|, or empty if that isn't a key.
QByteArray PublicKey(const QByteArray& private_key);

// The body of a message carrying |plain| to the subscriber with the public key
// |p256dh| and authentication secret |auth|, in the aes128gcm content
// encoding. Empty if they aren't valid.
QByteArray Encrypt(const QByteArray& plain, const QByteArray& p256dh,
                   const QByteArray& auth);
// The same with a given |private_key| and |salt|, for tests. Every message
// needs new ones.
QByteArray Encrypt(const QByteArray& plain, const QByteArray& p256dh,
                   const QByteArray& auth, const QByteArray& private_key,
                   const QByteArray& salt);

// The Authorization header for a message to |endpoint| signed with
// |private_key|, good until |expires|, which must be within 24 hours. Empty if
// it couldn't be signed.
QByteArray Authorization(const QUrl& endpoint, const QByteArray& private_key,
                         const QDateTime& expires);

// Whether |endpoint| is somewhere messages may be sent: an https URL.
bool IsEndpoint(const QUrl& endpoint);

}  // namespace webpush

#endif  // NETWORKREMOTE_PUSH_WEBPUSH_H_
