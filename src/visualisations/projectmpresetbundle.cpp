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

#include "projectmpresetbundle.h"

#include <QDataStream>
#include <QFile>
#include <QList>
#include <QtDebug>

namespace {

const char kIndexName[] = "/index";
const char kBundlesDir[] = "/bundles/";

QList<QByteArray> ReadList(const QString& filename) {
  QFile file(filename);
  if (!file.open(QIODevice::ReadOnly)) {
    qWarning() << "Failed to open projectM preset bundle" << filename;
    return QList<QByteArray>();
  }

  QList<QByteArray> ret;
  QDataStream stream(&file);
  // What pack_projectm_presets.py writes.
  stream.setVersion(QDataStream::Qt_6_0);
  stream >> ret;
  if (stream.status() != QDataStream::Ok) {
    qWarning() << "Corrupt projectM preset bundle" << filename;
    return QList<QByteArray>();
  }
  return ret;
}

}  // namespace

namespace ProjectMPresetBundle {

bool Exists(const QString& root) { return QFile::exists(root + kIndexName); }

QStringList List(const QString& root) {
  QStringList ret;
  for (const QByteArray& path : ReadList(root + kIndexName)) {
    ret << root + "/" + QString::fromUtf8(path);
  }
  return ret;
}

QByteArray Read(const QString& root, const QString& path) {
  if (!path.startsWith(root + "/")) return QByteArray();

  const QString relative = path.mid(root.length() + 1);
  const int slash = relative.lastIndexOf('/');
  if (slash == -1) return QByteArray();
  const QByteArray name = relative.mid(slash + 1).toUtf8();

  // Names and contents alternate.
  const QList<QByteArray> items =
      ReadList(root + kBundlesDir + relative.left(slash));
  for (int i = 0; i + 1 < items.count(); i += 2) {
    if (items[i] == name) return items[i + 1];
  }
  return QByteArray();
}

}  // namespace ProjectMPresetBundle
