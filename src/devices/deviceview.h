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

#ifndef DEVICEVIEW_H
#define DEVICEVIEW_H

#include <QHash>
#include <QPersistentModelIndex>
#include <memory>

#include "core/song.h"
#include "library/libraryview.h"
#include "widgets/autoexpandingtreeview.h"

class QAction;
class QMenu;
class QSortFilterProxyModel;

class Application;
class DeviceManager;
class DeviceProperties;
class LibraryModel;
class MergedProxyModel;
class RemoteDeviceLister;
class RemoteSongsModel;
struct RemoteSyncedMusic;

class DeviceItemDelegate : public LibraryItemDelegate {
 public:
  DeviceItemDelegate(QObject* parent);

  static const int kIconPadding;

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const;
};

class DeviceView : public AutoExpandingTreeView {
  Q_OBJECT

 public:
  DeviceView(QWidget* parent = nullptr);
  ~DeviceView();

  void SetApplication(Application* app);

 signals:
  // Clicked the empty view, which offers to pair a device.
  void ShowPairingSettings();

 protected:
  void contextMenuEvent(QContextMenuEvent*);
  void mouseDoubleClickEvent(QMouseEvent* event);
  void mouseReleaseEvent(QMouseEvent* event);
  void paintEvent(QPaintEvent* event);

 private slots:
  // Device menu actions
  void Connect();
  void Unmount();
  void Forget();
  void Properties();
  // For a paired remote.
  void SyncedMusic();

  // Library menu actions
  void Load();
  void AddToPlaylist();
  void OpenInNewPlaylist();
  void Organise();
  void Delete();

  void DeviceConnected(QModelIndex idx);
  void DeviceDisconnected(QModelIndex idx);

  // Paired remotes list their songs whether or not they're connected.
  void DevicesAdded(const QModelIndex& parent, int first, int last);
  void DevicesAboutToBeRemoved(const QModelIndex& parent, int first, int last);
  void SyncedMusicChanged(const RemoteSyncedMusic& music);

  void DeleteFinished(const SongList& songs_with_errors);

  // AutoExpandingTreeView
  bool CanRecursivelyExpand(const QModelIndex& index) const;

 private:
  // With media sync, the empty view offers to pair a device when clicked.
  bool OffersPairing() const;
  // Shows a pointing hand over the view while it offers to pair a device.
  void UpdateCursor();

  // The device id of the paired remote at |device_idx|, or empty if it isn't
  // one.
  QString RemoteDeviceId(const QModelIndex& device_idx) const;
  // Opens the Synced music dialog, with |rule_id| selected if it's given.
  void ShowSyncedMusic(const QModelIndex& device_idx, const QString& rule_id);
  // Lists why the remote keeps the selected songs.
  void FillSyncedByMenu(const RemoteSongsModel* songs,
                        const QModelIndex& device_idx);

  QModelIndex MapToDevice(const QModelIndex& merged_model_index) const;
  QModelIndex MapToLibrary(const QModelIndex& merged_model_index) const;
  QModelIndex FindParentDevice(const QModelIndex& merged_model_index) const;
  SongList GetSelectedSongs() const;
  // Unpairs a paired remote, once the user says so.
  void ForgetRemote(RemoteDeviceLister* remotes, const QModelIndex& device_idx,
                    const QString& unique_id);

 private:
  Application* app_;
  MergedProxyModel* merged_model_;
  QSortFilterProxyModel* sort_model_;

  std::unique_ptr<DeviceProperties> properties_dialog_;
  std::unique_ptr<OrganiseDialog> organise_dialog_;

  QMenu* device_menu_;
  QAction* eject_action_;
  QAction* forget_action_;
  QAction* properties_action_;
  QAction* synced_music_action_;
  QAction* synced_music_separator_;

  QMenu* library_menu_;
  QAction* load_action_;
  QAction* add_to_playlist_action_;
  QAction* open_in_new_playlist_;
  QAction* organise_action_;
  QAction* delete_action_;
  QMenu* synced_by_menu_;

  struct RemoteSongs {
    RemoteSongsModel* songs = nullptr;
    // The remote's row in |sort_model_|.
    QPersistentModelIndex device;
  };
  // By device id.
  QHash<QString, RemoteSongs> remote_songs_;

  QModelIndex menu_index_;
};

#endif  // DEVICEVIEW_H
