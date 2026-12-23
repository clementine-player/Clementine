/* This file is part of Clementine.
   Copyright 2012, David Sansome <me@davidsansome.com>
   Copyright 2014, Krzysztof A. Sobiecki <sobkas@gmail.com>
   Copyright 2014, John Maguire <john.maguire@gmail.com>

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

#include "podcastdownloader.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QNetworkReply>
#include <QSettings>
#include <QTimer>

#include "core/application.h"
#include "core/logging.h"
#include "core/network.h"
#include "core/tagreaderclient.h"
#include "core/timeconstants.h"
#include "core/utilities.h"
#include "library/librarydirectorymodel.h"
#include "library/librarymodel.h"
#include "podcastbackend.h"
#include "widgets/fileview.h"

const char* PodcastDownloader::kSettingsGroup = "Podcasts";

namespace {
// Days of audio, so that a server can't fill the disk.
const qint64 kMaxEpisodeSize = 4LL * 1024 * 1024 * 1024;
}  // namespace

Task::Task(PodcastEpisode episode, QFile* file, PodcastBackend* backend)
    : file_(file),
      episode_(episode),
      req_(QNetworkRequest(episode.url())),
      backend_(backend),
      network_(new NetworkAccessManager(this)),
      repl(new RedirectFollower(network_->get(req_))) {
  connect(repl.get(), SIGNAL(readyRead()), SLOT(reading()));
  connect(repl.get(), SIGNAL(finished()), SLOT(finishedInternal()));
  connect(repl.get(), SIGNAL(downloadProgress(qint64, qint64)),
          SLOT(downloadProgressInternal(qint64, qint64)));
  emit ProgressChanged(episode_, PodcastDownload::Queued, 0);
}

PodcastEpisode Task::episode() const { return episode_; }

void Task::reading() {
  // Guard against reads arriving after cancel/close or null redirect reply.
  if (!repl || !repl->reply() || !file_ || !file_->isOpen()) return;
  qint64 bytes = 0;
  forever {
    bytes = repl->bytesAvailable();
    if (bytes <= 0) break;

    file_->write(repl->reply()->read(bytes));
  }
}
void Task::finishedPublic() {
  disconnect(repl.get(), SIGNAL(readyRead()), 0, 0);
  disconnect(repl.get(), SIGNAL(downloadProgress(qint64, qint64)), 0, 0);
  disconnect(repl.get(), SIGNAL(finished()), 0, 0);
  // Abort the active reply before closing and deleting the partial file.
  if (repl && repl->reply()) {
    repl->reply()->abort();
  }
  emit ProgressChanged(episode_, PodcastDownload::NotDownloading, 0);
  // Close before removing the partial file.
  if (file_) {
    file_->close();
    file_->remove();
  }
  emit finished(this);
}

void Task::finishedInternal() {
  if (repl->error() != QNetworkReply::NoError || repl->hit_redirect_limit()) {
    qLog(Warning) << "Error downloading episode:" << repl->errorString();
    emit ProgressChanged(episode_, PodcastDownload::NotDownloading, 0);
    // Close before removing the partial file.
    if (file_) {
      file_->close();
      file_->remove();
    }
    emit finished(this);
    return;
  }

  // Drain remaining buffered bytes and close the file handle before
  // SaveFileBlocking() writes tags to the same path.
  reading();
  if (file_) {
    file_->flush();
    file_->close();
  }

  qLog(Info) << "Download of" << file_->fileName() << "finished";

  // Tell the database the episode has been updated.  Get it from the DB again
  // in case the listened field changed in the mean time.
  PodcastEpisode episode = episode_;
  episode.set_downloaded(true);
  episode.set_local_url(QUrl::fromLocalFile(file_->fileName()));
  backend_->UpdateEpisodes(PodcastEpisodeList() << episode);
  Podcast podcast =
      backend_->GetSubscriptionById(episode.podcast_database_id());
  Song song = episode_.ToSong(podcast);

  emit ProgressChanged(episode_, PodcastDownload::Finished, 0);

  // I didn't ecountered even a single podcast with a correct metadata
  TagReaderClient::Instance()->SaveFileBlocking(file_->fileName(), song);
  emit finished(this);
}

void Task::downloadProgressInternal(qint64 received, qint64 total) {
  if (received > kMaxEpisodeSize || total > kMaxEpisodeSize) {
    qLog(Warning) << "Episode is too big to download:" << episode_.url();
    repl->abort();
    return;
  }
  if (total <= 0) {
    emit ProgressChanged(episode_, PodcastDownload::Downloading, 0);
  } else {
    emit ProgressChanged(episode_, PodcastDownload::Downloading,
                         static_cast<float>(received) / total * 100);
  }
}

PodcastDownloader::PodcastDownloader(Application* app, QObject* parent)
    : QObject(parent),
      app_(app),
      backend_(app_->podcast_backend()),
      network_(new NetworkAccessManager(this)),
      disallowed_filename_characters_("[^a-zA-Z0-9_~ -]"),
      auto_download_(false) {
  connect(backend_, SIGNAL(EpisodesAdded(PodcastEpisodeList)),
          SLOT(EpisodesAdded(PodcastEpisodeList)));
  connect(backend_, SIGNAL(SubscriptionAdded(Podcast)),
          SLOT(SubscriptionAdded(Podcast)));
  connect(app_, SIGNAL(SettingsChanged()), SLOT(ReloadSettings()));

  ReloadSettings();
}

QString PodcastDownloader::DefaultDownloadDir() const {
  QString prefix = QDir::homePath();

  LibraryDirectoryModel* model = app_->directory_model();
  if (model->rowCount() > 0) {
    // Download to the first library directory if there is one set
    prefix = model->index(0, 0).data().toString();
  }

  return prefix + "/Podcasts";
}

void PodcastDownloader::ReloadSettings() {
  QSettings s;
  s.beginGroup(kSettingsGroup);

  auto_download_ = s.value("auto_download", false).toBool();
  download_dir_ = s.value("download_dir", DefaultDownloadDir()).toString();
}

QString PodcastDownloader::FilenameForEpisode(
    const QString& directory, const PodcastEpisode& episode) const {
  // The feed chooses the URL, so only take an audio file's extension from it.
  QString file_extension = QFileInfo(episode.url().path()).suffix();
  if (!QDir::match(QString(FileView::kFileFilter).split(' '),
                   "episode." + file_extension.toLower())) {
    file_extension.clear();
  }
  // Omit the '.' separator when the episode URL has no file extension.
  const QString extension_suffix =
      file_extension.isEmpty() ? QString() : ("." + file_extension);
  int count = 0;

  // The file name contains the publication date and episode title
  QString base_filename =
      episode.publication_date().date().toString(Qt::ISODate) + "-" +
      SanitiseFilenameComponent(episode.title());

  // Add numbers on to the end of the filename until we find one that doesn't
  // exist.
  forever {
    QString filename;

    if (count == 0) {
      filename =
          QString("%1/%2%3").arg(directory, base_filename, extension_suffix);
    } else {
      filename = QString("%1/%2 (%3)%4")
                     .arg(directory, base_filename, QString::number(count),
                          extension_suffix);
    }

    if (!QFile::exists(filename)) {
      return filename;
    }

    count++;
  }
}

void PodcastDownloader::DownloadEpisode(const PodcastEpisode& episode) {
  if (!IsWebUrl(episode.url())) {
    qLog(Warning) << "Not downloading an episode that isn't on the web:"
                  << episode.url();
    return;
  }

  for (Task* tas : list_tasks_) {
    if (tas->episode().database_id() == episode.database_id()) {
      return;
    }
  }

  Podcast podcast =
      backend_->GetSubscriptionById(episode.podcast_database_id());
  if (!podcast.is_valid()) {
    qLog(Warning) << "The podcast that contains episode" << episode.url()
                  << "doesn't exist any more";
    return;
  }
  const QString directory =
      download_dir_ + "/" + SanitiseFilenameComponent(podcast.title());
  const QString filepath = FilenameForEpisode(directory, episode);

  // Open the output file
  QDir().mkpath(directory);
  QFile* file = new QFile(filepath);
  if (!file->open(QIODevice::WriteOnly)) {
    qLog(Warning) << "Could not open the file" << filepath << "for writing";
    delete file;
    return;
  }

  Task* task = new Task(episode, file, backend_);

  list_tasks_ << task;
  qLog(Info) << "Downloading" << task->episode().url() << "to" << filepath;
  connect(task, SIGNAL(finished(Task*)), SLOT(ReplyFinished(Task*)));
  connect(task,
          SIGNAL(ProgressChanged(const PodcastEpisode&, PodcastDownload::State,
                                 int)),
          SIGNAL(ProgressChanged(const PodcastEpisode&, PodcastDownload::State,
                                 int)));
}

PodcastDownloader::~PodcastDownloader() {
  // Snapshot and clear list_tasks_ and disconnect before deleting so
  // Task::finished() cannot re-enter ReplyFinished() during teardown.
  const QList<Task*> remaining = list_tasks_;
  list_tasks_.clear();
  for (Task* task : remaining) {
    disconnect(task, nullptr, this, nullptr);
    task->finishedPublic();
    delete task;
  }
}

void PodcastDownloader::ReplyFinished(Task* task) {
  list_tasks_.removeAll(task);
  // Use deleteLater(): ReplyFinished runs synchronously inside Task's
  // finished() emission, so immediate delete would cause UAF.
  task->deleteLater();
}

QString PodcastDownloader::SanitiseFilenameComponent(
    const QString& text) const {
  return QString(text)
      .replace(disallowed_filename_characters_, " ")
      .simplified();
}

void PodcastDownloader::SubscriptionAdded(const Podcast& podcast) {
  EpisodesAdded(podcast.episodes());
}

void PodcastDownloader::EpisodesAdded(const PodcastEpisodeList& episodes) {
  if (auto_download_) {
    for (const PodcastEpisode& episode : episodes) {
      DownloadEpisode(episode);
    }
  }
}

PodcastEpisodeList PodcastDownloader::EpisodesDownloading(
    const PodcastEpisodeList& episodes) {
  PodcastEpisodeList ret;
  for (Task* tas : list_tasks_) {
    for (PodcastEpisode episode : episodes) {
      if (tas->episode().database_id() == episode.database_id()) {
        ret << episode;
      }
    }
  }
  return ret;
}

void PodcastDownloader::cancelDownload(const PodcastEpisodeList& episodes) {
  QList<Task*> ta;
  for (Task* tas : list_tasks_) {
    for (PodcastEpisode episode : episodes) {
      if (tas->episode().database_id() == episode.database_id()) {
        ta << tas;
      }
    }
  }
  for (Task* tas : ta) {
    // Remove from list_tasks_ before finishedPublic() in case it triggers
    // teardown or re-checks active tasks synchronously.
    list_tasks_.removeAll(tas);
    tas->finishedPublic();
  }
}
