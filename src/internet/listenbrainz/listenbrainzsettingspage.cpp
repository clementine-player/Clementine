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

#include "listenbrainzsettingspage.h"

#include <QMessageBox>
#include <QSettings>

#include "core/application.h"
#include "listenbrainzservice.h"
#include "ui/iconloader.h"
#include "ui_listenbrainzsettingspage.h"

ListenBrainzSettingsPage::ListenBrainzSettingsPage(SettingsDialog* dialog)
    : SettingsPage(dialog),
      service_(dialog->app()->listenbrainz()),
      ui_(new Ui_ListenBrainzSettingsPage) {
  ui_->setupUi(this);
  setWindowIcon(IconLoader::Load("musicbrainz", IconLoader::Provider));

  connect(service_, &ListenBrainzService::AuthenticationComplete, this,
          &ListenBrainzSettingsPage::AuthenticationComplete);
  connect(ui_->login_state, &LoginStateWidget::LogoutClicked, this,
          &ListenBrainzSettingsPage::Logout);
  connect(ui_->login_state, &LoginStateWidget::LoginClicked, this,
          &ListenBrainzSettingsPage::Login);
  connect(ui_->login, &QPushButton::clicked, this,
          &ListenBrainzSettingsPage::Login);

  ui_->login_state->AddCredentialField(ui_->token);
  ui_->login_state->AddCredentialGroup(ui_->login_container);

  resize(sizeHint());
}

ListenBrainzSettingsPage::~ListenBrainzSettingsPage() { delete ui_; }

void ListenBrainzSettingsPage::Login() {
  waiting_for_auth_ = true;
  ui_->login_state->SetLoggedIn(LoginStateWidget::LoginInProgress);
  service_->Authenticate(ui_->token->text());
}

void ListenBrainzSettingsPage::AuthenticationComplete(
    bool success, const QString& error_message) {
  if (!waiting_for_auth_) return;
  waiting_for_auth_ = false;

  if (success) {
    Save();
  } else {
    QMessageBox::warning(this, tr("Authentication failed"),
                         error_message.isEmpty()
                             ? tr("Could not validate ListenBrainz user token.")
                             : error_message);
  }

  RefreshControls(success);
}

void ListenBrainzSettingsPage::Load() {
  ui_->scrobble->setChecked(service_->IsScrobblingEnabled());
  ui_->prefer_albumartist->setChecked(service_->PreferAlbumArtist());
  RefreshControls(service_->IsAuthenticated());
}

void ListenBrainzSettingsPage::Save() {
  QSettings s;
  s.beginGroup(ListenBrainzService::kSettingsGroup);
  s.setValue("ScrobblingEnabled", ui_->scrobble->isChecked());
  s.setValue("PreferAlbumArtist", ui_->prefer_albumartist->isChecked());
  s.endGroup();

  service_->ReloadSettings();
}

void ListenBrainzSettingsPage::Logout() {
  ui_->token->clear();
  RefreshControls(false);
  service_->SignOut();
}

void ListenBrainzSettingsPage::RefreshControls(bool authenticated) {
  ui_->login_state->SetLoggedIn(
      authenticated ? LoginStateWidget::LoggedIn : LoginStateWidget::LoggedOut,
      service_->username());
}
