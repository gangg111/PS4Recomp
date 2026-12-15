// SPDX-License-Identifier: GPL-2.0-or-later
package org.ps4recomp.host;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.os.LocaleList;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.Spinner;
import android.widget.TextView;

import java.io.File;

/**
 * The game's activity: a full-screen surface for the Vulkan GPU backend and the Java side of the
 * Android host layer (pkg/runtime/android/host/ps4_android_host.c). The title is
 * libps4title.so; its main() starts on the first surface. Game data is read from
 * &lt;external files dir&gt;/game, saves and settings go to the app's internal files dir.
 */
public final class GameActivity extends Activity implements SurfaceHolder.Callback {
    static {
        System.loadLibrary("ps4title");
    }

    private static native void nativeStart(Activity activity, android.view.Surface surface, String appDir,
                                           String dataDir, String[] locales);
    private static native void nativeSurfaceLost();
    private static native void nativeSettingsChosen(int lang, boolean pro, boolean vibration, boolean remember);
    private static native void nativeNoticeClosed();
    private static native boolean nativeKey(int keyCode, boolean down, int metaState);

    private boolean started;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().getAttributes().layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        setContentView(view);
        hideSystemBars();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    private void hideSystemBars() {
        WindowInsetsController c = getWindow().getInsetsController();
        if (c == null) return;
        c.hide(WindowInsets.Type.systemBars());
        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        if (started) return;
        started = true;
        File external = getExternalFilesDir(null);
        File game = new File(external != null ? external : getFilesDir(), "game");
        String[] locales = LocaleList.getDefault().toLanguageTags().split(",");
        nativeStart(this, holder.getSurface(), game.getAbsolutePath(), getFilesDir().getAbsolutePath(), locales);
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        if (started) nativeSurfaceLost();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        InputDevice device = event.getDevice();
        boolean keyboard = device != null && (device.getSources() & InputDevice.SOURCE_KEYBOARD) != 0 &&
                device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC;
        int action = event.getAction();
        if (keyboard && (action == KeyEvent.ACTION_DOWN || action == KeyEvent.ACTION_UP) &&
                nativeKey(event.getKeyCode(), action == KeyEvent.ACTION_DOWN, event.getMetaState())) {
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    /** The startup settings window (ps4_host_startup_settings); called from a native thread. */
    void showStartupSettings(String title, String language, String pro, String vibration, String remember, String ok,
                             String[] langNames, int[] langCodes, int lang, boolean proOn, boolean vibrationOn,
                             boolean langLocked, boolean proLocked, boolean vibrationLocked, boolean rtl) {
        runOnUiThread(() -> {
            LinearLayout form = new LinearLayout(this);
            form.setOrientation(LinearLayout.VERTICAL);
            int pad = (int) (20 * getResources().getDisplayMetrics().density);
            form.setPadding(pad, pad / 2, pad, 0);
            if (rtl) form.setLayoutDirection(View.LAYOUT_DIRECTION_RTL);

            TextView langLabel = new TextView(this);
            langLabel.setText(language);
            form.addView(langLabel);
            Spinner langs = new Spinner(this);
            ArrayAdapter<String> adapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, langNames);
            adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
            langs.setAdapter(adapter);
            for (int i = 0; i < langCodes.length; i++) {
                if (langCodes[i] == lang) langs.setSelection(i);
            }
            langs.setEnabled(!langLocked);
            langs.setContentDescription(language);
            form.addView(langs);

            CheckBox proBox = checkbox(pro, proOn, proLocked);
            CheckBox vibrationBox = checkbox(vibration, vibrationOn, vibrationLocked);
            CheckBox rememberBox = checkbox(remember, true, false);
            form.addView(proBox);
            form.addView(vibrationBox);
            form.addView(rememberBox);

            new AlertDialog.Builder(this)
                    .setTitle(title)
                    .setView(form)
                    .setCancelable(false)
                    .setPositiveButton(ok, (d, w) -> nativeSettingsChosen(
                            langCodes[langs.getSelectedItemPosition()], proBox.isChecked(),
                            vibrationBox.isChecked(), rememberBox.isChecked()))
                    .show();
        });
    }

    private CheckBox checkbox(String text, boolean on, boolean locked) {
        CheckBox b = new CheckBox(this);
        b.setText(text);
        b.setChecked(on);
        b.setEnabled(!locked);
        return b;
    }

    /** A message with an OK button; called from a native thread, which waits until it is closed. */
    void showNotice(String message, String ok) {
        runOnUiThread(() -> new AlertDialog.Builder(this)
                .setMessage(message)
                .setCancelable(false)
                .setPositiveButton(ok, (d, w) -> nativeNoticeClosed())
                .show());
    }
}
