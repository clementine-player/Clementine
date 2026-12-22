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

#include "networkremote/push/webpush.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QtEndian>
#include <memory>

#include "networkremote/pairing/remotekeys.h"

namespace webpush {

namespace {

const char kGroup[] = "P-256";
// Who to contact about the messages, which RFC 8292 asks for.
const char kSubject[] = "https://www.clementine-player.org";

constexpr int kSaltSize = 16;
constexpr int kContentKeySize = 16;
constexpr int kNonceSize = 12;
constexpr int kTagSize = 16;
// The size of a record. A message is one, which may be shorter.
constexpr quint32 kRecordSize = 4096;
// Marks the end of the last record's plaintext.
constexpr char kLastRecord = 2;
// Each of the two numbers in a signature.
constexpr int kSignaturePartSize = 32;

template <auto Free>
struct Deleter {
  template <typename T>
  void operator()(T* p) const {
    Free(p);
  }
};
// Takes back any errors OpenSSL queues while it exists. Qt's TLS sockets on
// this thread would take one left behind for their own.
class ErrorScope {
 public:
  ErrorScope() { ERR_set_mark(); }
  ~ErrorScope() { ERR_pop_to_mark(); }
  ErrorScope(const ErrorScope&) = delete;
  ErrorScope& operator=(const ErrorScope&) = delete;
};

using Bignum = std::unique_ptr<BIGNUM, Deleter<BN_clear_free>>;
using Cipher = std::unique_ptr<EVP_CIPHER_CTX, Deleter<EVP_CIPHER_CTX_free>>;
using Digest = std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX_free>>;
using Group = std::unique_ptr<EC_GROUP, Deleter<EC_GROUP_free>>;
using Key = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>>;
using KeyContext = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX_free>>;
using ParamBuilder =
    std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD_free>>;
using Params = std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM_free>>;
using Point = std::unique_ptr<EC_POINT, Deleter<EC_POINT_free>>;
using Signature = std::unique_ptr<ECDSA_SIG, Deleter<ECDSA_SIG_free>>;

const uint8_t* Bytes(const QByteArray& data) {
  return reinterpret_cast<const uint8_t*>(data.constData());
}

uint8_t* Bytes(QByteArray* data) {
  return reinterpret_cast<uint8_t*>(data->data());
}

// |public_key| with its |private_key|, or alone if that's empty, for OpenSSL.
// Null if they aren't valid.
Key MakeKey(const QByteArray& public_key, const QByteArray& private_key) {
  if (public_key.size() != kPublicKeySize) return nullptr;
  Bignum number;
  ParamBuilder builder(OSSL_PARAM_BLD_new());
  if (!builder ||
      !OSSL_PARAM_BLD_push_utf8_string(builder.get(),
                                       OSSL_PKEY_PARAM_GROUP_NAME, kGroup, 0) ||
      !OSSL_PARAM_BLD_push_octet_string(builder.get(), OSSL_PKEY_PARAM_PUB_KEY,
                                        public_key.constData(),
                                        public_key.size())) {
    return nullptr;
  }
  if (!private_key.isEmpty()) {
    number.reset(BN_bin2bn(Bytes(private_key), private_key.size(), nullptr));
    if (!number || !OSSL_PARAM_BLD_push_BN(
                       builder.get(), OSSL_PKEY_PARAM_PRIV_KEY, number.get())) {
      return nullptr;
    }
  }
  const Params params(OSSL_PARAM_BLD_to_param(builder.get()));
  const KeyContext context(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  EVP_PKEY* key = nullptr;
  if (!params || !context || EVP_PKEY_fromdata_init(context.get()) <= 0 ||
      EVP_PKEY_fromdata(
          context.get(), &key,
          private_key.isEmpty() ? EVP_PKEY_PUBLIC_KEY : EVP_PKEY_KEYPAIR,
          params.get()) <= 0) {
    return nullptr;
  }
  return Key(key);
}

// The secret |ours| and |theirs| agree on, or empty if they can't.
QByteArray SharedSecret(EVP_PKEY* ours, EVP_PKEY* theirs) {
  const KeyContext context(EVP_PKEY_CTX_new(ours, nullptr));
  QByteArray secret(32, '\0');
  size_t size = secret.size();
  // Setting the peer also checks that its key is a point on the curve.
  if (!context || EVP_PKEY_derive_init(context.get()) <= 0 ||
      EVP_PKEY_derive_set_peer(context.get(), theirs) <= 0 ||
      EVP_PKEY_derive(context.get(), Bytes(&secret), &size) <= 0 ||
      size != size_t(secret.size())) {
    return QByteArray();
  }
  return secret;
}

// |plain| in AES-128-GCM, followed by the tag. Empty if that fails.
QByteArray Aes128Gcm(const QByteArray& key, const QByteArray& nonce,
                     const QByteArray& plain) {
  const Cipher context(EVP_CIPHER_CTX_new());
  QByteArray sealed(plain.size() + kTagSize, '\0');
  int size = 0;
  int final_size = 0;
  if (!context ||
      !EVP_EncryptInit_ex(context.get(), EVP_aes_128_gcm(), nullptr, Bytes(key),
                          Bytes(nonce)) ||
      !EVP_EncryptUpdate(context.get(), Bytes(&sealed), &size, Bytes(plain),
                         plain.size()) ||
      !EVP_EncryptFinal_ex(context.get(), Bytes(&sealed) + size, &final_size) ||
      !EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_GET_TAG, kTagSize,
                           Bytes(&sealed) + plain.size())) {
    return QByteArray();
  }
  return sealed;
}

// |message|'s ES256 signature as a JWT has it, the two numbers side by side.
// Empty if that fails.
QByteArray SignEs256(EVP_PKEY* key, const QByteArray& message) {
  const Digest context(EVP_MD_CTX_new());
  size_t size = 0;
  if (!context ||
      EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, key) <=
          0 ||
      EVP_DigestSign(context.get(), nullptr, &size, Bytes(message),
                     message.size()) <= 0) {
    return QByteArray();
  }
  QByteArray der(int(size), '\0');
  if (EVP_DigestSign(context.get(), Bytes(&der), &size, Bytes(message),
                     message.size()) <= 0) {
    return QByteArray();
  }
  const uint8_t* start = Bytes(std::as_const(der));
  const Signature signature(d2i_ECDSA_SIG(nullptr, &start, long(size)));
  QByteArray ret(2 * kSignaturePartSize, '\0');
  if (!signature ||
      BN_bn2binpad(ECDSA_SIG_get0_r(signature.get()), Bytes(&ret),
                   kSignaturePartSize) < 0 ||
      BN_bn2binpad(ECDSA_SIG_get0_s(signature.get()),
                   Bytes(&ret) + kSignaturePartSize, kSignaturePartSize) < 0) {
    return QByteArray();
  }
  return ret;
}

QByteArray JsonPart(const QJsonObject& object) {
  return remotekeys::ToBase64Url(
      QJsonDocument(object).toJson(QJsonDocument::Compact));
}

}  // namespace

