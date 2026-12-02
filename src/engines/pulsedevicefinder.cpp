/* This file is part of Clementine.
   Copyright 2012, David Sansome <me@davidsansome.com>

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

#include "engines/pulsedevicefinder.h"

#include <QScopeGuard>

#include "core/logging.h"

PulseDeviceFinder::PulseDeviceFinder()
    : DeviceFinder("pulsesink"), mainloop_(nullptr), context_(nullptr) {}

bool PulseDeviceFinder::Initialise() {
  mainloop_ = pa_mainloop_new();
  if (!mainloop_) {
    qLog(Warning) << "Failed to create pulseaudio mainloop";
    return false;
  }

  return Reconnect();
}

bool PulseDeviceFinder::Reconnect() {
  if (context_) {
    pa_context_disconnect(context_);
    pa_context_unref(context_);
  }

  context_ = pa_context_new(pa_mainloop_get_api(mainloop_),
                            "Clementine device finder");
  if (!context_) {
    qLog(Warning) << "Failed to create pulseaudio context";
    return false;
  }

  if (pa_context_connect(context_, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
    qLog(Warning) << "Failed to connect pulseaudio context";
    // Drop the unconnected context so callers don't disconnect or reuse it.
    pa_context_unref(context_);
    context_ = nullptr;
    return false;
  }

  // Wait for the context to be connected.
  forever {
    const pa_context_state state = pa_context_get_state(context_);
    if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) {
      qLog(Warning) << "Connection to pulseaudio failed";
      return false;
    }

    if (state == PA_CONTEXT_READY) {
      return true;
    }

    // Bail out if the mainloop errors instead of spinning forever.
    if (pa_mainloop_iterate(mainloop_, true, nullptr) < 0) {
      qLog(Warning) << "Pulseaudio mainloop failed while connecting";
      return false;
    }
  }
}

QList<DeviceFinder::Device> PulseDeviceFinder::ListDevices() {
  if (!mainloop_) {
    return QList<Device>();
  }
  // Reconnect lazily if Initialise() failed or PulseAudio restarted since then.
  if (!context_ || pa_context_get_state(context_) != PA_CONTEXT_READY) {
    if (!Reconnect()) {
      return QList<Device>();
    }
  }

  // Cap at one reconnect retry so a persistently failing daemon cannot loop
  // forever.
  for (int attempt = 0; attempt < 2; ++attempt) {
    ListDevicesState state;
    pa_operation* op = pa_context_get_sink_info_list(
        context_, &PulseDeviceFinder::GetSinkInfoCallback, &state);
    if (!op) {
      if (attempt == 0 && Reconnect()) {
        continue;
      }
      return state.devices;
    }

    // Cancel an incomplete operation before stack-allocated `state` unwinds,
    // and always unref pa_operation to avoid leaking it.
    auto cleanup_op = qScopeGuard([op, &state]() {
      if (!state.finished) {
        pa_operation_cancel(op);
      }
      pa_operation_unref(op);
    });

    bool should_retry = false;
    forever {
      if (state.finished) {
        return state.devices;
      }

      switch (pa_context_get_state(context_)) {
        case PA_CONTEXT_READY:
          break;
        case PA_CONTEXT_FAILED:
        case PA_CONTEXT_TERMINATED:
          // Maybe pulseaudio died.  Try reconnecting once.
          if (attempt != 0) {
            return state.devices;
          }
          should_retry = true;
          break;
        default:
          return state.devices;
      }

      if (should_retry) {
        break;
      }

      // Bail out if the mainloop errors instead of spinning forever.
      if (pa_mainloop_iterate(mainloop_, true, nullptr) < 0) {
        return state.devices;
      }
    }

    if (!should_retry || !Reconnect()) {
      return state.devices;
    }
  }

  return QList<Device>();
}

void PulseDeviceFinder::GetSinkInfoCallback(pa_context* c,
                                            const pa_sink_info* info, int eol,
                                            void* state_voidptr) {
  ListDevicesState* state = reinterpret_cast<ListDevicesState*>(state_voidptr);

  if (info) {
    Device dev;
    dev.device_property_value = QString::fromUtf8(info->name);
    dev.description = QString::fromUtf8(info->description);
    // proplist or the icon property may be null on virtual/minimal sinks.
    const char* icon_name =
        info->proplist ? pa_proplist_gets(info->proplist, "device.icon_name")
                       : nullptr;
    dev.icon_name = icon_name ? QString::fromUtf8(icon_name) : QString();

    state->devices.append(dev);
  }

  if (eol) {
    state->finished = true;
  }
}

PulseDeviceFinder::~PulseDeviceFinder() {
  if (context_) {
    pa_context_disconnect(context_);
    pa_context_unref(context_);
  }

  if (mainloop_) {
    pa_mainloop_free(mainloop_);
  }
}
