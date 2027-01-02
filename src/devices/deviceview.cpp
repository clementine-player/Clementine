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

#include "deviceview.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <memory>

#include "connecteddevice.h"
#include "core/application.h"
#include "core/closure.h"
#include "core/deletefiles.h"
#include "core/mergedproxymodel.h"
#include "core/mimedata.h"
#include "core/utilities.h"
#include "devicelister.h"
#include "devicemanager.h"
#include "deviceproperties.h"
#include "library/librarydirectorymodel.h"
#include "library/librarymodel.h"
#include "library/libraryview.h"
#include "networkremote/networkremote.h"
#include "remotedevicelister.h"
#include "remotesongsmodel.h"
#include "syncedmusicdialog.h"
#include "ui/iconloader.h"
#include "ui/organisedialog.h"
#include "ui/organiseerrordialog.h"

const int DeviceItemDelegate::kIconPadding = 6;

DeviceItemDelegate::DeviceItemDelegate(QObject* parent)
    : LibraryItemDelegate(parent) {}

void DeviceItemDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt,
                               const QModelIndex& index) const {
  // Is it a device or a library item?
  if (index.data(DeviceManager::Role_State).isNull()) {
    LibraryItemDelegate::paint(p, opt, index);
    return;
  }

  // Draw the background
  const QWidget* widget = opt.widget;
  QStyle* style = widget->style() ? widget->style() : QApplication::style();
  style->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, p, widget);

  p->save();

  // Font for the status line
  QFont status_font(opt.font);

#ifdef Q_OS_WIN32
  status_font.setPointSize(status_font.pointSize() - 1);
#else
  status_font.setPointSize(status_font.pointSize() - 2);
#endif

  const int text_height =
      QFontMetrics(opt.font).height() + QFontMetrics(status_font).height();

  QRect line1(opt.rect);
  QRect line2(opt.rect);
  line1.setTop(line1.top() + (opt.rect.height() - text_height) / 2);
  line2.setTop(line1.top() + QFontMetrics(opt.font).height());
  line1.setLeft(line1.left() + DeviceManager::kDeviceIconSize + kIconPadding);
  line2.setLeft(line2.left() + DeviceManager::kDeviceIconSize + kIconPadding);

  // Change the color for selected items
  if (opt.state & QStyle::State_Selected) {
    p->setPen(opt.palette.color(QPalette::HighlightedText));
  }

  // Draw the icon
  p->drawPixmap(opt.rect.topLeft(),
                index.data(Qt::DecorationRole).value<QPixmap>());

  // Draw the first line (device name)
  p->drawText(line1, Qt::AlignLeft | Qt::AlignTop, index.data().toString());

  // Draw the second line (status)
  DeviceManager::State state = static_cast<DeviceManager::State>(
      index.data(DeviceManager::Role_State).toInt());
  QVariant progress = index.data(DeviceManager::Role_UpdatingPercentage);
  QString status_text;
  const QString lister_status =
      index.data(DeviceManager::Role_Status).toString();

  if (progress.isValid()) {
    status_text = tr("Updating %1%...").arg(progress.toInt());
  } else if (state != DeviceManager::State_Connected &&
             !lister_status.isEmpty()) {
    status_text = lister_status;
  } else {
    switch (state) {
      case DeviceManager::State_Remembered:
        status_text = tr("Not connected");
        break;

      case DeviceManager::State_NotMounted:
        status_text = tr("Not mounted - double click to mount");
        break;

      case DeviceManager::State_NotConnected:
        status_text = tr("Double click to open");
        break;

      case DeviceManager::State_Connected: {
        QVariant song_count = index.data(DeviceManager::Role_SongCount);
        if (song_count.isValid()) {
          int count = song_count.toInt();
          if (count == 1)  // TODO: Fix this properly
            status_text = tr("%1 song").arg(count);
          else
            status_text = tr("%1 songs").arg(count);
        } else {
          status_text = index.data(DeviceManager::Role_MountPath).toString();
        }
        break;
      }
    }
  }

  if (opt.state & QStyle::State_Selected)
    p->setPen(opt.palette.color(QPalette::HighlightedText));
  else
    p->setPen(opt.palette.color(QPalette::Dark));
  p->setFont(status_font);
  p->drawText(line2, Qt::AlignLeft | Qt::AlignTop, status_text);

  p->restore();
}

