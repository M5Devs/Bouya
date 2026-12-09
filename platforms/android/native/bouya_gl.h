/*
 * Bouya - Android presentation of guest frames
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

#ifndef BOUYA_GL_H
#define BOUYA_GL_H

#include <EGL/egl.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct BouyaGL BouyaGL;

/* Creates an EGL context on @window and a surface for it.  Returns NULL when
 * the window cannot be wrapped, e.g. after the surface was destroyed. */
BouyaGL *bouya_gl_create(EGLNativeWindowType window, int width, int height,
                         char *error, int error_len);

/* Uploads one XRGB8888 guest frame and presents it, letterboxed and
 * aspect-preserving, with vsync pacing from eglSwapBuffers(). */
bool bouya_gl_present(BouyaGL *gl, const uint8_t *pixels, uint32_t width,
                      uint32_t height, uint32_t stride);

/* Re-creates the EGL surface after the Android surface changed. */
bool bouya_gl_resize(BouyaGL *gl, EGLNativeWindowType window, int width,
                     int height);

void bouya_gl_destroy(BouyaGL *gl);

#endif /* BOUYA_GL_H */
