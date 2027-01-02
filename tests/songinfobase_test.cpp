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

#include "songinfo/songinfobase.h"

#include <gtest/gtest.h>

#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>

#include "songinfo/songinfofetcher.h"
#include "songinfo/songinfoprovider.h"
#include "test_utils.h"

namespace {

// With no providers, so nothing is fetched.
class TestInfoView : public SongInfoBase {
 public:
  TestInfoView() { SetPlaceholderText("Nothing playing"); }

  QLabel* placeholder() const {
    for (QLabel* label : findChildren<QLabel*>()) {
      if (label->text() == "Nothing playing") return label;
    }
    return nullptr;
  }
};

// Counts the songs it's asked about, and never answers.
class FakeProvider : public SongInfoProvider {
 public:
  explicit FakeProvider(bool online) : online_(online) {}

  void FetchInfo(int id, const Song& metadata) override { ++fetches_; }
  bool IsOnline() const override { return online_; }

  int fetches() const { return fetches_; }

 private:
  const bool online_;
  int fetches_ = 0;
};

class FakeInfoView : public SongInfoBase {
 public:
  // Takes ownership of the provider.
  explicit FakeInfoView(FakeProvider* provider) {
    provider->setParent(this);
    fetcher_->AddProvider(provider);
    SetPlaceholderText("Nothing playing");
    SetOfflinePlaceholderText("Turned off");
  }

  QString placeholder() const {
    for (QLabel* label : findChildren<QLabel*>()) {
      if (label->isVisible()) return label->text();
    }
    return QString();
  }
};

Song MakeSong(const QString& title) {
  Song song;
  song.Init(title, "Artist", "Album", 100);
  return song;
}

TEST(SongInfoBaseTest, PlaceholderWhenNothingPlays) {
  TestInfoView view;
  view.show();
  ASSERT_TRUE(view.placeholder());
  EXPECT_TRUE(view.placeholder()->isVisible());

  view.SongChanged(MakeSong("One"));
  EXPECT_FALSE(view.placeholder()->isVisible());

  // Stopped.
  view.SongFinished();
  EXPECT_TRUE(view.placeholder()->isVisible());

  // The same song again is shown again.
  view.SongChanged(MakeSong("One"));
  EXPECT_FALSE(view.placeholder()->isVisible());
}

TEST(SongInfoBaseTest, HiddenViewCatchesUpWhenShown) {
  TestInfoView view;
  view.SongChanged(MakeSong("One"));
  view.show();
  EXPECT_FALSE(view.placeholder()->isVisible());
}

class SongInfoBaseOnlineTest : public ::testing::Test {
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

  void SetUp() override { QSettings().remove(SongInfoBase::kSettingsGroup); }

  static void SetOnline(bool online) {
    QSettings s;
    s.beginGroup(SongInfoBase::kSettingsGroup);
    s.setValue(SongInfoBase::kOnlineInfoKey, online);
  }

  static QTemporaryDir* settings_dir_;
};

QTemporaryDir* SongInfoBaseOnlineTest::settings_dir_ = nullptr;

TEST_F(SongInfoBaseOnlineTest, OnlineByDefault) {
  EXPECT_TRUE(SongInfoBase::OnlineInfoEnabled());

  FakeProvider* provider = new FakeProvider(true);
  FakeInfoView view(provider);
  view.show();
  view.SongChanged(MakeSong("One"));
  EXPECT_EQ(1, provider->fetches());
}

TEST_F(SongInfoBaseOnlineTest, OfflineSkipsOnlineProviders) {
  SetOnline(false);

  FakeProvider* provider = new FakeProvider(true);
  FakeInfoView view(provider);
  view.show();
  view.SongChanged(MakeSong("One"));
  EXPECT_EQ(0, provider->fetches());
  EXPECT_EQ("Turned off", view.placeholder());

  // Stopped.
  view.SongFinished();
  EXPECT_EQ("Nothing playing", view.placeholder());
}

TEST_F(SongInfoBaseOnlineTest, OfflineKeepsOtherProviders) {
  SetOnline(false);

  FakeProvider* provider = new FakeProvider(false);
  FakeInfoView view(provider);
  view.show();
  view.SongChanged(MakeSong("One"));
  EXPECT_EQ(1, provider->fetches());
  EXPECT_EQ(QString(), view.placeholder());
}

TEST_F(SongInfoBaseOnlineTest, TurningOnFetchesTheSongShowing) {
  SetOnline(false);

  FakeProvider* provider = new FakeProvider(true);
  FakeInfoView view(provider);
  view.show();
  view.SongChanged(MakeSong("One"));
  EXPECT_EQ(0, provider->fetches());

  SetOnline(true);
  view.ReloadSettings();
  EXPECT_EQ(1, provider->fetches());

  // Settings saved without this one changing don't fetch again.
  view.ReloadSettings();
  EXPECT_EQ(1, provider->fetches());
}

TEST_F(SongInfoBaseOnlineTest, TurningOnWhileHiddenFetchesWhenShown) {
  SetOnline(false);

  FakeProvider* provider = new FakeProvider(true);
  FakeInfoView view(provider);
  view.show();
  view.SongChanged(MakeSong("One"));
  view.hide();

  SetOnline(true);
  view.ReloadSettings();
  EXPECT_EQ(0, provider->fetches());

  view.show();
  EXPECT_EQ(1, provider->fetches());
}

}  // namespace
