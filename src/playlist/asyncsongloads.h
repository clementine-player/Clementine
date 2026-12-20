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

#ifndef PLAYLIST_ASYNCSONGLOADS_H
#define PLAYLIST_ASYNCSONGLOADS_H

#include <QThreadPool>
#include <QtConcurrentRun>
#include <stop_token>
#include <utility>

// Runs the background part of adding songs to playlists, such as reading the
// files in a folder and their tags. Those loads use the library and the tag
// reader, so the Application stops them and waits for them before it destroys
// either.
class AsyncSongLoads {
 public:
  AsyncSongLoads() = default;
  ~AsyncSongLoads() { StopAndWait(); }

  AsyncSongLoads(const AsyncSongLoads&) = delete;
  AsyncSongLoads& operator=(const AsyncSongLoads&) = delete;

  // Loads should check this between files and give up once it's stopped.
  std::stop_token stop_token() const { return stop_.get_token(); }

  template <typename Function>
  void Run(Function&& function) {
    (void)QtConcurrent::run(&pool_, std::forward<Function>(function));
  }

  // Asks every load to stop, and returns once they all have.
  void StopAndWait() {
    stop_.request_stop();
    pool_.waitForDone();
  }

 private:
  std::stop_source stop_;
  QThreadPool pool_;
};

#endif  // PLAYLIST_ASYNCSONGLOADS_H
