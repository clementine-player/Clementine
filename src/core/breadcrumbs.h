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

#ifndef CORE_BREADCRUMBS_H_
#define CORE_BREADCRUMBS_H_

#include <cstddef>

// Breadcrumbs: a trail of what Clementine did in the run up to a crash, sent
// with its crash report (see CrashReporting) to show how it got there.
//
// A breadcrumb is only ever fixed text written in the code, such as "Closed a
// playlist": never a song, a file name, a QString or anything else that comes
// from the user or the computer, so a report can't carry their data this way.
// The compiler enforces it: Message only takes text it can read while it
// compiles, which a string literal or a constexpr array is, and nothing else
// is.
//
// Each breadcrumb is written to disk as it's added, so that it survives the
// crash. Add them for things that happen now and then, such as the user doing
// something, not in loops or for each song in a playlist.
namespace breadcrumbs {

// What part of Clementine a breadcrumb is about.
enum class Category {
  kPlaylist,
  kPlayback,
  kAudioCd,
  kDevices,
  kRemote,
};

namespace internal {
// Not constexpr, so calling it while compiling fails, with its name in the
// error.
void BreadcrumbMustBeFixedText();
}  // namespace internal

// A breadcrumb's text, fixed when Clementine is compiled.
class Message {
 public:
  // Implicit, so a string literal can be passed straight to Add().
  template <std::size_t N>
  consteval Message(const char (&text)[N])  // NOLINT(runtime/explicit)
      : text_(text) {
    // Reading the text here, while compiling, is what turns away anything
    // that isn't fixed: the contents of an array that can change aren't
    // known until Clementine runs.
    if (N < 2 || text[N - 1] != '\0') internal::BreadcrumbMustBeFixedText();
  }

  const char* text() const { return text_; }

 private:
  const char* text_;
};

// Adds a breadcrumb to the next crash report, if crash reporting is running.
void Add(Category category, Message message);

// The name Sentry shows for a category. Public for tests.
const char* CategoryName(Category category);

}  // namespace breadcrumbs

#endif  // CORE_BREADCRUMBS_H_
