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

/*
 * The guest scanout arrives as XRGB8888 from libbouya_core's frame callback,
 * on the core's frame thread.  That thread owns the EGL context, uploads the
 * pixels into one texture and draws a full-screen triangle strip; the guest
 * resolution is independent of the window, so the image is letterboxed.
 */

#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bouya_gl.h"

#define BOUYA_GL_MAX_DIM 16384

struct BouyaGL {
    EGLDisplay display;
    EGLContext context;
    EGLSurface surface;
    EGLConfig config;
    GLuint program;
    GLuint texture;
    GLint tex_uniform;
    GLint pos_attr;
    int viewport_width;
    int viewport_height;
    int texture_width;
    int texture_height;
};

static const char *const vertex_shader =
    "attribute vec2 pos;\n"
    "varying vec2 uv;\n"
    "void main() {\n"
    "    uv = vec2(pos.x * 0.5 + 0.5, 1.0 - (pos.y * 0.5 + 0.5));\n"
    "    gl_Position = vec4(pos, 0.0, 1.0);\n"
    "}\n";

static const char *const fragment_shader =
    "precision mediump float;\n"
    "varying vec2 uv;\n"
    "uniform sampler2D frame;\n"
    "void main() { gl_FragColor = texture2D(frame, uv); }\n";

static void set_error(char *error, int error_len, const char *message)
{
    if (error && error_len > 0) {
        snprintf(error, error_len, "%s", message);
    }
}

