/*
 * Bouya core embedding API - implementation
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

#include "qemu/osdep.h"
#include "qemu/aio.h"
#include "qemu/main-loop.h"
#include "qemu/queue.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "system/replay.h"
#include "system/runstate.h"
#include "system/system.h"
#include "ui/console.h"
#include "ui/input.h"

#include "bouya_core.h"
#include "ui/bouya-fb.h"

#define BOUYA_CORE_VERSION "0.2.0"

/* How often the frame pump looks for a new scanout, and the input queue is
 * drained.  Both are cheap: a sequence-number check and a short list walk. */
#define BOUYA_FRAME_POLL_NS  (G_USEC_PER_SEC / 60)
#define BOUYA_INPUT_POLL_MS  4

enum bouya_input_kind {
    INPUT_KEY,
    INPUT_BUTTON,
    INPUT_AXIS,
    INPUT_TOUCH,
};

typedef struct bouya_input_event {
    QSIMPLEQ_ENTRY(bouya_input_event) next;
    enum bouya_input_kind kind;
    uint32_t code;
    int32_t x, y;
    int32_t max_x, max_y;
    int32_t pressed;
} bouya_input_event;

struct bouya_core {
    char **argv;
    int argc;
    char *fb_path;
    bool fb_path_owned;

    QemuThread thread;
    bool thread_created;
    bool started;
    bool finished;
    bool stop_requested;

    QemuThread frame_thread;
    bool frame_thread_running;
    int frame_thread_stop;
    QemuMutex frame_lock;
    uint64_t frames_delivered;

    QemuThread audio_thread;
    bool audio_thread_running;
    int audio_thread_stop;
    char *audio_fifo;
    size_t audio_header_left;

    char *sensor_pipe;
    int sensor_fd;

    bouya_frame_callback frame_cb;
    void *frame_user;
    bouya_audio_callback audio_cb;
    void *audio_user;

    QemuMutex lock;
    QSIMPLEQ_HEAD(, bouya_input_event) input_queue;
    QEMUTimer *input_timer;
    QemuConsole *con;
};

/* ------------------------------------------------------------------ */
/* Helpers                                                             */

static char *bouya_tmp_path(const char *name)
{
    return g_strdup_printf("%s/bouya-%s-%" PRIu64, g_get_tmp_dir(), name,
                           (uint64_t)getpid());
}

