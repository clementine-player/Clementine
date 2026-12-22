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

#include "syncedmusicdialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "core/closure.h"
#include "core/utilities.h"
#include "networkremote/networkremote.h"
#include "networkremote/sync/syncstatestore.h"

namespace {

enum Column {
  Column_Title,
  Column_Updates,
  Column_Songs,
  Column_Size,
  Column_Synced,
  ColumnCount
};

// The fields a change edit carries: how the rule updates and how much it
// keeps.
cpb::remote::SyncRuleState ChangeableSettings(
    const cpb::remote::SyncRuleState& rule) {
  cpb::remote::SyncRuleState settings;
  if (rule.has_refresh()) settings.set_refresh(rule.refresh());
  if (rule.has_refresh_interval_hours()) {
    settings.set_refresh_interval_hours(rule.refresh_interval_hours());
  }
  if (rule.has_refresh_after_percent()) {
    settings.set_refresh_after_percent(rule.refresh_after_percent());
  }
  if (rule.has_limit_items()) settings.set_limit_items(rule.limit_items());
  if (rule.has_limit_bytes()) settings.set_limit_bytes(rule.limit_bytes());
  return settings;
}

QString TitleOf(const QString& rule_id,
                const cpb::remote::RequestReportSyncState& state) {
  for (const cpb::remote::SyncRuleState& rule : state.rules()) {
    if (QString::fromStdString(rule.rule_id()) == rule_id) {
      return QString::fromStdString(rule.title());
    }
  }
  return QString();
}

}  // namespace

QList<SyncedMusicRow> SyncedMusicRows(const RemoteSyncedMusic& kept) {
  QHash<QString, qint64> sizes;
  for (const cpb::remote::SyncItemState& item : kept.state.items()) {
    sizes[QString::fromStdString(item.item_key())] = item.size_bytes();
  }

  QList<SyncedMusicRow> rows;
  QHash<QString, int> by_rule_id;
  for (const cpb::remote::SyncRuleState& rule : kept.state.rules()) {
    SyncedMusicRow row;
    row.rule_id = QString::fromStdString(rule.rule_id());
    row.revision = rule.revision();
    row.title = QString::fromStdString(rule.title());
    row.kind = rule.kind();
    row.settings = ChangeableSettings(rule);
    row.songs = rule.item_keys_size();
    for (const std::string& key : rule.item_keys()) {
      row.bytes += sizes.value(QString::fromStdString(key));
    }
    if (rule.has_last_synced_msec()) {
      row.last_synced = QDateTime::fromMSecsSinceEpoch(rule.last_synced_msec());
    }
    if (!row.rule_id.isEmpty()) by_rule_id[row.rule_id] = rows.size();
    rows << row;
  }

  for (const cpb::remote::SyncEdit& edit : kept.pending) {
    const QString edit_id = QString::fromStdString(edit.edit_id());
    if (edit.kind() == cpb::remote::SYNC_EDIT_KIND_ADD_RULE) {
      SyncedMusicRow row;
      row.title = QString::fromStdString(edit.rule().title());
      row.kind = edit.rule().kind();
      row.settings = ChangeableSettings(edit.rule());
      row.change = SyncedMusicRow::Change::kAdding;
      row.edit_id = edit_id;
      rows << row;
      continue;
    }

    const auto it =
        by_rule_id.constFind(QString::fromStdString(edit.rule_id()));
    if (it == by_rule_id.constEnd()) continue;
    SyncedMusicRow* row = &rows[*it];
    row->edit_id = edit_id;
    if (edit.kind() == cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE) {
      row->change = SyncedMusicRow::Change::kRemoving;
    } else if (edit.kind() == cpb::remote::SYNC_EDIT_KIND_CHANGE_RULE) {
      row->change = SyncedMusicRow::Change::kChanging;
      row->settings = ChangeableSettings(edit.rule());
    }
  }
  return rows;
}

