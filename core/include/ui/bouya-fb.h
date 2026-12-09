/*
 * Bouya framebuffer transport
 *
 * A DisplayChangeListener that copies the primary console scanout into a
 * shared file, so the Qt front-end can present guest frames at full rate
 * instead of polling QMP "screendump".  Both the software (virtio-gpu-pci)
 * and the accelerated (virtio-gpu-gl-pci + egl-headless) scanouts end up in
 * the console surface, so one listener serves both.
 *
 * This file is shared with the front-end: keep it free of QEMU headers and
 * of anything but fixed-width integers.
 *
 * Layout of the shared file:
 *
 *   +-------------------+ 0
 *   | BouyaFBHeader     |
 *   +-------------------+ header_size (128, the struct is smaller)
 *   | BouyaFBSlot[N]    | slots_offset
 *   +-------------------+ slots_offset + N * sizeof(slot)
 *   | frame slot 0      | slot[i].offset, slot[i].size
 *   | frame slot 1      |
 *   | ...               |
 *   +-------------------+
 *
 * Publishing protocol (single writer, any number of readers):
 *
 *   1. the writer fills a slot that no reader can still be holding
 *      (BOUYA_FB_SLOTS is large enough that a reader finishes long before
 *      the writer wraps around),
 *   2. it stores the new sequence number into slot.seq with release
 *      ordering,
 *   3. it stores write_index and write_seq with release ordering.
 *
 * A reader samples write_seq with acquire ordering, copies the slot named by
 * write_index and re-checks that slot's seq.  If the slot changed underneath
 * it the frame is dropped, never torn.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef BOUYA_FB_H
#define BOUYA_FB_H

#include <stdint.h>

#define BOUYA_FB_MAGIC          0x31424642u /* "BFB1" */
#define BOUYA_FB_VERSION        1u
#define BOUYA_FB_SLOTS          3
#define BOUYA_FB_HEADER_SIZE    128u /* reserved area before the slot table */

/* Slot pixel layout: 32bpp, byte order B,G,R,X (PIXMAN_x8r8g8b8). */
#define BOUYA_FB_FORMAT_XRGB8888 1u

/* header flags */
#define BOUYA_FB_FLAG_VALID      (1u << 0) /* at least one frame published   */
#define BOUYA_FB_FLAG_GL         (1u << 1) /* scanout came from a GL backend */

typedef struct BouyaFBHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t slot_count;

    uint32_t width;
    uint32_t height;
    uint32_t stride;                    /* bytes per line, always width * 4 */
    uint32_t format;                    /* BOUYA_FB_FORMAT_* */

    uint32_t flags;                     /* BOUYA_FB_FLAG_* */
    uint32_t write_index;               /* slot holding the newest frame */
    uint64_t frame_count;               /* frames published so far */

    uint64_t write_seq;                 /* bumped after every publish */
    uint64_t timestamp_ns;              /* CLOCK_MONOTONIC at publish */
    uint64_t slots_offset;
    uint64_t reserved;
} BouyaFBHeader;

typedef struct BouyaFBSlot {
    uint64_t seq;                       /* 0 until the slot is first written */
    uint64_t offset;                    /* byte offset of the pixels */
    uint64_t size;                      /* byte size of the pixels */
} BouyaFBSlot;

/* Implemented by core/ui/bouya-fb.c. */
void bouya_fb_init(const char *path);
void bouya_fb_cleanup(void);

#endif /* BOUYA_FB_H */
