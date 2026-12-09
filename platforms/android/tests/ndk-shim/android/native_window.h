/*
 * Host-side stand-in for the NDK's <android/native_window.h>.
 *
 * Copyright (C) 2026 Bouya contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This header exists only so check-native.sh can compile the JNI layer with a
 * desktop compiler.  The real header ships with the NDK; nothing here is
 * linked into the Android build.
 */

#ifndef BOUYA_NDK_SHIM_NATIVE_WINDOW_H
#define BOUYA_NDK_SHIM_NATIVE_WINDOW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ANativeWindow ANativeWindow;

struct ANativeWindow {
    int32_t (*query)(ANativeWindow *window, int what, int32_t *value);
    int32_t (*perform)(ANativeWindow *window, int operation, ...);
};

void ANativeWindow_acquire(ANativeWindow *window);
void ANativeWindow_release(ANativeWindow *window);

#ifdef __cplusplus
}
#endif

#endif /* BOUYA_NDK_SHIM_NATIVE_WINDOW_H */