QString NotAppliedText(const cpb::remote::NotAppliedSyncEdit& not_applied,
                       const cpb::remote::RequestReportSyncState& state) {
  const cpb::remote::SyncEdit& edit = not_applied.edit();
  QString title = QString::fromStdString(edit.rule().title());
  if (title.isEmpty()) {
    title = TitleOf(QString::fromStdString(edit.rule_id()), state);
  }
  if (title.isEmpty()) {
    // TRANSLATORS: In the Synced music dialog, for a change the device didn't
    // make to something Clementine no longer knows the name of.
    return SyncedMusicDialog::tr("The device didn't make one of your changes.");
  }

  switch (not_applied.outcome()) {
    case cpb::remote::SYNC_EDIT_OUTCOME_CHANGED_ON_CLIENT:
      // TRANSLATORS: In the Synced music dialog. %1 is an album, artist,
      // playlist or song the device keeps.
      return SyncedMusicDialog::tr(
                 "%1 was changed on the device first, so your change "
                 "wasn't made.")
          .arg(title);
    case cpb::remote::SYNC_EDIT_OUTCOME_RULE_GONE:
      // TRANSLATORS: In the Synced music dialog. %1 is an album, artist,
      // playlist or song the device used to keep.
      return SyncedMusicDialog::tr(
                 "%1 is no longer kept on the device, so your change wasn't "
                 "made.")
          .arg(title);
    case cpb::remote::SYNC_EDIT_OUTCOME_ALREADY_KEPT:
      // TRANSLATORS: In the Synced music dialog. %1 is an album, artist,
      // playlist or song.
      return SyncedMusicDialog::tr("The device already keeps %1.").arg(title);
    default:
      // TRANSLATORS: In the Synced music dialog. %1 is an album, artist,
      // playlist or song the device keeps.
      return SyncedMusicDialog::tr(
                 "The device couldn't make your change to %1.")
          .arg(title);
  }
}

QString RefreshText(cpb::remote::SyncRefresh refresh) {
  switch (refresh) {
    case cpb::remote::SYNC_REFRESH_NEVER:
      // TRANSLATORS: How something a device keeps is updated: it keeps the
      // songs it has now.
      return SyncedMusicDialog::tr("Never");
    case cpb::remote::SYNC_REFRESH_ON_CONNECT:
      // TRANSLATORS: How something a device keeps is updated: each time the
      // device connects to Clementine.
      return SyncedMusicDialog::tr("Every time it connects");
    case cpb::remote::SYNC_REFRESH_INTERVAL:
      // TRANSLATORS: How something a device keeps is updated: after a set
      // number of hours.
      return SyncedMusicDialog::tr("Every few hours");
    case cpb::remote::SYNC_REFRESH_AFTER_LISTENING:
      // TRANSLATORS: How something a device keeps is updated: once enough of
      // its songs have been played.
      return SyncedMusicDialog::tr("After listening");
    default:
      return QString();
  }
}

bool TakesSyncEdits(const RemoteSyncedMusic& kept) {
  for (const int feature : kept.state.features()) {
    if (feature == cpb::remote::CLIENT_SYNC_FEATURE_EDITS) return true;
  }
  return false;
}

