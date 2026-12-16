// SPDX-License-Identifier: GPL-2.0-or-later
package org.ps4recomp.host;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.view.MotionEvent;
import android.view.View;

import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

/**
 * The overlay's menus, taken from the Need for Speed: Most Wanted Android port by the same author and drawn
 * like that game's option screens: the screen's name in blackletter above a
 * black panel with diagonal stripes, a striped band at its top and bottom, white corner marks around it;
 * rows with the label right-aligned in khaki and the value centred in white, the selected label pulsing in
 * orange between gold chevrons with orange corner marks at the panel's edges, sliders as a row of gold
 * segments, and the screen's buttons below the panel as key caps on striped tabs. Questions use the same
 * panel with the text in white and the answers as rows. Laid out in a 1600x900 space scaled to the screen
 * and centred. Invisible and transparent to touches while nothing is open, so it can sit over the touch
 * controls in the same non-focusable window (a focusable one would take the activity's focus).
 */
final class GameMenu extends View {
    static final class Item {
        final String label;
        Supplier<String> value;          // shown on the right; null for an action row
        Runnable left, right, activate;  // choice rows cycle with left/right; action rows activate
        Supplier<Float> amount;          // 0..1: a slider row
        Consumer<Float> setAmount;
        float step;                      // a slider's step for the pad and the arrows (0: 5% and 10%)
        Supplier<Boolean> visible;       // null: always shown
        Supplier<Boolean> enabled;       // null: always; a disabled row is drawn dimmed and does nothing
        Item(String label) { this.label = label; }
        boolean choice() { return left != null || right != null; }
    }
    static final class Screen {
        final String title;
        final List<Item> items = new ArrayList<>();
        String[] buttons = new String[0];   // drawn left to right below the panel; the last one is Back
        IntConsumer pressed;                // index into buttons
        Screen(String title) { this.title = title; }
        Item add(String label) { Item item = new Item(label); items.add(item); return item; }
    }

    // The game's palette (measured on its option screens).
    private static final int KHAKI = 0xFFC8C496, ORANGE = 0xFFD08A2C, ORANGE_DARK = 0xFF1C1408, WHITE = 0xFFFDFDFD,
            CORNER = 0xFFF4F2EA, BRACKET = 0xFFCF8A30, STRIPE_BODY = 0xFF0A0A0A, STRIPE_BAND = 0xFF1F1F1F, BAND = 0xFF040404,
            SEPARATOR = 0xFF262626, TRACK = 0xFF1E1E1E, TRACK_EDGE = 0xFF2E2E2E, GOLD = 0xFFC69A2E, GOLD_DARK = 0xFF7A5A14,
            DISABLED = 0xFF5A5848, SCROLL = 0xFF96965A, SCROLL_TRACK = 0xFF5C5C5C;
    static final float W = 1600, H = 900;
    private static final float PANEL_L = 110, PANEL_R = 1490, PANEL_T = 196, PANEL_B = 770, BAND_T = 92, BAND_B = 50, SEP = 9;
    private static final float ROW_TOP = PANEL_T + BAND_T + SEP + 18, ROW_H = 62, ROWS_BOTTOM = PANEL_B - BAND_B - SEP - 10;
    private static final float LABEL_RIGHT = 852, VALUE_L = 900, VALUE_R = 1420, TEXT = 40;

