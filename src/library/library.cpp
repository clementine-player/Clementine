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

#include "library.h"

#include "core/application.h"
#include "core/database.h"
#include "core/player.h"
#include "core/tagreaderclient.h"
#include "core/taskmanager.h"
#include "core/thread.h"
#include "librarybackend.h"
#include "librarydirectorymodel.h"
#include "librarymodel.h"
#include "smartplaylists/generator.h"
#include "smartplaylists/querygenerator.h"
#include "smartplaylists/search.h"

const char* Library::kSongsTable = "songs";
const char* Library::kDirsTable = "directories";
const char* Library::kSubdirsTable = "subdirectories";
const char* Library::kFtsTable = "songs_fts";

namespace {

// Songs added to the library in the last |days| days: a window that moves on,
// so old songs leave it.
smart_playlists::SearchTerm AddedInTheLast(int days) {
  smart_playlists::SearchTerm term(
      smart_playlists::SearchTerm::Field_DateCreated,
      smart_playlists::SearchTerm::Op_NumericDate, days);
  term.date_ = smart_playlists::SearchTerm::Date_Day;
  return term;
}

}  // namespace

Library::Library(Application* app, QObject* parent)
    : QObject(parent),
      app_(app),
      backend_(nullptr),
      model_(nullptr),
      watcher_(nullptr),
      watcher_thread_(nullptr),
      save_statistics_in_files_(false),
      save_ratings_in_files_(false) {
  backend_.reset(new LibraryBackend);
  backend()->moveToThread(app->database()->thread());

  backend_->Init(app->database(), kSongsTable, kDirsTable, kSubdirsTable,
                 kFtsTable);

  using smart_playlists::Generator;
  using smart_playlists::GeneratorPtr;
  using smart_playlists::QueryGenerator;
  using smart_playlists::Search;
  using smart_playlists::SearchTerm;

  model_ = new LibraryModel(backend_, app_, this);
  dir_model_ = new LibraryDirectoryModel(backend_, this);
  model_->set_show_smart_playlists(true);
  model_->set_default_smart_playlists(
      LibraryModel::DefaultGenerators()
      << (LibraryModel::GeneratorList()
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "50 random tracks"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_Random, SearchTerm::Field_Title, 50)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Ever played"),
                 Search(Search::Type_And,
                        Search::TermList()
                            << SearchTerm(SearchTerm::Field_PlayCount,
                                          SearchTerm::Op_GreaterThan, 0),
                        Search::Sort_Random, SearchTerm::Field_Title)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Never played"),
                 Search(Search::Type_And,
                        Search::TermList()
                            << SearchTerm(SearchTerm::Field_PlayCount,
                                          SearchTerm::Op_Equals, 0),
                        Search::Sort_Random, SearchTerm::Field_Title)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Last played"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_FieldDesc, SearchTerm::Field_LastPlayed)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Most played"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_FieldDesc, SearchTerm::Field_PlayCount)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Favourite tracks"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_FieldDesc, SearchTerm::Field_Score)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Newest tracks"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_FieldDesc,
                        SearchTerm::Field_DateCreated))))
      << (LibraryModel::GeneratorList()
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "All tracks"),
                 Search(Search::Type_All, Search::TermList(),
                        Search::Sort_FieldAsc, SearchTerm::Field_Artist, -1)))
          << GeneratorPtr(new QueryGenerator(
                 QT_TRANSLATE_NOOP("Library", "Least favourite tracks"),
                 Search(Search::Type_Or,
                        Search::TermList()
                            << SearchTerm(SearchTerm::Field_Rating,
                                          SearchTerm::Op_LessThan, 0.6)
                            << SearchTerm(SearchTerm::Field_SkipCount,
                                          SearchTerm::Op_GreaterThan, 4),
                        Search::Sort_FieldDesc, SearchTerm::Field_SkipCount))))
      << (LibraryModel::GeneratorList() << GeneratorPtr(new QueryGenerator(
              QT_TRANSLATE_NOOP("Library", "Dynamic random mix"),
              Search(Search::Type_All, Search::TermList(), Search::Sort_Random,
                     SearchTerm::Field_Title),
              true)))
      << (LibraryModel::GeneratorList() << GeneratorPtr(new QueryGenerator(
              QT_TRANSLATE_NOOP("Library", "Added in the last 30 days"),
              Search(Search::Type_And, Search::TermList() << AddedInTheLast(30),
                     Search::Sort_FieldDesc, SearchTerm::Field_DateCreated,
                     -1)))));

  // full rescan revisions
  full_rescan_revisions_[26] = tr("CUE sheet support");
  full_rescan_revisions_[50] = tr("Original year tag support");

  ReloadSettings();
}

