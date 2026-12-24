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

#include "projectmvisualisation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGraphicsView>
#include <QMessageBox>
#include <QMutexLocker>
#include <QPaintEngine>
#include <QPainter>
#include <QResource>
#include <QSettings>
#include <QTimer>
#include <QTimerEvent>
#include <QtDebug>

#include "config.h"
#include "projectmpresetbundle.h"
#include "projectmpresetmodel.h"
#include "visualisationcontainer.h"

#ifdef Q_OS_MAC
#include <OpenGL/gl.h>

#include "core/mac_startup.h"
#else
#include <GL/gl.h>
#endif

namespace {
const char kResourcePresetPath[] = ":/projectm-presets";
}  // namespace

ProjectMVisualisation::ProjectMVisualisation(VisualisationContainer* container)
    : QGraphicsScene(container),
      projectm_(nullptr),
      playlist_(nullptr),
      preset_model_(nullptr),
      mode_(Random),
      duration_(15),
      pixel_ratio_(container->devicePixelRatio()),
      container_(container) {
  connect(this, SIGNAL(sceneRectChanged(QRectF)),
          SLOT(SceneRectChanged(QRectF)));
}

ProjectMVisualisation::~ProjectMVisualisation() {
  // Synchronize with GStreamer's ConsumeBuffer() thread before destroying.
  QMutexLocker l(&mutex_);
  if (playlist_) {
    projectm_playlist_destroy(playlist_);
    playlist_ = nullptr;
  }
  if (projectm_) {
    projectm_destroy(projectm_);
    projectm_ = nullptr;
  }
}

void ProjectMVisualisation::InitProjectM() {
  // Find the projectM presets
  QStringList paths = QStringList()
#ifdef USE_INSTALL_PREFIX
                      << CMAKE_INSTALL_PREFIX
                      "/share/clementine/projectm-presets"
                      << CMAKE_INSTALL_PREFIX "/share/projectM/presets"
#endif
                      << "/usr/share/clementine/projectm-presets"
                      << "/usr/local/share/clementine/projectm-presets"
                      << "/usr/share/projectM/presets"
                      << "/usr/local/share/projectM/presets";

#if defined(Q_OS_WIN32) || defined(Q_OS_MAC)
#if defined(Q_OS_WIN32)
  const QString bundled_path =
      QCoreApplication::applicationDirPath() + "/projectm-presets";
#else
  const QString bundled_path = mac::GetResourcesPath() + "/projectm-presets";
#endif
  paths.prepend(bundled_path);

  // The bundled presets are packed into one resource file by
  // cmake/ProjectMPresets.cmake, because installing ~10,000 small files is
  // slow. ProjectMPresetBundle reads them.
  if (!QFile::exists(kResourcePresetPath)) {
    QResource::registerResource(bundled_path + ".rcc");
  }
  paths.prepend(kResourcePresetPath);
#endif

  for (const QString& path : paths) {
    if (!QFile::exists(path)) continue;

    // Don't use empty directories
    if (QDir(path)
            .entryList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)
            .isEmpty())
      continue;

    preset_path_ = path;
    break;
  }

  // Create and configure a local handle before publishing projectm_ under
  // mutex_ so ConsumeBuffer() cannot read a partially initialized instance.
  projectm_handle pm = projectm_create();
  if (!pm) {
    qWarning("Failed to create projectM instance");
    return;
  }

  // Configure rendering parameters
  projectm_set_mesh_size(pm, 32, 24);
  projectm_set_fps(pm, 35);
  projectm_set_soft_cut_duration(pm, 5.0);
  projectm_set_preset_duration(pm, static_cast<double>(duration_));
  projectm_set_hard_cut_enabled(pm, false);

  size_t w = static_cast<size_t>(sceneRect().width() * pixel_ratio_);
  size_t h = static_cast<size_t>(sceneRect().height() * pixel_ratio_);
  if (w == 0) w = 512;
  if (h == 0) h = 512;
  projectm_set_window_size(pm, w, h);

  {
    QMutexLocker l(&mutex_);
    projectm_ = pm;
  }

  // Create playlist manager
  playlist_ = projectm_playlist_create(projectm_);
  projectm_playlist_set_shuffle(playlist_, true);
  projectm_playlist_set_preset_load_event_callback(
      playlist_, &ProjectMVisualisation::PresetLoadCallback, this);

  preset_model_ = new ProjectMPresetModel(this, this);
  Load();

  // Start at a random preset.
  if (projectm_playlist_size(playlist_) > 0) {
    projectm_playlist_play_next(playlist_, true);
  }

  if (preset_path_.isNull()) {
    qWarning("ProjectM presets could not be found, search path was:\n  %s",
             paths.join("\n  ").toLocal8Bit().constData());
    // We're inside drawBackground() here. A modal dialog's event loop would
    // disturb the GL state, and projectM would then crash rendering this frame.
    QTimer::singleShot(0, this, []() {
      QMessageBox::warning(
          nullptr, tr("Missing projectM presets"),
          tr("Clementine could not load any projectM visualisations.  Check "
             "that you have installed Clementine properly."));
    });
  }
}

