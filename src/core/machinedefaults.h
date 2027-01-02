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

#ifndef CORE_MACHINEDEFAULTS_H_
#define CORE_MACHINEDEFAULTS_H_

#include <QString>
#include <QVariant>

// Settings chosen for everyone on the computer, by the Windows installer's
// privacy page: each is used until a user sets their own. The installer runs
// as an administrator, for the whole computer, so it can't reach the settings
// of the users who'll run Clementine.
namespace MachineDefaults {

// Where the installer writes them, in HKEY_LOCAL_MACHINE's 64-bit view: a key
// for each settings group, holding a DWORD value for each setting.
extern const char* kRegistryKey;

// The computer's default for a setting, or fallback if it has none.
QVariant Value(const QString& group, const QString& key,
               const QVariant& fallback);

// Reads them from this INI file, on any platform, rather than the registry.
// An empty path goes back to the registry.
void SetFileForTesting(const QString& path);

}  // namespace MachineDefaults

#endif  // CORE_MACHINEDEFAULTS_H_