Library::~Library() { StopWatcher(); }

void Library::StopWatcher() {
  // Library() calls ReloadSettings() and may be destroyed before Init() runs.
  if (watcher_thread_) {
    // The thread runs at idle priority, which on Windows only gets the CPU when
    // nothing else wants it. While the rest of Clementine shuts down, it can
    // take longer than the wait below to unwind a stopped scan and quit, and
    // deleting it while it runs is fatal.
    watcher_thread_->setPriority(QThread::NormalPriority);
  }
  if (watcher_) {
    watcher_->Stop();
    watcher_->deleteLater();
    watcher_ = nullptr;
  }
  if (watcher_thread_) {
    watcher_thread_->exit();
    watcher_thread_->wait(5000 /* five seconds */);
  }
}

void Library::Init() {
  watcher_ = new LibraryWatcher;
  // Wire dependencies before moving watcher_ to watcher_thread_ and starting
  // it so watcher slots never observe half-initialized pointers.
  watcher_->set_backend(backend_.get());
  watcher_->set_task_manager(app_->task_manager());

  watcher_thread_ = new Thread(this);
  watcher_thread_->setObjectName("Library watcher");
  watcher_thread_->SetIoPriority(Utilities::IOPRIO_CLASS_IDLE);

  watcher_->moveToThread(watcher_thread_);
  watcher_thread_->start(QThread::IdlePriority);

  connect(backend_.get(),
          SIGNAL(DirectoryDiscovered(Directory, SubdirectoryList)), watcher_,
          SLOT(AddDirectory(Directory, SubdirectoryList)));
  // RemoveDirectory should be called from the sender's thread.
  connect(backend_.get(), &LibraryBackend::DirectoryDeleted, watcher_,
          &LibraryWatcher::RemoveDirectory, Qt::DirectConnection);
  connect(backend_.get(), SIGNAL(SongsRatingChanged(SongList)),
          SLOT(SongsRatingChanged(SongList)));
  connect(backend_.get(), SIGNAL(SongsStatisticsChanged(SongList)),
          SLOT(SongsStatisticsChanged(SongList)));
  connect(watcher_, SIGNAL(NewOrUpdatedSongs(SongList)), backend_.get(),
          SLOT(AddOrUpdateSongs(SongList)));
  connect(watcher_, SIGNAL(SongsMTimeUpdated(SongList)), backend_.get(),
          SLOT(UpdateMTimesOnly(SongList)));
  connect(watcher_, SIGNAL(SongsDeleted(SongList)), backend_.get(),
          SLOT(MarkSongsUnavailable(SongList)));
  connect(watcher_, SIGNAL(SongsReadded(SongList, bool)), backend_.get(),
          SLOT(MarkSongsUnavailable(SongList, bool)));
  connect(watcher_, SIGNAL(SubdirsDiscovered(SubdirectoryList)), backend_.get(),
          SLOT(AddOrUpdateSubdirs(SubdirectoryList)));
  connect(watcher_, SIGNAL(SubdirsMTimeUpdated(SubdirectoryList)),
          backend_.get(), SLOT(AddOrUpdateSubdirs(SubdirectoryList)));
  connect(watcher_, SIGNAL(CompilationsNeedUpdating()), backend_.get(),
          SLOT(UpdateCompilations()));
  connect(watcher_, &LibraryWatcher::Error, app_, &Application::AddError);
  connect(app_->playlist_manager(), SIGNAL(CurrentSongChanged(Song)),
          SLOT(CurrentSongChanged(Song)));
  connect(app_->player(), SIGNAL(Stopped()), SLOT(Stopped()));

  // This will start the watcher checking for updates
  backend_->LoadDirectoriesAsync();
}

void Library::IncrementalScan() {
  if (watcher_) watcher_->IncrementalScanAsync();
}

