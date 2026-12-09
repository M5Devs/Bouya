/*
 * Bouya core embedding API
 *
 * Copyright (C) 2026 Bouya contributors
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 2 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef BOUYA_CORE_H
#define BOUYA_CORE_H

/*
 * The embeddable form of bouya-core.
 *
 * The desktop front-end runs the ``bouya-core`` executable and talks to it
 * over QMP; the Android port cannot do that, so this header describes the same
 * emulator as an in-process library: create it, start it, receive frames and
 * audio through callbacks, inject input, stop it, destroy it.
 *
 * The library runs QEMU's main loop on its own thread, so every function here
 * is safe to call from any thread unless documented otherwise.  Only one core
 * may run per process: QEMU keeps global state.
 *
 * Threading model:
 *   - create/destroy are not thread safe against each other, but a created
 *     core may be started, driven and stopped from different threads as long
 *     as those calls do not overlap.
 *   - the display and audio callbacks run on library threads and must not
 *     block; they must not call back into the core.
 *   - input functions only enqueue work and return immediately.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bouya_core bouya_core;

/* ------------------------------------------------------------------ */
/* Configuration                                                       */

typedef struct bouya_core_config {
    /** Size of this structure; lets newer callers pass a larger struct. */
    uint32_t struct_size;

    /**
     * QEMU arguments, excluding the program name, exactly as they would be
     * passed to the bouya-core executable.  The array and its strings must
     * stay valid until bouya_core_start() returns.
     */
    const char *const *argv;
    int argc;

    /**
     * Optional path for the frame transport file.  When NULL a file in the
     * system temporary directory is created and removed by the library.
     */
    const char *framebuffer_path;

    /** Reserved, must be zero. */
    uint32_t flags;
} bouya_core_config;

/* ------------------------------------------------------------------ */
/* Frames                                                              */

enum bouya_frame_transport {
    /** Pixels in B,G,R,X byte order, *stride* bytes per line. */
    BOUYA_FRAME_CPU_PIXELS = 1,
};

typedef struct bouya_core_frame {
    uint32_t width;
    uint32_t height;
    uint32_t stride;            /**< bytes per line */
    uint32_t transport;         /**< enum bouya_frame_transport */
    const void *pixels;         /**< valid only inside the callback */
    uint64_t sequence;          /**< monotonically increasing frame number */
    int accelerated;            /**< non-zero when the scanout is virgl-backed */
} bouya_core_frame;

/** Called once per new guest frame, on a library thread. */
typedef void (*bouya_frame_callback)(void *user, const bouya_core_frame *frame);

/* ------------------------------------------------------------------ */
/* Audio                                                               */

typedef struct bouya_audio_format {
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bytes_per_sample;  /**< 2 for signed 16-bit PCM */
} bouya_audio_format;

/**
 * Called with interleaved PCM as the guest plays it.  *samples* is valid only
 * inside the callback.  Returns the number of frames accepted; a short count
 * makes the library drop the remainder.
 */
typedef size_t (*bouya_audio_callback)(void *user,
                                       const void *samples, size_t frames,
                                       const bouya_audio_format *format);

/* ------------------------------------------------------------------ */
/* Input                                                               */

enum bouya_key_action {
    BOUYA_KEY_RELEASE = 0,
    BOUYA_KEY_PRESS = 1,
};

enum bouya_button {
    BOUYA_BUTTON_LEFT = 1,
    BOUYA_BUTTON_MIDDLE = 2,
    BOUYA_BUTTON_RIGHT = 3,
};

enum bouya_axis {
    BOUYA_AXIS_X = 0,
    BOUYA_AXIS_Y = 1,
};

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */

/**
 * Allocate a core.  Nothing is started yet.  Returns NULL on invalid input;
 * *error* (when not NULL) receives a human readable message.
 */
bouya_core *bouya_core_create(const bouya_core_config *config,
                              char *error, size_t error_len);

/**
 * Start the emulator thread.  Returns 0 on success, -1 on failure.  Frames
 * and audio are only delivered once a display/audio callback is installed;
 * both may be installed before or after start().
 */
int bouya_core_start(bouya_core *core);

/**
 * Ask the guest to shut down and wait up to *timeout_ms* for the emulator
 * thread to finish.  Returns 0 when the core stopped, -1 on timeout or when
 * the core was never started.  Idempotent.
 */
int bouya_core_stop(bouya_core *core, int timeout_ms);

/** True while the emulator thread is running. */
int bouya_core_is_running(const bouya_core *core);

/** Stop (if needed), release every resource and free the core. */
void bouya_core_destroy(bouya_core *core);

/* ------------------------------------------------------------------ */
/* Callbacks                                                           */

void bouya_core_set_frame_callback(bouya_core *core,
                                   bouya_frame_callback callback, void *user);
void bouya_core_set_audio_callback(bouya_core *core,
                                   bouya_audio_callback callback, void *user);

/* ------------------------------------------------------------------ */
/* Input injection                                                     */

/**
 * Press or release a Linux input event code (KEY_A, BTN_SOUTH, ...), which is
 * what virtio-input devices expect.
 */
int bouya_core_send_key(bouya_core *core, uint32_t linux_keycode,
                        enum bouya_key_action action);

/** Press or release a pointer button. */
int bouya_core_send_button(bouya_core *core, enum bouya_button button,
                           enum bouya_key_action action);

/** Move an absolute pointer or gamepad axis to *value* in [0, 0x7fff]. */
int bouya_core_send_axis(bouya_core *core, enum bouya_axis axis,
                         int32_t value);

/**
 * Report one touch point, in guest pixels.  *slot* identifies the finger so
 * several can be tracked at once (multitouch), *pressed* selects touch down
 * from touch up.  Pass width/height 0 to use the guest's current resolution.
 */
int bouya_core_send_touch(bouya_core *core, int slot, int x, int y,
                          int pressed, int width, int height);

/**
 * Report an accelerometer sample (m/s^2).  Delivered to the guest over the
 * "bouya.sensors" virtio-serial port, which the library adds to the machine.
 */
int bouya_core_send_sensor(bouya_core *core, float x, float y, float z);

/* ------------------------------------------------------------------ */
/* Diagnostics                                                         */

/** Number of frames delivered to the frame callback so far. */
uint64_t bouya_core_frames_delivered(const bouya_core *core);

/** Path of the frame transport file (empty when none was created). */
const char *bouya_core_framebuffer_path(const bouya_core *core);

/** Library version, e.g. "0.2.0". */
const char *bouya_core_version(void);

#ifdef __cplusplus
}
#endif

#endif /* BOUYA_CORE_H */
