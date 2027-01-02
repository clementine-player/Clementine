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

#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>

#include "core/crashreporting.h"
#include "gtest/gtest.h"
#include "songinfo/lyricsfetcher.h"
#include "songinfo/songinfobase.h"

namespace {

class MachineDefaultsTest : public ::testing::Test {
 protected:
  static void SetUpTestCase() {
    settings_dir_ = new QTemporaryDir;
    // In an INI file there rather than, on Windows, the registry, which
    // setPath() doesn't move.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       settings_dir_->path());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       settings_dir_->path());
  }

  static void TearDownTestCase() {
    delete settings_dir_;
    settings_dir_ = nullptr;
  }

  void SetUp() override {
    QSettings().clear();
    defaults_file_ = settings_dir_->filePath("machine-defaults.ini");
    QSettings(defaults_file_, QSettings::IniFormat).clear();
    MachineDefaults::SetFileForTesting(defaults_file_);
  }

  void TearDown() override { MachineDefaults::SetFileForTesting(QString()); }

  // As the installer writes them, with 0 and 1 for off and on.
  void SetMachineDefault(const char* group, const char* key, int value) {
    QSettings s(defaults_file_, QSettings::IniFormat);
    s.beginGroup(group);
    s.setValue(key, value);
  }

  static void SetUserValue(const char* group, const char* key, bool value) {
    QSettings s;
    s.beginGroup(group);
    s.setValue(key, value);
  }

  static QTemporaryDir* settings_dir_;
  QString defaults_file_;
};

QTemporaryDir* MachineDefaultsTest::settings_dir_ = nullptr;

TEST_F(MachineDefaultsTest, FallbackWithoutDefaults) {
  EXPECT_EQ(QVariant(true), MachineDefaults::Value("Group", "key", true));
}

TEST_F(MachineDefaultsTest, ValueFromDefaults) {
  SetMachineDefault("Group", "key", 0);
  EXPECT_FALSE(MachineDefaults::Value("Group", "key", true).toBool());
  // Only that group's.
  EXPECT_TRUE(MachineDefaults::Value("Other", "key", true).toBool());
}

TEST_F(MachineDefaultsTest, AllOnWithoutDefaults) {
  EXPECT_TRUE(CrashReporting::IsEnabled());
  EXPECT_TRUE(LyricsFetcher::OnlineEnabled());
  EXPECT_TRUE(SongInfoBase::OnlineInfoEnabled());
}

TEST_F(MachineDefaultsTest, InstallerTurnedOff) {
  SetMachineDefault(CrashReporting::kSettingsGroup,
                    CrashReporting::kAskAfterCrash, 0);
  SetMachineDefault(LyricsFetcher::kSettingsGroup,
                    LyricsFetcher::kOnlineLyricsKey, 0);
  SetMachineDefault(SongInfoBase::kSettingsGroup, SongInfoBase::kOnlineInfoKey,
                    0);

  EXPECT_FALSE(CrashReporting::IsEnabled());
  EXPECT_FALSE(LyricsFetcher::OnlineEnabled());
  EXPECT_FALSE(SongInfoBase::OnlineInfoEnabled());
}

TEST_F(MachineDefaultsTest, UserSettingWins) {
  SetMachineDefault(CrashReporting::kSettingsGroup,
                    CrashReporting::kAskAfterCrash, 0);
  SetMachineDefault(SongInfoBase::kSettingsGroup, SongInfoBase::kOnlineInfoKey,
                    1);

  SetUserValue(CrashReporting::kSettingsGroup, CrashReporting::kAskAfterCrash,
               true);
  SetUserValue(SongInfoBase::kSettingsGroup, SongInfoBase::kOnlineInfoKey,
               false);

  EXPECT_TRUE(CrashReporting::IsEnabled());
  EXPECT_FALSE(SongInfoBase::OnlineInfoEnabled());
}

// The installer's privacy page writes a value for each setting that it
// offers, and those must be the settings Clementine reads.
TEST(MachineDefaultsInstallerTest, InstallerWritesTheSettingsRead) {
  QFile file(INSTALLER_SCRIPT);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly | QIODevice::Text));
  const QString script = QString::fromUtf8(file.readAll());

  const QRegularExpression key_re(R"re(!define PRIVACY_KEY "([^"]+)")re");
  const QRegularExpressionMatch key = key_re.match(script);
  ASSERT_TRUE(key.hasMatch());
  EXPECT_EQ(QString(MachineDefaults::kRegistryKey), key.captured(1));

  QSet<QString> written;
  const QRegularExpression write_re(
      R"re(WriteRegDWORD HKLM "\$\{PRIVACY_KEY\}\\([^"]+)" "([^"]+)")re");
  for (const QRegularExpressionMatch& match : write_re.globalMatch(script)) {
    written << match.captured(1) + "/" + match.captured(2);
  }

  const QSet<QString> read = {
      QString(CrashReporting::kSettingsGroup) + "/" +
          CrashReporting::kAskAfterCrash,
      QString(LyricsFetcher::kSettingsGroup) + "/" +
          LyricsFetcher::kOnlineLyricsKey,
      QString(SongInfoBase::kSettingsGroup) + "/" +
          SongInfoBase::kOnlineInfoKey,
  };
  EXPECT_EQ(read, written);
}

}  // namespace