void Library::FullScan() {
  if (watcher_) watcher_->FullScanAsync();
}

void Library::PauseWatcher() {
  if (watcher_) watcher_->SetRescanPausedAsync(true);
}

void Library::ResumeWatcher() {
  if (watcher_) watcher_->SetRescanPausedAsync(false);
}

void Library::ReloadSettings() {
  // Library() invokes ReloadSettings() before Init() creates watcher_.
  if (watcher_) watcher_->ReloadSettingsAsync();

  // These don't belong in LibraryBackend's group but it's too late to change
  // now.
  QSettings s;
  s.beginGroup(LibraryBackend::kSettingsGroup);
  save_statistics_in_files_ =
      s.value("save_statistics_in_file", false).toBool();
  save_ratings_in_files_ = s.value("save_ratings_in_file", false).toBool();
}

void Library::WriteAllSongsStatisticsToFiles() {
  const SongList all_songs = backend_->GetAllSongs();

  const int task_id = app_->task_manager()->StartTask(
      tr("Saving songs statistics into songs files"));
  app_->task_manager()->SetTaskBlocksLibraryScans(task_id);

  const int nb_songs = all_songs.size();
  int i = 0;
  for (const Song& song : all_songs) {
    TagReaderClient::Instance()->UpdateSongStatisticsBlocking(song);
    TagReaderClient::Instance()->UpdateSongRatingBlocking(song);
    app_->task_manager()->SetTaskProgress(task_id, ++i, nb_songs);
  }
  app_->task_manager()->SetTaskFinished(task_id);
}

void Library::Stopped() { CurrentSongChanged(Song()); }

void Library::CurrentSongChanged(const Song& song) {
  // Snapshot and clear both pending WMA updates before dispatching so
  // both rating and statistics are saved and re-entrancy can't double-send.
  const Song rating_song = queued_rating_;
  const Song stats_song = queued_statistics_;
  queued_rating_ = Song();
  queued_statistics_ = Song();

  auto send_statistics = [this](const Song& stats) {
    if (!stats.is_valid()) return;
    TagReaderReply* reply =
        app_->tag_reader_client()->UpdateSongStatistics(stats);
    if (reply) {
      connect(reply, SIGNAL(Finished(bool)), reply, SLOT(deleteLater()));
    }
  };

  if (rating_song.is_valid()) {
    TagReaderReply* reply =
        app_->tag_reader_client()->UpdateSongRating(rating_song);
    if (reply) {
      connect(reply, SIGNAL(Finished(bool)), reply, SLOT(deleteLater()));
      // Chain statistics after rating finishes instead of running both
      // concurrently so two workers don't race writing the same WMA file.
      if (stats_song.is_valid()) {
        connect(
            reply, &_MessageReplyBase::Finished, this,
            [this, stats_song](bool) {
              TagReaderReply* stats_reply =
                  app_->tag_reader_client()->UpdateSongStatistics(stats_song);
              if (stats_reply) {
                connect(stats_reply, SIGNAL(Finished(bool)), stats_reply,
                        SLOT(deleteLater()));
              }
            });
      }
    } else {
      send_statistics(stats_song);
    }
  } else {
    send_statistics(stats_song);
  }

  // Clear current_wma_song_url_ when playing a non-WMA track or stopping
  // so future edits to the previous WMA file aren't deferred indefinitely.
  if (song.filetype() == Song::Type_Asf) {
    current_wma_song_url_ = song.url();
  } else {
    current_wma_song_url_.clear();
  }
}

void Library::SongsRatingChanged(const SongList& songs) {
  if (save_ratings_in_files_) {
    app_->tag_reader_client()->UpdateSongsRating(
        FilterCurrentWMASong(songs, &queued_rating_));
  }
}

void Library::SongsStatisticsChanged(const SongList& songs) {
  if (save_statistics_in_files_) {
    app_->tag_reader_client()->UpdateSongsStatistics(
        FilterCurrentWMASong(songs, &queued_statistics_));
  }
}

SongList Library::FilterCurrentWMASong(SongList songs, Song* queued) {
  for (SongList::iterator it = songs.begin(); it != songs.end();) {
    if (it->url() == current_wma_song_url_) {
      *queued = *it;
      it = songs.erase(it);
    } else {
      ++it;
    }
  }
  return songs;
}
