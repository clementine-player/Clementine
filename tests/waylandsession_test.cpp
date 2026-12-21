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

#include "core/waylandsession.h"

#include "gtest/gtest.h"

namespace {

using Arguments = QList<QByteArray>;

TEST(WaylandSessionTest, AddsSessionAfterProgramName) {
  EXPECT_EQ(Arguments({"clementine", "-session", "abc-123", "song.mp3"}),
            WaylandSession::WithSession({"clementine", "song.mp3"}, "abc-123"));
}

TEST(WaylandSessionTest, LeavesArgumentsWithoutSavedSession) {
  EXPECT_EQ(Arguments({"clementine", "song.mp3"}),
            WaylandSession::WithSession({"clementine", "song.mp3"}, ""));
}

TEST(WaylandSessionTest, KeepsSessionAlreadyGiven) {
  const Arguments arguments = {"clementine", "-session", "from-manager"};
  EXPECT_EQ(arguments, WaylandSession::WithSession(arguments, "abc-123"));
}

TEST(WaylandSessionTest, LeavesOutSessionWithUnderscore) {
  // Qt would take "123" as the session's key and "abc" as its name.
  EXPECT_EQ(Arguments({"clementine"}),
            WaylandSession::WithSession({"clementine"}, "abc_123"));
}

}  // namespace