SyncedMusicDialog::SyncedMusicDialog(NetworkRemote* remote,
                                     const QString& device_id,
                                     const QString& name,
                                     const QString& select_rule_id,
                                     QWidget* parent)
    : QDialog(parent),
      remote_(remote),
      device_id_(device_id),
      name_(name),
      select_rule_id_(select_rule_id),
      summary_(new QLabel(this)),
      waiting_(new QLabel(this)),
      not_applied_box_(new QWidget(this)),
      not_applied_(new QLabel(not_applied_box_)),
      tree_(new QTreeWidget(this)),
      // TRANSLATORS: Button in the Synced music dialog that changes whether
      // something the device keeps is updated.
      edit_(new QPushButton(tr("Edit..."), this)),
      // TRANSLATORS: Button in the Synced music dialog that stops the device
      // keeping something.
      remove_(new QPushButton(tr("Remove..."), this)),
      // TRANSLATORS: Button in the Synced music dialog that takes back a change
      // that's waiting for the device.
      undo_(new QPushButton(tr("Undo change"), this)) {
  setAttribute(Qt::WA_DeleteOnClose);
  // TRANSLATORS: Title of the dialog listing the music a paired device keeps
  // to play offline. %1 is the device's name.
  setWindowTitle(tr("Synced music on %1").arg(name));
  resize(720, 420);

  summary_->setWordWrap(true);
  waiting_->setWordWrap(true);
  not_applied_->setWordWrap(true);
  not_applied_->setTextFormat(Qt::PlainText);

  QHBoxLayout* not_applied_layout = new QHBoxLayout(not_applied_box_);
  not_applied_layout->setContentsMargins(0, 0, 0, 0);
  not_applied_layout->addWidget(not_applied_, 1);
  // TRANSLATORS: Button that hides the list of changes a device didn't make.
  QPushButton* dismiss = new QPushButton(tr("Dismiss"), not_applied_box_);
  not_applied_layout->addWidget(dismiss, 0, Qt::AlignTop);
  not_applied_box_->hide();

  tree_->setRootIsDecorated(false);
  tree_->setUniformRowHeights(true);
  tree_->setColumnCount(ColumnCount);
  tree_->setHeaderLabels({
      // TRANSLATORS: Column heading in the Synced music dialog: the album,
      // artist, playlist or song the device keeps.
      tr("Kept"),
      // TRANSLATORS: Column heading in the Synced music dialog: when the device
      // updates what it keeps.
      tr("Updates"),
      // TRANSLATORS: Column heading in the Synced music dialog: how many songs.
      tr("Songs"),
      // TRANSLATORS: Column heading in the Synced music dialog: how much space
      // the songs take.
      tr("Size"),
      // TRANSLATORS: Column heading in the Synced music dialog: when the device
      // last updated it.
      tr("Updated"),
  });
  tree_->header()->setSectionResizeMode(Column_Title, QHeaderView::Stretch);
  tree_->header()->setStretchLastSection(false);

  QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  buttons->addButton(undo_, QDialogButtonBox::ActionRole);
  buttons->addButton(edit_, QDialogButtonBox::ActionRole);
  buttons->addButton(remove_, QDialogButtonBox::ActionRole);

  QVBoxLayout* layout = new QVBoxLayout(this);
  layout->addWidget(summary_);
  layout->addWidget(not_applied_box_);
  layout->addWidget(tree_, 1);
  layout->addWidget(waiting_);
  layout->addWidget(buttons);

  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(dismiss, &QPushButton::clicked, this,
          &SyncedMusicDialog::DismissNotApplied);
  connect(tree_, &QTreeWidget::itemSelectionChanged, this,
          &SyncedMusicDialog::SelectionChanged);
  connect(tree_, &QTreeWidget::itemDoubleClicked, this,
          &SyncedMusicDialog::Edit);
  connect(edit_, &QPushButton::clicked, this, &SyncedMusicDialog::Edit);
  connect(remove_, &QPushButton::clicked, this, &SyncedMusicDialog::Remove);
  connect(undo_, &QPushButton::clicked, this, &SyncedMusicDialog::Undo);
  // Queued: the remote has its own thread, and sends what it keeps by value.
  connect(remote_, &NetworkRemote::SyncedMusicChanged, this,
          &SyncedMusicDialog::SyncedMusicChanged);

  // TRANSLATORS: In the Synced music dialog while Clementine reads what the
  // device keeps.
  summary_->setText(tr("Loading..."));
  SelectionChanged();
  PostTo(remote_, &NetworkRemote::SendSyncedMusic, device_id_);
}