DeviceView::DeviceView(QWidget* parent)
    : AutoExpandingTreeView(parent),
      app_(nullptr),
      merged_model_(nullptr),
      sort_model_(nullptr),
      properties_dialog_(new DeviceProperties),
      device_menu_(nullptr),
      library_menu_(nullptr) {
  setItemDelegate(new DeviceItemDelegate(this));
  SetExpandOnReset(false);
  setAttribute(Qt::WA_MacShowFocusRect, false);
  setHeaderHidden(true);
  setAllColumnsShowFocus(true);
  setDragEnabled(true);
  setDragDropMode(QAbstractItemView::DragOnly);
  setSelectionMode(QAbstractItemView::ExtendedSelection);
}

DeviceView::~DeviceView() {}

void DeviceView::SetApplication(Application* app) {
  Q_ASSERT(app_ == nullptr);
  app_ = app;

  connect(app_->device_manager(), SIGNAL(DeviceConnected(QModelIndex)),
          SLOT(DeviceConnected(QModelIndex)));
  connect(app_->device_manager(), SIGNAL(DeviceDisconnected(QModelIndex)),
          SLOT(DeviceDisconnected(QModelIndex)));

  // Before the models below hear of it, so that a remote's songs go first.
  connect(app_->device_manager(), &QAbstractItemModel::rowsAboutToBeRemoved,
          this, &DeviceView::DevicesAboutToBeRemoved);

  sort_model_ = new QSortFilterProxyModel(this);
  sort_model_->setSourceModel(app_->device_manager());
  sort_model_->setDynamicSortFilter(true);
  sort_model_->setSortCaseSensitivity(Qt::CaseInsensitive);
  sort_model_->sort(0);

  merged_model_ = new MergedProxyModel(this);
  merged_model_->setSourceModel(sort_model_);

  connect(merged_model_,
          SIGNAL(SubModelReset(QModelIndex, QAbstractItemModel*)),
          SLOT(RecursivelyExpand(QModelIndex)));

  setModel(merged_model_);
  if (NetworkRemote::MediaSyncEnabled()) {
    connect(merged_model_, &QAbstractItemModel::rowsInserted, this,
            &DeviceView::UpdateCursor);
    connect(merged_model_, &QAbstractItemModel::rowsRemoved, this,
            &DeviceView::UpdateCursor);
    connect(merged_model_, &QAbstractItemModel::modelReset, this,
            &DeviceView::UpdateCursor);
    UpdateCursor();
  }
  properties_dialog_->SetDeviceManager(app_->device_manager());

  if (NetworkRemote::MediaSyncEnabled()) {
    // Queued: the remote has its own thread, and sends what it has by value.
    connect(app_->network_remote(), &NetworkRemote::SyncedMusicChanged, this,
            &DeviceView::SyncedMusicChanged);
    // After the models above, which need the device's row first.
    connect(app_->device_manager(), &QAbstractItemModel::rowsInserted, this,
            &DeviceView::DevicesAdded);
    DevicesAdded(QModelIndex(), 0,
                 app_->device_manager()->rowCount(QModelIndex()) - 1);
  }

  organise_dialog_.reset(new OrganiseDialog(app_->task_manager()));
  organise_dialog_->SetDestinationModel(app_->directory_model());
}

bool DeviceView::OffersPairing() const {
  return NetworkRemote::MediaSyncEnabled() && model() &&
         model()->rowCount() == 0;
}

