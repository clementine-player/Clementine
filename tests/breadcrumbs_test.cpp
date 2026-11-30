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

#include "core/breadcrumbs.h"

#include <QString>
#include <string>
#include <type_traits>

#include "gtest/gtest.h"

namespace {

using breadcrumbs::Category;
using breadcrumbs::Message;

// Text that isn't fixed can't become a breadcrumb. Runtime arrays and
// constexpr ones look the same to these checks; the first is turned away when
// Message's constructor reads it, which the build of every Add() call does.
static_assert(std::is_constructible_v<Message, const char (&)[6]>);
static_assert(!std::is_constructible_v<Message, const char*>);
static_assert(!std::is_constructible_v<Message, QString>);
static_assert(!std::is_constructible_v<Message, std::string>);

constexpr char kFixed[] = "Fixed";

TEST(BreadcrumbsTest, KeepsFixedText) {
  constexpr Message literal("Closed a playlist");
  EXPECT_STREQ("Closed a playlist", literal.text());

  constexpr Message array(kFixed);
  EXPECT_EQ(kFixed, array.text());
}

TEST(BreadcrumbsTest, NamesCategories) {
  EXPECT_STREQ("playlist", breadcrumbs::CategoryName(Category::kPlaylist));
  EXPECT_STREQ("playback", breadcrumbs::CategoryName(Category::kPlayback));
  EXPECT_STREQ("audio_cd", breadcrumbs::CategoryName(Category::kAudioCd));
  EXPECT_STREQ("devices", breadcrumbs::CategoryName(Category::kDevices));
  EXPECT_STREQ("remote", breadcrumbs::CategoryName(Category::kRemote));
}

TEST(BreadcrumbsTest, AddsNothingWithoutCrashReporting) {
  // Crash reporting isn't running in tests, so this is only kept from
  // crashing.
  breadcrumbs::Add(Category::kPlaylist, "Closed a playlist");
}

}  // namespace
