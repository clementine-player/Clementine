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

#ifndef DEVICES_SYNCEDMUSICDIALOG_H_
#define DEVICES_SYNCEDMUSICDIALOG_H_

#include <QDateTime>
#include <QDialog>
#include <QList>
#include <QString>

#include "networkremote/sync/remotesyncedmusic.h"

class NetworkRemote;
class QLabel;
class QPushButton;
class QTreeWidget;
class QWidget;

// A line of the Synced music dialog: one of a paired remote's sync rules, or
// one being added from Clementine.
struct SyncedMusicRow {
  enum class Change { kNone, kAdding, kChanging, kRemoving };

  // Empty for a rule being added.
  QString rule_id;
  qint64 revision = 0;
  QString title;
  cpb::remote::SyncSourceKind kind = cpb::remote::SYNC_SOURCE_KIND_UNSPECIFIED;
  // As the remote has it, or as it will be once a waiting change is made.
  cpb::remote::SyncRuleState settings;
  // -1 until the remote has it.
  int songs = -1;
  qint64 bytes = 0;
  // Invalid until it first syncs.
  QDateTime last_synced;
  // The change waiting to be sent for it, if any.
  Change change = Change::kNone;
  QString edit_id;
};

// The rows for what |kept| has: its rules in the remote's order, then the
// ones being added. A rule with a change waiting shows the newest one.
QList<SyncedMusicRow> SyncedMusicRows(const RemoteSyncedMusic& kept);

// What the dialog says about a change the remote didn't apply.
QString NotAppliedText(const cpb::remote::NotAppliedSyncEdit& not_applied,
                       const cpb::remote::RequestReportSyncState& state);

// How a rule refreshes, as the dialog says it.
QString RefreshText(cpb::remote::SyncRefresh refresh);

// Whether the remote takes changes from Clementine, as it last said.
bool TakesSyncEdits(const RemoteSyncedMusic& kept);

// Shows what a paired remote keeps, from the Devices tab, and queues changes
// to it: removing a rule, or changing whether it updates. The remote makes
// them when it connects. With --media-sync.
class SyncedMusicDialog : public QDialog {
  Q_OBJECT

 public:
  // Selects the rule |select_rule_id| once it's listed, if it's given.
  SyncedMusicDialog(NetworkRemote* remote, const QString& device_id,
                    const QString& name, const QString& select_rule_id,
                    QWidget* parent = nullptr);

 private slots:
  void SyncedMusicChanged(const RemoteSyncedMusic& kept);
  void SelectionChanged();
  void Remove();
  void Edit();
  void Undo();
  void DismissNotApplied();

 private:
  // The selected row, or null.
  const SyncedMusicRow* SelectedRow() const;

  NetworkRemote* remote_;
  const QString device_id_;
  const QString name_;

  // Empty once it's been selected.
  QString select_rule_id_;

  RemoteSyncedMusic kept_;
  QList<SyncedMusicRow> rows_;

  QLabel* summary_;
  QLabel* waiting_;
  QWidget* not_applied_box_;
  QLabel* not_applied_;
  QTreeWidget* tree_;
  QPushButton* edit_;
  QPushButton* remove_;
  QPushButton* undo_;
};

#endif  // DEVICES_SYNCEDMUSICDIALOG_H_
