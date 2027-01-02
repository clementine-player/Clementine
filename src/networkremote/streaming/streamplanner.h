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

#ifndef NETWORKREMOTE_STREAMING_STREAMPLANNER_H_
#define NETWORKREMOTE_STREAMING_STREAMPLANNER_H_

#include <QList>
#include <QString>
#include <QStringList>

#include "core/song.h"
#include "engines/playbackrequest.h"

namespace cpb {
namespace remote {
class RendererCapabilities;
class RequestSyncManifest;
}  // namespace remote
}  // namespace cpb

// What a renderer said it can play, in a form the planner can use without
// protobuf.
struct RendererCaps {
  struct Format {
    QString mime_type;
    QList<int> sample_rates_hz;  // empty = any
    int max_channels = 0;        // 0 = any

    bool AcceptsSampleRate(int hz) const {
      return sample_rates_hz.isEmpty() || hz <= 0 ||
             sample_rates_hz.contains(hz);
    }
  };

  QList<Format> formats;
  int max_bitrate_kbps = 0;  // 0 = no limit
  bool gapless = false;
  bool http_range = false;
  // Fetches a path on the address it connected to, so it's sent no host.
  bool relative_urls = false;

  // Limits on what a renderer may describe. The planner renders a format's
  // sample rates into every pipeline it builds, so they're kept small.
  static const int kMaxFormats;
  static const int kMaxSampleRates;
  static const int kMaxMimeTypeLength;
  static const int kMaxSampleRateHz;
  static const int kMaxChannels;

  // Converts what a renderer sent, dropping anything out of range: formats
  // past kMaxFormats or with an unusable MIME type, sample rates past
  // kMaxSampleRates or not in 1..kMaxSampleRateHz, and negative limits.
  static RendererCaps FromProto(const cpb::remote::RendererCapabilities& pb);
  static RendererCaps FromSyncManifest(
      const cpb::remote::RequestSyncManifest& pb);

  // The format that accepts |mime_type|, or nullptr. An entry without a
  // codecs= parameter accepts any codec in that container.
  const Format* Find(const QString& mime_type) const;
  bool Accepts(const QString& mime_type) const {
    return Find(mime_type) != nullptr;
  }

  QStringList mime_types() const;
};

// How a remote that syncs asked for its songs, from RequestSyncManifest.
struct SyncSettings {
  // What the server can convert to, from StreamPlanner::EncodeFormats()
  // whose encoders are installed. Empty: only originals are sent.
  QStringList encodable_mime_types;
  // SYNC_QUALITY_ALWAYS_CONVERT.
  bool always_convert = false;
  // SYNC_QUALITY_SAVE_SPACE: convert anything over max_bitrate_kbps.
  bool save_space = false;
  // SYNC_LOSSLESS_CONVERT.
  bool convert_lossless = false;
  // 0 = the encoder's default.
  int max_bitrate_kbps = 0;
  // Tried first, if the remote plays it too. Empty = the server's choice.
  QString preferred_mime_type;

  static SyncSettings FromSyncManifest(
      const cpb::remote::RequestSyncManifest& pb,
      const QStringList& encodable_mime_types);
};

struct StreamSettings {
  // Convert lossless files even when the renderer could play them. Shared
  // with the remote's download setting.
  bool transcode_lossless = false;
  // Decode and encode even if the renderer could play the source. Used to
  // retry an item the renderer said it could play, but couldn't.
  bool force_encode = false;
};

// How one track is delivered to a renderer. See docs/design/remote-streaming.md
// section 4.3.
struct StreamPlan {
  enum Mode {
    // Nothing the renderer supports can be produced.
    Unplayable,
    // The original local file, byte for byte.
    Direct,
    // Through a GStreamer pipeline.
    Pipeline,
    // The original file, byte for byte, fetched from the Internet service
    // it's on, such as Plex. Only for remotes that sync.
    Relay,
    // Converted to a file, as Pipeline would encode it, which is then sent
    // like Direct. Only for remotes that sync. See SyncConverter.
    Convert,
  };
  enum Output {
    // Remux the source codec without decoding it.
    Passthrough,
    // Decode and encode.
    Encode,
  };

  Mode mode = Unplayable;
  Output output = Encode;

  // What the renderer receives.
  QString mime_type;

  // Pipeline and Convert: caps at which uridecodebin stops decoding.
  // "audio/x-raw" for Encode.
  QString decode_caps;
  // Pipeline and Convert: gst-launch description of the elements between the
  // decoder and the appsink, or the file.
  QString tail;
  // Encode only: the bitrate it's encoded at.
  int bitrate_kbps = 0;
  // Convert only: the file name extension of what it's converted to.
  QString extension;

  // Where the track starts and ends within the source, for cue sheets.
  qint64 beginning_nanosec = 0;
  qint64 end_nanosec = 0;  // <= 0: to the end of the source
  // Length the renderer shows. <= 0 if unknown (radio).
  qint64 length_nanosec = 0;

  // Human readable reason, for logging.
  QString reason;
};

class StreamPlanner {
 public:
  static StreamPlan Plan(const MediaPlaybackRequest& req, const Song& song,
                         const RendererCaps& caps,
                         const StreamSettings& settings);

  // For a remote that syncs: Direct for a local file it can play, Relay for
  // a file it can play on an Internet service, Convert for one it can't (or
  // |settings| say to convert) when the server can convert, and Unplayable
  // for anything else. |type| is what the file is, as songs on services
  // often don't say.
  static StreamPlan PlanDownload(const Song& song, Song::FileType type,
                                 const RendererCaps& caps,
                                 const SyncSettings& settings);

  // The MIME types the encoders can make, best first, with what they're
  // made of: each entry's elements, which must all be installed.
  struct EncodeFormat {
    QString mime_type;
    QStringList elements;
  };
  static QList<EncodeFormat> EncodeFormats();
};

#endif  // NETWORKREMOTE_STREAMING_STREAMPLANNER_H_
