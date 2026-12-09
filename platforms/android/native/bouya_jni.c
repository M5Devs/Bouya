/*
 * Bouya - Android JNI bridge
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
 * The Android front-end embeds the emulator: libbouya_core runs the machine on
 * its own thread and hands each guest frame to on_frame(), which presents it
 * through EGL on that same thread (the EGL context is created there, so no
 * context sharing or extra copy is needed).
 */

/* strdup() lives in POSIX 2008; bionic exposes it unconditionally, hosted
 * libc needs the feature test macro. */
#define _POSIX_C_SOURCE 200809L

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bouya_core.h"
#include "bouya_gl.h"

typedef struct AndroidCore {
    bouya_core *core;
    BouyaGL *gl;
    ANativeWindow *window;
    pthread_mutex_t lock;
    char error[256];
    uint32_t frame_width;
    uint32_t frame_height;
    int64_t frames_presented;
} AndroidCore;

static void present_frame(void *user, const bouya_core_frame *frame)
{
    AndroidCore *state = user;

    pthread_mutex_lock(&state->lock);
    if (state->gl) {
        if (bouya_gl_present(state->gl, frame->pixels, frame->width,
                             frame->height, frame->stride)) {
            state->frames_presented++;
        }
        state->frame_width = frame->width;
        state->frame_height = frame->height;
    }
    pthread_mutex_unlock(&state->lock);
}

static void release_surface(AndroidCore *state)
{
    pthread_mutex_lock(&state->lock);
    if (state->gl) {
        bouya_gl_destroy(state->gl);
        state->gl = NULL;
    }
    if (state->window) {
        ANativeWindow_release(state->window);
        state->window = NULL;
    }
    pthread_mutex_unlock(&state->lock);
}

JNIEXPORT jlong JNICALL
Java_dev_bouya_BouyaNative_nativeCreate(JNIEnv *env, jclass clazz,
                                        jobjectArray args)
{
    AndroidCore *state = calloc(1, sizeof(*state));
    bouya_core_config config = { 0 };
    const char **argv;
    jsize count;
    int i;

    (void)clazz;
    if (!state) {
        return 0;
    }
    pthread_mutex_init(&state->lock, NULL);

    count = args ? (*env)->GetArrayLength(env, args) : 0;
    argv = calloc(count + 1, sizeof(*argv));
    if (!argv) {
        free(state);
        return 0;
    }
    for (i = 0; i < count; i++) {
        jstring item = (jstring)(*env)->GetObjectArrayElement(env, args, i);
        const char *text = item ? (*env)->GetStringUTFChars(env, item, NULL)
                                : NULL;
        argv[i] = text ? strdup(text) : strdup("");
        if (text) {
            (*env)->ReleaseStringUTFChars(env, item, text);
        }
        if (item) {
            (*env)->DeleteLocalRef(env, item);
        }
    }

    config.struct_size = sizeof(config);
    config.argv = argv;
    config.argc = count;
    state->core = bouya_core_create(&config, state->error,
                                    sizeof(state->error));
    for (i = 0; i < count; i++) {
        free((void *)argv[i]);
    }
    free(argv);

    if (!state->core) {
        pthread_mutex_destroy(&state->lock);
        free(state);
        return 0;
    }
    bouya_core_set_frame_callback(state->core, present_frame, state);
    return (jlong)(intptr_t)state;
}

JNIEXPORT jstring JNICALL
Java_dev_bouya_BouyaNative_nativeLastError(JNIEnv *env, jclass clazz,
                                           jlong handle)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)clazz;
    return (*env)->NewStringUTF(env, state ? state->error : "no core");
}

