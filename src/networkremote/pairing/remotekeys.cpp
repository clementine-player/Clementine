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

#include "networkremote/pairing/remotekeys.h"

#include <QCryptographicHash>
#include <QFile>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>

#include "core/logging.h"

namespace remotekeys {

namespace {

const char kDevicePrefix[] = "d1:";
const char kPairingSalt[] = "clementine-remote-pairing-v1";
const char kLinkSalt[] = "clementine-remote-pairing-link-v1";
const char kZeroconfSalt[] = "clementine-remote-zeroconf-v1";
constexpr int kZeroconfTagSize = 12;
const char kDevicePskSalt[] = "clementine-remote-device-psk-v1";
const char kIdentityKeySalt[] = "clementine-remote-device-identity-v1";
const char kPushKeySalt[] = "clementine-remote-device-push-v1";
// 16 bytes in unpadded base64url.
constexpr int kBase64PartLength = 22;

// |text| as kIdentityPartSize bytes, or empty if it isn't their unpadded
// base64url.
QByteArray IdentityPart(const QByteArray& text) {
  static const QRegularExpression kBase64Url("^[A-Za-z0-9_-]+$");
  if (text.size() != kBase64PartLength ||
      !kBase64Url.match(QString::fromLatin1(text)).hasMatch()) {
    return QByteArray();
  }
  const QByteArray bytes = QByteArray::fromBase64(
      text, QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
  // Only the canonical encoding, so each identity has one spelling.
  if (bytes.size() != kIdentityPartSize || ToBase64Url(bytes) != text) {
    return QByteArray();
  }
  return bytes;
}

QByteArray RandomBytes(int length) {
  QByteArray bytes(length, '\0');
  for (int i = 0; i < length; ++i) {
    bytes[i] = char(QRandomGenerator::system()->bounded(256));
  }
  return bytes;
}

}  // namespace

const char kPairingIdentity[] = "p1";
const char kLinkIdentity[] = "l1";

QByteArray ToBase64Url(const QByteArray& bytes) {
  return bytes.toBase64(QByteArray::Base64UrlEncoding |
                        QByteArray::OmitTrailingEquals);
}

Identity ParseIdentity(const QByteArray& identity) {
  Identity ret;
  if (identity == kPairingIdentity) {
    ret.kind = KeyKind::Pairing;
  } else if (identity == kLinkIdentity) {
    ret.kind = KeyKind::Link;
  } else if (identity.startsWith(kDevicePrefix)) {
    const QList<QByteArray> parts =
        identity.mid(int(strlen(kDevicePrefix))).split('.');
    if (parts.size() == 2) {
      const QByteArray nonce = IdentityPart(parts[0]);
      const QByteArray tag = IdentityPart(parts[1]);
      if (!nonce.isEmpty() && !tag.isEmpty()) {
        ret.kind = KeyKind::Device;
        ret.nonce = nonce;
        ret.tag = tag;
      }
    }
  }
  return ret;
}

QByteArray NewDeviceIdentity(const QByteArray& secret) {
  const QByteArray nonce = RandomBytes(kIdentityPartSize);
  return kDevicePrefix + ToBase64Url(nonce) + "." +
         ToBase64Url(IdentityTag(IdentityKey(secret), nonce));
}

bool IdentityMatches(const Identity& identity, const QByteArray& secret) {
  if (identity.kind != KeyKind::Device) return false;
  const QByteArray expected = IdentityTag(IdentityKey(secret), identity.nonce);
  if (expected.size() != identity.tag.size()) return false;
  unsigned char difference = 0;
  for (int i = 0; i < expected.size(); ++i) {
    difference |= expected[i] ^ identity.tag[i];
  }
  return difference == 0;
}

QByteArray Hkdf(const QByteArray& salt, const QByteArray& ikm, int length,
                const QByteArray& info) {
  const QByteArray prk =
      QMessageAuthenticationCode::hash(ikm, salt, QCryptographicHash::Sha256);
  QByteArray okm;
  QByteArray block;
  for (char counter = 1; okm.size() < length; ++counter) {
    block.append(info);
    block.append(counter);
    block = QMessageAuthenticationCode::hash(block, prk,
                                             QCryptographicHash::Sha256);
    okm.append(block);
  }
  return okm.left(length);
}

QByteArray PairingKey(const QString& canonical_code) {
  return Hkdf(kPairingSalt, canonical_code.toUtf8(), kKeySize);
}

QByteArray LinkKey(const QByteArray& link_secret) {
  return Hkdf(kLinkSalt, link_secret, kKeySize);
}

QByteArray ZeroconfTag(const QString& server_id) {
  return ToBase64Url(
      Hkdf(kZeroconfSalt, server_id.toUtf8(), kKeySize).left(kZeroconfTagSize));
}

QByteArray DevicePsk(const QByteArray& secret) {
  return Hkdf(kDevicePskSalt, secret, kKeySize);
}

QByteArray IdentityKey(const QByteArray& secret) {
  return Hkdf(kIdentityKeySalt, secret, kKeySize);
}

QByteArray PushKey(const QByteArray& secret) {
  return Hkdf(kPushKeySalt, secret, kKeySize);
}

QByteArray IdentityTag(const QByteArray& identity_key,
                       const QByteArray& nonce) {
  return QMessageAuthenticationCode::hash(nonce, identity_key,
                                          QCryptographicHash::Sha256)
      .left(kIdentityPartSize);
}

const QStringList& PairingWords() {
  static const QStringList kWords = []() {
    QFile file(":/remote/pairingwords.txt");
    if (!file.open(QIODevice::ReadOnly)) {
      qLog(Error) << "Couldn't read the pairing words";
      return QStringList();
    }
    // Split on any whitespace, so a checkout with Windows line endings reads
    // the same words.
    static const QRegularExpression kWhitespace("\\s+");
    return QString::fromUtf8(file.readAll())
        .split(kWhitespace, Qt::SkipEmptyParts);
  }();
  return kWords;
}

QString CanonicalPairingCode(const QString& typed) {
  QString lower = typed;
  for (QChar& c : lower) {
    if (c >= 'A' && c <= 'Z') c = QChar(c.unicode() - 'A' + 'a');
  }
  static const QRegularExpression kSeparators("[^a-z]+");
  const QStringList words = lower.split(kSeparators, Qt::SkipEmptyParts);
  if (words.size() != kPairingCodeWords) return QString();

  static const QSet<QString> kKnown(PairingWords().begin(),
                                    PairingWords().end());
  for (const QString& word : words) {
    if (!kKnown.contains(word)) return QString();
  }
  return words.join('-');
}

QString NewPairingCode() {
  const QStringList& words = PairingWords();
  QStringList code;
  for (int i = 0; i < kPairingCodeWords; ++i) {
    code << words[QRandomGenerator::system()->bounded(int(words.size()))];
  }
  return code.join('-');
}

QString NewDeviceId() {
  return QString::fromLatin1(ToBase64Url(RandomBytes(16)));
}

QByteArray NewDeviceSecret() { return RandomBytes(kKeySize); }

QByteArray NewLinkSecret() { return RandomBytes(kKeySize); }

}  // namespace remotekeys
