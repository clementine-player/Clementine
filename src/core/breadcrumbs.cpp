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

#include "config.h"
#include "core/crashreporting.h"

#ifdef HAVE_SENTRY
#include <sentry.h>
#endif

namespace breadcrumbs {

void Add(Category category, Message message) {
#ifdef HAVE_SENTRY
  // Before sentry_init(), or without it, Sentry would only keep them in
  // memory.
  if (!CrashReporting::IsRunning()) return;

  sentry_value_t breadcrumb =
      sentry_value_new_breadcrumb("default", message.text());
  sentry_value_set_by_key(breadcrumb, "category",
                          sentry_value_new_string(CategoryName(category)));
  sentry_add_breadcrumb(breadcrumb);
#else
  static_cast<void>(category);
  static_cast<void>(message);
#endif
}

const char* CategoryName(Category category) {
  switch (category) {
    case Category::kPlaylist:
      return "playlist";
    case Category::kPlayback:
      return "playback";
    case Category::kAudioCd:
      return "audio_cd";
    case Category::kDevices:
      return "devices";
    case Category::kRemote:
      return "remote";
  }
  return "unknown";
}

}  // namespace breadcrumbs
