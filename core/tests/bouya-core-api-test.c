/*
 * Bouya - libbouya_core API test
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

/*
 * Exercises the embedding API the way the Android front-end will: create a
 * core in-process, receive guest frames through the callback, inject input,
 * and shut it down cleanly.  It is a plain program rather than a QTest case so
 * it can also be run by hand against a staged library.
 */

#include <glib.h>
#include <inttypes.h>

#include <stdio.h>

#include "bouya_core.h"

static int frames;
static int saw_accelerated;
static uint32_t last_width, last_height;

static void on_frame(void *user, const bouya_core_frame *frame)
{
    (void)user;
    frames++;
    last_width = frame->width;
    last_height = frame->height;
    if (frame->accelerated) {
        saw_accelerated = 1;
    }
}

int main(int argc, char **argv)
{
    static const char *const base_args[] = {
        "-M", "q35",
        "-accel", "tcg",
        "-smp", "1",
        "-m", "128",
        "-display", "none",
        "-no-reboot",
        "-serial", "none",
        "-device", "virtio-gpu-pci",
        "-nic", "none",
    };
    const char *args[G_N_ELEMENTS(base_args) + 2];
    int arg_count = 0;
    bouya_core_config config = { 0 };

    for (size_t i = 0; i < G_N_ELEMENTS(base_args); i++) {
        args[arg_count++] = base_args[i];
    }
    /* When the test runs outside the build tree the firmware is not found
     * relative to the executable, so allow an explicit path. */
    if (argc > 1) {
        args[arg_count++] = "-L";
        args[arg_count++] = argv[1];
    }

    config.struct_size = sizeof(config);
    config.argv = args;
    config.argc = arg_count;
    char error[256] = { 0 };
    bouya_core *core;

    printf("bouya-core-api: version %s\n", bouya_core_version());

    core = bouya_core_create(&config, error, sizeof(error));
    if (!core) {
        fprintf(stderr, "bouya-core-api: create failed: %s\n", error);
        return 1;
    }
    {
        const char *fb_path = bouya_core_framebuffer_path(core);
        printf("bouya-core-api: frame transport %p '%s'\n", (void *)fb_path,
               fb_path);
    }

    bouya_core_set_frame_callback(core, on_frame, NULL);

    if (bouya_core_start(core) != 0) {
        fprintf(stderr, "bouya-core-api: start failed\n");
        bouya_core_destroy(core);
        return 1;
    }

    for (int waited = 0; waited < 30000 && frames < 3; waited++) {
        g_usleep(1000);
    }
    if (frames < 3) {
        fprintf(stderr, "bouya-core-api: only %d frames in 30s\n", frames);
        bouya_core_destroy(core);
        return 1;
    }
    printf("bouya-core-api: %d frames, %ux%u, %s scanout\n", frames,
           last_width, last_height,
           saw_accelerated ? "accelerated" : "software");

    if (bouya_core_send_key(core, 0x1e, BOUYA_KEY_PRESS) != 0 ||
        bouya_core_send_key(core, 0x1e, BOUYA_KEY_RELEASE) != 0 ||
        bouya_core_send_axis(core, BOUYA_AXIS_X, 0x4000) != 0 ||
        bouya_core_send_button(core, BOUYA_BUTTON_LEFT, BOUYA_KEY_PRESS) != 0 ||
        bouya_core_send_button(core, BOUYA_BUTTON_LEFT, BOUYA_KEY_RELEASE) != 0 ||
        bouya_core_send_touch(core, 0, 100, 100, 1, 720, 400) != 0 ||
        bouya_core_send_touch(core, 0, 100, 100, 0, 720, 400) != 0) {
        fprintf(stderr, "bouya-core-api: input injection failed\n");
        bouya_core_destroy(core);
        return 1;
    }

    if (bouya_core_send_sensor(core, 0.0f, 9.8f, 0.0f) != 0) {
        fprintf(stderr, "bouya-core-api: sensor injection failed\n");
        bouya_core_destroy(core);
        return 1;
    }

    if (bouya_core_stop(core, 15000) != 0) {
        fprintf(stderr, "bouya-core-api: stop timed out\n");
        bouya_core_destroy(core);
        return 1;
    }
    printf("bouya-core-api: stopped after %" PRIu64 " delivered frames\n",
           bouya_core_frames_delivered(core));

    bouya_core_destroy(core);
    printf("bouya-core-api: ok\n");
    return 0;
}
