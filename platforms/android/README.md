# Bouya on Android

The Android front-end embeds the same `libbouya_core.so` the desktop build
uses. There is no second emulator: the phone app is another host of the core
API in `core/include/bouya_core.h`.

## Layout

```
platforms/android/
  native/bouya_gl.[ch]   EGL/GLES2 presenter: uploads core frames as textures
  native/bouya_jni.c     JNI bridge: lifecycle, input, surface, sensor feed
  app/src/main/java/dev/bouya/BouyaNative.java   native method declarations
  app/src/main/java/dev/bouya/BouyaActivity.java SurfaceView + touch input
  app/src/main/AndroidManifest.xml
  app/build.gradle       externalNativeBuild -> CMakeLists.txt
  CMakeLists.txt         builds libbouya.so from the native sources
```

## Prerequisites

- Android SDK with platform 34 and build-tools 34
- Android NDK r26 or newer (`ANDROID_NDK_HOME`)
- JDK 17 or newer (Gradle 8 requires it)
- A host toolchain able to build the core for the device ABI (see below)

## 1. Build the core for the device

The core must be built as a shared library for `arm64-v8a`:

```sh
export NDK="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64"
BOUYA_TARGETS=arm-softmmu BOUYA_ENABLE_SHARED=1 BOUYA_ENABLE_VIRGL=0 \
.github/scripts/configure-core.sh core core/build-android \
    --cross-prefix="$NDK/bin/aarch64-linux-android34-" \
    --cc="$NDK/bin/aarch64-linux-android34-clang" \
    --cpu=aarch64 --disable-werror
ninja -C core/build-android libbouya_core.so
```

Extra arguments after the build directory are forwarded to `core/configure`,
which is how the cross toolchain, target CPU and ABI-specific flags are passed.
`arm-softmmu` is the guest architecture (32-bit Android); `--cpu=aarch64` is the
host the emulator itself runs on.

VirGL is disabled for the device build in this step: the guest GPU path needs a
host GL context that the app creates through EGL, and `BOUYA_ENABLE_VIRGL=0`
keeps the core free of a second EGL stack while the Android presenter is
stabilised.

## 2. Build the app

```sh
cd platforms/android
gradle :app:assembleDebug        # or ./gradlew once a wrapper is generated
```

`settings.gradle` pulls the Android Gradle plugin from the Google repository,
`app/build.gradle` points CMake at `../CMakeLists.txt` (the module next to the
app) and at `core/build-android/libbouya_core.so`. Pass
`-PbouyaCoreLib=<path>` when the core library lives elsewhere.

The Gradle wrapper is not checked in yet; generate it once with
`gradle wrapper --gradle-version 8.7`, or open `platforms/android` in Android
Studio.

## 3. What the bridge does

- `nativeCreate(String[] argv)` builds a `bouya_core_config` (size-checked) and
  starts the core with the app's data directory as the image path.
- `nativeSetSurface(Surface)` creates the EGL surface on the SurfaceView and
  hands it to `bouya_gl`, which uploads each delivered frame as a texture.
- `nativeTouch`, `nativeKey`, `nativeAxis` forward input events to
  `bouya_core_send_*`.
- `nativeSensor` forwards accelerometer and orientation samples to
  `bouya_core_send_sensor`, the same port the desktop `SensorBridge` writes to.

## Verification status

The native layer compiles cleanly with `-Wall -Wextra` against the real
`jni.h`, hosted EGL/GLES2 and `core/include/bouya_core.h`. A full NDK build and
an on-device run have not been performed yet; that is tracked as the next step
for this platform.