void ProjectMVisualisation::drawBackground(QPainter* p, const QRectF&) {
  p->beginNativePainting();

  if (!projectm_) {
    InitProjectM();
  }

  if (projectm_ && !pending_preset_.isNull()) {
    LoadPreset(pending_preset_, true);
    pending_preset_.clear();
  }

  if (projectm_) {
    // A QOpenGLWidget doesn't draw to FBO 0, so plain
    // projectm_opengl_render_frame() would composite somewhere never shown.
    // Needs projectM >= 4.2.0.
    // projectm_ lifetime is confined to the GUI thread, and libprojectM's PCM
    // ring buffer uses its own internal mutex, so we don't hold mutex_ here.
    projectm_opengl_render_frame_fbo(projectm_,
                                     container_->CurrentFramebufferObject());
  }

  p->endNativePainting();
}

void ProjectMVisualisation::LoadPreset(const QString& path,
                                       bool smooth_transition) {
  // projectM can't read packed presets, so read those ourselves.
  if (!path.startsWith(kResourcePresetPath)) {
    projectm_load_preset_file(projectm_, path.toUtf8().constData(),
                              smooth_transition);
    return;
  }

  const QByteArray data = ProjectMPresetBundle::Read(kResourcePresetPath, path);
  if (data.isNull()) {
    qWarning() << "Failed to read projectM preset" << path;
    return;
  }
  projectm_load_preset_data(projectm_, data.constData(), smooth_transition);
}

bool ProjectMVisualisation::PresetLoadCallback(unsigned int,
                                               const char* filename,
                                               bool hard_cut, void* user_data) {
  const QString path = QString::fromUtf8(filename);
  // Let the playlist load plain files itself, so it keeps retrying the next
  // preset when one fails.
  if (!path.startsWith(kResourcePresetPath)) return false;

  static_cast<ProjectMVisualisation*>(user_data)->LoadPreset(path, !hard_cut);
  return true;
}

void ProjectMVisualisation::SceneRectChanged(const QRectF& rect) {
  pixel_ratio_ = container_->devicePixelRatio();

  if (projectm_) {
    projectm_set_window_size(projectm_,
                             static_cast<size_t>(rect.width() * pixel_ratio_),
                             static_cast<size_t>(rect.height() * pixel_ratio_));
  }
}

void ProjectMVisualisation::SetDuration(int seconds) {
  duration_ = seconds;

  if (projectm_)
    projectm_set_preset_duration(projectm_, static_cast<double>(duration_));

  Save();
}

void ProjectMVisualisation::ConsumeBuffer(GstBuffer* buffer, int) {
  GstMapInfo map;
  // Only unmap when gst_buffer_map() succeeds, but always unref the buffer.
  if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
    const unsigned int samples_per_channel =
        static_cast<unsigned int>(map.size / sizeof(int16_t) / 2);
    const int16_t* data = reinterpret_cast<const int16_t*>(map.data);

    // Runs on GStreamer's streaming thread; lock against InitProjectM/dtor.
    QMutexLocker l(&mutex_);
    if (projectm_) {
      projectm_pcm_add_int16(projectm_, data, samples_per_channel,
                             PROJECTM_STEREO);
    }

    gst_buffer_unmap(buffer, &map);
  }
  gst_buffer_unref(buffer);
}

