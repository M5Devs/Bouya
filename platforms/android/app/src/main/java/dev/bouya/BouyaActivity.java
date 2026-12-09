package dev.bouya;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;

/**
 * Hosts one emulator session.
 *
 * <p>The activity owns nothing but the surface and the input plumbing: the
 * machine, the frame callback and the GLES presentation all run in native code.
 */
public final class BouyaActivity extends Activity
        implements SurfaceHolder.Callback, View.OnTouchListener {

    private static final String TAG = "Bouya";

    private long handle;
    private SurfaceView surfaceView;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        surfaceView.setOnTouchListener(this);
        surfaceView.setFocusable(true);
        surfaceView.setFocusableInTouchMode(true);
        setContentView(surfaceView);

        String[] args = getIntent().getStringArrayExtra("bouya.args");
        if (args == null) {
            args = defaultArgs();
        }
        handle = BouyaNative.nativeCreate(args);
        if (handle == 0) {
            Log.e(TAG, "core creation failed");
            finish();
        }
        Log.i(TAG, "bouya-core " + BouyaNative.nativeVersion());
    }

    private static String[] defaultArgs() {
        return new String[] {
            "-M", "q35",
            "-accel", "tcg",
            "-smp", "2",
            "-m", "1024",
            "-display", "none",
            "-device", "virtio-gpu-pci",
            "-device", "virtio-snd-pci",
            "-nic", "user,model=virtio-net-pci",
            "-virtfs", "local,path=/sdcard/bouya,mount_tag=host0,security_model=none",
        };
    }

    @Override
    protected void onDestroy() {
        if (handle != 0) {
            BouyaNative.nativeStop(handle);
            BouyaNative.nativeDestroy(handle);
            handle = 0;
        }
        super.onDestroy();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        attach(holder.getSurface(), holder.getSurfaceFrame().width(),
               holder.getSurfaceFrame().height());
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        attach(holder.getSurface(), width, height);
        if (handle != 0 && !BouyaNative.nativeStart(handle)) {
            Log.e(TAG, "start failed: " + BouyaNative.nativeLastError(handle));
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        if (handle != 0) {
            BouyaNative.nativeStop(handle);
            BouyaNative.nativeSetSurface(handle, null, 0, 0);
        }
    }

    private void attach(Surface surface, int width, int height) {
        if (handle == 0) {
            return;
        }
        if (!BouyaNative.nativeSetSurface(handle, surface, width, height)) {
            Log.e(TAG, "surface attach failed: " + BouyaNative.nativeLastError(handle));
        }
    }

    @Override
    public boolean onTouch(View view, MotionEvent event) {
        if (handle == 0) {
            return false;
        }
        int action = event.getActionMasked();
        float x = event.getX();
        float y = event.getY();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
            case MotionEvent.ACTION_MOVE:
                BouyaNative.nativeTouch(handle, 0, x, y, true);
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL:
                BouyaNative.nativeTouch(handle, 0, x, y, false);
                return true;
            default:
                return false;
        }
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        int linux = KeyEvent.keyCodeToLinuxKeycode(keyCode);
        if (handle != 0 && linux != 0) {
            BouyaNative.nativeKey(handle, linux, true);
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        int linux = KeyEvent.keyCodeToLinuxKeycode(keyCode);
        if (handle != 0 && linux != 0) {
            BouyaNative.nativeKey(handle, linux, false);
        }
        return super.onKeyUp(keyCode, event);
    }
}
