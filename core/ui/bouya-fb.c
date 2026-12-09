/*
 * Bouya framebuffer transport -- see include/ui/bouya-fb.h for the format.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include "qemu/error-report.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "ui/bouya-fb.h"
#include "ui/console.h"
#include "ui/surface.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Safety net for devices that only produce frames on refresh (VGA, ...). */
#define BOUYA_FB_TICK_NS (1000 * 1000 * 16)
/* Never copy the whole frame more often than this. */
#define BOUYA_FB_MIN_INTERVAL_NS (1000 * 1000 * 2)

typedef struct BouyaFB {
    DisplayChangeListener dcl;
    DisplaySurface *surface;

    char *path;
#ifdef _WIN32
    HANDLE file;
    HANDLE mapping;
#else
    int fd;
#endif
    uint8_t *base;
    uint64_t mapped_size;

    BouyaFBHeader *header;
    BouyaFBSlot *slots;
    uint32_t published;
    uint64_t seq;
    int64_t last_publish_ns;
    bool dirty;
    QEMUTimer *timer;
} BouyaFB;

static BouyaFB *bouya_fb;

/* ------------------------------------------------------------------------ */
/* Shared file                                                              */

static bool bouya_fb_map(BouyaFB *fb, uint64_t size)
{
#ifdef _WIN32
    if (fb->mapping) {
        CloseHandle(fb->mapping);
        fb->mapping = NULL;
    }
    if (fb->base) {
        UnmapViewOfFile(fb->base);
        fb->base = NULL;
    }
    if (size == 0) {
        return true;
    }
    fb->mapping = CreateFileMappingA(fb->file, NULL, PAGE_READWRITE,
                                     (DWORD)(size >> 32), (DWORD)size, NULL);
    if (!fb->mapping) {
        error_report("bouya-fb: CreateFileMapping failed: %lu", GetLastError());
        return false;
    }
    fb->base = MapViewOfFile(fb->mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!fb->base) {
        error_report("bouya-fb: MapViewOfFile failed: %lu", GetLastError());
        CloseHandle(fb->mapping);
        fb->mapping = NULL;
        return false;
    }
#else
    if (fb->base && fb->mapped_size) {
        munmap(fb->base, fb->mapped_size);
        fb->base = NULL;
    }
    if (size == 0) {
        return true;
    }
    if (ftruncate(fb->fd, size) != 0) {
        error_report("bouya-fb: cannot size %s: %s", fb->path, strerror(errno));
        return false;
    }
    fb->base = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fb->fd, 0);
    if (fb->base == MAP_FAILED) {
        fb->base = NULL;
        error_report("bouya-fb: cannot map %s: %s", fb->path, strerror(errno));
        return false;
    }
#endif
    fb->mapped_size = size;
    return true;
}

static bool bouya_fb_open(BouyaFB *fb, const char *path)
{
    fb->path = g_strdup(path);
#ifdef _WIN32
    fb->file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                           NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fb->file == INVALID_HANDLE_VALUE) {
        error_report("bouya-fb: cannot create %s: %lu", path, GetLastError());
        return false;
    }
#else
    fb->fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fb->fd < 0) {
        error_report("bouya-fb: cannot create %s: %s", path, strerror(errno));
        return false;
    }
#endif
    return true;
}

/*
 * Lay the file out for a *width* x *height* frame.  Called whenever the
 * console changes size; readers notice because the header changes under a
 * new write_seq.
 */
