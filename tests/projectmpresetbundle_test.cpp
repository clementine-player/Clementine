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

#include "visualisations/projectmpresetbundle.h"

#include <gtest/gtest.h>

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "test_utils.h"

namespace {

class ProjectMPresetBundleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.isValid());
    ASSERT_TRUE(QDir(root()).mkpath("bundles/Dancer"));
  }

  QString root() const { return dir_.path(); }

  void Write(const QString& name, const QList<QByteArray>& items) {
    QFile file(root() + "/" + name);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << items;
  }

  QTemporaryDir dir_;
};

TEST_F(ProjectMPresetBundleTest, Exists) {
  EXPECT_FALSE(ProjectMPresetBundle::Exists(root()));
  Write("index", {});
  EXPECT_TRUE(ProjectMPresetBundle::Exists(root()));
}

TEST_F(ProjectMPresetBundleTest, Lists) {
  Write("index", {"Dancer/Aurora/$$$ [a]; b.milk", "Dancer/\xc3\xa9.milk"});
  EXPECT_EQ(QStringList() << root() + "/Dancer/Aurora/$$$ [a]; b.milk"
                          << root() + "/Dancer/" + QChar(0xe9) + ".milk",
            ProjectMPresetBundle::List(root()));
}

TEST_F(ProjectMPresetBundleTest, Reads) {
  Write("bundles/Dancer/Aurora",
        {"a.milk", "contents of a", "\xc3\xa9.milk", "contents of e"});
  const QString dir = root() + "/Dancer/Aurora/";
  EXPECT_EQ("contents of a",
            ProjectMPresetBundle::Read(root(), dir + "a.milk"));
  EXPECT_EQ("contents of e",
            ProjectMPresetBundle::Read(root(), dir + QChar(0xe9) + ".milk"));
}

TEST_F(ProjectMPresetBundleTest, MissingPresets) {
  Write("bundles/Dancer/Aurora", {"a.milk", "contents of a"});
  // Contents aren't mistaken for a name.
  for (const QString& path :
       {root() + "/Dancer/Aurora/contents of a",
        root() + "/Dancer/Aurora/b.milk", root() + "/Dancer/Other/a.milk",
        root() + "/a.milk", QString("/elsewhere/Dancer/Aurora/a.milk")}) {
    EXPECT_TRUE(ProjectMPresetBundle::Read(root(), path).isNull())
        << path.toStdString();
  }
}

TEST_F(ProjectMPresetBundleTest, Truncated) {
  const QString name = "bundles/Dancer/Aurora";
  Write(name, {"a.milk", "contents of a"});
  QFile file(root() + "/" + name);
  ASSERT_TRUE(file.resize(file.size() - 1));
  EXPECT_TRUE(
      ProjectMPresetBundle::Read(root(), root() + "/Dancer/Aurora/a.milk")
          .isNull());
}

}  // namespace
