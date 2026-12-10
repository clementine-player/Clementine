/* This file is part of Clementine.
   Copyright 2026, Clementine contributors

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

#ifndef INTERNET_LISTENBRAINZ_LISTENBRAINZSETTINGSPAGE_H_
#define INTERNET_LISTENBRAINZ_LISTENBRAINZSETTINGSPAGE_H_

#include "ui/settingspage.h"

class ListenBrainzService;
class Ui_ListenBrainzSettingsPage;

class ListenBrainzSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit ListenBrainzSettingsPage(SettingsDialog* dialog);
  ~ListenBrainzSettingsPage() override;

  void Load() override;
  void Save() override;

 private slots:
  void Login();
  void AuthenticationComplete(bool success, const QString& error_message);
  void Logout();

 private:
  void RefreshControls(bool authenticated);

  ListenBrainzService* service_;
  Ui_ListenBrainzSettingsPage* ui_;
  bool waiting_for_auth_ = false;
};

#endif  // INTERNET_LISTENBRAINZ_LISTENBRAINZSETTINGSPAGE_H_
