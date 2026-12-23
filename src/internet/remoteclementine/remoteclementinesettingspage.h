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

#ifndef INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESETTINGSPAGE_H_
#define INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESETTINGSPAGE_H_

#include <QList>
#include <QSet>
#include <QString>

#include "internet/remoteclementine/remoteclementinediscovery.h"
#include "internet/remoteclementine/remoteclementineservice.h"
#include "networkremote/pairing/pairinglink.h"
#include "ui/settingspage.h"

class Ui_RemoteClementineSettingsPage;

class RemoteClementineSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  explicit RemoteClementineSettingsPage(SettingsDialog* dialog);
  ~RemoteClementineSettingsPage() override;

  void Load() override;
  void Save() override;

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private slots:
  void OnDiscoveredServersChanged(const QList<DiscoveredClementine>& servers);
  void OnServerSelectionChanged(int index);
  void OnPairingInputEdited();
  void OnConfirmNonLocalToggled();
  void StartPairing();
  void Unpair();
  void RefreshCatalogue();
  void OnLoginStateChanged(RemoteClementineService::LoginState state);
  void OnPairingSucceeded();
  void OnPairingFailed(const QString& message);
  void OnCredentialsChanged();
  void OnSyncStateChanged(bool syncing);

 private:
  void UpdateDiscoveredServers(const QList<DiscoveredClementine>& servers);
  void UpdateServerFieldsVisibility();
  void UpdatePairingInputValidation();
  void UpdatePairedUi();
  void UpdateActionButtons();

  bool IsManualServerSelected() const;
  QString SelectedHost() const;
  quint16 SelectedPort() const;
  QString SelectedServerName() const;

  Ui_RemoteClementineSettingsPage* ui_;
  RemoteClementineService* service_;

  QSet<QString> valid_words_;
  QList<DiscoveredClementine> discovered_servers_;
  QString canonical_code_;

  pairinglink::ParsedLink parsed_link_;
  QStringList last_non_local_hosts_;
  bool input_is_link_;
  bool parsed_link_valid_;
  bool link_has_non_local_host_;
  bool user_chose_manual_;
};

#endif  // INTERNET_REMOTECLEMENTINE_REMOTECLEMENTINESETTINGSPAGE_H_