void DeviceView::UpdateCursor() {
  if (OffersPairing()) {
    viewport()->setCursor(Qt::PointingHandCursor);
  } else {
    viewport()->unsetCursor();
  }
}

void DeviceView::paintEvent(QPaintEvent* event) {
  if (model() && model()->rowCount() > 0) {
    AutoExpandingTreeView::paintEvent(event);
    return;
  }

  // Nothing to list yet, so say what will appear here.
  QPainter p(viewport());
  const int kMargin = 10;
  QRect rect = viewport()->rect().adjusted(kMargin, kMargin, -kMargin, 0);
  const int kFlags = Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap;

  QFont bold_font(font());
  bold_font.setBold(true);

  if (OffersPairing()) {
    // Like the empty library: a picture, and a line saying what a click does.
    const int kIconSize = 64;
    const QPixmap icon = IconLoader::Load("phone", IconLoader::Base)
                             .pixmap(kIconSize, kIconSize);
    const QSize icon_size = icon.deviceIndependentSize().toSize();
    const QRect icon_rect(rect.left() + (rect.width() - icon_size.width()) / 2,
                          rect.top() + 40, icon_size.width(),
                          icon_size.height());
    p.drawPixmap(icon_rect, icon);

    p.setFont(bold_font);
    QRect title_rect;
    p.drawText(rect.adjusted(0, icon_rect.bottom() + 20 - rect.top(), 0, 0),
               kFlags, tr("No devices"), &title_rect);

    p.setFont(font());
    QRect click_rect;
    p.drawText(rect.adjusted(0, title_rect.bottom() + 5 - rect.top(), 0, 0),
               kFlags,
               // TRANSLATORS: In the empty Devices tab. Clicking it opens the
               // Network Remote settings, where a phone or tablet running
               // Clementine Remote pairs with Clementine.
               tr("Click here to pair a device"), &click_rect);

    rect.setTop(click_rect.bottom() + kMargin);
  } else {
    p.setFont(bold_font);
    QRect title_rect;
    p.setPen(palette().color(QPalette::Disabled, QPalette::Text));
    p.drawText(rect, kFlags, tr("No devices"), &title_rect);
    rect.setTop(title_rect.bottom() + kMargin);
  }

  p.setPen(palette().color(QPalette::Disabled, QPalette::Text));
  p.setFont(font());
  p.drawText(rect, kFlags,
             tr("Phones, music players, USB drives and audio CDs appear here "
                "when you connect them."));
}

void DeviceView::mouseReleaseEvent(QMouseEvent* event) {
  AutoExpandingTreeView::mouseReleaseEvent(event);

  if (event->button() == Qt::LeftButton && OffersPairing()) {
    emit ShowPairingSettings();
  }
}

