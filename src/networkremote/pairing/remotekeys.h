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

#ifndef NETWORKREMOTE_PAIRING_REMOTEKEYS_H_
#define NETWORKREMOTE_PAIRING_REMOTEKEYS_H_

#include <QByteArray>
#include <QString>
#include <QStringList>

// The pre-shared keys remotes connect with over TLS, and the identities that
// name them. See "Keys" in docs/remote-protocol.md.
namespace remotekeys {

// Every key and secret, and the HKDF output, is this long.
constexpr int kKeySize = 32;
// The nonce and tag in a device identity are each this long.
constexpr int kIdentityPartSize = 16;
// Words in a pairing code.
constexpr int kPairingCodeWords = 8;

// What a PSK identity names.
enum class KeyKind {
  // Not an identity we know.
  Unknown,
  // "d1:", a nonce, "." and a tag: a paired client's own key.
  Device,
  // "p1": the pairing code Clementine is showing, typed.
  Pairing,
  // "l1": the link secret in the QR code Clementine is showing.
  Link,
};

// Whether |kind| pairs a new client: Pairing or Link.
inline bool IsPairing(KeyKind kind) {
  return kind == KeyKind::Pairing || kind == KeyKind::Link;
}

struct Identity {
  KeyKind kind = KeyKind::Unknown;
  // For a device identity, as sent.
  QByteArray nonce;
  QByteArray tag;
  // For a device identity, once RemotePairing has found whose it is: the
  // device id, and whether it was made with the secret the client is
  // re-keying to.
  QString id;
  bool new_secret = false;
  // Whether that client was removed from the paired phones.
  bool removed = false;
};

Identity ParseIdentity(const QByteArray& identity);
extern const char kPairingIdentity[];
extern const char kLinkIdentity[];

// A device identity for |secret|, with a new random nonce, as a client makes
// one for each connection.
QByteArray NewDeviceIdentity(const QByteArray& secret);
// Whether |identity|'s tag was made with |secret|, compared in constant time.
bool IdentityMatches(const Identity& identity, const QByteArray& secret);

// HKDF-SHA256 (RFC 5869). Every key here is made with empty info.
QByteArray Hkdf(const QByteArray& salt, const QByteArray& ikm, int length,
                const QByteArray& info = QByteArray());

// The pairing PSK for the pairing code |canonical_code|.
QByteArray PairingKey(const QString& canonical_code);
// The link PSK for the link secret |link_secret|.
QByteArray LinkKey(const QByteArray& link_secret);
// The tag Clementine publishes in its Zeroconf TXT record for |server_id|,
// which a client holding the server id can recognise and nobody else can
// turn back into it: 12 bytes of HKDF output in unpadded base64url.
QByteArray ZeroconfTag(const QString& server_id);
// The device PSK and identity key derived from a device secret.
QByteArray DevicePsk(const QByteArray& secret);
QByteArray IdentityKey(const QByteArray& secret);
// The key pushes to a device are sealed with, derived from its secret.
QByteArray PushKey(const QByteArray& secret);
// The tag of a device identity: the first kIdentityPartSize bytes of
// HMAC-SHA256(|identity_key|, |nonce|).
QByteArray IdentityTag(const QByteArray& identity_key, const QByteArray& nonce);

// The words pairing codes are made of: EFF's short wordlist 1 without
// "yo-yo", in order.
const QStringList& PairingWords();

// |typed| as the canonical form that goes into PairingKey: lower case, one
// hyphen between words. Any run of characters other than ASCII letters
// separates words, and only ASCII letters are lower-cased, whatever the
// locale. Empty unless it is kPairingCodeWords words from PairingWords().
QString CanonicalPairingCode(const QString& typed);

// A new random pairing code, in canonical form.
QString NewPairingCode();
// A new device id: 16 random bytes in unpadded base64url.
QString NewDeviceId();
// A new device secret or link secret: kKeySize random bytes.
QByteArray NewDeviceSecret();
QByteArray NewLinkSecret();

// |bytes| in unpadded base64url, as identities and links carry them.
QByteArray ToBase64Url(const QByteArray& bytes);

}  // namespace remotekeys

#endif  // NETWORKREMOTE_PAIRING_REMOTEKEYS_H_