void SyncedMusicDialog::SyncedMusicChanged(const RemoteSyncedMusic& kept) {
  if (kept.device_id != device_id_) return;

  QString selected_rule;
  QString selected_edit;
  if (!select_rule_id_.isEmpty()) {
    selected_rule = select_rule_id_;
    select_rule_id_.clear();
  } else if (const SyncedMusicRow* row = SelectedRow()) {
    selected_rule = row->rule_id;
    selected_edit = row->edit_id;
  }

  kept_ = kept;
  rows_ = SyncedMusicRows(kept_);
  const QLocale locale;

  if (!kept_.reported) {
    // TRANSLATORS: In the Synced music dialog, before the device has said what
    // it keeps.
    summary_->setText(
        tr("This device hasn't said what it keeps yet. It will the next time "
           "it connects."));
  } else {
    const SyncStateStore::Summary summary =
        SyncStateStore::Summarize(kept_.state, kept_.reported_at);
    QStringList parts;
    // TRANSLATORS: In the Synced music dialog. %1 is a size, such as 2.1 GB.
    parts << tr("%1 of music").arg(Utilities::PrettySize(summary.used_bytes));
    if (summary.free_bytes >= 0) {
      // TRANSLATORS: In the Synced music dialog: the space left on the device.
      // %1 is a size, such as 12 GB.
      parts << tr("%1 free").arg(Utilities::PrettySize(summary.free_bytes));
    }
    if (summary.reported_at.isValid()) {
      // TRANSLATORS: In the Synced music dialog: when the device last said what
      // it keeps. %1 is a time, such as "Today 14:02" or "3 days ago".
      parts << tr("as of %1")
                   .arg(Utilities::Ago(summary.reported_at.toSecsSinceEpoch(),
                                       locale));
    }
    QString text = parts.join(" · ");
    if (!TakesSyncEdits(kept_)) {
      text += "\n" +
              // TRANSLATORS: In the Synced music dialog, for a device whose
              // Clementine Remote is too old to take changes from Clementine.
              tr("Update Clementine Remote on this device to change what it "
                 "keeps from here.");
    }
    summary_->setText(text);
  }

  if (kept_.pending.isEmpty()) {
    waiting_->hide();
  } else {
    // TRANSLATORS: In the Synced music dialog. %Ln is how many changes made in
    // Clementine the device hasn't made yet.
    waiting_->setText(tr("%Ln changes will be made when the device connects.",
                         "", kept_.pending.size()));
    waiting_->show();
  }

  if (kept_.not_applied.isEmpty()) {
    not_applied_box_->hide();
  } else {
    QStringList lines;
    for (const cpb::remote::NotAppliedSyncEdit& edit : kept_.not_applied) {
      lines << NotAppliedText(edit, kept_.state);
    }
    not_applied_->setText(lines.join("\n"));
    not_applied_box_->show();
  }

  tree_->clear();
  QTreeWidgetItem* to_select = nullptr;
  for (int i = 0; i < rows_.size(); ++i) {
    const SyncedMusicRow& row = rows_[i];
    QTreeWidgetItem* item = new QTreeWidgetItem(tree_);
    item->setData(Column_Title, Qt::UserRole, i);
    item->setText(Column_Title, row.title);

    QString updates = RefreshText(row.settings.refresh());
    switch (row.change) {
      case SyncedMusicRow::Change::kAdding:
        // TRANSLATORS: In the Synced music dialog, for something the device
        // will start keeping when it connects.
        updates = tr("Adding when it connects");
        break;
      case SyncedMusicRow::Change::kRemoving:
        // TRANSLATORS: In the Synced music dialog, for something the device
        // will stop keeping when it connects.
        updates = tr("Removing when it connects");
        break;
      case SyncedMusicRow::Change::kChanging:
        // TRANSLATORS: In the Synced music dialog, for something whose updates
        // change when the device connects. %1 is how it will update, such as
        // "Never".
        updates = tr("%1, when it connects").arg(updates);
        break;
      case SyncedMusicRow::Change::kNone:
        break;
    }
    item->setText(Column_Updates, updates);
    if (row.change != SyncedMusicRow::Change::kNone) {
      QFont font = item->font(Column_Updates);
      font.setItalic(true);
      item->setFont(Column_Updates, font);
    }

    if (row.songs >= 0) {
      item->setText(Column_Songs, locale.toString(row.songs));
      item->setText(Column_Size, Utilities::PrettySize(row.bytes));
      item->setTextAlignment(Column_Songs, Qt::AlignRight | Qt::AlignVCenter);
      item->setTextAlignment(Column_Size, Qt::AlignRight | Qt::AlignVCenter);
    }
    if (row.last_synced.isValid()) {
      item->setText(Column_Synced,
                    Utilities::Ago(row.last_synced.toSecsSinceEpoch(), locale));
    }

    if ((!selected_rule.isEmpty() && row.rule_id == selected_rule) ||
        (selected_rule.isEmpty() && !selected_edit.isEmpty() &&
         row.edit_id == selected_edit)) {
      to_select = item;
    }
  }
  for (int i = Column_Updates; i < ColumnCount; ++i) {
    tree_->resizeColumnToContents(i);
  }
  if (to_select) tree_->setCurrentItem(to_select);
  SelectionChanged();
}

const SyncedMusicRow* SyncedMusicDialog::SelectedRow() const {
  const QList<QTreeWidgetItem*> selected = tree_->selectedItems();
  if (selected.isEmpty()) return nullptr;
  const int i = selected[0]->data(Column_Title, Qt::UserRole).toInt();
  if (i < 0 || i >= rows_.size()) return nullptr;
  return &rows_[i];
}

void SyncedMusicDialog::SelectionChanged() {
  const SyncedMusicRow* row = SelectedRow();
  const bool editable = TakesSyncEdits(kept_);
  const bool kept_rule = row && !row->rule_id.isEmpty() &&
                         row->change != SyncedMusicRow::Change::kRemoving;
  edit_->setEnabled(editable && kept_rule);
  remove_->setEnabled(editable && kept_rule);
  undo_->setEnabled(row && row->change != SyncedMusicRow::Change::kNone);
}

