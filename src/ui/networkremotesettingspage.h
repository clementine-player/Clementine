/* This file is part of Clementine.
   Copyright 2010, David Sansome <me@davidsansome.com>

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

#ifndef NETWORKREMOTESETTINGSPAGE_H
#define NETWORKREMOTESETTINGSPAGE_H

#include <QHostAddress>
#include <QList>
#include <QStringList>

#include "settingspage.h"

class QListWidgetItem;
class QTimer;
class RemotePairing;
class Ui_NetworkRemoteSettingsPage;

class NetworkRemoteSettingsPage : public SettingsPage {
  Q_OBJECT

 public:
  NetworkRemoteSettingsPage(SettingsDialog* dialog);
  ~NetworkRemoteSettingsPage();

  void Load();
  void Save();

 protected:
  bool eventFilter(QObject* object, QEvent* event);
  void showEvent(QShowEvent* event);
  void hideEvent(QHideEvent* event);

 private slots:
  void Options();
  void AddNetwork();
  void RemoveNetwork();
  void NewPairingCode();
  void CopyPairingCode();
  void CopyPairingLink();
  void ForgetPhone();

 private:
  // Fills the listen network list with the networks this computer is on,
  // checking the ones in |chosen|. Chosen networks that it isn't on now -
  // at home while it's at work, say - are kept, so saving doesn't quietly
  // drop them.
  void PopulateListenNetworks(const QStringList& chosen);
  // Adds a row for |network|, which was added by hand rather than being an
  // interface's, given this computer's |addresses| in it.
  QListWidgetItem* AddChosenNetwork(const QString& network,
                                    const QList<QHostAddress>& addresses);
  // Warns about chosen listen networks that only allowing local clients
  // leaves nobody able to connect through.
  void UpdateListenWarning();
  void UpdateRemoveButton();

  // The paired phones and the pairing code, while remote encryption is on
  // and the server has started; otherwise null.
  RemotePairing* pairing() const;
  // Shows the current pairing code and paired phones. The code changes when
  // a phone pairs with it or it runs out, and phones pair from elsewhere, so
  // this runs on a timer while the page is shown.
  void UpdatePairing();

  static const char* kPlayStoreUrl;

  Ui_NetworkRemoteSettingsPage* ui_;
  QTimer* pairing_timer_;
  // What UpdatePairing last showed, so it only redraws on a change.
  QString shown_link_;
  // The pairing code shown, as words separated by spaces.
  QString shown_code_;
  QStringList shown_phones_;
};

#endif  // NETWORKREMOTESETTINGSPAGE_H