static GLuint compile(GLenum type, const char *source, char *error,
                      int error_len)
{
    GLuint shader = glCreateShader(type);
    GLint ok = GL_FALSE;

    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        set_error(error, error_len, "shader compilation failed");
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static bool create_program(BouyaGL *gl, char *error, int error_len)
{
    GLuint vertex = compile(GL_VERTEX_SHADER, vertex_shader, error, error_len);
    GLuint fragment;

    if (!vertex) {
        return false;
    }
    fragment = compile(GL_FRAGMENT_SHADER, fragment_shader, error, error_len);
    if (!fragment) {
        glDeleteShader(vertex);
        return false;
    }

    gl->program = glCreateProgram();
    glAttachShader(gl->program, vertex);
    glAttachShader(gl->program, fragment);
    glBindAttribLocation(gl->program, 0, "pos");
    glLinkProgram(gl->program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    GLint linked = GL_FALSE;
    glGetProgramiv(gl->program, GL_LINK_STATUS, &linked);
    if (!linked) {
        set_error(error, error_len, "shader link failed");
        return false;
    }

    gl->pos_attr = glGetAttribLocation(gl->program, "pos");
    gl->tex_uniform = glGetUniformLocation(gl->program, "frame");

    glGenTextures(1, &gl->texture);
    glBindTexture(GL_TEXTURE_2D, gl->texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

static EGLConfig pick_config(EGLDisplay display)
{
    const EGLint attributes[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 0,
        EGL_DEPTH_SIZE, 0,
        EGL_NONE,
    };
    EGLConfig config;
    EGLint count = 0;

    if (!eglChooseConfig(display, attributes, &config, 1, &count) || count < 1) {
        return NULL;
    }
    return config;
}

BouyaGL *bouya_gl_create(EGLNativeWindowType window, int width, int height,
                         char *error, int error_len)
{
    BouyaGL *gl;
    const EGLint context_attributes[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE,
    };

    gl = calloc(1, sizeof(*gl));
    if (!gl) {
        set_error(error, error_len, "out of memory");
        return NULL;
    }

    gl->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (gl->display == EGL_NO_DISPLAY || !eglInitialize(gl->display, NULL, NULL)) {
        set_error(error, error_len, "eglInitialize failed");
        free(gl);
        return NULL;
    }

    gl->config = pick_config(gl->display);
    if (!gl->config) {
        set_error(error, error_len, "no ES2 window config");
        eglTerminate(gl->display);
        free(gl);
        return NULL;
    }

    gl->context = eglCreateContext(gl->display, gl->config, EGL_NO_CONTEXT,
                                   context_attributes);
    if (gl->context == EGL_NO_CONTEXT) {
        set_error(error, error_len, "eglCreateContext failed");
        eglTerminate(gl->display);
        free(gl);
        return NULL;
    }

    if (!bouya_gl_resize(gl, window, width, height)) {
        set_error(error, error_len, "eglCreateWindowSurface failed");
        eglDestroyContext(gl->display, gl->context);
        eglTerminate(gl->display);
        free(gl);
        return NULL;
    }

    if (!eglMakeCurrent(gl->display, gl->surface, gl->surface, gl->context)) {
        set_error(error, error_len, "eglMakeCurrent failed");
        bouya_gl_destroy(gl);
        return NULL;
    }

    if (!create_program(gl, error, error_len)) {
        bouya_gl_destroy(gl);
        return NULL;
    }

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    eglSwapBuffers(gl->display, gl->surface);
    return gl;
}

bool bouya_gl_resize(BouyaGL *gl, EGLNativeWindowType window, int width,
                     int height)
{
    if (!gl || window == (EGLNativeWindowType)0) {
        return false;
    }
    if (gl->surface != EGL_NO_SURFACE && gl->surface) {
        eglMakeCurrent(gl->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        eglDestroySurface(gl->display, gl->surface);
        gl->surface = EGL_NO_SURFACE;
    }
    gl->surface = eglCreateWindowSurface(gl->display, gl->config, window, NULL);
    if (gl->surface == EGL_NO_SURFACE) {
        return false;
    }
    gl->viewport_width = width > 0 ? width : 1;
    gl->viewport_height = height > 0 ? height : 1;
    return eglMakeCurrent(gl->display, gl->surface, gl->surface, gl->context);
}

/* Aspect-preserving destination rectangle inside the window. */
static void letterbox(const BouyaGL *gl, int *x, int *y, int *w, int *h)
{
    float window_aspect = (float)gl->viewport_width / gl->viewport_height;
    float frame_aspect = (float)gl->texture_width / gl->texture_height;

    if (frame_aspect > window_aspect) {
        *w = gl->viewport_width;
        *h = (int)(gl->viewport_width / frame_aspect);
    } else {
        *h = gl->viewport_height;
        *w = (int)(gl->viewport_height * frame_aspect);
    }
    *x = (gl->viewport_width - *w) / 2;
    *y = (gl->viewport_height - *h) / 2;
}

bool bouya_gl_present(BouyaGL *gl, const uint8_t *pixels, uint32_t width,
                      uint32_t height, uint32_t stride)
{
    static const GLfloat strip[] = {
        -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f,
    };
    int x, y, w, h;

    if (!gl || !pixels || width == 0 || height == 0 ||
        width > BOUYA_GL_MAX_DIM || height > BOUYA_GL_MAX_DIM) {
        return false;
    }
    /* GLES2 cannot skip row padding, so only tightly packed frames are
     * accepted; libbouya_core always publishes stride == width * 4. */
    if (stride != width * 4) {
        return false;
    }
    if (!gl->surface || gl->surface == EGL_NO_SURFACE) {
        return false;
    }
    if (!eglMakeCurrent(gl->display, gl->surface, gl->surface, gl->context)) {
        return false;
    }

    if ((int)width != gl->texture_width || (int)height != gl->texture_height) {
        glBindTexture(GL_TEXTURE_2D, gl->texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        gl->texture_width = width;
        gl->texture_height = height;
    }

    glBindTexture(GL_TEXTURE_2D, gl->texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA,
                    GL_UNSIGNED_BYTE, pixels);

    letterbox(gl, &x, &y, &w, &h);
    glViewport(x, y, w, h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(gl->program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gl->texture);
    glUniform1i(gl->tex_uniform, 0);
    glEnableVertexAttribArray(gl->pos_attr);
    glVertexAttribPointer(gl->pos_attr, 2, GL_FLOAT, GL_FALSE, 0, strip);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(gl->pos_attr);

    /* eglSwapBuffers() blocks on the compositor, which paces the guest to the
     * display refresh rate. */
    return eglSwapBuffers(gl->display, gl->surface);
}

void bouya_gl_destroy(BouyaGL *gl)
{
    if (!gl) {
        return;
    }
    if (gl->display != EGL_NO_DISPLAY && gl->display) {
        eglMakeCurrent(gl->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        if (gl->texture) {
            glDeleteTextures(1, &gl->texture);
        }
        if (gl->program) {
            glDeleteProgram(gl->program);
        }
        if (gl->surface && gl->surface != EGL_NO_SURFACE) {
            eglDestroySurface(gl->display, gl->surface);
        }
        if (gl->context && gl->context != EGL_NO_CONTEXT) {
            eglDestroyContext(gl->display, gl->context);
        }
        eglTerminate(gl->display);
    }
    free(gl);
}