void DeviceView::contextMenuEvent(QContextMenuEvent* e) {
  if (!device_menu_) {
    device_menu_ = new QMenu(this);
    library_menu_ = new QMenu(this);

    // Device menu
    // TRANSLATORS: In the menu for a paired phone in the Devices tab: shows
    // the music it keeps to play offline.
    synced_music_action_ = device_menu_->addAction(
        IconLoader::Load("view-media-playlist", IconLoader::Base),
        tr("Synced music..."), this, SLOT(SyncedMusic()));
    synced_music_separator_ = device_menu_->addSeparator();
    eject_action_ = device_menu_->addAction(
        IconLoader::Load("media-eject", IconLoader::Base),
        tr("Safely remove device"), this, SLOT(Unmount()));
    forget_action_ = device_menu_->addAction(
        IconLoader::Load("list-remove", IconLoader::Base), tr("Forget device"),
        this, SLOT(Forget()));
    device_menu_->addSeparator();
    properties_action_ = device_menu_->addAction(
        IconLoader::Load("configure", IconLoader::Base),
        tr("Device properties..."), this, SLOT(Properties()));

    // Library menu
    add_to_playlist_action_ = library_menu_->addAction(
        IconLoader::Load("media-playback-start", IconLoader::Base),
        tr("Append to current playlist"), this, SLOT(AddToPlaylist()));
    load_action_ = library_menu_->addAction(
        IconLoader::Load("media-playback-start", IconLoader::Base),
        tr("Replace current playlist"), this, SLOT(Load()));
    open_in_new_playlist_ = library_menu_->addAction(
        IconLoader::Load("document-new", IconLoader::Base),
        tr("Open in new playlist"), this, SLOT(OpenInNewPlaylist()));
    library_menu_->addSeparator();
    organise_action_ = library_menu_->addAction(
        IconLoader::Load("edit-copy", IconLoader::Base),
        tr("Copy to library..."), this, SLOT(Organise()));
    delete_action_ = library_menu_->addAction(
        IconLoader::Load("edit-delete", IconLoader::Base),
        tr("Delete from device..."), this, SLOT(Delete()));
    // TRANSLATORS: In the menu for songs a paired phone keeps, in the Devices
    // tab: a submenu of the albums, artists and playlists it keeps them for.
    synced_by_menu_ = library_menu_->addMenu(
        IconLoader::Load("phone", IconLoader::Base), tr("Synced by"));
  }

  menu_index_ = currentIndex();

  const QModelIndex device_index = MapToDevice(menu_index_);
  const QModelIndex library_index = MapToLibrary(menu_index_);

  if (device_index.isValid()) {
    DeviceLister* lister = app_->device_manager()->GetLister(device_index);
    const bool is_plugged_in = lister;
    const bool is_remembered =
        app_->device_manager()->GetDatabaseId(device_index) != -1;
    // A paired remote is forgotten by unpairing it, and has nothing to eject
    // or set.
    const bool is_remote = qobject_cast<RemoteDeviceLister*>(lister);

    forget_action_->setEnabled(is_remembered || is_remote);
    eject_action_->setEnabled(is_plugged_in);
    eject_action_->setVisible(!is_remote);
    properties_action_->setVisible(!is_remote);
    synced_music_action_->setVisible(is_remote);
    synced_music_separator_->setVisible(is_remote);

    device_menu_->popup(e->globalPos());
  } else if (library_index.isValid()) {
    const QModelIndex parent_device_index = FindParentDevice(menu_index_);
    const RemoteSongsModel* remote_songs =
        qobject_cast<const RemoteSongsModel*>(library_index.model());
    // Its songs come and go by its sync rules, and are already in the library.
    organise_action_->setVisible(!remote_songs);
    delete_action_->setVisible(!remote_songs);
    synced_by_menu_->menuAction()->setVisible(false);
    if (remote_songs) {
      // Nothing can be done with the songs Clementine can't name.
      if (remote_songs->Songs({library_index}).isEmpty()) return;
      FillSyncedByMenu(remote_songs, parent_device_index);
    }

    bool is_filesystem_device = false;
    if (parent_device_index.isValid()) {
      std::shared_ptr<ConnectedDevice> device =
          app_->device_manager()->GetConnectedDevice(parent_device_index);
      if (device && !device->LocalPath().isEmpty()) is_filesystem_device = true;
    }

    organise_action_->setEnabled(is_filesystem_device);

    library_menu_->popup(e->globalPos());
  }
}

QModelIndex DeviceView::MapToDevice(
    const QModelIndex& merged_model_index) const {
  QModelIndex sort_model_index = merged_model_->mapToSource(merged_model_index);
  if (sort_model_index.model() != sort_model_) return QModelIndex();

  return sort_model_->mapToSource(sort_model_index);
}

QModelIndex DeviceView::FindParentDevice(
    const QModelIndex& merged_model_index) const {
  QModelIndex index = merged_model_->FindSourceParent(merged_model_index);
  if (index.model() != sort_model_) return QModelIndex();

  return sort_model_->mapToSource(index);
}

