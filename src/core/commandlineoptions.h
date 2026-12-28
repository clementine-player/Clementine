/* This file is part of Clementine.
   Copyright 2010-2011, David Sansome <davidsansome@gmail.com>
   Copyright 2011, John Maguire <john.maguire@gmail.com>
   Copyright 2011, Andrea Decorte <adecorte@gmail.com>
   Copyright 2013, Kevin Cox <kevincox.ca@gmail.com>
   Copyright 2013, Mateusz Kowalczyk <fuuzetsu@fuuzetsu.co.uk>
   Copyright 2014, Alexander Bikadorov <abiku@cs.tu-berlin.de>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>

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

#ifndef CORE_COMMANDLINEOPTIONS_H_
#define CORE_COMMANDLINEOPTIONS_H_

#include <QDataStream>
#include <QList>
#include <QUrl>

class CommandlineOptions {
  friend QDataStream& operator<<(QDataStream& s, const CommandlineOptions& a);
  friend QDataStream& operator>>(QDataStream& s, CommandlineOptions& a);

 public:
  explicit CommandlineOptions(int argc = 0, char** argv = nullptr);

  static const char* kHelpText;
  static const char* kVersionText;

  // Don't change the values or order, these get serialised and sent to
  // possibly a different version of Clementine
  enum UrlListAction {
    UrlList_Append = 0,
    UrlList_Load = 1,
    UrlList_None = 2,
    UrlList_CreateNew = 3,
  };
  enum PlayerAction {
    Player_None = 0,
    Player_Play = 1,
    Player_PlayPause = 2,
    Player_Pause = 3,
    Player_Stop = 4,
    Player_Previous = 5,
    Player_Next = 6,
    Player_RestartOrPrevious = 7,
    Player_StopAfterCurrent = 8,
    Player_PlayPlaylist = 9,
  };

  bool Parse();

  bool is_empty() const;
  bool contains_play_options() const;

  UrlListAction url_list_action() const { return url_list_action_; }
  PlayerAction player_action() const { return player_action_; }
  int set_volume() const { return set_volume_; }
  int volume_modifier() const { return volume_modifier_; }
  int seek_to() const { return seek_to_; }
  int seek_by() const { return seek_by_; }
  int play_track_at() const { return play_track_at_; }
  bool delete_current_track() const { return delete_current_track_; }
  int play_and_exit_timeout_secs() const { return play_and_exit_timeout_secs_; }
  QString screenshots_dir() const { return screenshots_dir_; }
  QString screenshot_theme() const { return screenshot_theme_; }
  QString remote_name() const { return remote_name_; }
  bool media_sync() const { return media_sync_; }
  bool remote_encryption() const { return remote_encryption_; }
  bool karaoke() const { return karaoke_; }
  bool crash() const { return crash_; }
  bool show_osd() const { return show_osd_; }
  bool toggle_pretty_osd() const { return toggle_pretty_osd_; }
  QList<QUrl> urls() const { return urls_; }
  QString language() const { return language_; }
  QString log_levels() const { return log_levels_; }
  QString playlist_name() const { return playlist_name_; }

  QByteArray Serialize() const;
  void Load(const QByteArray& serialized);

 private:
  // These are "invalid" characters to pass to getopt_long for options that
  // shouldn't have a short (single character) option.
  enum LongOptions {
    VolumeUp = 256,
    VolumeDown,
    SeekTo,
    SeekBy,
    Quiet,
    Verbose,
    LogLevels,
    Version,
    VolumeIncreaseBy,
    VolumeDecreaseBy,
    RestartOrPrevious,
    PlayAndExit,
    Screenshots,
    ScreenshotTheme,
    RemoteName,
    MediaSync,
    RemoteEncryption,
    Karaoke,
    Crash
  };

  QString tr(const char* source_text);
  void RemoveArg(const QString& starts_with, int count);

 private:
  int argc_;
  char** argv_;

  UrlListAction url_list_action_;
  PlayerAction player_action_;

  // Don't change the type of these.
  int set_volume_;
  int volume_modifier_;
  int seek_to_;
  int seek_by_;
  int play_track_at_;
  bool delete_current_track_;
  bool show_osd_;
  bool toggle_pretty_osd_;
  int play_and_exit_timeout_secs_;
  // Not serialized: a Clementine taking screenshots never hands its options
  // to another one.
  QString screenshots_dir_;
  QString screenshot_theme_;
  // Not serialized: it only matters when Clementine starts.
  QString remote_name_;
  // Not serialized: it only matters when Clementine starts.
  bool media_sync_;
  // Not serialized: it only matters when Clementine starts.
  bool remote_encryption_;
  // Not serialized: it only matters when Clementine starts.
  bool karaoke_;
  bool crash_;
  QString language_;
  QString log_levels_;
  QString playlist_name_;

  QList<QUrl> urls_;
};

QDataStream& operator<<(QDataStream& s, const CommandlineOptions& a);
QDataStream& operator>>(QDataStream& s, CommandlineOptions& a);

#endif  // CORE_COMMANDLINEOPTIONS_H_
