package com.example.port;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.Surface;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;

import com.example.port.launcher.Launch;
import port.app.FpsCounter;
import port.app.FpsOverlay;
import port.app.SystemInfo;

/** The game's activity: the launcher starts it with the chosen renderer and folders (Launch), it loads the native
 *  library (the lifted game and the Win32 host), hands it the surface and the userdata folder, and reports the
 *  game's state back to the launcher. A starting point: add the game's controls, settings and text input here
 *  (see the Arkham City port's GameActivity for a full one). */
public final class GameActivity extends Activity implements SurfaceHolder.Callback {
    /* The host's entry points (android-win32-d3d9-host, host/android_main.c); PORT_JNI in port_game.h must name
       this package and class. */
    static native void nativeSurface(Surface surface);
    static native int nativeConfigure(int fps, int queryWaitUs, int precacheWaitUs, boolean benchmark);
    static native int nativeStart(String userdata, String renderer, boolean fixedSeed, int renderWidth, int renderHeight, int executionMode);
    static native int nativeStatus();
    static native void nativePause(boolean paused);
    static native void nativeKey(int vk, boolean down);
    static native boolean nativeGamepad(boolean present, int buttons, int leftTrigger, int rightTrigger,
                                        int leftX, int leftY, int rightX, int rightY);
    static native long nativeFrameTimes(int[] intervalsUs);
    static native String nativeGpuStrings();

    private final Handler handler = new Handler();
    private Launch launch;
    private FrameLayout root;
    private TextView status;
    private FpsOverlay fpsOverlay;
    private boolean surfaceReady, started;
    private int displayWidth, displayHeight;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        root = new FrameLayout(this);
        SurfaceView surface = new SurfaceView(this);
        surface.getHolder().addCallback(this);
        root.addView(surface, new FrameLayout.LayoutParams(-1, -1));
        status = new TextView(this);
        status.setTextColor(0xFFFFFFFF);
        status.setGravity(Gravity.CENTER);
        root.addView(status, new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);