QModelIndex DeviceView::MapToLibrary(
    const QModelIndex& merged_model_index) const {
  QModelIndex sort_model_index = merged_model_->mapToSource(merged_model_index);
  if (const QSortFilterProxyModel* sort_model =
          qobject_cast<const QSortFilterProxyModel*>(
              sort_model_index.model())) {
    return sort_model->mapToSource(sort_model_index);
  }

  return QModelIndex();
}

void DeviceView::Connect() {
  QModelIndex device_idx = MapToDevice(menu_index_);
  app_->device_manager()->data(device_idx,
                               MusicStorage::Role_StorageForceConnect);
}

void DeviceView::DeviceConnected(QModelIndex idx) {
  std::shared_ptr<ConnectedDevice> device =
      app_->device_manager()->GetConnectedDevice(idx);
  if (!device) return;

  QModelIndex sort_idx = sort_model_->mapFromSource(idx);

  QSortFilterProxyModel* sort_model =
      new QSortFilterProxyModel(device->model());
  sort_model->setSourceModel(device->model());
  sort_model->setSortRole(LibraryModel::Role_SortText);
  sort_model->setDynamicSortFilter(true);
  sort_model->sort(0);
  merged_model_->AddSubModel(sort_idx, sort_model);

  expand(menu_index_);
}

void DeviceView::DeviceDisconnected(QModelIndex idx) {
  merged_model_->RemoveSubModel(sort_model_->mapFromSource(idx));
}

void DeviceView::Forget() {
  QModelIndex device_idx = MapToDevice(menu_index_);
  QString unique_id = app_->device_manager()
                          ->data(device_idx, DeviceManager::Role_UniqueId)
                          .toString();
  if (RemoteDeviceLister* remotes = qobject_cast<RemoteDeviceLister*>(
          app_->device_manager()->GetLister(device_idx))) {
    ForgetRemote(remotes, device_idx, unique_id);
    return;
  }
  if (app_->device_manager()->GetLister(device_idx) &&
      app_->device_manager()->GetLister(device_idx)->AskForScan(unique_id)) {
    std::unique_ptr<QMessageBox> dialog(new QMessageBox(
        QMessageBox::Question, tr("Forget device"),
        tr("Forgetting a device will remove it from this list and Clementine "
           "will have to rescan all the songs again next time you connect it."),
        QMessageBox::Cancel, this));
    QPushButton* forget =
        dialog->addButton(tr("Forget device"), QMessageBox::DestructiveRole);
    dialog->exec();

    if (dialog->clickedButton() != forget) return;
  }

  app_->device_manager()->Forget(device_idx);
}

void DeviceView::ForgetRemote(RemoteDeviceLister* remotes,
                              const QModelIndex& device_idx,
                              const QString& unique_id) {
  const QString name = app_->device_manager()
                           ->data(device_idx, DeviceManager::Role_FriendlyName)
                           .toString();
  // As the network remote's settings page asks.
  if (QMessageBox::question(
          this,
          // TRANSLATORS: The title of the question asked before forgetting a
          // paired device.
          tr("Forget this device?"),
          // TRANSLATORS: Asked before forgetting a paired device. %1 is its
          // name.
          Utilities::AsPlainText(
              tr("%1 will be disconnected, and has to pair again to connect.")
                  .arg(name))) != QMessageBox::Yes) {
    return;
  }
  remotes->Forget(unique_id);
}

QString DeviceView::RemoteDeviceId(const QModelIndex& device_idx) const {
  if (!qobject_cast<RemoteDeviceLister*>(
          app_->device_manager()->GetLister(device_idx))) {
    return QString();
  }
  return RemoteDeviceLister::DeviceId(
      app_->device_manager()
          ->data(device_idx, DeviceManager::Role_UniqueId)
          .toString());
}