void ProjectMVisualisation::SetSelected(const QStringList& paths,
                                        bool selected) {
  if (!playlist_) return;

  for (const QString& path : paths) {
    int index = IndexOfPreset(path);
    if (selected && index == -1) {
      projectm_playlist_add_preset(playlist_, path.toUtf8().constData(), false);
    } else if (!selected && index != -1) {
      projectm_playlist_remove_preset(playlist_, static_cast<uint32_t>(index));
    }
  }

  Save();
}

void ProjectMVisualisation::ClearSelected() {
  if (playlist_) projectm_playlist_clear(playlist_);
  Save();
}

int ProjectMVisualisation::IndexOfPreset(const QString& path) const {
  if (!playlist_) return -1;

  uint32_t size = projectm_playlist_size(playlist_);
  for (uint32_t i = 0; i < size; ++i) {
    char* item = projectm_playlist_item(playlist_, i);
    if (item) {
      bool match = (QString::fromUtf8(item) == path);
      projectm_playlist_free_string(item);
      if (match) return static_cast<int>(i);
    }
  }
  return -1;
}

void ProjectMVisualisation::Load() {
  QSettings s;
  s.beginGroup(VisualisationContainer::kSettingsGroup);
  mode_ = Mode(s.value("mode", 0).toInt());
  duration_ = s.value("duration", duration_).toInt();

  if (projectm_)
    projectm_set_preset_duration(projectm_, static_cast<double>(duration_));

  if (playlist_) {
    projectm_playlist_clear(playlist_);
    switch (mode_) {
      case Random:
        for (int i = 0; i < preset_model_->all_presets_.count(); ++i) {
          projectm_playlist_add_preset(
              playlist_,
              preset_model_->all_presets_[i].path_.toUtf8().constData(), false);
          preset_model_->all_presets_[i].selected_ = true;
        }
        break;

      case FromList: {
        QStringList keys(s.value("preset_paths").toStringList());
        for (const QString& key : keys) {
          const QString path = PresetPath(key);
          projectm_playlist_add_preset(playlist_, path.toUtf8().constData(),
                                       false);
          preset_model_->MarkSelected(path, true);
        }
      }
    }

    projectm_playlist_set_shuffle(playlist_, true);
  }
}

void ProjectMVisualisation::Save() {
  // preset_model_ is created lazily in InitProjectM() on first GL render.
  if (!preset_model_) return;
  QStringList keys;

  for (const ProjectMPresetModel::Preset& preset :
       preset_model_->all_presets_) {
    if (preset.selected_) keys << PresetKey(preset.path_);
  }

  QSettings s;
  s.beginGroup(VisualisationContainer::kSettingsGroup);
  s.setValue("preset_paths", keys);
  s.setValue("mode", mode_);
  s.setValue("duration", duration_);
}

QString ProjectMVisualisation::PresetKey(const QString& path) const {
  if (!preset_path_.isEmpty() && path.startsWith(preset_path_ + "/")) {
    return path.mid(preset_path_.length() + 1);
  }
  return path;
}

QString ProjectMVisualisation::PresetPath(const QString& key) const {
  if (preset_path_.isEmpty()) return key;
  if (QDir::isRelativePath(key)) return preset_path_ + "/" + key;

  // Older versions saved absolute paths into the projectm-presets directory
  // that the presets are now packed from.
  const QString old_dir = "/projectm-presets/";
  const int i = key.lastIndexOf(old_dir);
  if (i != -1) return preset_path_ + "/" + key.mid(i + old_dir.length());

  return key;
}

void ProjectMVisualisation::SetMode(Mode mode) {
  mode_ = mode;
  Save();
}

QString ProjectMVisualisation::preset_url() const { return preset_path_; }

void ProjectMVisualisation::SetImmediatePreset(const QString& path) {
  pending_preset_ = path;
}

void ProjectMVisualisation::Lock(bool lock) {
  if (!projectm_) return;
  projectm_set_preset_locked(projectm_, lock);

  if (!lock) Load();
}
