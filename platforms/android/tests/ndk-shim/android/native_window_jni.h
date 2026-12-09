/*
 * Host-side stand-in for the NDK's <android/native_window_jni.h>.
 *
 * Copyright (C) 2026 Bouya contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * See native_window.h: only check-native.sh uses this.
 */

#ifndef BOUYA_NDK_SHIM_NATIVE_WINDOW_JNI_H
#define BOUYA_NDK_SHIM_NATIVE_WINDOW_JNI_H

#include <jni.h>

#include <android/native_window.h>

#ifdef __cplusplus
extern "C" {
#endif

ANativeWindow *ANativeWindow_fromSurface(JNIEnv *env, jobject surface);

#ifdef __cplusplus
}
#endif

#endif /* BOUYA_NDK_SHIM_NATIVE_WINDOW_JNI_H */