void DeviceView::DevicesAdded(const QModelIndex& parent, int first, int last) {
  if (parent.isValid()) return;
  for (int row = first; row <= last; ++row) {
    const QModelIndex device_idx = app_->device_manager()->index(row, 0);
    const QString device_id = RemoteDeviceId(device_idx);
    if (device_id.isEmpty() || remote_songs_.contains(device_id)) continue;

    RemoteSongsModel* songs =
        new RemoteSongsModel(app_->library_backend(), app_, this);
    QSortFilterProxyModel* sorted = new QSortFilterProxyModel(songs);
    sorted->setSourceModel(songs);
    sorted->setSortRole(LibraryModel::Role_SortText);
    sorted->setDynamicSortFilter(true);
    sorted->sort(0);
    const QModelIndex sort_idx = sort_model_->mapFromSource(device_idx);
    merged_model_->AddSubModel(sort_idx, sorted);

    remote_songs_.insert(device_id, {songs, sort_idx});
    PostTo(app_->network_remote(), &NetworkRemote::SendSyncedMusic, device_id);
  }
}

void DeviceView::DevicesAboutToBeRemoved(const QModelIndex& parent, int first,
                                         int last) {
  if (parent.isValid()) return;
  for (int row = first; row <= last; ++row) {
    const QModelIndex device_idx = app_->device_manager()->index(row, 0);
    const QModelIndex sort_idx = sort_model_->mapFromSource(device_idx);
    // Its backend, and so its id, can have gone already.
    for (const QString& device_id : remote_songs_.keys()) {
      if (remote_songs_[device_id].device != sort_idx) continue;
      RemoteSongsModel* songs = remote_songs_.take(device_id).songs;
      // Rows first, so that the view hears of each one going.
      songs->removeRows(0, songs->rowCount());
      merged_model_->RemoveSubModel(sort_idx);
      delete songs;
    }
  }
}

void DeviceView::SyncedMusicChanged(const RemoteSyncedMusic& music) {
  const auto it = remote_songs_.constFind(music.device_id);
  if (it != remote_songs_.constEnd()) it->songs->SetMusic(music);
}

void DeviceView::FillSyncedByMenu(const RemoteSongsModel* songs,
                                  const QModelIndex& device_idx) {
  QModelIndexList selected;
  for (const QModelIndex& merged_index : selectionModel()->selectedRows()) {
    const QModelIndex index = MapToLibrary(merged_index);
    if (index.model() == songs) selected << index;
  }

  synced_by_menu_->clear();
  const RemoteSongsModel::Reasons reasons = songs->ReasonsFor(selected);
  const QPersistentModelIndex device(device_idx);
  for (const RemoteSongsModel::Rule& rule : reasons.rules) {
    QString title = rule.title;
    synced_by_menu_->addAction(
        IconLoader::Load("view-media-playlist", IconLoader::Base),
        title.replace('&', "&&"), this, [this, device, rule_id = rule.id]() {
          ShowSyncedMusic(device, rule_id);
        });
  }
  if (reasons.downloaded_there) {
    // TRANSLATORS: In the "Synced by" menu for songs a paired phone keeps, when
    // the user downloaded them on the phone itself.
    synced_by_menu_->addAction(tr("Downloaded on the device"))
        ->setEnabled(false);
  }
  synced_by_menu_->menuAction()->setVisible(!synced_by_menu_->isEmpty());
}

void DeviceView::SyncedMusic() {
  ShowSyncedMusic(MapToDevice(menu_index_), QString());
}

void DeviceView::ShowSyncedMusic(const QModelIndex& device_idx,
                                 const QString& rule_id) {
  const QString device_id = RemoteDeviceId(device_idx);
  if (device_id.isEmpty()) return;
  const QString name = app_->device_manager()
                           ->data(device_idx, DeviceManager::Role_FriendlyName)
                           .toString();
  // Deletes itself when it's closed.
  SyncedMusicDialog* dialog = new SyncedMusicDialog(
      app_->network_remote(), device_id, name, rule_id, this);
  dialog->show();
}