    private static Typeface body, title;
    static Typeface font(Context context, boolean heavy) {
        if (body == null) body = Typeface.createFromAsset(context.getAssets(), "fonts/Saira-ExpandedBold.ttf");
        return body;
    }
    static Typeface titleFont(Context context) {
        if (title == null) title = Typeface.createFromAsset(context.getAssets(), "fonts/PirataOne-Regular.ttf");
        return title;
    }

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), line = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final TextPaint text = new TextPaint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private Screen screen;
    private int row, pressedButton = -1, padButton = -1;   // padButton: the button below the panel a pad has selected
    private float scroll, scrollMax, dragStartY, scrollStart; private boolean dragging, sliding;
    // A question on top of the screen (or alone).
    private String dialogText; private String[] dialogButtons; private IntConsumer dialogChosen; private int dialogSelected;
    private Runnable onClose;
    private float scale = 1, offsetX, offsetY;
    private final long start = android.os.SystemClock.uptimeMillis();

    GameMenu(Context context) {
        super(context);
        line.setStyle(Paint.Style.STROKE);
        text.setTypeface(font(context, false));
    }

    /** The rows shown now: a row can depend on another. */
    private List<Item> shown() {
        List<Item> list = new ArrayList<>();
        for (Item item : screen.items) if (item.visible == null || item.visible.get()) list.add(item);
        if (row >= list.size()) row = Math.max(0, list.size() - 1);
        return list;
    }

    boolean isOpen() { return screen != null || dialogText != null; }

    /** Shows a screen; onClose runs once when the menu is fully closed. */
    void open(Screen screen, Runnable onClose) {
        this.screen = screen; this.onClose = onClose; row = 0; scroll = 0; pressedButton = -1; padButton = -1;
        invalidate();
    }
    /** The same screen rebuilt (texts in another language): the selected row, scroll and close action stay. */
    void replace(Screen screen) {
        this.screen = screen; row = Math.min(row, Math.max(0, screen.items.size() - 1));
        invalidate();
    }
    /** A question with its answers (the last one is the safe answer); over the open screen if any. */
    void ask(String message, String[] buttons, int selected, IntConsumer chosen) {
        dialogText = message; dialogButtons = buttons; dialogSelected = selected; dialogChosen = chosen; dialogLayout = null;
        invalidate();
    }
    void refresh() { invalidate(); }
    /** Takes the question away without an answer (it was settled elsewhere); the screen under it stays. */
    void dismissDialog() {
        dialogText = null; dialogChosen = null;
        invalidate();
        if (screen == null) close();
    }
    boolean dialogOpen() { return dialogText != null; }
    void close() {
        screen = null; dialogText = null;
        Runnable done = onClose; onClose = null;
        invalidate();
        if (done != null) done.run();
    }

    // Layout

    private static RectF rowRect(int i, float scroll) { return new RectF(PANEL_L, ROW_TOP + i * ROW_H - scroll, PANEL_R, ROW_TOP + (i + 1) * ROW_H - scroll); }
    private float[] buttonLefts;   // the buttons below the panel are as wide as their labels
    private RectF button(int i) {
        if (buttonLefts == null || buttonLefts.length != screen.buttons.length + 1) {
            buttonLefts = new float[screen.buttons.length + 1];
            text.setTypeface(font(getContext(), true)); text.setTextSize(34); text.setLetterSpacing(.06f);
            float x = PANEL_L;
            for (int b = 0; b < screen.buttons.length; b++) { buttonLefts[b] = x; x += 86 + text.measureText(screen.buttons[b]) + 56 + 18; }
            buttonLefts[screen.buttons.length] = x;
            text.setLetterSpacing(0);
        }
        return new RectF(buttonLefts[i], 806, buttonLefts[i + 1] - 18, 860);
    }
    private static RectF leftArrow(RectF r) { return new RectF(VALUE_L - 34, r.top + 10, VALUE_L + 6, r.bottom - 10); }
    private static RectF rightArrow(RectF r) { return new RectF(VALUE_R - 6, r.top + 10, VALUE_R + 34, r.bottom - 10); }
    private static RectF valueArea(RectF r) { return new RectF(VALUE_L + 20, r.top, VALUE_R - 20, r.bottom); }
    // The question grows with its text and stays centred: laid out on demand.
    private StaticLayout dialogLayout; private String dialogLaidOut;
    private final RectF dialogPanel = new RectF();
    private float dialogTextTop, answersTop;
    private static final float DIALOG_L = 210, DIALOG_R = 1390, ANSWER_H = 62;
    private void layoutDialog() {
        if (dialogText == null || (dialogText.equals(dialogLaidOut) && dialogLayout != null)) return;
        text.setTypeface(font(getContext(), true)); text.setTextSize(36); text.setColor(WHITE); text.setLetterSpacing(.06f);
        dialogLayout = StaticLayout.Builder.obtain(dialogText, 0, dialogText.length(), text, (int) (DIALOG_R - DIALOG_L - 120))
                .setAlignment(Layout.Alignment.ALIGN_NORMAL).setMaxLines(10).setEllipsize(android.text.TextUtils.TruncateAt.END).build();
        text.setLetterSpacing(0);
        dialogLaidOut = dialogText;
        float content = dialogLayout.getHeight();
        float inner = 36 + content + 30 + dialogButtons.length * ANSWER_H + 24;
        float h = BAND_T * .6f + SEP + inner + SEP + BAND_B * .7f, top = Math.max(16, (H - h) / 2);
        dialogPanel.set(DIALOG_L, top, DIALOG_R, top + h);
        dialogTextTop = top + BAND_T * .6f + SEP + 36;
        answersTop = dialogTextTop + content + 30;
    }
    private RectF dialogButton(int i) {
        layoutDialog();
        return new RectF(DIALOG_L, answersTop + i * ANSWER_H, DIALOG_R, answersTop + (i + 1) * ANSWER_H);
    }

    // Drawing

    @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        scale = Math.min(w / W, h / H);
        offsetX = (w - W * scale) / 2; offsetY = (h - H * scale) / 2;
    }

    /** 0..1: the selected label's pulse, as the game's (about 1.4 s from bright to dark and back). */
    private float pulse() {
        double t = ((android.os.SystemClock.uptimeMillis() - start) % 1400) / 1400.0;
        return (float) (.5 + .5 * Math.cos(t * 2 * Math.PI));
    }
    private static int mix(int a, int b, float f) {
        int ar = a >> 16 & 255, ag = a >> 8 & 255, ab = a & 255, br = b >> 16 & 255, bg = b >> 8 & 255, bb = b & 255;
        return 0xFF000000 | Math.round(ar + (br - ar) * f) << 16 | Math.round(ag + (bg - ag) * f) << 8 | Math.round(ab + (bb - ab) * f);
    }

    @Override protected void onDraw(Canvas canvas) {
        if (!isOpen()) return;
        canvas.drawColor(0x8C000000);
        canvas.save(); canvas.translate(offsetX, offsetY); canvas.scale(scale, scale);
        if (screen != null) drawScreen(canvas);
        if (dialogText != null) drawDialog(canvas);
        canvas.restore();
        postInvalidateOnAnimation();   // the pulse
    }

    /** The striped panel: bands at the top and bottom, a grey line under and over them, white corner marks. */
    private void panel(Canvas canvas, RectF p, float bandTop, float bandBottom) {
        fill.setColor(0xFF000000); canvas.drawRect(p, fill);
        canvas.save(); canvas.clipRect(p);
        stripes(canvas, p, STRIPE_BODY, 15, 30);
        RectF top = new RectF(p.left, p.top, p.right, p.top + bandTop), bottom = new RectF(p.left, p.bottom - bandBottom, p.right, p.bottom);
        for (RectF band : new RectF[]{top, bottom}) {
            fill.setColor(BAND); canvas.drawRect(band, fill);
            canvas.save(); canvas.clipRect(band); stripes(canvas, band, STRIPE_BAND, 19, 38); canvas.restore();
        }
        fill.setColor(SEPARATOR);
        canvas.drawRect(p.left, top.bottom, p.right, top.bottom + SEP, fill);
        canvas.drawRect(p.left, bottom.top - SEP, p.right, bottom.top, fill);
        canvas.restore();
        // The white corner marks a little outside the panel.
        line.setColor(CORNER); line.setStrokeWidth(5); line.setStrokeCap(Paint.Cap.BUTT);
        float o = 18, a = 30;
        corner(canvas, p.left - o, p.top - o, a, a); corner(canvas, p.right + o, p.top - o, -a, a);
        corner(canvas, p.left - o, p.bottom + o, a, -a); corner(canvas, p.right + o, p.bottom + o, -a, -a);
    }
    private void stripes(Canvas canvas, RectF r, int color, float width, float period) {
        fill.setColor(color);
        for (float x = r.left - r.height(); x < r.right; x += period) {
            path.reset();
            path.moveTo(x, r.bottom); path.lineTo(x + width, r.bottom);
            path.lineTo(x + width + r.height(), r.top); path.lineTo(x + r.height(), r.top); path.close();
            canvas.drawPath(path, fill);
        }
    }
    private void corner(Canvas canvas, float x, float y, float dx, float dy) {
        canvas.drawLine(x, y, x + dx, y, line); canvas.drawLine(x, y, x, y + dy, line);
    }

    private void drawScreen(Canvas canvas) {
        // The screen's name: the game writes it in lower case.
        text.setTypeface(titleFont(getContext())); text.setTextSize(124); text.setTextScaleX(1.2f); text.setColor(0xFFF0EEE6);
        text.setTextAlign(Paint.Align.LEFT);
        canvas.drawText(screen.title.toLowerCase(java.util.Locale.ROOT), PANEL_L - 10, 150, text);
        text.setTextScaleX(1);
        RectF p = new RectF(PANEL_L, PANEL_T, PANEL_R, PANEL_B);
        panel(canvas, p, BAND_T, BAND_B);
        List<Item> list = shown();
        scrollMax = Math.max(0, ROW_TOP + list.size() * ROW_H - ROWS_BOTTOM);
        scroll = Math.max(0, Math.min(scroll, scrollMax));
        float glow = pulse();
        canvas.save(); canvas.clipRect(PANEL_L, PANEL_T + BAND_T + SEP, PANEL_R, PANEL_B - BAND_B - SEP);
        for (int i = 0; i < list.size(); i++) {
            Item item = list.get(i);
            RectF r = rowRect(i, scroll);
            if (r.bottom < PANEL_T || r.top > PANEL_B) continue;
            boolean selected = i == row && padButton < 0;
            boolean enabled = item.enabled == null || item.enabled.get();
            int color = !enabled ? DISABLED : selected ? mix(ORANGE_DARK, ORANGE, glow) : KHAKI;
            // Every label, action rows included, ends on the same column, like the game's option screens.
            label(canvas, item.label, LABEL_RIGHT, r.centerY(), TEXT, color, Paint.Align.RIGHT, LABEL_RIGHT - PANEL_L - 40);
            RectF value = valueArea(r);
            if (item.amount != null) {
                RectF bar = barArea(item, r);
                segments(canvas, bar, item.amount.get(), enabled);
                if (item.value != null) label(canvas, item.value.get(), value.left + 60, r.centerY(), TEXT, enabled ? WHITE : DISABLED, Paint.Align.CENTER, 120);
            }
            else if (item.value != null) label(canvas, item.value.get(), value.centerX(), r.centerY(), TEXT, enabled ? WHITE : DISABLED, Paint.Align.CENTER, value.width());
            if (selected) {
                brackets(canvas, r);
                if (enabled && (item.choice() || item.amount != null)) { chevron(canvas, leftArrow(r), -1, glow); chevron(canvas, rightArrow(r), 1, glow); }
            }
        }
        canvas.restore();
        if (scrollMax > 0) {  // where the visible rows sit in the whole list: the game's bar right of the panel
            float top = PANEL_T + 70, bottom = PANEL_B - 70, track = bottom - top, total = track + scrollMax, thumb = Math.max(60, track * track / total);
            float y = top + (track - thumb) * scroll / scrollMax;
            fill.setColor(SCROLL_TRACK); canvas.drawRect(PANEL_R + 26, top, PANEL_R + 40, bottom, fill);
            fill.setColor(SCROLL); canvas.drawRect(PANEL_R + 26, y, PANEL_R + 40, y + thumb, fill);
            vChevron(canvas, PANEL_R + 33, PANEL_T + 36, -1); vChevron(canvas, PANEL_R + 33, PANEL_B - 36, 1);
        }
        for (int i = 0; i < screen.buttons.length; i++) {
            RectF b = button(i);
            boolean lit = i == pressedButton || i == padButton;
            // The back button carries the pad's B or circle while a pad is connected, no key cap otherwise.
            boolean back = i == screen.buttons.length - 1;
            int glyph = back && padGlyph != null ? padGlyph.getAsInt() : 0;
            boolean cap = !back || glyph != 0;
            // Without a pad the stripes fill the whole button; the label keeps its place either way, so
            // nothing moves when the pad's B or circle appears in front of it.
            RectF tab = new RectF(b.left + (cap ? 72 : 4), b.top + 4, b.right, b.bottom - 4);
            float labelX = b.left + 72 + 16;
            fill.setColor(BAND); canvas.drawRect(b, fill);
            canvas.save(); canvas.clipRect(tab); fill.setColor(0xFF000000); canvas.drawRect(tab, fill); stripes(canvas, tab, STRIPE_BAND, 15, 30); canvas.restore();
            if (cap) keyCap(canvas, new RectF(b.left + 8, b.top + 6, b.left + 64, b.bottom - 6), Integer.toString(i + 1), glyph);
            text.setLetterSpacing(.06f);
            label(canvas, screen.buttons[i], labelX, b.centerY(), 34, lit ? ORANGE : WHITE, Paint.Align.LEFT, b.right - labelX - 4);
            text.setLetterSpacing(0);
        }
    }

    private void drawDialog(Canvas canvas) {
        if (screen != null) { fill.setColor(0x9E000000); canvas.drawRect(0, 0, W, H, fill); }
        layoutDialog();
        panel(canvas, dialogPanel, BAND_T * .6f, BAND_B * .7f);
        text.setTypeface(font(getContext(), true)); text.setTextSize(36); text.setColor(WHITE); text.setLetterSpacing(.06f);
        canvas.save(); canvas.translate(DIALOG_L + 60, dialogTextTop); dialogLayout.draw(canvas); canvas.restore();
        text.setLetterSpacing(0);
        float glow = pulse();
        for (int i = 0; i < dialogButtons.length; i++) {
            RectF b = dialogButton(i);
            boolean selected = i == dialogSelected;
            label(canvas, dialogButtons[i], b.centerX(), b.centerY(), TEXT, selected ? mix(ORANGE_DARK, ORANGE, glow) : KHAKI, Paint.Align.CENTER, b.width() - 120);
            if (selected) brackets(canvas, b);
        }
    }

    private void label(Canvas canvas, String value, float x, float centerY, float size, int color, Paint.Align align, float maxWidth) {
        text.setTypeface(font(getContext(), true)); text.setTextSize(size); text.setColor(color); text.setTextAlign(align);
        if (text.getLetterSpacing() == 0) text.setLetterSpacing(.06f);
        String shown = android.text.TextUtils.ellipsize(value, text, maxWidth, android.text.TextUtils.TruncateAt.END).toString();
        Paint.FontMetrics m = text.getFontMetrics();
        canvas.drawText(shown, x, centerY - (m.ascent + m.descent) / 2, text);
        text.setTextAlign(Paint.Align.LEFT); text.setLetterSpacing(0);
    }
    /** The orange corner marks at the panel's edges around the selected row. */
    private void brackets(Canvas canvas, RectF r) {
        line.setColor(BRACKET); line.setStrokeWidth(4); line.setStrokeCap(Paint.Cap.BUTT);
        float t = r.top - 4, b = r.bottom + 4, l = r.left + 6, rr = r.right - 6, a = 20;
        corner(canvas, l, t, a, a); corner(canvas, rr, t, -a, a); corner(canvas, l, b, a, -a); corner(canvas, rr, b, -a, -a);
    }
    /** The game's gold chevron, filled, with a darker lower half. */
    private void chevron(Canvas canvas, RectF r, int direction, float glow) {
        float cx = r.centerX(), cy = r.centerY(), h = r.height() * .46f, w = h * .62f, t = h * .55f, d = direction;
        path.reset();
        path.moveTo(cx - w * d, cy - h); path.lineTo(cx - w * d + t * d, cy - h);
        path.lineTo(cx + w * d, cy); path.lineTo(cx - w * d + t * d, cy + h);
        path.lineTo(cx - w * d, cy + h); path.lineTo(cx + (w - t) * d, cy); path.close();
        fill.setShader(new LinearGradient(0, cy - h, 0, cy + h, mix(0xFF8A6410, 0xFFF0B828, .55f + .45f * glow), 0xFF8A6410, Shader.TileMode.CLAMP));
        canvas.drawPath(path, fill);
        fill.setShader(null);
    }
    /** The scroll bar's chevron, up (-1) or down (1). */
    private void vChevron(Canvas canvas, float cx, float cy, int direction) {
        float w = 16, h = 12, t = 8, d = direction;
        path.reset();
        path.moveTo(cx - w, cy - h * d); path.lineTo(cx, cy + (h - t) * d - t * d + t * d); path.lineTo(cx + w, cy - h * d);
        path.lineTo(cx + w, cy - h * d + t * d); path.lineTo(cx, cy + h * d); path.lineTo(cx - w, cy - h * d + t * d); path.close();
        fill.setColor(GOLD); canvas.drawPath(path, fill);
    }
    /** A key cap: a white rounded outline with the key's name (or a pad's back button). */
    private void keyCap(Canvas canvas, RectF r, String key, int glyph) {
        if (glyph == 0) { fill.setColor(0xFF000000); canvas.drawRoundRect(r, 8, 8, fill); }   // the pad's round button stands alone
        if (glyph != 0) { backGlyph(canvas, glyph, r.centerX(), r.centerY(), Math.min(r.width(), r.height()) / 2 - 3); return; }
        line.setColor(WHITE); line.setStrokeWidth(3.5f); canvas.drawRoundRect(inset(r, 2), 8, 8, line);
        text.setTypeface(font(getContext(), false)); text.setTextSize(key.length() > 1 ? 20 : 26); text.setColor(WHITE); text.setTextAlign(Paint.Align.CENTER);
        Paint.FontMetrics m = text.getFontMetrics();
        canvas.drawText(key, r.centerX(), r.centerY() - (m.ascent + m.descent) / 2, text);
        text.setTextAlign(Paint.Align.LEFT);
    }
    /** Which back button a connected pad has: 0 none (touch only), 1 Xbox style B, 2 PlayStation circle. */
    java.util.function.IntSupplier padGlyph;
    private void backGlyph(Canvas canvas, int glyph, float cx, float cy, float radius) {
        if (glyph == 2) {   // PlayStation: the pinkish-red circle symbol on a dark button
            fill.setColor(0xFF1C1C1C); canvas.drawCircle(cx, cy, radius, fill);
            line.setColor(0xFFFF6E7E); line.setStrokeWidth(radius * .17f); canvas.drawCircle(cx, cy, radius * .5f, line);
        } else {            // Xbox: a red button with a white B
            fill.setColor(0xFFE0453A); canvas.drawCircle(cx, cy, radius, fill);
            text.setTypeface(font(getContext(), true)); text.setTextSize(radius * 1.35f); text.setColor(WHITE); text.setTextAlign(Paint.Align.LEFT);
            android.graphics.Rect bounds = new android.graphics.Rect(); text.getTextBounds("B", 0, 1, bounds);
            canvas.drawText("B", cx - bounds.exactCenterX(), cy - bounds.exactCenterY(), text);
        }
    }
    /** The game's slider: a dark track with ten gold segments, filled up to the value. */
    private void segments(Canvas canvas, RectF area, float fraction, boolean enabled) {
        float cy = area.centerY(), h = 14, l = area.left + 10, r = area.right - 10;
        fill.setColor(TRACK_EDGE); canvas.drawRect(l - 4, cy - h / 2 - 3, r + 4, cy + h / 2 + 3, fill);
        fill.setColor(TRACK); canvas.drawRect(l - 2, cy - h / 2 - 1, r + 2, cy + h / 2 + 1, fill);
        float f = Math.max(0, Math.min(1, fraction)), end = l + (r - l) * f, seg = (r - l) / 10, gap = 4;
        if (end <= l) return;
        canvas.save(); canvas.clipRect(l, cy - h, end, cy + h);
        fill.setShader(enabled ? new LinearGradient(0, cy - h / 2, 0, cy + h / 2, new int[]{0xFFE8C058, GOLD, GOLD_DARK}, null, Shader.TileMode.CLAMP) : null);
        if (!enabled) fill.setColor(DISABLED);
        for (int i = 0; i < 10; i++) canvas.drawRoundRect(new RectF(l + i * seg + gap / 2, cy - h / 2 + 2, l + (i + 1) * seg - gap / 2, cy + h / 2 - 2), 4, 4, fill);
        fill.setShader(null);
        canvas.restore();
    }
    private static RectF inset(RectF r, float by) { return new RectF(r.left + by, r.top + by, r.right - by, r.bottom - by); }

    // Pad

    static final int PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_ACCEPT = 16, PAD_BACK = 32;
    /** One step from a pad: up and down move through the rows (and the answers of a question) and on to the
     *  buttons below the panel, left and right change the value, accept activates, back presses the screen's
     *  last button (Back) or the question's safe answer. */
    void pad(int key) {
        if (dialogText != null) {
            if (key == PAD_UP || key == PAD_LEFT) dialogSelected = Math.max(0, dialogSelected - 1);
            else if (key == PAD_DOWN || key == PAD_RIGHT) dialogSelected = Math.min(dialogButtons.length - 1, dialogSelected + 1);
            else if (key == PAD_ACCEPT) choose(dialogSelected);
            else if (key == PAD_BACK) choose(dialogButtons.length - 1);
            invalidate(); return;
        }
        if (screen == null) return;
        List<Item> list = shown();
        if (key == PAD_BACK) { back(); invalidate(); return; }
        if (padButton >= 0 || list.isEmpty()) {
            if (padButton < 0) padButton = 0;
            if (key == PAD_UP) { if (!list.isEmpty()) { padButton = -1; row = list.size() - 1; } }
            else if (key == PAD_LEFT) { if (padButton > 0) padButton--; }
            else if (key == PAD_RIGHT || key == PAD_DOWN) { if (padButton < screen.buttons.length - 1) padButton++; }
            else if (key == PAD_ACCEPT && padButton < screen.buttons.length && screen.pressed != null) { int b = padButton; screen.pressed.accept(b); }
        } else {
            Item item = list.get(row);
            boolean enabled = item.enabled == null || item.enabled.get();
            if (key == PAD_UP) { if (row > 0) row--; }
            else if (key == PAD_DOWN) { if (row < list.size() - 1) row++; else if (screen.buttons.length > 0) padButton = 0; }
            else if (enabled && key == PAD_LEFT) { if (item.amount != null) item.setAmount.accept(item.amount.get() - (item.step > 0 ? item.step : .05f)); else if (item.left != null) item.left.run(); }
            else if (enabled && key == PAD_RIGHT) { if (item.amount != null) item.setAmount.accept(item.amount.get() + (item.step > 0 ? item.step : .05f)); else if (item.right != null) item.right.run(); }
            else if (enabled && key == PAD_ACCEPT) { if (item.activate != null) item.activate.run(); else if (item.right != null) item.right.run(); }
            // Keep the selected row inside the panel.
            if (screen != null && padButton < 0) {
                float top = ROW_TOP + row * ROW_H, bottom = top + ROW_H;
                if (top - scroll < ROW_TOP) scroll = top - ROW_TOP;
                else if (bottom - scroll > ROWS_BOTTOM) scroll = bottom - ROWS_BOTTOM;
                scroll = Math.max(0, scroll);
            }
        }
        invalidate();
    }
    private void back() {
        if (screen.buttons.length > 0 && screen.pressed != null) screen.pressed.accept(screen.buttons.length - 1);
        else close();
    }

    // Touch

    @Override public boolean onTouchEvent(MotionEvent e) {
        if (!isOpen()) return false;   // the controls underneath get it
        float x = (e.getX() - offsetX) / scale, y = (e.getY() - offsetY) / scale;
        int action = e.getActionMasked();
        if (dialogText != null) {
            if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_MOVE)
                for (int i = 0; i < dialogButtons.length; i++) if (dialogButton(i).contains(x, y)) { dialogSelected = i; invalidate(); }
            if (action == MotionEvent.ACTION_UP)
                for (int i = 0; i < dialogButtons.length; i++) if (dialogButton(i).contains(x, y)) { choose(i); break; }
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            dragging = false; sliding = false; dragStartY = y; scrollStart = scroll; pressedButton = -1; padButton = -1;
            for (int i = 0; i < screen.buttons.length; i++) if (button(i).contains(x, y)) pressedButton = i;
            int hit = rowAt(x, y);
            if (hit >= 0) {
                row = hit;
                Item item = shown().get(hit);
                RectF r = rowRect(hit, scroll);
                if (item.amount != null && barArea(item, r).contains(x, y)) { sliding = true; slide(item, r, x); }
            }
            invalidate();
        } else if (action == MotionEvent.ACTION_MOVE) {
            if (sliding) { Item item = shown().get(row); slide(item, rowRect(row, scroll), x); }
            else if (Math.abs(y - dragStartY) > 20 && scrollMax > 0) { dragging = true; scroll = Math.max(0, Math.min(scrollMax, scrollStart - (y - dragStartY))); invalidate(); }
        } else if (action == MotionEvent.ACTION_UP) {
            if (pressedButton >= 0 && button(pressedButton).contains(x, y)) {
                int b = pressedButton; pressedButton = -1; invalidate();
                if (screen.pressed != null) screen.pressed.accept(b);
                return true;
            }
            pressedButton = -1;
            int hit = rowAt(x, y);
            if (!dragging && !sliding && hit == row && hit >= 0) tapRow(shown().get(hit), rowRect(hit, scroll), x);
            invalidate();
        } else if (action == MotionEvent.ACTION_CANCEL) { pressedButton = -1; invalidate(); }
        return true;
    }
    private int rowAt(float x, float y) {
        if (y < PANEL_T + BAND_T + SEP || y > PANEL_B - BAND_B - SEP || x < PANEL_L || x > PANEL_R) return -1;
        int i = (int) Math.floor((y + scroll - ROW_TOP) / ROW_H);
        return i >= 0 && i < shown().size() ? i : -1;
    }
    private void tapRow(Item item, RectF r, float x) {
        if (item.amount != null) {
            if (leftArrow(r).contains(x, r.centerY())) item.setAmount.accept(item.amount.get() - (item.step > 0 ? item.step : .1f));
            else if (rightArrow(r).contains(x, r.centerY())) item.setAmount.accept(item.amount.get() + (item.step > 0 ? item.step : .1f));
        } else if (item.choice()) {
            // Like the game: the left chevron goes back, anything else forward.
            if (leftArrow(r).contains(x, r.centerY()) && item.left != null) item.left.run();
            else if (item.activate != null && !rightArrow(r).contains(x, r.centerY())) item.activate.run();   // a row with both: the chevrons step, the rest activates
            else if (item.right != null) item.right.run();
        } else if (item.activate != null) item.activate.run();
        invalidate();
    }
    /** A slider's bar: the whole value area, or its right part when the row shows its number too. */
    private RectF barArea(Item item, RectF r) {
        RectF value = valueArea(r);
        return item.value == null ? value : new RectF(value.left + 120, value.top, value.right, value.bottom);
    }
    private void slide(Item item, RectF r, float x) {
        RectF bar = barArea(item, r);
        item.setAmount.accept((x - bar.left - 10) / (bar.width() - 20));
        invalidate();
    }
    private void choose(int index) {
        IntConsumer chosen = dialogChosen;
        dialogText = null; dialogChosen = null;
        invalidate();
        if (chosen != null) chosen.accept(index);
        if (screen == null && dialogText == null) close();
    }
}
