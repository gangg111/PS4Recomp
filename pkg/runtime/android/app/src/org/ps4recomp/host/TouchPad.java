// SPDX-License-Identifier: GPL-2.0-or-later
package org.ps4recomp.host;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.Map;

/**
 * The on-screen controls of a PlayStation 4 pad: both sticks, the d-pad, the four face buttons, L1 L2 R1 R2,
 * L3 R3, Options and the touch pad click, plus a button that opens the controls' menu (GameMenu). Drawn,
 * touched and edited as the author's Need for Speed: Most Wanted Android port does (RacingControlsView):
 * round icon buttons, each finger tracked on its own, a layout editor with a grid and a panel in the style
 * of the game menus, positions saved as distances from the nearest edge so a control keeps its spot on the
 * folded and the unfolded screen.
 *
 * The controls produce one pad state, sent to the native pad on every change
 * (Gamepads.nativeScreenControls): the pad core merges it like the keyboard, so a controller keeps the
 * pad. A finger between two neighbouring face buttons (or d-pad arrows) holds both; fingers on buttons
 * slide from one to the next; a stick belongs to the finger that took it until it lifts.
 */
final class TouchPad extends View {
    private static final int ROUND = 0, RECT = 1, STICK = 2, TOUCH_PAD = 3, MENU = 4;
    private static final int ACCENT = 0xFFFF9A32;

    /** Show the controls: 0 until a controller is used (a touch brings them back), 1 always, 2 never
     *  (only the menu button stays). */
    static final int SHOW_AUTO = 0, SHOW_ALWAYS = 1, SHOW_NEVER = 2;

    private static final class Control {
        final String id, icon;
        final int shape, bits;
        final String group;            // neighbours that a finger between them holds together: "face", "dpad"
        final RectF area = new RectF(), original = new RectF(), home = new RectF();
        int held;
        boolean hidden;
        float sx, sy;                  // a stick's deflection, -1..1, y down
        Control(String id, int shape, String icon, int bits, String group) {
            this.id = id; this.shape = shape; this.icon = icon; this.bits = bits; this.group = group;
        }
    }
    /** What a finger holds: a control, and a neighbour when it lies between two. */
    private static final class Finger { Control a, b; }

    private final Runnable openMenu;
    private final SharedPreferences prefs;
    private final ArrayList<Control> controls = new ArrayList<>();
    private final HashMap<Integer, Finger> fingers = new HashMap<>();
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private float scale = 1;
    private boolean editing, hiddenByGamepad;
    private int showMode;
    private boolean haptics;
    // The frame rate readout: game frames (flips) a second, measured over half a second.
    private boolean showFps;
    private int fps = -1;
    private long fpsFlips, fpsTime;
    private final Runnable fpsTick = this::measureFps;
    // The state last sent to the pad.
    private int sentBits = -1;
    private float sentLx, sentLy, sentRx, sentRy;

    TouchPad(Context context, Runnable openMenu) {
        super(context);
        this.openMenu = openMenu;
        prefs = context.getSharedPreferences("touch_controls_v1", Context.MODE_PRIVATE);
        showMode = prefs.getInt("show", SHOW_AUTO);
        haptics = prefs.getBoolean("haptics", true);
        showFps = prefs.getBoolean("fps", true);
        setAlpha(prefs.getFloat("opacity", 1f));
        setContentDescription("Game controls");
        setHapticFeedbackEnabled(true);
        line.setStyle(Paint.Style.STROKE);
        line.setStrokeCap(Paint.Cap.ROUND);
        line.setStrokeJoin(Paint.Join.ROUND);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(GameMenu.font(context, true));
    }

    // ---- Settings ----------------------------------------------------------------------------------------

    int showMode() { return showMode; }
    void setShowMode(int mode) {
        showMode = mode;
        prefs.edit().putInt("show", mode).apply();
        hiddenByGamepad = false;
        releaseAll();
        invalidate();
    }
    float opacity() { return getAlpha(); }
    void setOpacity(float value) {
        float v = Math.max(.2f, Math.min(1f, value));
        setAlpha(v);
        prefs.edit().putFloat("opacity", v).apply();
    }
    boolean haptics() { return haptics; }
    void setHaptics(boolean on) { haptics = on; prefs.edit().putBoolean("haptics", on).apply(); }
    boolean showFps() { return showFps; }
    void setShowFps(boolean on) {
        showFps = on;
        prefs.edit().putBoolean("fps", on).apply();
        removeCallbacks(fpsTick);
        fps = -1;
        if (on && isAttachedToWindow()) measureFps();
        invalidate();
    }