void DeviceView::Properties() {
  properties_dialog_->ShowDevice(MapToDevice(menu_index_));
}

void DeviceView::mouseDoubleClickEvent(QMouseEvent* event) {
  AutoExpandingTreeView::mouseDoubleClickEvent(event);

  QModelIndex merged_index = indexAt(event->pos());
  QModelIndex device_index = MapToDevice(merged_index);
  if (device_index.isValid()) {
    menu_index_ = merged_index;
    if (qobject_cast<RemoteDeviceLister*>(
            app_->device_manager()->GetLister(device_index))) {
      SyncedMusic();
    } else if (!app_->device_manager()->GetConnectedDevice(device_index)) {
      Connect();
    }
  }
}

SongList DeviceView::GetSelectedSongs() const {
  QModelIndexList selected_merged_indexes = selectionModel()->selectedRows();
  SongList songs;
  for (const QModelIndex& merged_index : selected_merged_indexes) {
    QModelIndex library_index = MapToLibrary(merged_index);
    if (!library_index.isValid()) continue;

    const LibraryModel* library =
        qobject_cast<const LibraryModel*>(library_index.model());
    if (!library) continue;

    songs << library->GetChildSongs(library_index);
  }
  return songs;
}

void DeviceView::Load() {
  QMimeData* data = model()->mimeData(selectedIndexes());
  if (MimeData* mime_data = qobject_cast<MimeData*>(data)) {
    mime_data->clear_first_ = true;
  }
  emit AddToPlaylistSignal(data);
}

void DeviceView::AddToPlaylist() {
  emit AddToPlaylistSignal(model()->mimeData(selectedIndexes()));
}

void DeviceView::OpenInNewPlaylist() {
  QMimeData* data = model()->mimeData(selectedIndexes());
  if (MimeData* mime_data = qobject_cast<MimeData*>(data)) {
    mime_data->open_in_new_playlist_ = true;
  }
  emit AddToPlaylistSignal(data);
}

void DeviceView::Delete() {
  if (selectedIndexes().isEmpty()) return;

  // Take the device of the first selected item
  QModelIndex device_index = FindParentDevice(selectedIndexes()[0]);
  if (!device_index.isValid()) return;

  if (QMessageBox::question(this, tr("Delete files"),
                            tr("These files will be deleted from the device, "
                               "are you sure you want to continue?"),
                            QMessageBox::Yes,
                            QMessageBox::Cancel) != QMessageBox::Yes)
    return;

  std::shared_ptr<MusicStorage> storage =
      device_index.data(MusicStorage::Role_Storage)
          .value<std::shared_ptr<MusicStorage>>();

  DeleteFiles* delete_files = new DeleteFiles(app_->task_manager(), storage);
  connect(delete_files, SIGNAL(Finished(SongList)),
          SLOT(DeleteFinished(SongList)));
  delete_files->Start(GetSelectedSongs());
}

void DeviceView::Organise() {
  SongList songs = GetSelectedSongs();
  QStringList filenames;
  for (const Song& song : songs) {
    filenames << song.url().toLocalFile();
  }

  organise_dialog_->SetCopy(true);
  organise_dialog_->SetFilenames(filenames);
  organise_dialog_->show();
}

void DeviceView::Unmount() {
  QModelIndex device_idx = MapToDevice(menu_index_);
  app_->device_manager()->Unmount(device_idx);
}

void DeviceView::DeleteFinished(const SongList& songs_with_errors) {
  if (songs_with_errors.isEmpty()) return;

  OrganiseErrorDialog* dialog = new OrganiseErrorDialog(this);
  dialog->Show(OrganiseErrorDialog::Type_Delete, songs_with_errors);
  // It deletes itself when the user closes it
}

bool DeviceView::CanRecursivelyExpand(const QModelIndex& index) const {
  // Never expand devices
  return index.parent().isValid();
}
