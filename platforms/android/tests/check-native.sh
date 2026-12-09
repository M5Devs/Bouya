#!/bin/sh
#
# Compile the JNI/EGL layer with the host compiler.
#
# The Android front-end links against libbouya_core.so and the NDK, neither of
# which is available on a normal CI runner.  Compiling with -fsyntax-only still
# catches the mistakes that matter: the public core header drifting away from
# the JNI code, EGL/GLES type mismatches, and C99/POSIX nits.  The NDK's
# <android/native_window*.h> are replaced by the two-header shim in ndk-shim/.
#
# Usage: check-native.sh [--cc <compiler>]

set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
cc=${CC:-cc}

if [ "${1:-}" = "--cc" ]; then
    cc=$2
fi

if ! command -v "$cc" >/dev/null 2>&1; then
    echo "check-native: compiler '$cc' not found" >&2
    exit 1
fi

if [ -n "${JAVA_HOME:-}" ] && [ -f "$JAVA_HOME/include/jni.h" ]; then
    jdk=$JAVA_HOME
else
    javac=$(command -v javac || true)
    if [ -z "$javac" ]; then
        echo "check-native: no JDK found; install openjdk-21-jdk-headless" >&2
        exit 1
    fi
    jdk=$(dirname "$(dirname "$(readlink -f "$javac")")")
fi

"$cc" -fsyntax-only -std=c11 -Wall -Wextra -Werror \
    -I"$jdk/include" -I"$jdk/include/linux" \
    -I"$root/core/include" -I"$root/platforms/android/native" \
    -I"$here/ndk-shim" \
    "$root/platforms/android/native/bouya_jni.c" \
    "$root/platforms/android/native/bouya_gl.c"

echo "check-native: OK ($("$cc" --version | head -1))"