JNIEXPORT jboolean JNICALL
Java_dev_bouya_BouyaNative_nativeSetSurface(JNIEnv *env, jclass clazz,
                                            jlong handle, jobject surface,
                                            jint width, jint height)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;
    ANativeWindow *window;

    (void)clazz;
    if (!state) {
        return JNI_FALSE;
    }

    release_surface(state);
    if (!surface) {
        return JNI_TRUE;
    }

    window = ANativeWindow_fromSurface(env, surface);
    if (!window) {
        return JNI_FALSE;
    }

    pthread_mutex_lock(&state->lock);
    state->window = window;
    // EGLNativeWindowType is ANativeWindow * under the NDK and an integer
    // handle on hosted EGL, so the cast keeps this portable.
    state->gl = bouya_gl_create((EGLNativeWindowType)window, width, height,
                                state->error,
                                sizeof(state->error));
    pthread_mutex_unlock(&state->lock);
    return state->gl ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_dev_bouya_BouyaNative_nativeStart(JNIEnv *env, jclass clazz, jlong handle)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)env;
    (void)clazz;
    if (!state || !state->core) {
        return JNI_FALSE;
    }
    return bouya_core_start(state->core) == 0 ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_dev_bouya_BouyaNative_nativeStop(JNIEnv *env, jclass clazz, jlong handle)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)env;
    (void)clazz;
    if (state && state->core) {
        bouya_core_stop(state->core, 10000);
    }
}

JNIEXPORT void JNICALL
Java_dev_bouya_BouyaNative_nativeDestroy(JNIEnv *env, jclass clazz,
                                         jlong handle)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)env;
    (void)clazz;
    if (!state) {
        return;
    }
    if (state->core) {
        bouya_core_destroy(state->core);
    }
    release_surface(state);
    pthread_mutex_destroy(&state->lock);
    free(state);
}

JNIEXPORT jlong JNICALL
Java_dev_bouya_BouyaNative_nativeFramesPresented(JNIEnv *env, jclass clazz,
                                                 jlong handle)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;
    jlong frames = 0;

    (void)env;
    (void)clazz;
    if (state) {
        pthread_mutex_lock(&state->lock);
        frames = state->frames_presented;
        pthread_mutex_unlock(&state->lock);
    }
    return frames;
}

/* Input -------------------------------------------------------------- */

JNIEXPORT jboolean JNICALL
Java_dev_bouya_BouyaNative_nativeKey(JNIEnv *env, jclass clazz, jlong handle,
                                     jint linux_keycode, jboolean down)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)env;
    (void)clazz;
    if (!state || !state->core) {
        return JNI_FALSE;
    }
    return bouya_core_send_key(state->core, (uint32_t)linux_keycode,
                               down ? BOUYA_KEY_PRESS
                                    : BOUYA_KEY_RELEASE) == 0;
}

JNIEXPORT jboolean JNICALL
Java_dev_bouya_BouyaNative_nativeTouch(JNIEnv *env, jclass clazz, jlong handle,
                                       jint slot, jfloat x, jfloat y,
                                       jboolean down)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;
    uint32_t width, height;

    (void)env;
    (void)clazz;
    if (!state || !state->core) {
        return JNI_FALSE;
    }

    pthread_mutex_lock(&state->lock);
    width = state->frame_width;
    height = state->frame_height;
    pthread_mutex_unlock(&state->lock);
    if (width == 0 || height == 0) {
        /* No frame yet: the guest resolution is still unknown. */
        return JNI_FALSE;
    }

    return bouya_core_send_touch(state->core, slot, (int)x, (int)y, down,
                                 (int)width, (int)height) == 0;
}

JNIEXPORT jboolean JNICALL
Java_dev_bouya_BouyaNative_nativeSensor(JNIEnv *env, jclass clazz, jlong handle,
                                        jfloat x, jfloat y, jfloat z)
{
    AndroidCore *state = (AndroidCore *)(intptr_t)handle;

    (void)env;
    (void)clazz;
    if (!state || !state->core) {
        return JNI_FALSE;
    }
    return bouya_core_send_sensor(state->core, x, y, z) == 0;
}

JNIEXPORT jstring JNICALL
Java_dev_bouya_BouyaNative_nativeVersion(JNIEnv *env, jclass clazz)
{
    (void)clazz;
    return (*env)->NewStringUTF(env, bouya_core_version());
}