QByteArray NewPrivateKey() {
  const ErrorScope errors;
  const Key key(EVP_EC_gen(kGroup));
  BIGNUM* number = nullptr;
  if (!key ||
      !EVP_PKEY_get_bn_param(key.get(), OSSL_PKEY_PARAM_PRIV_KEY, &number)) {
    return QByteArray();
  }
  const Bignum owned(number);
  QByteArray ret(kPrivateKeySize, '\0');
  if (BN_bn2binpad(number, Bytes(&ret), kPrivateKeySize) < 0) {
    return QByteArray();
  }
  return ret;
}

QByteArray PublicKey(const QByteArray& private_key) {
  const ErrorScope errors;
  if (private_key.size() != kPrivateKeySize) return QByteArray();
  const Group group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1));
  const Bignum number(BN_bin2bn(Bytes(private_key), kPrivateKeySize, nullptr));
  if (!group || !number || BN_is_zero(number.get()) ||
      BN_cmp(number.get(), EC_GROUP_get0_order(group.get())) >= 0) {
    return QByteArray();
  }
  const Point point(EC_POINT_new(group.get()));
  QByteArray ret(kPublicKeySize, '\0');
  if (!point ||
      !EC_POINT_mul(group.get(), point.get(), number.get(), nullptr, nullptr,
                    nullptr) ||
      EC_POINT_point2oct(group.get(), point.get(),
                         POINT_CONVERSION_UNCOMPRESSED, Bytes(&ret), ret.size(),
                         nullptr) != size_t(kPublicKeySize)) {
    return QByteArray();
  }
  return ret;
}

