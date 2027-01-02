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

#ifndef SONGINFOBASE_H
#define SONGINFOBASE_H

#include <QWidget>

#include "collapsibleinfopane.h"
#include "core/song.h"
#include "playlist/playlistitem.h"
#include "smartplaylists/generator_fwd.h"
#include "songinfofetcher.h"
#include "widgets/widgetfadehelper.h"

class CollapsibleInfoPane;
class WidgetFadeHelper;

class QNetworkAccessManager;
class QLabel;
class QScrollArea;
class QVBoxLayout;

class SongInfoBase : public QWidget {
  Q_OBJECT

 public:
  SongInfoBase(QWidget* parent = nullptr);

  static const char* kSettingsGroup;
  // Whether providers that send details of the song online may fetch.
  static const char* kOnlineInfoKey;

  static bool OnlineInfoEnabled();

 public slots:
  void SongChanged(const Song& metadata);
  void SongFinished();
  virtual void ReloadSettings();

 signals:
  void ShowSettingsDialog();
  void DoGlobalSearch(const QString& query);

 protected:
  void showEvent(QShowEvent* e);

  virtual void Update(const Song& metadata);
  virtual bool NeedsUpdate(const Song& old_metadata,
                           const Song& new_metadata) const {
    return true;
  }

  QScrollArea* scroll_area() const { return scroll_area_; }
  // What to say when nothing is playing.
  void SetPlaceholderText(const QString& text);
  // What to say when every provider is online and online information is
  // turned off.
  void SetOfflinePlaceholderText(const QString& text);

  void AddWidget(QWidget* widget);
  void AddSection(CollapsibleInfoPane* section);
  void Clear();
  void CollapseSections();

 protected slots:
  virtual void InfoResultReady(int id, const CollapsibleInfoPane::Data& data);
  virtual void ResultReady(int id, const SongInfoFetcher::Result& result);

 protected:
  QNetworkAccessManager* network_;
  SongInfoFetcher* fetcher_;
  int current_request_id_;

 private:
  void MaybeUpdate(const Song& metadata);
  void ConnectWidget(QWidget* widget);
  // Enables the providers the online information setting allows, and returns
  // whether there are any.
  bool EnableProviders();

 private slots:
  void SectionToggled(bool value);

 private:
  QScrollArea* scroll_area_;

  QVBoxLayout* container_;
  QList<QWidget*> widgets_;

  QWidget* section_container_;
  QList<CollapsibleInfoPane*> sections_;

  WidgetFadeHelper* fader_;
  // Shown when nothing is playing.
  QLabel* placeholder_;
  QString placeholder_text_;
  QString offline_placeholder_text_;
  bool online_;

  Song queued_metadata_;
  Song old_metadata_;
  bool dirty_;
};

#endif  // SONGINFOBASE_H
