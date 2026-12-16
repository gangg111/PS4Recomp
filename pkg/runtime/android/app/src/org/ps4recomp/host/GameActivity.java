// SPDX-License-Identifier: GPL-2.0-or-later
package org.ps4recomp.host;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.os.Build;
import android.os.Bundle;
import android.os.LocaleList;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.window.OnBackInvokedDispatcher;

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
    /** Frames the game has flipped so far (sceVideoOutSubmitFlip and GPU flips). */
    static native long nativeFlipCount();
    private static native void nativeSettingsChosen(int lang, boolean pro, boolean vibration, boolean remember);
    private static native void nativeNoticeClosed();
    private static native boolean nativeKey(int keyCode, boolean down, int metaState);
    private static native boolean nativePanelButton(int kind, int serial, int action, int selected);
    private static native void nativePanelEdit(int kind, int serial, String text, int caret);
    private static native void nativePanelCaret(int kind, int serial, int caret);

    private static final int PANEL_KINDS = 9; // ps4_android_ui.c KIND_COUNT
    private static final int EDIT_FIELD = 1, EDIT_MULTILINE = 2, EDIT_PASSWORD = 4;

    private boolean started;
    private FrameLayout root;
    private Gamepads gamepads;
    private TouchPad touchPad;
    private GameMenu menu;
    private Object menuBack;   // the OnBackInvokedCallback while the menu is open (API 33+)
    private final Panel[] panels = new Panel[PANEL_KINDS];
    private StoreIcon storeIcon;
    private int storeIconPos, storeIconLayout;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().getAttributes().layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        root = new FrameLayout(this);
        root.addView(view, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        touchPad = new TouchPad(this, this::openControlsMenu);
        root.addView(touchPad, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        menu = new GameMenu(this);
        root.addView(menu, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);
        gamepads = new Gamepads(this);
        menu.padGlyph = () -> gamepads.any() ? 2 : 0;
        root.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            if (storeIcon != null && (r - l != or - ol || b - t != ob - ot)) v.post(this::placeStoreIcon);
        });
        hideSystemBars();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
        else {
            gamepads.release();
            touchPad.releaseAll();
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        gamepads.listen(true);
    }

    @Override
    protected void onPause() {
        super.onPause();
        gamepads.listen(false);
        gamepads.release();
        touchPad.releaseAll();
    }

    // ---- The on-screen controls' menu (GameMenu) ----

    private static final String[] SHOW_NAMES = {"Until a controller is used", "Always", "Never"};

    private void openControlsMenu() {
        touchPad.releaseAll();
        gamepads.release();
        GameMenu.Screen screen = new GameMenu.Screen("Touch controls");
        screen.add("Edit layout").activate = () -> { menu.close(); touchPad.startEditing(); };
        GameMenu.Item show = screen.add("Show controls");
        show.value = () -> SHOW_NAMES[touchPad.showMode()];
        show.left = () -> touchPad.setShowMode((touchPad.showMode() + SHOW_NAMES.length - 1) % SHOW_NAMES.length);
        show.right = () -> touchPad.setShowMode((touchPad.showMode() + 1) % SHOW_NAMES.length);
        GameMenu.Item opacity = screen.add("Opacity");
        opacity.amount = () -> (touchPad.opacity() - .2f) / .8f;
        opacity.setAmount = v -> touchPad.setOpacity(.2f + .8f * Math.max(0f, Math.min(1f, v)));
        opacity.value = () -> Math.round(touchPad.opacity() * 100) + "%";
        GameMenu.Item haptics = screen.add("Vibrate on press");
        haptics.value = () -> touchPad.haptics() ? "On" : "Off";
        haptics.left = haptics.right = () -> touchPad.setHaptics(!touchPad.haptics());
        GameMenu.Item fps = screen.add("Frame rate");
        fps.value = () -> touchPad.showFps() ? "On" : "Off";
        fps.left = fps.right = () -> touchPad.setShowFps(!touchPad.showFps());
        screen.buttons = new String[]{"Back"};
        screen.pressed = b -> menu.close();
        menu.open(screen, this::controlsMenuClosed);
        if (Build.VERSION.SDK_INT >= 33) {
            android.window.OnBackInvokedCallback back = () -> menu.pad(GameMenu.PAD_BACK);
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, back);
            menuBack = back;
        }
    }

    private void controlsMenuClosed() {
        if (Build.VERSION.SDK_INT >= 33 && menuBack != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback((android.window.OnBackInvokedCallback) menuBack);
        }
        menuBack = null;
    }

    /** A controller's key while the menu is open: the d-pad moves, Cross accepts, Circle goes back. */
    private boolean menuKey(KeyEvent event) {
        if (event.getAction() != KeyEvent.ACTION_DOWN) return true;
        switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP: menu.pad(GameMenu.PAD_UP); break;
            case KeyEvent.KEYCODE_DPAD_DOWN: menu.pad(GameMenu.PAD_DOWN); break;
            case KeyEvent.KEYCODE_DPAD_LEFT: menu.pad(GameMenu.PAD_LEFT); break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: menu.pad(GameMenu.PAD_RIGHT); break;
            case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: menu.pad(GameMenu.PAD_ACCEPT); break;
            case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_BACK: menu.pad(GameMenu.PAD_BACK); break;
            default: break;
        }
        return true;
    }

    /** Whether a system dialog is open: controllers then drive it, not the game. */
    private boolean panelOpen() {
        for (Panel p : panels) if (p != null) return true;
        return false;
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
        boolean controller = Gamepads.fromController(event.getSource(), device);
        if (menu.isOpen() && (controller || event.getKeyCode() == KeyEvent.KEYCODE_BACK)) return menuKey(event);
        if (!panelOpen() && controller && gamepads.key(event)) {
            if (gamepads.takeUsed()) touchPad.gamepadUsed();
            return true;
        }
        boolean keyboard = device != null && (device.getSources() & InputDevice.SOURCE_KEYBOARD) != 0 &&
                device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC;
        int action = event.getAction();
        if (keyboard && (action == KeyEvent.ACTION_DOWN || action == KeyEvent.ACTION_UP) &&
                nativeKey(event.getKeyCode(), action == KeyEvent.ACTION_DOWN, event.getMetaState())) {
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        // While the menu is open a controller's hat is left to the system, which turns it into d-pad keys.
        if (!menu.isOpen() && !panelOpen() && Gamepads.fromController(event.getSource(), event.getDevice()) &&
                gamepads.motion(event)) {
            if (gamepads.takeUsed()) touchPad.gamepadUsed();
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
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

    // ---- System dialogs (pkg/runtime/android/host/ps4_android_ui.c) ----
    //
    // A panel is a non-modal window over the game: a title, a text, an optional image, progress
    // bar, text field and note line, and a row of buttons. The game keeps running behind it. One
    // panel per dialog kind; native code is called with the dialog's serial and the pressed
    // button's action, and answers whether the panel closes.

    private int dp(float v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    /** An EditText that reports caret moves. */
    private static final class CaretEditText extends EditText {
        Runnable onCaret;

        CaretEditText(Context c) {
            super(c);
        }

        @Override
        protected void onSelectionChanged(int start, int end) {
            super.onSelectionChanged(start, end);
            if (onCaret != null) onCaret.run();
        }
    }

    private final class Panel {
        final int kind, serial;
        AlertDialog dialog;
        TextView text, note;
        ProgressBar progress;
        CaretEditText edit;
        boolean programmatic; // a change made by the game, not by the player
        boolean closed;
        int selected = -1; // the chosen item of the panel's list

        Panel(int kind, int serial) {
            this.kind = kind;
            this.serial = serial;
        }

        void press(int action) {
            if (closed) return;
            if (nativePanelButton(kind, serial, action, selected) && panels[kind] == this) close();
        }

        void close() {
            closed = true;
            if (panels[kind] == this) panels[kind] = null;
            dialog.dismiss();
        }
    }

    /** Shows a panel; called from a native thread. */
    void showPanel(int kind, int serial, String title, String text, String[] buttons, boolean[] enabled, int[] actions,
                   int focus, int back, int progress, byte[] image, int edit, String editText, String hint,
                   int maxLength, int caret, String[] items, int selected) {
        runOnUiThread(() -> {
            Panel old = panels[kind];
            if (old != null) old.close(); // a panel the game left open
            Panel p = new Panel(kind, serial);
            panels[kind] = p;

            LinearLayout body = new LinearLayout(this);
            body.setOrientation(LinearLayout.VERTICAL);
            int pad = dp(20);
            body.setPadding(pad, dp(8), pad, dp(8));
            if (image != null) {
                Bitmap bmp = BitmapFactory.decodeByteArray(image, 0, image.length);
                if (bmp != null) {
                    ImageView iv = new ImageView(this);
                    iv.setImageBitmap(bmp);
                    iv.setAdjustViewBounds(true);
                    iv.setMaxHeight(dp(120));
                    body.addView(iv);
                }
            }
            p.text = new TextView(this);
            p.text.setText(text);
            p.text.setTextIsSelectable(true);
            body.addView(p.text);
            if (items != null && items.length > 0) {
                RadioGroup group = new RadioGroup(this);
                for (int i = 0; i < items.length; i++) {
                    RadioButton item = new RadioButton(this);
                    item.setId(View.generateViewId());
                    item.setText(items[i]);
                    group.addView(item);
                    if (i == selected) {
                        group.check(item.getId());
                        p.selected = i;
                    }
                }
                group.setOnCheckedChangeListener((g, id) -> p.selected = g.indexOfChild(g.findViewById(id)));
                body.addView(group);
            }
            if (progress >= 0) {
                p.progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
                p.progress.setMax(100);
                p.progress.setProgress(progress);
                body.addView(p.progress);
            }
            Button[] row = new Button[buttons.length];
            if ((edit & EDIT_FIELD) != 0) {
                p.edit = new CaretEditText(this);
                int type = InputType.TYPE_CLASS_TEXT;
                if ((edit & EDIT_MULTILINE) != 0) {
                    type |= InputType.TYPE_TEXT_FLAG_MULTI_LINE;
                    p.edit.setMinLines(3);
                    p.edit.setGravity(Gravity.TOP | Gravity.START);
                }
                if ((edit & EDIT_PASSWORD) != 0) type |= InputType.TYPE_TEXT_VARIATION_PASSWORD;
                p.edit.setInputType(type);
                if (maxLength > 0) p.edit.setFilters(new InputFilter[] {new InputFilter.LengthFilter(maxLength)});
                p.edit.setHint(hint);
                p.edit.setText(editText);
                p.edit.setSelection(Math.min(caret, p.edit.length()));
                if (focus >= 0 && (edit & EDIT_MULTILINE) == 0) {
                    p.edit.setImeOptions(EditorInfo.IME_ACTION_DONE);
                    p.edit.setImeActionLabel(buttons[focus], EditorInfo.IME_ACTION_DONE);
                    p.edit.setOnEditorActionListener((v, id, ev) -> {
                        if (row[focus].isEnabled()) row[focus].performClick();
                        return true;
                    });
                }
                p.edit.addTextChangedListener(new TextWatcher() {
                    @Override
                    public void beforeTextChanged(CharSequence s, int start, int count, int after) {}

                    @Override
                    public void onTextChanged(CharSequence s, int start, int before, int count) {}

                    @Override
                    public void afterTextChanged(Editable s) {
                        if (p.closed || p.programmatic) return;
                        nativePanelEdit(kind, serial, s.toString(), p.edit.getSelectionEnd());
                    }
                });
                // Typing moves the caret as well; looking at it after the pending text change keeps
                // those from counting as caret moves.
                p.edit.onCaret = () -> p.edit.post(() -> {
                    if (!p.closed && !p.programmatic) nativePanelCaret(kind, serial, p.edit.getSelectionEnd());
                });
                body.addView(p.edit);
            }
            p.note = new TextView(this);
            p.note.setTextColor(Color.rgb(0xE5, 0x39, 0x35));
            p.note.setVisibility(View.GONE);
            body.addView(p.note);

            LinearLayout buttonRow = new LinearLayout(this);
            buttonRow.setGravity(Gravity.END);
            for (int i = 0; i < buttons.length; i++) {
                Button b = new Button(this, null, android.R.attr.buttonBarButtonStyle);
                b.setText(buttons[i]);
                b.setEnabled(enabled[i]);
                int action = actions[i];
                b.setOnClickListener(v -> p.press(action));
                row[i] = b;
                buttonRow.addView(b);
            }
            body.addView(buttonRow);

            ScrollView scroll = new ScrollView(this);
            scroll.addView(body);
            p.dialog = new AlertDialog.Builder(this).setTitle(title).setView(scroll).setCancelable(false).create();
            Runnable onBack = () -> {
                if (back >= 0 && row[back].isEnabled()) row[back].performClick();
            };
            if (Build.VERSION.SDK_INT >= 33) {
                p.dialog.getOnBackInvokedDispatcher()
                        .registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, onBack::run);
            } else {
                p.dialog.setOnKeyListener((d, key, ev) -> {
                    if (key != KeyEvent.KEYCODE_BACK) return false;
                    if (ev.getAction() == KeyEvent.ACTION_UP) onBack.run();
                    return true;
                });
            }
            Window w = p.dialog.getWindow();
            if (w != null) {
                // Non-modal: touches outside the panel reach the game.
                w.addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL);
                if (p.edit != null) w.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
            }
            p.dialog.show();
            if (p.edit != null) {
                p.edit.requestFocus();
            } else if (focus >= 0) {
                row[focus].requestFocus();
            }
        });
    }

    /** The game closed the dialog; called from a native thread. */
    void dismissPanel(int kind) {
        runOnUiThread(() -> {
            Panel p = panels[kind];
            if (p != null) p.close();
        });
    }

    private void withPanel(int kind, int serial, java.util.function.Consumer<Panel> f) {
        runOnUiThread(() -> {
            Panel p = panels[kind];
            if (p != null && p.serial == serial && !p.closed) f.accept(p);
        });
    }

    void setPanelText(int kind, int serial, String text) {
        withPanel(kind, serial, p -> p.text.setText(text));
    }

    void setPanelNote(int kind, int serial, String note) {
        withPanel(kind, serial, p -> {
            p.note.setText(note);
            p.note.setVisibility(note.isEmpty() ? View.GONE : View.VISIBLE);
        });
    }

    void setPanelProgress(int kind, int serial, int value) {
        withPanel(kind, serial, p -> {
            if (p.progress != null) p.progress.setProgress(value);
        });
    }

    /** The game set the text (null: unchanged) and the caret; not reported back. */
    void setPanelEdit(int kind, int serial, String text, int caret) {
        withPanel(kind, serial, p -> {
            if (p.edit == null) return;
            p.programmatic = true;
            if (text != null) p.edit.setText(text);
            p.edit.setSelection(Math.min(caret, p.edit.length()));
            p.programmatic = false;
        });
    }

    // ---- Store icon (ps4_np_commerce_ui_icon) ----

    /** A 52 dp rounded badge with a shopping bag, near the bottom edge of the game view. */
    private static final class StoreIcon extends View {
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), stroke = new Paint(Paint.ANTI_ALIAS_FLAG),
                bag = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF r = new RectF();
        private final Path handle = new Path();

        StoreIcon(Context c) {
            super(c);
            fill.setColor(Color.argb(230, 0, 55, 145));
            stroke.setColor(Color.argb(210, 255, 255, 255));
            stroke.setStyle(Paint.Style.STROKE);
            bag.setColor(Color.WHITE);
            line.setColor(Color.WHITE);
            line.setStyle(Paint.Style.STROKE);
        }

        @Override
        protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), d = getResources().getDisplayMetrics().density;
            stroke.setStrokeWidth(2 * d);
            r.set(d, d, w - d, h - d);
            c.drawRoundRect(r, 10 * d, 10 * d, fill);
            c.drawRoundRect(r, 10 * d, 10 * d, stroke);
            // The bag: a body with rounded bottom corners and a handle over it.
            float bw = w * 0.42f, bh = h * 0.36f, left = (w - bw) / 2, top = h * 0.40f;
            r.set(left, top, left + bw, top + bh);
            c.drawRoundRect(r, 3 * d, 3 * d, bag);
            line.setStrokeWidth(2.2f * d);
            handle.reset();
            r.set(left + bw * 0.22f, top - bh * 0.42f, left + bw * 0.78f, top + bh * 0.42f);
            handle.addArc(r, 180, 180);
            c.drawPath(handle, line);
        }
    }

    /** Shows or hides the store icon; called from a native thread. */
    void storeIcon(boolean shown, int pos, int layout) {
        runOnUiThread(() -> {
            if (!shown) {
                if (storeIcon != null) root.removeView(storeIcon);
                storeIcon = null;
                return;
            }
            storeIconPos = pos;
            storeIconLayout = layout;
            if (storeIcon == null) {
                storeIcon = new StoreIcon(this);
                storeIcon.setClickable(false);
                root.addView(storeIcon);
            }
            placeStoreIcon();
        });
    }

    /** Places the icon over the game view; it follows the view's size (folding, unfolding). */
    private void placeStoreIcon() {
        if (storeIcon == null) return;
        final int pos = storeIconPos, layout = storeIconLayout;
        {
            // The safe-area scale of the layout: FIXED_90 0.90, FOLLOW_SAFE_AREA 0.95, DEFAULT 1.
            float scale = layout == 2 ? 0.90f : layout == 1 ? 0.95f : 1f;
            int size = dp(52), padPx = dp(16);
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(size, size);
            int insetX = Math.round(root.getWidth() * (1 - scale) / 2);
            int insetY = Math.round(root.getHeight() * (1 - scale) / 2);
            lp.gravity = Gravity.BOTTOM | (pos == 1 ? Gravity.START : pos == 2 ? Gravity.END : Gravity.CENTER_HORIZONTAL);
            lp.leftMargin = pos == 1 ? insetX + padPx : 0;
            lp.rightMargin = pos == 2 ? insetX + padPx : 0;
            lp.bottomMargin = insetY + padPx;
            storeIcon.setLayoutParams(lp);
        }
    }

    // ---- Camera permission (ps4_android_camera.c) ----

    private static final int CAMERA_REQUEST = 1;
    private final Object cameraLock = new Object();
    private Boolean cameraAnswer;

    /** Whether the game may use the camera; asks the player once. Called from a native thread. */
    boolean cameraPermission() throws InterruptedException {
        if (checkSelfPermission(android.Manifest.permission.CAMERA) == android.content.pm.PackageManager.PERMISSION_GRANTED) {
            return true;
        }
        synchronized (cameraLock) {
            cameraAnswer = null;
            runOnUiThread(() -> requestPermissions(new String[] {android.Manifest.permission.CAMERA}, CAMERA_REQUEST));
            while (cameraAnswer == null) cameraLock.wait();
            return cameraAnswer;
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(requestCode, permissions, results);
        if (requestCode != CAMERA_REQUEST) return;
        synchronized (cameraLock) {
            cameraAnswer = results.length > 0 && results[0] == android.content.pm.PackageManager.PERMISSION_GRANTED;
            cameraLock.notifyAll();
        }
    }
}
