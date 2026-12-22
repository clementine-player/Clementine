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

#include "networkremote/push/pushnudge.h"

#include <QRandomGenerator>
#include <string>

#include "airplay/airplaycrypto.h"

namespace pushnudge {

QByteArray Seal(const QByteArray& key, const cpb::remote::PushNudge& nudge) {
  QByteArray nonce(kNonceSize, '\0');
  QRandomGenerator::system()->generate(nonce.begin(), nonce.end());
  return Seal(key, nonce, nudge);
}

QByteArray Seal(const QByteArray& key, const QByteArray& nonce,
                const cpb::remote::PushNudge& nudge) {
  const QByteArray plain = QByteArray::fromStdString(nudge.SerializeAsString());
  QByteArray sealed = nonce;
  sealed.append(airplay::Seal(key, nonce, QByteArray(), plain));
  return sealed;
}

bool Open(const QByteArray& key, const QByteArray& sealed,
          cpb::remote::PushNudge* nudge) {
  if (sealed.size() < kNonceSize) return false;
  QByteArray plain;
  return airplay::Open(key, sealed.left(kNonceSize), QByteArray(),
                       sealed.mid(kNonceSize), &plain) &&
         nudge->ParseFromArray(plain.constData(), plain.size());
}

}  // namespace pushnudge
