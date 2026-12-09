package dev.bouya;

/**
 * Thin Java surface over libbouya.so, which embeds libbouya_core.
 *
 * <p>Every method is a direct call into the native bridge; the emulator thread
 * and the EGL context live entirely in native code.
 */
public final class BouyaNative {
    static {
        System.loadLibrary("bouya");
    }

    private BouyaNative() {
    }

    /** Creates a core for the given bouya-core command line. Returns 0 on failure. */
    public static native long nativeCreate(String[] args);

    /** Human-readable reason the last failure happened. */
    public static native String nativeLastError(long handle);

    /** Attaches a SurfaceView surface; pass null to detach. */
    public static native boolean nativeSetSurface(long handle, android.view.Surface surface,
                                                  int width, int height);

    public static native boolean nativeStart(long handle);

    public static native void nativeStop(long handle);

    public static native void nativeDestroy(long handle);

    public static native long nativeFramesPresented(long handle);

    /** Linux evdev keycode, as produced by {@link BouyaActivity}. */
    public static native boolean nativeKey(long handle, int linuxKeycode, boolean down);

    /** Touch in guest pixels; the frame size is tracked natively. */
    public static native boolean nativeTouch(long handle, int slot, float x, float y,
                                             boolean down);

    /** Accelerometer in m/s^2, delivered to the guest's bouya.sensors port. */
    public static native boolean nativeSensor(long handle, float x, float y, float z);

    public static native String nativeVersion();
}