    // ---- Frame rate ----------------------------------------------------------------------------------------

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        if (showFps) measureFps();
    }

    @Override protected void onDetachedFromWindow() {
        removeCallbacks(fpsTick);
        super.onDetachedFromWindow();
    }

    private void measureFps() {
        long flips = GameActivity.nativeFlipCount(), now = android.os.SystemClock.elapsedRealtimeNanos();
        if (fpsTime != 0 && now > fpsTime) {
            int value = Math.round((flips - fpsFlips) * 1e9f / (now - fpsTime));
            if (value != fps) { fps = value; invalidate(); }
        }
        fpsFlips = flips;
        fpsTime = now;
        postDelayed(fpsTick, 500);
    }

    /** A controller was used: in the automatic mode the controls make way until the screen is touched. */
    void gamepadUsed() {
        if (showMode != SHOW_AUTO || hiddenByGamepad || editing) return;
        releaseAll();
        hiddenByGamepad = true;
        invalidate();
    }

    void startEditing() { releaseAll(); editing = true; selected = null; invalidate(); }
    boolean isEditing() { return editing; }

    // ---- Layout ------------------------------------------------------------------------------------------

    @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) { layoutControls(); }

    /** A control centred ex, ey from the nearest edge (negative: from the right or bottom), w x h units. */
    private void addAt(String id, float ex, float ey, float w, float h, int shape, String icon, int bits, String group) {
        Control c = new Control(id, shape, icon, bits, group);
        float sw = getWidth() / scale, sh = getHeight() / scale;
        float cx = fromEdge(ex, sw), cy = fromEdge(ey, sh);
        c.original.set(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2);
        c.home.set(c.original);
        clamp(c.home);
        String key = "c." + id;
        float factor = prefs.getFloat(key + ".size", 1f);
        if (prefs.contains(key + ".ex")) {
            cx = fromEdge(prefs.getFloat(key + ".ex", ex), sw);
            cy = fromEdge(prefs.getFloat(key + ".ey", ey), sh);
        }
        c.area.set(cx - w * factor / 2, cy - h * factor / 2, cx + w * factor / 2, cy + h * factor / 2);
        c.hidden = shape != MENU && prefs.getBoolean(key + ".hidden", false);
        clamp(c.area);
        controls.add(c);
    }
    private void round(String id, float ex, float ey, float d, String icon, int bits, String group) {
        addAt(id, ex, ey, d, d, ROUND, icon, bits, group);
    }

    private void layoutControls() {
        releaseAll();
        controls.clear();
        selected = null;
        dragPointer = -1;
        if (getWidth() == 0) return;
        scale = Math.min(getResources().getDisplayMetrics().density, getWidth() / 820f);
        float w = getWidth() / scale;
        // Top row: the shoulders at the sides, the touch pad in the middle between the menu and Options.
        addAt("l2", 60, 34, 96, 44, RECT, "L2", Gamepads.BIT_L2, null);
        addAt("l1", 168, 34, 96, 44, RECT, "L1", Gamepads.BIT_L1, null);
        addAt("r1", -168, 34, 96, 44, RECT, "R1", Gamepads.BIT_R1, null);
        addAt("r2", -60, 34, 96, 44, RECT, "R2", Gamepads.BIT_R2, null);
        addAt("touch", w / 2, 34, 190, 50, TOUCH_PAD, "touch", Gamepads.BIT_TOUCH, null);
        addAt("menu", w / 2 - 136, 34, 44, 44, MENU, "menu", 0, null);
        round("options", w / 2 + 136, 34, 44, "options", Gamepads.BIT_START, null);
        // Left: the d-pad over the left stick; right: the face buttons over the right stick.
        float a = 52, d = 54;
        round("up", 95, -185 - a, d, "up", Gamepads.BIT_UP, "dpad");
        round("down", 95, -185 + a, d, "down", Gamepads.BIT_DOWN, "dpad");
        round("left", 95 - a, -185, d, "left", Gamepads.BIT_LEFT, "dpad");
        round("right", 95 + a, -185, d, "right", Gamepads.BIT_RIGHT, "dpad");
        round("triangle", -95, -185 - a, d, "triangle", Gamepads.BIT_Y, "face");
        round("cross", -95, -185 + a, d, "cross", Gamepads.BIT_A, "face");
        round("square", -95 - a, -185, d, "square", Gamepads.BIT_X, "face");
        round("circle", -95 + a, -185, d, "circle", Gamepads.BIT_B, "face");
        addAt("lstick", 220, -95, 150, 150, STICK, "L", 0, null);
        addAt("rstick", -220, -95, 150, 150, STICK, "R", 0, null);
        round("l3", 330, -40, 42, "L3", Gamepads.BIT_L3, null);
        round("r3", -330, -40, 42, "R3", Gamepads.BIT_R3, null);
        send();
        invalidate();
    }

    private void clamp(RectF a) {
        float w = getWidth() / scale, h = getHeight() / scale;
        float dx = a.left < 4 ? 4 - a.left : a.right > w - 4 ? w - 4 - a.right : 0;
        float dy = a.top < 4 ? 4 - a.top : a.bottom > h - 4 ? h - 4 - a.bottom : 0;
        a.offset(dx, dy);
    }
    /** Position as distance from the nearer edge: positive from the left/top, negative from the right/bottom. */
    private static float toEdge(float v, float span) { return v <= span / 2 ? v : v - span; }
    private static float fromEdge(float e, float span) { return e >= 0 ? e : span + e; }

    private boolean shown(Control c) {
        if (editing) return true;
        if (c.hidden) return false;
        if (c.shape == MENU) return true;
        return showMode != SHOW_NEVER && !hiddenByGamepad;
    }

    // ---- Output ------------------------------------------------------------------------------------------

    /** Sends the pad state the held controls make, when it changed. */
    private void send() {
        int bits = 0;
        float lx = 0, ly = 0, rx = 0, ry = 0;
        for (Control c : controls) {
            if (c.held == 0) continue;
            bits |= c.bits;
            if (c.shape == STICK) {
                if (c.id.equals("lstick")) { lx = c.sx; ly = c.sy; } else { rx = c.sx; ry = c.sy; }
            }
        }
        if (bits == sentBits && lx == sentLx && ly == sentLy && rx == sentRx && ry == sentRy) return;
        sentBits = bits; sentLx = lx; sentLy = ly; sentRx = rx; sentRy = ry;
        Gamepads.nativeScreenControls(bits, lx, ly, rx, ry, (bits & Gamepads.BIT_L2) != 0 ? 1f : 0f,
                (bits & Gamepads.BIT_R2) != 0 ? 1f : 0f);
    }

    // ---- Drawing -----------------------------------------------------------------------------------------

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        canvas.save();
        canvas.scale(scale, scale);
        if (editing) { canvas.drawColor(0x55000000); drawGrid(canvas); }
        for (Control c : controls) {
            if (shown(c) && !(editing && c.hidden)) { drawControl(canvas, c); continue; }
            if (!editing) continue;
            canvas.saveLayerAlpha(null, 70);   // hidden: a faint ghost in the editor
            drawControl(canvas, c);
            canvas.restore();
        }
        if (editing) drawEditorPanel(canvas);
        else if (showFps && fps >= 0) drawFps(canvas);
        canvas.restore();
    }

    /** The frame rate, centred under the touch pad (or at the top when the touch pad is not shown). */
    private void drawFps(Canvas canvas) {
        float y = 26;
        for (Control c : controls) if (c.shape == TOUCH_PAD && shown(c)) y = c.area.bottom + 18;
        String value = fps + " FPS";
        text.setTextSize(15);
        float w = text.measureText(value) + 18, x = getWidth() / scale / 2;
        fill.setColor(0x8C141C26);
        canvas.drawRoundRect(x - w / 2, y - 12, x + w / 2, y + 12, 12, 12, fill);
        panelText(canvas, value, x, y, 15, fps >= 55 ? 0xFF8CE99A : fps >= 28 ? 0xFFFFD18A : 0xFFFF8A80, Paint.Align.CENTER);
    }

    private void drawControl(Canvas canvas, Control c) {
        boolean on = c.held > 0, picked = editing && c == selected;
        RectF a = c.area;
        float cx = a.centerX(), cy = a.centerY(), r = Math.min(a.width(), a.height()) / 2;
        line.setStrokeWidth(Math.max(1.6f, r * .06f));
        if (c.shape == RECT || c.shape == TOUCH_PAD) {
            float corner = c.shape == RECT ? a.height() * .35f : a.height() * .3f;
            fill.setColor(0x55000000);
            canvas.drawRoundRect(a.left, a.top + r * .12f, a.right, a.bottom + r * .12f, corner, corner, fill);
            fill.setColor(on ? 0xD0FF9A32 : 0x8C141C26);
            canvas.drawRoundRect(a, corner, corner, fill);
            line.setColor(picked ? 0xFFFFCF69 : on ? 0xFFFFD18A : 0x8CFFFFFF);
            float in = line.getStrokeWidth() / 2;
            canvas.drawRoundRect(a.left + in, a.top + in, a.right - in, a.bottom - in, corner - in, corner - in, line);
            if (c.shape == RECT) glyph(canvas, c.icon, cx, cy, a.height() * .5f, on ? 0xFFFFFFFF : 0xF0FFFFFF);
            else {   // the touch pad: a few grooves across its middle
                line.setColor(on ? 0xFFFFFFFF : 0x66FFFFFF);
                line.setStrokeWidth(Math.max(1.2f, a.height() * .04f));
                for (int i = -1; i <= 1; i++) {
                    float x = cx + i * a.width() * .12f;
                    canvas.drawLine(x - a.height() * .12f, cy - a.height() * .18f, x + a.height() * .12f, cy + a.height() * .18f, line);
                }
            }
            return;
        }
        if (c.shape == STICK) {
            fill.setColor(0x55000000);
            canvas.drawCircle(cx, cy + r * .06f, r, fill);
            fill.setColor(0x8C141C26);
            canvas.drawCircle(cx, cy, r, fill);
            line.setColor(picked ? 0xFFFFCF69 : 0x8CFFFFFF);
            canvas.drawCircle(cx, cy, r - line.getStrokeWidth() / 2, line);
            float knob = r * .42f, reach = r - knob;
            float kx = cx + c.sx * reach, ky = cy + c.sy * reach;
            fill.setColor(on ? ACCENT : 0xCC3A4654);
            canvas.drawCircle(kx, ky, knob, fill);
            line.setColor(0xB3FFFFFF);
            canvas.drawCircle(kx, ky, knob, line);
            glyph(canvas, c.icon, kx, ky, knob * .9f, 0xE6FFFFFF);
            return;
        }
        fill.setColor(0x55000000);
        canvas.drawCircle(cx, cy + r * .06f, r, fill);
        fill.setColor(on ? 0xD0FF9A32 : 0x8C141C26);
        canvas.drawCircle(cx, cy, r, fill);
        int face = faceColor(c);
        line.setColor(picked ? 0xFFFFCF69 : on ? 0xFFFFD18A : 0x8CFFFFFF);
        canvas.drawCircle(cx, cy, r - line.getStrokeWidth() / 2, line);
        int ink = on ? 0xFFFFFFFF : face != 0 ? face : 0xE6FFFFFF;
        line.setColor(ink);
        fill.setColor(ink);
        line.setStrokeWidth(Math.max(2.2f, r * .1f));
        drawIcon(canvas, c, cx, cy, r);
    }

    /** The PlayStation symbols' colours. */
    private static int faceColor(Control c) {
        switch (c.icon) {
            case "triangle": return 0xFF40E0B0;
            case "circle": return 0xFFFF6E7E;
            case "cross": return 0xFF7CB4FF;
            case "square": return 0xFFE79CF4;
            default: return 0;
        }
    }

    private void drawIcon(Canvas canvas, Control c, float cx, float cy, float r) {
        float s = r * .42f;
        switch (c.icon) {
            case "up": chevron(canvas, cx, cy, s, true); break;
            case "down": chevron(canvas, cx, cy, s, false); break;
            case "left": chevronSide(canvas, cx, cy, s, true); break;
            case "right": chevronSide(canvas, cx, cy, s, false); break;
            case "cross":
                canvas.drawLine(cx - s * .7f, cy - s * .7f, cx + s * .7f, cy + s * .7f, line);
                canvas.drawLine(cx + s * .7f, cy - s * .7f, cx - s * .7f, cy + s * .7f, line);
                break;
            case "circle": canvas.drawCircle(cx, cy, s * .78f, line); break;
            case "square": canvas.drawRect(cx - s * .68f, cy - s * .68f, cx + s * .68f, cy + s * .68f, line); break;
            case "triangle":
                path.reset();
                path.moveTo(cx, cy - s * .85f);
                path.lineTo(cx + s * .8f, cy + s * .55f);
                path.lineTo(cx - s * .8f, cy + s * .55f);
                path.close();
                canvas.drawPath(path, line);
                break;
            case "options":   // three lines, as printed beside the pad's Options button
                for (int i = -1; i <= 1; i++) canvas.drawLine(cx - s * .7f, cy + i * s * .5f, cx + s * .7f, cy + i * s * .5f, line);
                break;
            case "menu":      // sliders: the controls' own menu
                for (int i = -1; i <= 1; i++) {
                    float y = cy + i * s * .62f, k = cx + (i == 0 ? s * .35f : -s * .35f);
                    canvas.drawLine(cx - s * .85f, y, cx + s * .85f, y, line);
                    canvas.drawCircle(k, y, s * .22f, fill);
                }
                break;
            default: glyph(canvas, c.icon, cx, cy, r * .8f, line.getColor());
        }
    }
    private void chevron(Canvas canvas, float x, float y, float s, boolean up) {
        float d = up ? -1 : 1;
        path.reset();
        path.moveTo(x - s, y - d * s * .45f);
        path.lineTo(x, y + d * s * .45f);
        path.lineTo(x + s, y - d * s * .45f);
        canvas.drawPath(path, line);
    }
    private void chevronSide(Canvas canvas, float x, float y, float s, boolean left) {
        float d = left ? -1 : 1;
        path.reset();
        path.moveTo(x - d * s * .45f, y - s);
        path.lineTo(x + d * s * .45f, y);
        path.lineTo(x - d * s * .45f, y + s);
        canvas.drawPath(path, line);
    }
    private void glyph(Canvas canvas, String value, float x, float y, float size, int color) {
        text.setTextSize(size);
        text.setColor(color);
        canvas.drawText(value, x, y - (text.ascent() + text.descent()) / 2, text);
    }

    // ---- Editor panel ------------------------------------------------------------------------------------
    // The editor's tools drawn like the menus (GameMenu): a striped black panel with white corner marks
    // and a striped title band, khaki rows (the size on gold segments, the exact width in pixels and the
    // visibility between gold chevrons) and key-cap buttons. It starts in the middle of the screen and
    // its title band drags it anywhere.

    private static final float PANEL_W = 330, TITLE_H = 36, ROW_H = 36, BUTTON_H = 32;
    private static final int ROWS = 3;   // size, pixels, visible
    private static final int KHAKI = 0xFFC8C496, ORANGE = 0xFFD08A2C, GOLD = 0xFFC69A2E, CORNER = 0xFFF4F2EA;
    private static final float MIN_SIZE = .55f, MAX_SIZE = 2.5f;
    private Control selected;
    private int dragPointer = -1;
    private float dragX, dragY, freeX, freeY;
    private float panelX = Float.NaN, panelY;
    private boolean panelDrag, sizeDrag;
    private float panelGrabX, panelGrabY;

    private RectF panelRect() {
        float w = getWidth() / scale, h = getHeight() / scale, height = TITLE_H + ROWS * ROW_H + 16 + 2 * BUTTON_H + 18;
        if (Float.isNaN(panelX)) { panelX = (w - PANEL_W) / 2; panelY = (h - height) / 2; }
        panelX = Math.max(8, Math.min(w - PANEL_W - 8, panelX));
        panelY = Math.max(8, Math.min(h - height - 8, panelY));
        return new RectF(panelX, panelY, panelX + PANEL_W, panelY + height);
    }
    private RectF panelRow(int i) {
        RectF p = panelRect();
        float top = p.top + TITLE_H + 6 + i * ROW_H;
        return new RectF(p.left + 8, top, p.right - 8, top + ROW_H);
    }
    private RectF panelButton(int i) {   // 0 Save, 1 Cancel, 2 Default, 3 Menu: two rows of two
        RectF p = panelRect();
        float top = p.top + TITLE_H + ROWS * ROW_H + 16 + (i / 2) * (BUTTON_H + 6), half = (PANEL_W - 26) / 2;
        float left = p.left + 8 + (i % 2) * (half + 10);
        return new RectF(left, top, left + half, top + BUTTON_H);
    }
    private static RectF sizeBar(RectF row) { return new RectF(row.left + row.width() * .44f, row.top, row.right - 8, row.bottom); }
    private static RectF leftArrow(RectF row) {
        return new RectF(row.left + row.width() * .44f, row.top + 6, row.left + row.width() * .44f + 18, row.bottom - 6);
    }
    private static RectF rightArrow(RectF row) { return new RectF(row.right - 26, row.top + 6, row.right - 8, row.bottom - 6); }
    private float sizeFactor() { return selected == null ? 1 : selected.area.width() / selected.original.width(); }
    private void setSizeFactor(float factor) {
        if (selected == null) return;
        float f = Math.max(MIN_SIZE, Math.min(MAX_SIZE, factor));
        float cx = selected.area.centerX(), cy = selected.area.centerY();
        float w = selected.original.width() * f, h = selected.original.height() * f;
        selected.area.set(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2);
        clamp(selected.area);
    }

    private void stripes(Canvas canvas, RectF r, int color, float width, float period) {
        canvas.save();
        canvas.clipRect(r);
        fill.setColor(color);
        for (float x = r.left - r.height(); x < r.right; x += period) {
            path.reset();
            path.moveTo(x, r.bottom);
            path.lineTo(x + width, r.bottom);
            path.lineTo(x + width + r.height(), r.top);
            path.lineTo(x + r.height(), r.top);
            path.close();
            canvas.drawPath(path, fill);
        }
        canvas.restore();
    }
    private void corner(Canvas canvas, float x, float y, float dx, float dy) {
        canvas.drawLine(x, y, x + dx, y, line);
        canvas.drawLine(x, y, x, y + dy, line);
    }
    private void drawEditorPanel(Canvas canvas) {
        RectF p = panelRect();
        Paint.Cap cap = line.getStrokeCap();
        fill.setColor(0xF2000000);
        canvas.drawRect(p, fill);
        stripes(canvas, p, 0xFF0A0A0A, 5, 10);
        RectF band = new RectF(p.left, p.top, p.right, p.top + TITLE_H);
        fill.setColor(0xFF040404);
        canvas.drawRect(band, fill);
        stripes(canvas, band, 0xFF1F1F1F, 6, 12);
        fill.setColor(0xFF262626);
        canvas.drawRect(p.left, band.bottom, p.right, band.bottom + 3, fill);
        line.setStrokeCap(Paint.Cap.BUTT);
        line.setStrokeWidth(2.2f);
        line.setColor(CORNER);
        float o = 6, a = 12;
        corner(canvas, p.left - o, p.top - o, a, a);
        corner(canvas, p.right + o, p.top - o, -a, a);
        corner(canvas, p.left - o, p.bottom + o, a, -a);
        corner(canvas, p.right + o, p.bottom + o, -a, -a);
        panelText(canvas, "Edit controls", p.left + 12, band.centerY(), 17, 0xFFF0EEE6, Paint.Align.LEFT);
        boolean picked = selected != null && selected.shape != MENU;
        RectF row = panelRow(0);
        panelText(canvas, "Size", row.left + row.width() * .40f, row.centerY(), 15, picked ? ORANGE : KHAKI, Paint.Align.RIGHT);
        RectF bar = sizeBar(row);
        float cy = bar.centerY(), l = bar.left + 4, r = bar.right - 4, seg = (r - l) / 10;
        fill.setColor(0xFF2E2E2E);
        canvas.drawRect(l - 2, cy - 5, r + 2, cy + 5, fill);
        fill.setColor(0xFF1E1E1E);
        canvas.drawRect(l - 1, cy - 4, r + 1, cy + 4, fill);
        if (picked) {
            float f = (sizeFactor() - MIN_SIZE) / (MAX_SIZE - MIN_SIZE), end = l + (r - l) * Math.max(0, Math.min(1, f));
            canvas.save();
            canvas.clipRect(l, cy - 6, end, cy + 6);
            fill.setColor(GOLD);
            for (int i = 0; i < 10; i++) canvas.drawRoundRect(new RectF(l + i * seg + 1.2f, cy - 3, l + (i + 1) * seg - 1.2f, cy + 3), 2, 2, fill);
            canvas.restore();
        }
        row = panelRow(1);
        panelText(canvas, "Pixels", row.left + row.width() * .40f, row.centerY(), 15, KHAKI, Paint.Align.RIGHT);
        if (picked) {
            panelText(canvas, Math.round(selected.area.width() * scale) + " px", (leftArrow(row).right + rightArrow(row).left) / 2,
                    row.centerY(), 15, 0xFFFDFDFD, Paint.Align.CENTER);
            goldChevron(canvas, leftArrow(row), -1);
            goldChevron(canvas, rightArrow(row), 1);
        }
        row = panelRow(2);
        panelText(canvas, "Visible", row.left + row.width() * .40f, row.centerY(), 15, KHAKI, Paint.Align.RIGHT);
        if (picked) {
            panelText(canvas, selected.hidden ? "No" : "Yes", (leftArrow(row).right + rightArrow(row).left) / 2, row.centerY(), 15,
                    0xFFFDFDFD, Paint.Align.CENTER);
            goldChevron(canvas, leftArrow(row), -1);
            goldChevron(canvas, rightArrow(row), 1);
        }
        String[] labels = {"Save", "Cancel", "Default", "Menu"};
        for (int i = 0; i < 4; i++) {
            RectF b = panelButton(i);
            fill.setColor(0xFF000000);
            canvas.drawRoundRect(b, 5, 5, fill);
            line.setStrokeWidth(1.6f);
            line.setColor(CORNER);
            canvas.drawRoundRect(new RectF(b.left + .8f, b.top + .8f, b.right - .8f, b.bottom - .8f), 5, 5, line);
            panelText(canvas, labels[i], b.centerX(), b.centerY(), 14, 0xFFFCFCFC, Paint.Align.CENTER);
        }
        line.setStrokeCap(cap);
    }
    private void panelText(Canvas canvas, String value, float x, float centerY, float size, int color, Paint.Align align) {
        Paint.Align old = text.getTextAlign();
        text.setTextSize(size);
        text.setColor(color);
        text.setTextAlign(align);
        text.setLetterSpacing(.06f);
        canvas.drawText(value, x, centerY - (text.ascent() + text.descent()) / 2, text);
        text.setLetterSpacing(0);
        text.setTextAlign(old);
    }
    private void goldChevron(Canvas canvas, RectF r, int direction) {
        float cx = r.centerX(), cy = r.centerY(), h = r.height() * .46f, w = h * .62f, t = h * .55f, d = direction;
        path.reset();
        path.moveTo(cx - w * d, cy - h);
        path.lineTo(cx - w * d + t * d, cy - h);
        path.lineTo(cx + w * d, cy);
        path.lineTo(cx - w * d + t * d, cy + h);
        path.lineTo(cx - w * d, cy + h);
        path.lineTo(cx + (w - t) * d, cy);
        path.close();
        fill.setColor(0xFFD9A21A);
        canvas.drawPath(path, fill);
    }

    /** A touch on the panel: true when it took it (the finger then belongs to the panel until it lifts). */
    private boolean panelTouch(int action, float x, float y) {
        if (action == MotionEvent.ACTION_DOWN) {
            RectF p = panelRect();
            if (!p.contains(x, y)) return false;
            if (y < p.top + TITLE_H) { panelDrag = true; panelGrabX = x - panelX; panelGrabY = y - panelY; return true; }
            boolean picked = selected != null && selected.shape != MENU;
            if (picked && sizeBar(panelRow(0)).contains(x, y)) { sizeDrag = true; slideSize(x); return true; }
            RectF row = panelRow(1);
            if (picked && grow(leftArrow(row)).contains(x, y)) { stepPixels(-1); return true; }
            if (picked && grow(rightArrow(row)).contains(x, y)) { stepPixels(1); return true; }
            row = panelRow(2);
            if (picked && (grow(leftArrow(row)).contains(x, y) || grow(rightArrow(row)).contains(x, y))) {
                selected.hidden = !selected.hidden;
                return true;
            }
            for (int i = 0; i < 4; i++) {
                if (!panelButton(i).contains(x, y)) continue;
                if (i == 0) { saveLayout(); editing = false; layoutControls(); }
                else if (i == 1) { editing = false; layoutControls(); }
                else if (i == 2) { for (Control c : controls) { c.area.set(c.home); c.hidden = false; } selected = null; }
                else { editing = false; layoutControls(); openMenu.run(); }
                return true;
            }
            return true;   // the panel's background: nothing under it is picked
        }
        if (action == MotionEvent.ACTION_MOVE) {
            if (panelDrag) { panelX = x - panelGrabX; panelY = y - panelGrabY; return true; }
            if (sizeDrag) { slideSize(x); return true; }
            return false;
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            boolean mine = panelDrag || sizeDrag;
            panelDrag = sizeDrag = false;
            return mine;
        }
        return false;
    }
    private static RectF grow(RectF r) { return new RectF(r.left - 8, r.top - 6, r.right + 8, r.bottom + 6); }
    /** One screen pixel narrower or wider (rounded to whole pixels first), the height in proportion. */
    private void stepPixels(int step) {
        if (selected == null) return;
        float px = Math.round(selected.area.width() * scale) + step;
        setSizeFactor(px / scale / selected.original.width());
    }
    private void slideSize(float x) {
        RectF bar = sizeBar(panelRow(0));
        setSizeFactor(MIN_SIZE + (MAX_SIZE - MIN_SIZE) * Math.max(0, Math.min(1, (x - bar.left - 4) / (bar.width() - 8))));
    }

    // ---- Editor ------------------------------------------------------------------------------------------

    private void saveLayout() {
        SharedPreferences.Editor save = prefs.edit();
        float sw = getWidth() / scale, sh = getHeight() / scale;
        for (Control c : controls) {
            String key = "c." + c.id;
            save.putFloat(key + ".ex", toEdge(c.area.centerX(), sw)).putFloat(key + ".ey", toEdge(c.area.centerY(), sh))
                    .putFloat(key + ".size", c.area.width() / c.original.width()).putBoolean(key + ".hidden", c.hidden);
        }
        save.apply();
    }
    /** Editor grid, GRID units apart. Each half of the screen counts from its own edge, like the saved
     *  positions, so a control snapped next to the right or bottom edge sits on a line on every screen. */
    private static final float GRID = 12f;
    private static float snap(float v, float span) {
        return v <= span / 2 ? Math.round(v / GRID) * GRID : span - Math.round((span - v) / GRID) * GRID;
    }
    private void drawGrid(Canvas canvas) {
        float w = getWidth() / scale, h = getHeight() / scale;
        line.setStrokeWidth(1f);
        for (int i = 0; i * GRID <= w / 2; ++i) {
            line.setColor(i % 4 == 0 ? 0x40FFFFFF : 0x1CFFFFFF);
            canvas.drawLine(i * GRID, 0, i * GRID, h, line);
            canvas.drawLine(w - i * GRID, 0, w - i * GRID, h, line);
        }
        for (int i = 0; i * GRID <= h / 2; ++i) {
            line.setColor(i % 4 == 0 ? 0x40FFFFFF : 0x1CFFFFFF);
            canvas.drawLine(0, i * GRID, w, i * GRID, line);
            canvas.drawLine(0, h - i * GRID, w, h - i * GRID, line);
        }
    }
    private boolean editTouch(MotionEvent e) {
        int action = e.getActionMasked(), index = e.getActionIndex();
        float x = e.getX(index) / scale, y = e.getY(index) / scale;
        if ((e.getPointerCount() == 1 || action == MotionEvent.ACTION_DOWN) && panelTouch(action, x, y)) {
            invalidate();
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            selected = hit(e.getX(index), e.getY(index));
            dragPointer = e.getPointerId(index);
            dragX = x;
            dragY = y;
            if (selected != null) { freeX = selected.area.centerX(); freeY = selected.area.centerY(); }
        } else if (action == MotionEvent.ACTION_MOVE && selected != null && dragPointer >= 0) {
            int i = e.findPointerIndex(dragPointer);
            if (i >= 0) {   // the centre follows the finger, snapped to the nearest grid crossing
                x = e.getX(i) / scale;
                y = e.getY(i) / scale;
                freeX += x - dragX;
                freeY += y - dragY;
                dragX = x;
                dragY = y;
                selected.area.offset(snap(freeX, getWidth() / scale) - selected.area.centerX(),
                        snap(freeY, getHeight() / scale) - selected.area.centerY());
                clamp(selected.area);
            }
        } else if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP ||
                (action == MotionEvent.ACTION_POINTER_UP && e.getPointerId(index) == dragPointer)) {
            dragPointer = -1;
        }
        invalidate();
        return true;
    }

    // ---- Input -------------------------------------------------------------------------------------------

    /** The control under a point (view pixels): rectangles with a little slack, round ones by their circle. */
    private Control hit(float px, float py) {
        float x = px / scale, y = py / scale;
        Control best = null;
        double bestDistance = Double.MAX_VALUE;
        for (Control c : controls) {
            if (!shown(c)) continue;
            float cx = c.area.centerX(), cy = c.area.centerY();
            double d;
            if (c.shape == RECT || c.shape == TOUCH_PAD) {
                if (Math.abs(x - cx) > c.area.width() / 2 + 6 || Math.abs(y - cy) > c.area.height() / 2 + 6) continue;
                d = Math.hypot((x - cx) / c.area.width(), (y - cy) / c.area.height());
            } else {
                float r = Math.min(c.area.width(), c.area.height()) / 2;
                d = Math.hypot(x - cx, y - cy) / r;
                if (d > (c.shape == STICK ? 1.25 : 1.15)) continue;
            }
            if (d < bestDistance) { bestDistance = d; best = c; }
        }
        return best;
    }

    /** The two neighbouring buttons a finger at (x, y) holds together, or null: it lies in the middle
     *  30 % of the line between their centres (in the gap or on either button), within 0.6 of a radius
     *  of it, the two are each other's nearest neighbours in their group (not opposite each other) and
     *  the finger is on no third button. */
    private Control[] pairAt(float px, float py) {
        float x = px / scale, y = py / scale;
        for (Control c : controls) {
            if (c.group == null || !shown(c)) continue;
            for (Control d : controls) {
                if (d == c || !c.group.equals(d.group) || !shown(d) || controls.indexOf(d) < controls.indexOf(c) ||
                        !neighbours(c, d)) {
                    continue;
                }
                float ax = c.area.centerX(), ay = c.area.centerY(), bx = d.area.centerX(), by = d.area.centerY();
                float vx = bx - ax, vy = by - ay, len2 = vx * vx + vy * vy;
                if (len2 == 0) continue;
                float t = ((x - ax) * vx + (y - ay) * vy) / len2;
                if (t < .35f || t > .65f) continue;
                float qx = ax + t * vx, qy = ay + t * vy;
                float r = Math.min(Math.min(c.area.width(), c.area.height()), Math.min(d.area.width(), d.area.height())) / 2;
                if (Math.hypot(x - qx, y - qy) > .6f * r) continue;
                boolean onThird = false;
                for (Control e : controls) {
                    if (e == c || e == d || !shown(e) || e.shape == RECT || e.shape == TOUCH_PAD) continue;
                    float er = Math.min(e.area.width(), e.area.height()) / 2;
                    if (Math.hypot(x - e.area.centerX(), y - e.area.centerY()) <= er) { onThird = true; break; }
                }
                if (!onThird) return new Control[]{c, d};
            }
        }
        return null;
    }
    /** Whether a and b are each among the other's two nearest buttons of their group. */
    private boolean neighbours(Control a, Control b) { return nearTwo(a, b) && nearTwo(b, a); }
    private boolean nearTwo(Control a, Control b) {
        float db = dist(a, b);
        int closer = 0;
        for (Control o : controls) if (o != a && o != b && a.group.equals(o.group) && dist(a, o) < db - .01f) closer++;
        return closer < 2;
    }
    private static float dist(Control a, Control b) {
        return (float) Math.hypot(a.area.centerX() - b.area.centerX(), a.area.centerY() - b.area.centerY());
    }

    private void hold(Control c) {
        if (c == null || ++c.held != 1) return;
        if (haptics && c.shape != STICK && c.shape != MENU) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }
    private void release(Control c) {
        if (c == null || --c.held != 0) return;
        c.sx = 0;
        c.sy = 0;
    }
    private void release(Finger f) {
        if (f == null) return;
        release(f.a);
        release(f.b);
    }
    private void steer(Control c, float px, float py) {
        float r = Math.min(c.area.width(), c.area.height()) / 2, reach = r * .58f;
        float dx = (px / scale - c.area.centerX()) / reach, dy = (py / scale - c.area.centerY()) / reach;
        float len = (float) Math.hypot(dx, dy);
        if (len > 1) { dx /= len; dy /= len; }
        c.sx = dx;
        c.sy = dy;
    }
    /** Fingers the event no longer carries lost their ACTION_POINTER_UP: let them go. */
    private void releaseLiftedFingers(MotionEvent e) {
        Iterator<Map.Entry<Integer, Finger>> it = fingers.entrySet().iterator();
        while (it.hasNext()) {
            Map.Entry<Integer, Finger> finger = it.next();
            if (e.findPointerIndex(finger.getKey()) < 0) { release(finger.getValue()); it.remove(); }
        }
    }
    /** Lets go of every finger (pause, focus lost, a menu opened, the layout changed). */
    void releaseAll() {
        for (Finger f : fingers.values()) release(f);
        fingers.clear();
        for (Control c : controls) { c.held = 0; c.sx = 0; c.sy = 0; }
        send();
        invalidate();
    }

    /** Puts a finger on what is under it: a stick it takes only when no other finger holds it. */
    private Finger take(float x, float y) {
        Finger f = new Finger();
        Control c = hit(x, y);
        if (c != null && c.shape == STICK && c.held > 0) c = null;
        Control[] pair = c == null || c.group != null ? pairAt(x, y) : null;
        f.a = pair != null ? pair[0] : c;
        f.b = pair != null ? pair[1] : null;
        hold(f.a);
        hold(f.b);
        if (f.a != null && f.a.shape == STICK) steer(f.a, x, y);
        return f;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (editing) return editTouch(e);
        int action = e.getActionMasked(), index = e.getActionIndex(), id = e.getPointerId(index);
        if (hiddenByGamepad && (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN)) {
            hiddenByGamepad = false;   // a touch brings the controls back; this finger only shows them
            invalidate();
            return true;
        }
        if (action == MotionEvent.ACTION_CANCEL) { releaseAll(); return true; }
        // A new gesture means no finger is down: anything still held lost its ACTION_UP.
        if (action == MotionEvent.ACTION_DOWN) releaseAll();
        else releaseLiftedFingers(e);
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            release(fingers.put(id, take(e.getX(index), e.getY(index))));
        } else if (action == MotionEvent.ACTION_MOVE) {
            boolean changed = false;
            for (int i = 0; i < e.getPointerCount(); ++i) {
                Finger f = fingers.get(e.getPointerId(i));
                if (f == null) continue;
                float x = e.getX(i), y = e.getY(i);
                if (f.a != null && f.a.shape == STICK) { steer(f.a, x, y); changed = true; continue; }
                // Buttons of a group slide: the thumb rolls from one to the next and onto a pair.
                if (f.a != null && f.a.group == null) continue;
                Control next = hit(x, y), pair = null;
                if (next != null && next.group == null) next = null;
                Control[] both = pairAt(x, y);
                if (both != null) { next = both[0]; pair = both[1]; }
                if (next != f.a || pair != f.b) {
                    hold(next);
                    hold(pair);
                    release(f.a);
                    release(f.b);
                    f.a = next;
                    f.b = pair;
                    changed = true;
                }
            }
            if (!changed) return true;
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            Finger f = fingers.remove(id);
            release(f);
            if (f != null && f.a != null && f.a.shape == MENU && f.a == hit(e.getX(index), e.getY(index))) {
                releaseAll();
                openMenu.run();
                performClick();
            }
            if (action == MotionEvent.ACTION_UP) releaseAll();   // the last finger left
        }
        send();
        invalidate();
        return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
}