QByteArray Encrypt(const QByteArray& plain, const QByteArray& p256dh,
                   const QByteArray& auth) {
  QByteArray salt(kSaltSize, '\0');
  QRandomGenerator::system()->generate(salt.begin(), salt.end());
  return Encrypt(plain, p256dh, auth, NewPrivateKey(), salt);
}

QByteArray Encrypt(const QByteArray& plain, const QByteArray& p256dh,
                   const QByteArray& auth, const QByteArray& private_key,
                   const QByteArray& salt) {
  const ErrorScope errors;
  if (auth.size() != kAuthSize || salt.size() != kSaltSize ||
      plain.size() + 1 + kTagSize > int(kRecordSize)) {
    return QByteArray();
  }
  const QByteArray public_key = PublicKey(private_key);
  const Key ours = MakeKey(public_key, private_key);
  const Key theirs = MakeKey(p256dh, QByteArray());
  if (!ours || !theirs) return QByteArray();
  const QByteArray shared = SharedSecret(ours.get(), theirs.get());
  if (shared.isEmpty()) return QByteArray();

  // Each of these strings goes into the key with the zero that ends it.
  QByteArray info("WebPush: info", sizeof("WebPush: info"));
  info.append(p256dh);
  info.append(public_key);
  const QByteArray ikm = remotekeys::Hkdf(auth, shared, 32, info);
  const QByteArray content_key =
      remotekeys::Hkdf(salt, ikm, kContentKeySize,
                       QByteArray("Content-Encoding: aes128gcm",
                                  sizeof("Content-Encoding: aes128gcm")));
  const QByteArray nonce = remotekeys::Hkdf(
      salt, ikm, kNonceSize,
      QByteArray("Content-Encoding: nonce", sizeof("Content-Encoding: nonce")));

  QByteArray record = plain;
  record.append(kLastRecord);
  const QByteArray sealed = Aes128Gcm(content_key, nonce, record);
  if (sealed.isEmpty()) return QByteArray();

  // RFC 8188's header, with our public key as the key's id.
  const quint32 record_size = qToBigEndian(kRecordSize);
  QByteArray body = salt;
  body.append(reinterpret_cast<const char*>(&record_size), sizeof(record_size));
  body.append(char(public_key.size()));
  body.append(public_key);
  body.append(sealed);
  return body;
}

QByteArray Authorization(const QUrl& endpoint, const QByteArray& private_key,
                         const QDateTime& expires) {
  const ErrorScope errors;
  const QByteArray public_key = PublicKey(private_key);
  const Key key = MakeKey(public_key, private_key);
  if (!key) return QByteArray();

  // The endpoint's origin: its scheme, host, and port if it isn't the usual.
  QUrl origin;
  origin.setScheme(endpoint.scheme());
  origin.setHost(endpoint.host());
  if (endpoint.port() != 443) origin.setPort(endpoint.port());

  QByteArray token = JsonPart({{"typ", "JWT"}, {"alg", "ES256"}});
  token.append('.');
  token.append(JsonPart({{"aud", QString::fromLatin1(origin.toEncoded())},
                         {"exp", expires.toSecsSinceEpoch()},
                         {"sub", kSubject}}));
  const QByteArray signature = SignEs256(key.get(), token);
  if (signature.isEmpty()) return QByteArray();
  token.append('.');
  token.append(remotekeys::ToBase64Url(signature));

  QByteArray header = "vapid t=";
  header.append(token);
  header.append(", k=");
  header.append(remotekeys::ToBase64Url(public_key));
  return header;
}

bool IsEndpoint(const QUrl& endpoint) {
  return endpoint.isValid() && endpoint.scheme() == "https" &&
         !endpoint.host().isEmpty() && endpoint.userInfo().isEmpty();
}

}  // namespace webpush