void SyncedMusicDialog::Remove() {
  const SyncedMusicRow* row = SelectedRow();
  if (!row || row->rule_id.isEmpty()) return;

  if (QMessageBox::question(
          this,
          // TRANSLATORS: Title of the question asked before a device stops
          // keeping something.
          tr("Remove from this device?"),
          // TRANSLATORS: Asked before a device stops keeping something. %1 is
          // an album, artist, playlist or song, and %2 the device's name.
          tr("%1 will be removed from %2 the next time it connects. Its songs "
             "are deleted from the device, unless something else it keeps "
             "has them.")
              .arg(row->title, name_)) != QMessageBox::Yes) {
    return;
  }

  // A change waiting for the rule would no longer apply after removing it.
  if (row->change == SyncedMusicRow::Change::kChanging) {
    remote_->CancelSyncEdit(device_id_, row->edit_id);
  }
  cpb::remote::SyncEdit edit;
  edit.set_kind(cpb::remote::SYNC_EDIT_KIND_REMOVE_RULE);
  edit.set_rule_id(row->rule_id.toStdString());
  edit.set_base_revision(row->revision);
  remote_->QueueSyncEdit(device_id_, edit);
}

void SyncedMusicDialog::Edit() {
  const SyncedMusicRow* row = SelectedRow();
  if (!row || row->rule_id.isEmpty() ||
      row->change == SyncedMusicRow::Change::kRemoving ||
      !TakesSyncEdits(kept_)) {
    return;
  }

  QDialog dialog(this);
  // TRANSLATORS: Title of the dialog that changes something a device keeps.
  // %1 is an album, artist, playlist or song.
  dialog.setWindowTitle(tr("Change %1").arg(row->title));

  QComboBox* refresh = new QComboBox(&dialog);
  refresh->addItem(RefreshText(cpb::remote::SYNC_REFRESH_ON_CONNECT),
                   cpb::remote::SYNC_REFRESH_ON_CONNECT);
  refresh->addItem(RefreshText(cpb::remote::SYNC_REFRESH_NEVER),
                   cpb::remote::SYNC_REFRESH_NEVER);
  const cpb::remote::SyncRefresh current = row->settings.refresh();
  if (refresh->findData(current) < 0 && !RefreshText(current).isEmpty()) {
    refresh->addItem(RefreshText(current), current);
  }
  refresh->setCurrentIndex(qMax(0, refresh->findData(current)));

  QSpinBox* limit = new QSpinBox(&dialog);
  limit->setRange(0, 100000);
  // TRANSLATORS: In the dialog that changes something a device keeps, when
  // it keeps all its songs.
  limit->setSpecialValueText(tr("All of them"));
  limit->setValue(row->settings.limit_items());

  QDialogButtonBox* buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

  QFormLayout* layout = new QFormLayout(&dialog);
  // TRANSLATORS: Label for when a device updates something it keeps.
  layout->addRow(tr("Update it"), refresh);
  // TRANSLATORS: Label for how many songs a device keeps of an album,
  // artist or playlist.
  layout->addRow(tr("Songs to keep"), limit);
  layout->addRow(buttons);

  // The row can change while the dialog is open, so keep what's needed.
  const QString rule_id = row->rule_id;
  const qint64 revision = row->revision;
  const QString pending_change =
      row->change == SyncedMusicRow::Change::kChanging ? row->edit_id
                                                       : QString();
  cpb::remote::SyncRuleState settings = row->settings;
  const std::string before = settings.SerializeAsString();
  row = nullptr;
  if (dialog.exec() != QDialog::Accepted) return;

  settings.set_refresh(
      cpb::remote::SyncRefresh(refresh->currentData().toInt()));
  if (limit->value() > 0) {
    settings.set_limit_items(limit->value());
  } else {
    settings.clear_limit_items();
  }
  if (settings.SerializeAsString() == before) return;

  // Each change edit carries all the settings, so the new one replaces a
  // change still waiting.
  if (!pending_change.isEmpty()) {
    remote_->CancelSyncEdit(device_id_, pending_change);
  }
  cpb::remote::SyncEdit edit;
  edit.set_kind(cpb::remote::SYNC_EDIT_KIND_CHANGE_RULE);
  edit.set_rule_id(rule_id.toStdString());
  edit.set_base_revision(revision);
  *edit.mutable_rule() = settings;
  remote_->QueueSyncEdit(device_id_, edit);
}

void SyncedMusicDialog::Undo() {
  const SyncedMusicRow* row = SelectedRow();
  if (!row || row->edit_id.isEmpty()) return;
  remote_->CancelSyncEdit(device_id_, row->edit_id);
}

void SyncedMusicDialog::DismissNotApplied() {
  not_applied_box_->hide();
  remote_->ClearNotAppliedSyncEdits(device_id_);
}