        System.loadLibrary(PortConfig.LIBRARY);
        try {
            launch = Launch.attach(this);   /* before native code: PORT_* in the process environment */
        } catch (RuntimeException noLauncher) {
            android.util.Log.w(PortConfig.LOG_TAG, "launcher: " + noLauncher);
        }
        status.setText(say("Loading…", "Загрузка…", "Wird geladen…", "Wczytywanie…"));
        try {
            PortCrypto.init(getExternalFilesDir(null));
        } catch (IOException error) {
            refuse(say("Game storage: ", "Хранилище игры: ", "Speicher des Spiels: ", "Pamięć gry: ") + error.getMessage());
            return;
        }
        SystemInfo.gpuStrings = GameActivity::nativeGpuStrings;
    }

    private void startIfReady() {
        if (started || !surfaceReady || displayWidth == 0) return;
        File userdata = new File(getExternalFilesDir(null), "userdata");
        if (!userdata.isDirectory() && !userdata.mkdirs()) {
            refuse(say("Could not create ", "Не удалось создать ", "Konnte nicht angelegt werden: ", "Nie udało się utworzyć ") + userdata);
            return;
        }
        String renderer = launch != null && launch.renderer() != null ? launch.renderer() : "gles";
        int error = nativeConfigure(60, getIntent().getIntExtra("queryWaitUs", 0), getIntent().getIntExtra("precacheWaitUs", 50), false);
        if (error == 0) error = nativeStart(userdata.getAbsolutePath(), renderer, false, displayWidth, displayHeight, 0);
        if (error != 0) {
            refuse(say("Could not start the game thread: ", "Не удалось запустить игровой поток: ",
                "Der Spiel-Thread konnte nicht gestartet werden: ", "Nie udało się uruchomić wątku gry: ") + error);
            return;
        }
        started = true;
        if (launch != null) launch.starting();
        int counter = FpsCounter.mode(android.system.Os.getenv("PORT_OPTION_FPS_COUNTER"), FpsCounter.OFF);
        if (counter != FpsCounter.OFF) {
            float scale = FpsCounter.hudScale(getResources().getDisplayMetrics().density);
            if (counter == FpsCounter.FRAME_RATE) fpsOverlay = FpsOverlay.frameRateOnly(this, scale, GameActivity::nativeFrameTimes);
            else fpsOverlay = new FpsOverlay(this, scale, GameActivity::nativeFrameTimes, counter == FpsCounter.SYSTEM
                ? new SystemInfo(this, renderer, displayWidth, displayHeight, 60,
                    getDisplay() != null ? getDisplay().getRefreshRate() : 0) : null);
            root.addView(fpsOverlay, 1, new FrameLayout.LayoutParams(-1, -1));
            fpsOverlay.start();
        }
        handler.post(progress);
    }

    /** The game's state twice a second: Integer.MAX_VALUE once a frame was shown, MIN_VALUE while it runs
     *  without one, else its exit code. */
    private final Runnable progress = new Runnable() {
        @Override public void run() {
            int result = nativeStatus();
            if (result == Integer.MAX_VALUE) {
                status.setVisibility(View.GONE);
                if (launch != null) launch.firstFrame(root);
            } else if (result != Integer.MIN_VALUE) {
                if (launch != null) launch.exited(result);
                status.setText(String.format(java.util.Locale.ROOT, say("The game stopped: code %d. Log: userdata/%s",
                    "Игра остановилась: код %d. Журнал: userdata/%s", "Das Spiel wurde beendet: Code %d. Protokoll: userdata/%s",
                    "Gra zatrzymała się: kod %d. Dziennik: userdata/%s"), result, PortConfig.LOG_FILE));
                status.setVisibility(View.VISIBLE);
                return;
            }
            handler.postDelayed(this, 500);
        }
    };

    /** A message in the launcher's language (the device's without the launcher). */
    private String say(String english, String russian, String german, String polish) {
        String language = launch != null ? launch.language() : java.util.Locale.getDefault().getLanguage();
        switch (language) {
            case "ru": case "uk": case "be": return russian;
            case "de": return german;
            case "pl": return polish;
            default: return english;
        }
    }

    private void refuse(String message) {
        if (launch != null) launch.failed(message);
        status.setText(message);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) { nativeSurface(holder.getSurface()); surfaceReady = true; startIfReady(); }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        displayWidth = width;
        displayHeight = height;
        nativeSurface(holder.getSurface());
        startIfReady();
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { surfaceReady = false; nativeSurface(null); }
    @Override protected void onResume() { super.onResume(); nativePause(false); if (fpsOverlay != null) fpsOverlay.start(); }
    @Override protected void onPause() { if (fpsOverlay != null) fpsOverlay.stop(); nativePause(true); super.onPause(); }
    @Override protected void onDestroy() { handler.removeCallbacks(progress); super.onDestroy(); }

    /** Keyboard keys go to the game as Windows virtual-key codes; extend the map (and add gamepad handling through
     *  nativeGamepad) as the game needs. */
    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int vk = virtualKey(event.getKeyCode());
        if (vk != 0 && started) {
            nativeKey(vk, event.getAction() == KeyEvent.ACTION_DOWN);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    private static int virtualKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_ESCAPE: case KeyEvent.KEYCODE_BACK: return 0x1B;
            case KeyEvent.KEYCODE_ENTER: return 0x0D;
            case KeyEvent.KEYCODE_SPACE: return 0x20;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
            case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
            default:
                if (keyCode >= KeyEvent.KEYCODE_A && keyCode <= KeyEvent.KEYCODE_Z) return 'A' + keyCode - KeyEvent.KEYCODE_A;
                if (keyCode >= KeyEvent.KEYCODE_0 && keyCode <= KeyEvent.KEYCODE_9) return '0' + keyCode - KeyEvent.KEYCODE_0;
                return 0;
        }
    }
}
