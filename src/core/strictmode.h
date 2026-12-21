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

#ifndef CORE_STRICTMODE_H_
#define CORE_STRICTMODE_H_

// Strict mode: like Android's StrictMode, it logs work that makes the GUI
// unresponsive.  It's off unless CLEMENTINE_STRICT_MODE is set, and then it
// logs a warning for:
//
//  - each event on the GUI thread that takes longer than the threshold to
//    handle, naming the class it went to and the event's type,
//  - each time the GUI thread stays busy for longer than the threshold
//    without going back to waiting for events, and
//  - the first time each caller does blocking work on the GUI thread, such
//    as a database query, with a stack trace.
//
// CLEMENTINE_STRICT_MODE is the threshold in milliseconds, or 1 for the
// default of 100.
//
// It uses only Qt's public API: an event filter on the application, and
// QAbstractEventDispatcher::aboutToBlock().  It doesn't override
// QCoreApplication::notify(), which Qt may deprecate.
namespace strict_mode {

// Starts strict mode if CLEMENTINE_STRICT_MODE asks for it.  Call on the GUI
// thread once the application object exists.
void StartIfEnabled();

bool IsEnabled();

// Logs |what| if it's called on the GUI thread in strict mode, once for each
// |caller|.  Pass __builtin_return_address(0) as |caller|, so each place
// that calls the blocking function is logged once.
void CheckNotOnGuiThread(const char* what, const void* caller);

}  // namespace strict_mode

#endif  // CORE_STRICTMODE_H_