static bool bouya_fb_layout(BouyaFB *fb, unsigned width, unsigned height)
{
    uint64_t stride = (uint64_t)width * 4;
    uint64_t frame = stride * height;
    uint64_t slots_offset = ROUND_UP(sizeof(BouyaFBHeader), 64);
    uint64_t data_offset = ROUND_UP(slots_offset +
                                    BOUYA_FB_SLOTS * sizeof(BouyaFBSlot), 4096);
    uint64_t size = data_offset + BOUYA_FB_SLOTS * ROUND_UP(frame, 4096);
    unsigned i;

    if (frame == 0 || frame > 256 * MiB) {
        error_report("bouya-fb: refusing a %ux%u frame", width, height);
        return false;
    }

    if (!bouya_fb_map(fb, size)) {
        return false;
    }

    memset(fb->base, 0, data_offset);
    fb->header = (BouyaFBHeader *)fb->base;
    fb->slots = (BouyaFBSlot *)(fb->base + slots_offset);

    fb->header->magic = BOUYA_FB_MAGIC;
    fb->header->version = BOUYA_FB_VERSION;
    fb->header->header_size = BOUYA_FB_HEADER_SIZE;
    fb->header->slot_count = BOUYA_FB_SLOTS;
    fb->header->width = width;
    fb->header->height = height;
    fb->header->stride = (uint32_t)stride;
    fb->header->format = BOUYA_FB_FORMAT_XRGB8888;
    fb->header->slots_offset = slots_offset;

    for (i = 0; i < BOUYA_FB_SLOTS; i++) {
        fb->slots[i].offset = data_offset + i * ROUND_UP(frame, 4096);
        fb->slots[i].size = frame;
    }

    /* Slots start empty; a reader ignores them until seq is non-zero. */
    fb->published = BOUYA_FB_SLOTS - 1;
    return true;
}

static void bouya_fb_copy_frame(BouyaFB *fb, DisplaySurface *ds, uint8_t *dst)
{
    unsigned width = surface_width(ds);
    unsigned height = surface_height(ds);
    uint64_t stride = (uint64_t)width * 4;

    if (surface_format(ds) == PIXMAN_x8r8g8b8) {
        const uint8_t *src = surface_data(ds);
        int src_stride = surface_stride(ds);
        unsigned y;

        if (src_stride == (int)stride) {
            memcpy(dst, src, stride * height);
            return;
        }
        for (y = 0; y < height; y++) {
            memcpy(dst + y * stride, src + (size_t)y * src_stride, stride);
        }
        return;
    }

    /* Anything else (16bpp, ARGB, ...) goes through pixman. */
    pixman_image_t *out = pixman_image_create_bits(PIXMAN_x8r8g8b8, width,
                                                   height, (uint32_t *)dst,
                                                   (int)stride);
    if (!out) {
        return;
    }
    pixman_image_composite32(PIXMAN_OP_SRC, ds->image, NULL, out,
                             0, 0, 0, 0, 0, 0, width, height);
    pixman_image_unref(out);
}

static void bouya_fb_publish(BouyaFB *fb)
{
    DisplaySurface *ds = fb->surface;
    uint32_t index;
    BouyaFBSlot *slot;
    uint64_t seq;

    if (!ds || surface_is_placeholder(ds)) {
        return;
    }
    if (surface_width(ds) == 0 || surface_height(ds) == 0) {
        return;
    }

    if (!fb->header ||
        fb->header->width != surface_width(ds) ||
        fb->header->height != surface_height(ds)) {
        if (!bouya_fb_layout(fb, surface_width(ds), surface_height(ds))) {
            return;
        }
    }

    index = (fb->published + 1) % BOUYA_FB_SLOTS;
    slot = &fb->slots[index];

    bouya_fb_copy_frame(fb, ds, fb->base + slot->offset);

    seq = ++fb->seq;
    qatomic_set(&slot->seq, seq);
    qatomic_set(&fb->header->write_index, index);
    qatomic_set(&fb->header->frame_count, seq);
    qatomic_set(&fb->header->timestamp_ns,
                (uint64_t)qemu_clock_get_ns(QEMU_CLOCK_REALTIME));
    qatomic_set(&fb->header->flags,
                BOUYA_FB_FLAG_VALID |
                (qemu_console_has_gl(fb->dcl.con) ? BOUYA_FB_FLAG_GL : 0));
    qatomic_set(&fb->header->write_seq, seq);

    fb->published = index;
    fb->dirty = false;
    fb->last_publish_ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
}

/* ------------------------------------------------------------------------ */
/* DisplayChangeListener                                                    */

