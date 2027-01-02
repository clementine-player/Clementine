/* This file is part of Clementine.
   Copyright 2010-2012, David Sansome <me@davidsansome.com>
   Copyright 2011, Tyler Rhodes <tyler.s.rhodes@gmail.com>
   Copyright 2011, Paweł Bara <keirangtp@gmail.com>
   Copyright 2012, Arnaud Bienner <arnaud.bienner@gmail.com>
   Copyright 2014, John Maguire <john.maguire@gmail.com>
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

#include "internet/core/internetservice.h"

#include <QApplication>
#include <QClipboard>
#include <QIcon>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkReply>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <algorithm>

#include "core/application.h"
#include "core/closure.h"
#include "core/logging.h"
#include "core/mergedproxymodel.h"
#include "core/mimedata.h"
#include "devices/synctodevicemenu.h"
#include "internet/core/internetmodel.h"
#include "library/librarysyncsource.h"
#include "networkremote/networkremote.h"
#include "ui/iconloader.h"

InternetService::InternetService(const QString& name, Application* app,
                                 InternetModel* model, QObject* parent)
    : QObject(parent),
      app_(app),
      model_(model),
      name_(name),
      append_to_playlist_([&]() {
        QAction* action = new QAction(
            IconLoader::Load("media-playback-start", IconLoader::Base),
            tr("Append to current playlist"), nullptr);
        connect(action, SIGNAL(triggered()), this, SLOT(AppendToPlaylist()));
        return action;
      }),
      replace_playlist_([&]() {
        QAction* action = new QAction(
            IconLoader::Load("media-playback-start", IconLoader::Base),
            tr("Replace current playlist"), nullptr);
        connect(action, SIGNAL(triggered()), this, SLOT(ReplacePlaylist()));
        return action;
      }),
      open_in_new_playlist_([&]() {
        QAction* action =
            new QAction(IconLoader::Load("document-new", IconLoader::Base),
                        tr("Open in new playlist"), nullptr);
        connect(action, SIGNAL(triggered()), this, SLOT(OpenInNewPlaylist()));
        return action;
      }),
      separator_([]() {
        QAction* action = new QAction(nullptr);
        action->setSeparator(true);
        return action;
      }) {}

void InternetService::ShowUrlBox(const QString& title, const QString& url) {
  QMessageBox url_box;
  url_box.setWindowTitle(title);
  url_box.setWindowIcon(QIcon(":/icon.png"));
  url_box.setText(url);
  url_box.setStandardButtons(QMessageBox::Ok);
  QPushButton* copy_to_clipboard_button =
      url_box.addButton(tr("Copy to clipboard"), QMessageBox::ActionRole);

  url_box.exec();

  if (url_box.clickedButton() == copy_to_clipboard_button) {
    QApplication::clipboard()->setText(url);
  }
}

InternetService::~InternetService() {}

void InternetService::ShowContextMenu(const QPoint& global_pos) {
  if (!context_menu_) {
    context_menu_.reset(new QMenu);
    PopulateContextMenu();
  }
  UpdateContextMenu();
  PopupContextMenu(global_pos);
}

void InternetService::SetOwnLibrary(LibraryBackend* backend,
                                    LibraryModel* model,
                                    QSortFilterProxyModel* sort_model) {
  own_library_.backend = backend;
  own_library_.model = model;
  own_library_.sort_model = sort_model;

  // Once the rest of Clementine has been made, so that it follows the paired
  // remotes before the menu first opens.
  if (NetworkRemote::MediaSyncEnabled() && !sync_to_device_) {
    PostTo(this, [this]() {
      if (!sync_to_device_) {
        sync_to_device_.reset(new SyncToDeviceMenu(app_->network_remote()));
      }
    });
  }
}

void InternetService::PopupContextMenu(const QPoint& global_pos) {
  if (own_library_.model && sync_to_device_) {
    if (!sync_to_device_added_) {
      context_menu_->addSeparator();
      context_menu_->addMenu(sync_to_device_.get());
      sync_to_device_added_ = true;
    }

    // What's selected in the library, as it is when the menu opens.
    QList<QPersistentModelIndex> selected;
    for (const QModelIndex& index : model()->selected_indexes()) {
      if (index.model() != own_library_.sort_model) continue;
      selected << own_library_.sort_model->mapToSource(index);
    }
    const LibraryModel* library = own_library_.model;
    const QString service = name();
    auto sources = [library, service, selected]() {
      QList<cpb::remote::SyncSource> ret;
      for (const QPersistentModelIndex& index : selected) {
        ret << ServiceSyncSources(*library, index, service);
      }
      return ret;
    };
    const bool syncable =
        sync_to_device_->HasDevices() &&
        std::any_of(
            selected.begin(), selected.end(),
            [library, service](const QPersistentModelIndex& index) {
              return !ServiceSyncSources(*library, index, service).isEmpty();
            });
    sync_to_device_->Prepare(syncable, sources);
  }
  context_menu_->popup(global_pos);
}

QList<QAction*> InternetService::GetPlaylistActions() {
  return QList<QAction*>() << GetAppendToPlaylistAction()
                           << GetReplacePlaylistAction()
                           << GetOpenInNewPlaylistAction() << separator_.get();
}

QAction* InternetService::GetAppendToPlaylistAction() {
  return append_to_playlist_.get();
}

QAction* InternetService::GetReplacePlaylistAction() {
  return replace_playlist_.get();
}

QAction* InternetService::GetOpenInNewPlaylistAction() {
  return open_in_new_playlist_.get();
}

void InternetService::AddItemToPlaylist(const QModelIndex& index,
                                        AddMode add_mode) {
  AddItemsToPlaylist(QModelIndexList() << index, add_mode);
}

void InternetService::AddItemsToPlaylist(const QModelIndexList& indexes,
                                         AddMode add_mode) {
  QMimeData* data = model()->merged_model()->mimeData(
      model()->merged_model()->mapFromSource(indexes));
  if (MimeData* mime_data = qobject_cast<MimeData*>(data)) {
    mime_data->clear_first_ = add_mode == AddMode_Replace;
    mime_data->open_in_new_playlist_ = add_mode == AddMode_OpenInNew;
  }
  emit AddToPlaylistSignal(data);
}

void InternetService::AppendToPlaylist() {
  AddItemsToPlaylist(model()->selected_indexes(), AddMode_Append);
}

void InternetService::ReplacePlaylist() {
  AddItemsToPlaylist(model()->selected_indexes(), AddMode_Replace);
}

void InternetService::OpenInNewPlaylist() {
  AddItemsToPlaylist(model()->selected_indexes(), AddMode_OpenInNew);
}

QStandardItem* InternetService::CreateSongItem(const Song& song) {
  QStandardItem* item = new QStandardItem(song.PrettyTitleWithArtist());
  item->setData(InternetModel::Type_Track, InternetModel::Role_Type);
  item->setData(QVariant::fromValue(song), InternetModel::Role_SongMetadata);
  item->setData(InternetModel::PlayBehaviour_SingleItem,
                InternetModel::Role_PlayBehaviour);
  item->setData(song.url(), InternetModel::Role_Url);

  return item;
}

QJsonDocument InternetService::ParseJsonReply(QNetworkReply* reply) {
  if (reply->error() != QNetworkReply::NoError) {
    app_->AddError(
        tr("%1 request failed:\n%2").arg(name_).arg(reply->errorString()));
    return QJsonDocument();
  }

  QJsonParseError error;
  QJsonDocument document = QJsonDocument::fromJson(reply->readAll(), &error);
  if (error.error != QJsonParseError::NoError) {
    app_->AddError(tr("Failed to parse %1 response:\n%2")
                       .arg(name_)
                       .arg(error.errorString()));
    return QJsonDocument();
  }

  return document;
}