G_GNUC_PRINTF(3, 4)
static void bouya_set_error(char *error, size_t error_len, const char *fmt, ...)
{
    va_list ap;

    if (!error || error_len == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(error, error_len, fmt, ap);
    va_end(ap);
}

static int bouya_append_arg(bouya_core *core, const char *arg)
{
    core->argv = g_renew(char *, core->argv, core->argc + 2);
    core->argv[core->argc++] = g_strdup(arg);
    core->argv[core->argc] = NULL;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Frame pump                                                          */

static void *bouya_frame_pump(void *opaque)
{
    bouya_core *core = opaque;
    BouyaFBHeader *header = NULL;
    void *map = NULL;
    size_t map_size = 0;
    uint64_t last_seq = 0;
    int fd = -1;

    while (!qatomic_read(&core->frame_thread_stop)) {
        if (fd < 0) {
            fd = open(core->fb_path, O_RDONLY);
            if (fd < 0) {
                g_usleep(BOUYA_FRAME_POLL_NS / 1000);
                continue;
            }
        }

        struct stat st;
        if (fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(BouyaFBHeader)) {
            g_usleep(BOUYA_FRAME_POLL_NS / 1000);
            continue;
        }
        if (map && (size_t)st.st_size > map_size) {
            munmap(map, map_size);
            map = NULL;
        }
        if (!map) {
            map_size = st.st_size;
            map = mmap(NULL, map_size, PROT_READ, MAP_SHARED, fd, 0);
            if (map == MAP_FAILED) {
                map = NULL;
                g_usleep(BOUYA_FRAME_POLL_NS / 1000);
                continue;
            }
            header = map;
        }

        if (header->magic != BOUYA_FB_MAGIC || header->version != BOUYA_FB_VERSION) {
            g_usleep(BOUYA_FRAME_POLL_NS / 1000);
            continue;
        }

        uint64_t seq = qatomic_read(&header->write_seq);
        if (seq == 0 || seq == last_seq) {
            g_usleep(BOUYA_FRAME_POLL_NS / 1000);
            continue;
        }

        uint32_t index = qatomic_read(&header->write_index);
        uint32_t width = header->width;
        uint32_t height = header->height;
        uint32_t stride = header->stride;
        uint64_t slots_offset = header->slots_offset;
        BouyaFBSlot *slots = map + slots_offset;
        BouyaFBSlot *slot;

        if (width == 0 || height == 0 || stride < width * 4 ||
            index >= header->slot_count ||
            header->format != BOUYA_FB_FORMAT_XRGB8888 ||
            slots_offset + header->slot_count * sizeof(BouyaFBSlot) > map_size) {
            g_usleep(BOUYA_FRAME_POLL_NS / 1000);
            continue;
        }

        slot = &slots[index];
        if (slot->offset == 0 || slot->size < (uint64_t)stride * height ||
            slot->offset + slot->size > map_size) {
            g_usleep(BOUYA_FRAME_POLL_NS / 1000);
            continue;
        }

        bouya_frame_callback cb;
        void *user;
        qemu_mutex_lock(&core->lock);
        cb = core->frame_cb;
        user = core->frame_user;
        qemu_mutex_unlock(&core->lock);

        if (cb) {
            bouya_core_frame frame = {
                .width = width,
                .height = height,
                .stride = stride,
                .transport = BOUYA_FRAME_CPU_PIXELS,
                .pixels = (const uint8_t *)map + slot->offset,
                .sequence = seq,
                .accelerated = !!(header->flags & BOUYA_FB_FLAG_GL),
            };
            cb(user, &frame);
            qemu_mutex_lock(&core->frame_lock);
            core->frames_delivered++;
            qemu_mutex_unlock(&core->frame_lock);
        }
        last_seq = seq;
    }

    if (map) {
        munmap(map, map_size);
    }
    if (fd >= 0) {
        close(fd);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Audio pump                                                          */

static void *bouya_audio_pump(void *opaque)
{
    bouya_core *core = opaque;
    uint8_t buf[8192];
    int fd = -1;

    while (!qatomic_read(&core->audio_thread_stop)) {
        if (fd < 0) {
            fd = open(core->audio_fifo, O_RDONLY | O_NONBLOCK);
            if (fd < 0) {
                g_usleep(20000);
                continue;
            }
        }

        ssize_t got = read(fd, buf, sizeof(buf));
        if (got < 0) {
            if (errno != EAGAIN && errno != EINTR) {
                close(fd);
                fd = -1;
            }
            g_usleep(1000);
            continue;
        }
        if (got == 0) {
            /* No writer attached yet: the guest has not opened audio. */
            g_usleep(1000);
            continue;
        }

        /* The wav backend writes a 44-byte RIFF header first; drop it. */
        uint8_t *pcm = buf;
        ssize_t len = got;
        while (core->audio_header_left > 0 && len > 0) {
            pcm++;
            len--;
            core->audio_header_left--;
        }
        if (len == 0) {
            continue;
        }

        bouya_audio_callback cb;
        void *user;
        qemu_mutex_lock(&core->lock);
        cb = core->audio_cb;
        user = core->audio_user;
        qemu_mutex_unlock(&core->lock);
        if (!cb) {
            continue;
        }

        bouya_audio_format format = {
            .sample_rate = 44100,
            .channels = 2,
            .bytes_per_sample = 2,
        };
        size_t frame_bytes = format.channels * format.bytes_per_sample;
        cb(user, pcm, len / frame_bytes, &format);
    }

    if (fd >= 0) {
        close(fd);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Input pump (runs on the emulator thread)                            */

static void bouya_input_apply(bouya_core *core, bouya_input_event *ev)
{
    QemuConsole *con = core->con ?: qemu_console_lookup_by_index(0);

    switch (ev->kind) {
    case INPUT_KEY:
        qemu_input_event_send_key_linux(con, ev->code, ev->pressed);
        break;
    case INPUT_BUTTON:
        qemu_input_queue_btn(con, ev->code, ev->pressed);
        break;
    case INPUT_AXIS:
        qemu_input_queue_abs(con, ev->code, ev->x, 0, 0x7fff);
        break;
    case INPUT_TOUCH: {
        int slot = (int)ev->code;

        qemu_input_queue_mtt(con, INPUT_MULTI_TOUCH_TYPE_BEGIN, slot, slot);
        qemu_input_queue_mtt_abs(con, INPUT_AXIS_X, ev->x, 0, ev->max_x,
                                 slot, slot);
        qemu_input_queue_mtt_abs(con, INPUT_AXIS_Y, ev->y, 0, ev->max_y,
                                 slot, slot);
        qemu_input_queue_mtt(con, ev->pressed ? INPUT_MULTI_TOUCH_TYPE_UPDATE
                                              : INPUT_MULTI_TOUCH_TYPE_END,
                             slot, slot);
        break;
    }
    }
    qemu_input_event_sync();
}

static void bouya_input_timer(void *opaque)
{
    bouya_core *core = opaque;
    QSIMPLEQ_HEAD(, bouya_input_event) pending;

    QSIMPLEQ_INIT(&pending);
    qemu_mutex_lock(&core->lock);
    QSIMPLEQ_CONCAT(&pending, &core->input_queue);
    qemu_mutex_unlock(&core->lock);

    while (!QSIMPLEQ_EMPTY(&pending)) {
        bouya_input_event *ev = QSIMPLEQ_FIRST(&pending);
        QSIMPLEQ_REMOVE_HEAD(&pending, next);
        bouya_input_apply(core, ev);
        g_free(ev);
    }

    timer_mod(core->input_timer,
              qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + BOUYA_INPUT_POLL_MS);
}

/* ------------------------------------------------------------------ */
/* Emulator thread                                                     */

static void *bouya_emulator_thread(void *opaque)
{
    bouya_core *core = opaque;
    int status;

    qemu_init(core->argc, core->argv);

    /* qemu_init() returns with the BQL and the replay mutex held; the
     * standalone main() releases them and re-acquires them in the loop
     * thread, which is what happens here. */
    bql_unlock();
    replay_mutex_unlock();

    qemu_mutex_lock(&core->lock);
    core->started = true;
    qemu_mutex_unlock(&core->lock);

    core->con = qemu_console_lookup_by_index(0);
    core->input_timer = timer_new_ms(QEMU_CLOCK_REALTIME, bouya_input_timer,
                                     core);
    timer_mod(core->input_timer,
              qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + BOUYA_INPUT_POLL_MS);

    bql_lock();
    status = qemu_main_loop();
    qemu_cleanup(status);
    bql_unlock();
    replay_mutex_unlock();

    qemu_mutex_lock(&core->lock);
    core->finished = true;
    qemu_mutex_unlock(&core->lock);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */

const char *bouya_core_version(void)
{
    return BOUYA_CORE_VERSION;
}

bouya_core *bouya_core_create(const bouya_core_config *config,
                              char *error, size_t error_len)
{
    bouya_core *core;

    if (!config) {
        bouya_set_error(error, error_len, "invalid configuration");
        return NULL;
    }
    /* A strict size check keeps a caller built against a different header from
     * passing a struct whose fields the library would misread. */
    if (config->struct_size != sizeof(bouya_core_config)) {
        bouya_set_error(error, error_len,
                        "configuration size %u does not match library ABI %u",
                        (unsigned)config->struct_size,
                        (unsigned)sizeof(bouya_core_config));
        return NULL;
    }
    if (!config->argv || config->argc < 0) {
        bouya_set_error(error, error_len, "invalid configuration");
        return NULL;
    }

    core = g_new0(bouya_core, 1);
    qemu_mutex_init(&core->lock);
    qemu_mutex_init(&core->frame_lock);
    QSIMPLEQ_INIT(&core->input_queue);

    bouya_append_arg(core, "bouya-core");
    for (int i = 0; i < config->argc; i++) {
        if (!config->argv[i]) {
            bouya_set_error(error, error_len, "argv[%d] is NULL", i);
            bouya_core_destroy(core);
            return NULL;
        }
        bouya_append_arg(core, config->argv[i]);
    }

    if (config->framebuffer_path && config->framebuffer_path[0]) {
        core->fb_path = g_strdup(config->framebuffer_path);
    } else {
        core->fb_path = bouya_tmp_path("fb");
        core->fb_path_owned = true;
    }
    unlink(core->fb_path);
    bouya_append_arg(core, "-bouya-fb");
    bouya_append_arg(core, core->fb_path);

    return core;
}

void bouya_core_set_frame_callback(bouya_core *core,
                                   bouya_frame_callback callback, void *user)
{
    if (!core) {
        return;
    }
    qemu_mutex_lock(&core->lock);
    core->frame_cb = callback;
    core->frame_user = user;
    qemu_mutex_unlock(&core->lock);
}

void bouya_core_set_audio_callback(bouya_core *core,
                                   bouya_audio_callback callback, void *user)
{
    if (!core) {
        return;
    }
    qemu_mutex_lock(&core->lock);
    core->audio_cb = callback;
    core->audio_user = user;
    qemu_mutex_unlock(&core->lock);
}

int bouya_core_start(bouya_core *core)
{
    if (!core) {
        return -1;
    }
    if (core->started) {
        return 0;
    }

    /* Audio: the wav backend is the only file-based one, so the library
     * points it at a FIFO and pumps the PCM into the callback. */
    qemu_mutex_lock(&core->lock);
    bool want_audio = core->audio_cb != NULL;
    qemu_mutex_unlock(&core->lock);
    if (want_audio) {
        core->audio_fifo = bouya_tmp_path("audio");
        unlink(core->audio_fifo);
        if (mkfifo(core->audio_fifo, 0600) < 0) {
            return -1;
        }
        core->audio_header_left = 44;
        g_autofree char *audiodev = g_strdup_printf(
            "wav,id=bouya-audio,path=%s", core->audio_fifo);
        bouya_append_arg(core, "-audiodev");
        bouya_append_arg(core, audiodev);
        qatomic_set(&core->audio_thread_stop, false);
        qemu_thread_create(&core->audio_thread, "bouya-audio",
                           bouya_audio_pump, core, QEMU_THREAD_JOINABLE);
        core->audio_thread_running = true;
    }

    /* Sensors: a virtio-serial port fed by a chardev pipe.  The pipe chardev
     * expects both FIFOs to exist, so create them first. */
    core->sensor_pipe = bouya_tmp_path("sensor");
    g_autofree char *sensor_in = g_strdup_printf("%s.in", core->sensor_pipe);
    g_autofree char *sensor_out = g_strdup_printf("%s.out", core->sensor_pipe);
    unlink(sensor_in);
    unlink(sensor_out);
    if (mkfifo(sensor_in, 0600) < 0 || mkfifo(sensor_out, 0600) < 0) {
        g_free(core->sensor_pipe);
        core->sensor_pipe = NULL;
    }
    g_autofree char *sensor_chardev = g_strdup_printf(
        "pipe,id=bouya-sensors,path=%s", core->sensor_pipe);
    g_autofree char *sensor_port = g_strdup("bouya.sensors");
    bouya_append_arg(core, "-chardev");
    bouya_append_arg(core, sensor_chardev);
    bouya_append_arg(core, "-device");
    bouya_append_arg(core, "virtio-serial-pci,id=bouya-vserial");
    bouya_append_arg(core, "-device");
    bouya_append_arg(core, "virtserialport,bus=bouya-vserial.0,"
                           "chardev=bouya-sensors,name=bouya.sensors");
    core->sensor_fd = -1;

    qatomic_set(&core->frame_thread_stop, false);
    qemu_thread_create(&core->frame_thread, "bouya-frames",
                       bouya_frame_pump, core, QEMU_THREAD_JOINABLE);
    core->frame_thread_running = true;

    qemu_thread_create(&core->thread, "bouya-core",
                       bouya_emulator_thread, core, QEMU_THREAD_JOINABLE);
    core->thread_created = true;
    return 0;
}

static void bouya_stop_bh(void *opaque)
{
    qemu_system_shutdown_request(SHUTDOWN_CAUSE_HOST_QMP_QUIT);
}

int bouya_core_stop(bouya_core *core, int timeout_ms)
{
    if (!core) {
        return -1;
    }

    if (core->started && !core->finished) {
        core->stop_requested = true;
        aio_bh_schedule_oneshot(qemu_get_aio_context(), bouya_stop_bh, core);
    }

    if (core->thread_created) {
        /* qemu_thread_join() has no timeout; poll the finished flag instead so
         * a wedged guest cannot hang the caller forever. */
        int waited = 0;
        while (!core->finished && (timeout_ms < 0 || waited < timeout_ms)) {
            g_usleep(1000);
            waited++;
        }
        if (!core->finished) {
            return -1;
        }
        qemu_thread_join(&core->thread);
        core->thread_created = false;
    }

    qatomic_set(&core->frame_thread_stop, true);
    if (core->frame_thread_running) {
        qemu_thread_join(&core->frame_thread);
        core->frame_thread_running = false;
    }
    qatomic_set(&core->audio_thread_stop, true);
    if (core->audio_thread_running) {
        qemu_thread_join(&core->audio_thread);
        core->audio_thread_running = false;
    }

    return core->finished ? 0 : -1;
}

int bouya_core_is_running(const bouya_core *core)
{
    return core && core->started && !core->finished;
}

void bouya_core_destroy(bouya_core *core)
{
    if (!core) {
        return;
    }

    bouya_core_stop(core, 5000);

    if (core->input_timer) {
        timer_del(core->input_timer);
        timer_free(core->input_timer);
        core->input_timer = NULL;
    }

    while (!QSIMPLEQ_EMPTY(&core->input_queue)) {
        bouya_input_event *ev = QSIMPLEQ_FIRST(&core->input_queue);
        QSIMPLEQ_REMOVE_HEAD(&core->input_queue, next);
        g_free(ev);
    }

    if (core->sensor_fd >= 0) {
        close(core->sensor_fd);
    }
    if (core->sensor_pipe) {
        g_autofree char *in = g_strdup_printf("%s.in", core->sensor_pipe);
        g_autofree char *out = g_strdup_printf("%s.out", core->sensor_pipe);
        unlink(in);
        unlink(out);
        g_free(core->sensor_pipe);
    }
    if (core->audio_fifo) {
        unlink(core->audio_fifo);
        g_free(core->audio_fifo);
    }
    if (core->fb_path_owned && core->fb_path) {
        unlink(core->fb_path);
    }
    g_free(core->fb_path);

    for (int i = 0; i < core->argc; i++) {
        g_free(core->argv[i]);
    }
    g_free(core->argv);

    qemu_mutex_destroy(&core->lock);
    qemu_mutex_destroy(&core->frame_lock);
    g_free(core);
}

uint64_t bouya_core_frames_delivered(const bouya_core *core)
{
    uint64_t count;

    if (!core) {
        return 0;
    }
    qemu_mutex_lock((QemuMutex *)&core->frame_lock);
    count = core->frames_delivered;
    qemu_mutex_unlock((QemuMutex *)&core->frame_lock);
    return count;
}

const char *bouya_core_framebuffer_path(const bouya_core *core)
{
    return core && core->fb_path ? core->fb_path : "";
}

/* ------------------------------------------------------------------ */
/* Input injection                                                     */

static int bouya_queue_input(bouya_core *core, enum bouya_input_kind kind,
                             uint32_t code, int32_t x, int32_t y, int pressed)
{
    bouya_input_event *ev;

    if (!core) {
        return -1;
    }
    ev = g_new0(bouya_input_event, 1);
    ev->kind = kind;
    ev->code = code;
    ev->x = x;
    ev->y = y;
    ev->pressed = pressed;

    qemu_mutex_lock(&core->lock);
    QSIMPLEQ_INSERT_TAIL(&core->input_queue, ev, next);
    qemu_mutex_unlock(&core->lock);
    return 0;
}

int bouya_core_send_key(bouya_core *core, uint32_t linux_keycode,
                        enum bouya_key_action action)
{
    return bouya_queue_input(core, INPUT_KEY, linux_keycode, 0, 0,
                             action == BOUYA_KEY_PRESS);
}

int bouya_core_send_button(bouya_core *core, enum bouya_button button,
                           enum bouya_key_action action)
{
    return bouya_queue_input(core, INPUT_BUTTON, (uint32_t)button, 0, 0,
                             action == BOUYA_KEY_PRESS);
}

int bouya_core_send_axis(bouya_core *core, enum bouya_axis axis, int32_t value)
{
    InputAxis qemu_axis = axis == BOUYA_AXIS_Y ? INPUT_AXIS_Y : INPUT_AXIS_X;

    if (value < 0) {
        value = 0;
    } else if (value > 0x7fff) {
        value = 0x7fff;
    }
    return bouya_queue_input(core, INPUT_AXIS, qemu_axis, value, 0, 1);
}

int bouya_core_send_touch(bouya_core *core, int slot, int x, int y,
                          int pressed, int width, int height)
{
    bouya_input_event *ev;
    int ret;

    if (!core) {
        return -1;
    }
    if (width <= 0) {
        width = 1280;
    }
    if (height <= 0) {
        height = 720;
    }
    if (x < 0 || y < 0 || x >= width || y >= height || slot < 0) {
        return -1;
    }

    ret = bouya_queue_input(core, INPUT_TOUCH, (uint32_t)slot, x, y, pressed);
    if (ret == 0) {
        qemu_mutex_lock(&core->lock);
        QSIMPLEQ_FOREACH(ev, &core->input_queue, next) {
            if (ev->kind == INPUT_TOUCH && !ev->max_x) {
                ev->max_x = width - 1;
                ev->max_y = height - 1;
            }
        }
        qemu_mutex_unlock(&core->lock);
    }
    return ret;
}

int bouya_core_send_sensor(bouya_core *core, float x, float y, float z)
{
    g_autofree char *line = NULL;
    ssize_t written;

    if (!core || !core->sensor_pipe) {
        return -1;
    }
    if (core->sensor_fd < 0) {
        g_autofree char *path = g_strdup_printf("%s.in", core->sensor_pipe);
        core->sensor_fd = open(path, O_RDWR | O_NONBLOCK);
        if (core->sensor_fd < 0) {
            return -1;
        }
    }

    line = g_strdup_printf("{\"type\":\"accel\",\"x\":%.4f,\"y\":%.4f,"
                           "\"z\":%.4f}\n", x, y, z);
    written = write(core->sensor_fd, line, strlen(line));
    return written == (ssize_t)strlen(line) ? 0 : -1;
}
