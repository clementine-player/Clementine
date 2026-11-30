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

#include "core/crashreporting.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "gtest/gtest.h"

namespace {

class CrashReportingTest : public ::testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(dir_.isValid()); }

  // Saves an empty file at path, relative to the database.
  void SaveFile(const QString& path) {
    const QFileInfo info(dir_.path() + "/" + path);
    ASSERT_TRUE(info.dir().mkpath("."));
    QFile file(info.filePath());
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  // The file names of the pending reports.
  QStringList Pending() const {
    QStringList names;
    for (const QString& report : CrashReporting::PendingReports(dir_.path())) {
      names << QFileInfo(report).fileName();
    }
    return names;
  }

  QTemporaryDir dir_;
};

TEST_F(CrashReportingTest, KeepsReports) {
  ASSERT_TRUE(CrashReporting::KeepReport(dir_.path(), "b", "second"));
  ASSERT_TRUE(CrashReporting::KeepReport(dir_.path(), "a", "first"));

  EXPECT_EQ(QStringList() << "a.envelope" << "b.envelope", Pending());

  QFile file(CrashReporting::PendingReports(dir_.path()).first());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(QByteArray("first"), file.readAll());
}

TEST_F(CrashReportingTest, NoReportsAtFirst) {
  EXPECT_TRUE(Pending().isEmpty());
}

TEST_F(CrashReportingTest, RemovesOldReports) {
  SaveFile("unsent/unexpected.dmp");
  SaveFile("unsent/forced/forced.dmp");
  SaveFile("next-crash-forced");
  ASSERT_TRUE(CrashReporting::KeepReport(dir_.path(), "new", "envelope"));

  CrashReporting::RemoveOldReports(dir_.path());

  EXPECT_EQ(QStringList() << "new.envelope", Pending());
  EXPECT_EQ(QStringList() << "new.envelope",
            QDir(dir_.path() + "/unsent")
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot));
  EXPECT_FALSE(QFile::exists(dir_.path() + "/next-crash-forced"));
}

}  // namespace