static void bouya_fb_refresh(DisplayChangeListener *dcl)
{
    /* Same contract as egl-headless: let the device produce a frame. */
    qemu_console_hw_update(dcl->con);
}

static void bouya_fb_gfx_update(DisplayChangeListener *dcl,
                                int x, int y, int w, int h)
{
    BouyaFB *fb = container_of(dcl, BouyaFB, dcl);

    fb->dirty = true;
    /* Publish immediately unless we just did; the tick covers the rest. */
    if (qemu_clock_get_ns(QEMU_CLOCK_REALTIME) - fb->last_publish_ns
        >= BOUYA_FB_MIN_INTERVAL_NS) {
        bouya_fb_publish(fb);
    }
}

static void bouya_fb_gfx_switch(DisplayChangeListener *dcl,
                                struct DisplaySurface *new_surface)
{
    BouyaFB *fb = container_of(dcl, BouyaFB, dcl);

    fb->surface = new_surface;
    fb->dirty = true;
    bouya_fb_publish(fb);
}

/*
 * Deliberately a 2D-only listener.  A listener that advertises GL ops counts
 * as a GL client and is rejected as incompatible with the context owned by
 * egl-headless (ui/egl-headless.c: egl_is_compatible_dcl); 2D listeners are
 * compatible with every GL backend because those read the scanout back into
 * the console surface and call dpy_gfx_update.
 */
static const DisplayChangeListenerOps bouya_fb_ops = {
    .dpy_name       = "bouya-fb",
    .dpy_refresh    = bouya_fb_refresh,
    .dpy_gfx_update = bouya_fb_gfx_update,
    .dpy_gfx_switch = bouya_fb_gfx_switch,
};

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                */

static void bouya_fb_tick(void *opaque)
{
    BouyaFB *fb = opaque;

    if (fb->dcl.con) {
        qemu_console_hw_update(fb->dcl.con);
    }
    if (fb->dirty) {
        bouya_fb_publish(fb);
    }
    timer_mod(fb->timer,
              qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + BOUYA_FB_TICK_NS);
}

void bouya_fb_init(const char *path)
{
    QemuConsole *con;
    unsigned index;

    if (bouya_fb) {
        return;
    }
    if (!path || !*path) {
        error_report("bouya-fb: no output path given");
        return;
    }

    for (index = 0;; index++) {
        con = qemu_console_lookup_by_index(index);
        if (!con || !qemu_console_is_graphic(con)) {
            con = NULL;
            break;
        }
        break;
    }
    if (!con) {
        warn_report("bouya-fb: no graphic console, frame transport disabled");
        return;
    }

    BouyaFB *fb = g_new0(BouyaFB, 1);
    if (!bouya_fb_open(fb, path)) {
        g_free(fb);
        return;
    }

    fb->dcl.ops = &bouya_fb_ops;
    fb->surface = qemu_console_surface(con);
    qemu_console_register_listener(con, &fb->dcl, &bouya_fb_ops);

    fb->timer = timer_new_ns(QEMU_CLOCK_REALTIME, bouya_fb_tick, fb);
    timer_mod(fb->timer,
              qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + BOUYA_FB_TICK_NS);

    bouya_fb = fb;
    atexit(bouya_fb_cleanup);
}

void bouya_fb_cleanup(void)
{
    BouyaFB *fb = bouya_fb;

    if (!fb) {
        return;
    }
    bouya_fb = NULL;

    if (fb->timer) {
        timer_del(fb->timer);
        timer_free(fb->timer);
    }
    if (fb->dcl.con) {
        qemu_console_unregister_listener(&fb->dcl);
    }
    if (fb->base) {
        bouya_fb_map(fb, 0);
    }
#ifdef _WIN32
    if (fb->file && fb->file != INVALID_HANDLE_VALUE) {
        CloseHandle(fb->file);
    }
#else
    if (fb->fd >= 0) {
        close(fb->fd);
    }
#endif
    g_free(fb->path);
    g_free(fb);
}
