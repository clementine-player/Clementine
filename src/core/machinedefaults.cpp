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

#include "core/machinedefaults.h"

#include <QSettings>

#ifdef Q_OS_WIN32
#include <windows.h>
#endif

namespace MachineDefaults {

const char* kRegistryKey = "Software\\Clementine\\Defaults";

namespace {

QString& TestFile() {
  static QString path;
  return path;
}

}  // namespace

QVariant Value(const QString& group, const QString& key,
               const QVariant& fallback) {
  if (!TestFile().isEmpty()) {
    QSettings s(TestFile(), QSettings::IniFormat);
    s.beginGroup(group);
    return s.value(key, fallback);
  }

#ifdef Q_OS_WIN32
  // Read with the registry's own API rather than QSettings, which creates
  // the key when the process could write it, as an administrator can.
  const QString subkey = QString(kRegistryKey) + "\\" + group;
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_LOCAL_MACHINE,
                   reinterpret_cast<LPCWSTR>(subkey.utf16()),
                   reinterpret_cast<LPCWSTR>(key.utf16()),
                   RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &value,
                   &size) != ERROR_SUCCESS) {
    return fallback;
  }
  return static_cast<int>(value);
#else
  return fallback;
#endif
}

void SetFileForTesting(const QString& path) { TestFile() = path; }

}  // namespace MachineDefaults
