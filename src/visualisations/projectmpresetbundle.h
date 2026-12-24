/* This file is part of Clementine.
   Copyright 2026, David Sansome <me@davidsansome.com>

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

#ifndef PROJECTMPRESETBUNDLE_H
#define PROJECTMPRESETBUNDLE_H

#include <QByteArray>
#include <QString>
#include <QStringList>

// Reads the projectM presets that cmake/pack_projectm_presets.py packed, which
// describes the format. Each directory of presets is one file, because they
// compress far better together than one by one.
//
// A preset still has the path it would have as a file of its own: root, then
// the directory it was in, then its name.
namespace ProjectMPresetBundle {

// Whether root holds packed presets, rather than a file for each.
bool Exists(const QString& root);

// The paths of all the presets in root.
QStringList List(const QString& root);

// The contents of a preset List() returned, or a null QByteArray if it can't be
// read.
QByteArray Read(const QString& root, const QString& path);

}  // namespace ProjectMPresetBundle

#endif  // PROJECTMPRESETBUNDLE_H
