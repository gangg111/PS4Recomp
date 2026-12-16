// SPDX-License-Identifier: GPL-2.0-or-later
package org.ps4recomp.host;

import android.content.Context;
import android.graphics.Color;
import android.hardware.input.InputManager;
import android.hardware.lights.Light;
import android.hardware.lights.LightState;
import android.hardware.lights.LightsManager;
import android.hardware.lights.LightsRequest;
import android.os.Build;
import android.os.CombinedVibration;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.util.SparseArray;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

/**
 * Game controllers: the key and joystick events of each one become its whole state (buttons as
 * BIT_* bits, sticks and triggers), sent to the pad of the native side (ps4_pad_android.c) on every
 * change. The native side calls back {@link #rumble} and {@link #light} for the controller it
 * follows. Events arrive on the UI thread; the callbacks come from game threads.
 */
final class Gamepads implements InputManager.InputDeviceListener {
    // ps4_pad_android.c PAD_BIT_*
    static final int BIT_A = 1, BIT_B = 1 << 1, BIT_X = 1 << 2, BIT_Y = 1 << 3, BIT_L1 = 1 << 4, BIT_R1 = 1 << 5,
            BIT_L3 = 1 << 6, BIT_R3 = 1 << 7, BIT_START = 1 << 8, BIT_SELECT = 1 << 9, BIT_UP = 1 << 10,
            BIT_DOWN = 1 << 11, BIT_LEFT = 1 << 12, BIT_RIGHT = 1 << 13, BIT_TOUCH = 1 << 14, BIT_L2 = 1 << 15,
            BIT_R2 = 1 << 16;
    private static final int HAT_BITS = BIT_UP | BIT_DOWN | BIT_LEFT | BIT_RIGHT;

    static native void nativePad(int device, int vendor, int bits, float lx, float ly, float rx, float ry, float l2,
                                 float r2);
    static native void nativePadGone(int device);
    static native void nativeReleaseInput();
    static native void nativeScreenControls(int bits, float lx, float ly, float rx, float ry, float l2, float r2);

    /** One controller: its keys and its hat (a d-pad reported as axes) are kept apart, so that a
     *  release on one does not drop a press the other still holds. */
    private static final class Pad {
        int keys, hat;
        float lx, ly, rx, ry, l2, r2;
        int vendor;
        boolean rightStickRxRy; // the right stick is AXIS_RX/RY (no AXIS_Z/RZ)
        int sent = -1;
        float sentLx, sentLy, sentRx, sentRy, sentL2, sentR2;
    }

    private final SparseArray<Pad> pads = new SparseArray<>();
    private final InputManager inputManager;

    Gamepads(Context context) {
        inputManager = (InputManager) context.getSystemService(Context.INPUT_SERVICE);
    }

    /** Follow controllers being connected and removed (onResume; false in onPause). Controllers
     *  removed meanwhile are dropped. */
    void listen(boolean on) {
        if (!on) {
            inputManager.unregisterInputDeviceListener(this);
            return;
        }
        inputManager.registerInputDeviceListener(this, null);
        for (int i = pads.size() - 1; i >= 0; i--) {
            if (InputDevice.getDevice(pads.keyAt(i)) == null) onInputDeviceRemoved(pads.keyAt(i));
        }
    }

    private boolean used;

    /** Whether a controller was used (a button, the hat, a stick or trigger past half way) since the last call. */
    boolean takeUsed() {
        boolean u = used;
        used = false;
        return u;
    }

    /** Whether a controller has been used since the activity started following them. */
    boolean any() { return pads.size() > 0; }

    /** Nothing stays held (paused, focus lost, a system dialog open). */
    void release() {
        for (int i = 0; i < pads.size(); i++) {
            Pad p = pads.valueAt(i);
            p.keys = p.hat = 0;
            p.lx = p.ly = p.rx = p.ry = p.l2 = p.r2 = 0;
            p.sent = -1;
        }
        nativeReleaseInput();
    }

    @Override public void onInputDeviceAdded(int deviceId) {}
    @Override public void onInputDeviceChanged(int deviceId) {}

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        if (pads.get(deviceId) == null) return;
        pads.remove(deviceId);
        nativePadGone(deviceId);
    }

    /** Whether an event comes from a game controller. */
    static boolean fromController(int source, InputDevice device) {
        if ((source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
            return true;
        }
        if (device == null) return false;
        int sources = device.getSources();
        return (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private static int keyBit(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A: return BIT_A;
            case KeyEvent.KEYCODE_BUTTON_B: return BIT_B;
            case KeyEvent.KEYCODE_BUTTON_X: return BIT_X;
            case KeyEvent.KEYCODE_BUTTON_Y: return BIT_Y;
            case KeyEvent.KEYCODE_BUTTON_L1: return BIT_L1;
            case KeyEvent.KEYCODE_BUTTON_R1: return BIT_R1;
            case KeyEvent.KEYCODE_BUTTON_L2: return BIT_L2;
            case KeyEvent.KEYCODE_BUTTON_R2: return BIT_R2;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return BIT_L3;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return BIT_R3;
            case KeyEvent.KEYCODE_BUTTON_START: return BIT_START;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_BACK: // some controllers send their Select / Share button as Back
                return BIT_SELECT;
            case KeyEvent.KEYCODE_DPAD_UP: return BIT_UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return BIT_DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return BIT_LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return BIT_RIGHT;
            default: return 0;
        }
    }

    private Pad pad(int id, InputDevice device) {
        Pad p = pads.get(id);
        if (p != null) return p;
        p = new Pad();
        if (device != null) {
            p.vendor = device.getVendorId();
            p.rightStickRxRy = device.getMotionRange(MotionEvent.AXIS_Z) == null &&
                    device.getMotionRange(MotionEvent.AXIS_RX) != null;
        }
        pads.put(id, p);
        return p;
    }

    /** A controller's key; returns whether it is one of the pad's (then consumed). */
    boolean key(KeyEvent event) {
        int bit = keyBit(event.getKeyCode());
        if (bit == 0) return false;
        int action = event.getAction();
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) return true;
        Pad p = pad(event.getDeviceId(), event.getDevice());
        if (action == KeyEvent.ACTION_DOWN) p.keys |= bit;
        else p.keys &= ~bit;
        send(event.getDeviceId(), p);
        if (action == KeyEvent.ACTION_DOWN) used = true;
        return true;
    }

    /** A controller's joystick event; returns whether it was one. */
    boolean motion(MotionEvent event) {
        if ((event.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK ||
                event.getAction() != MotionEvent.ACTION_MOVE) {
            return false;
        }
        Pad p = pad(event.getDeviceId(), event.getDevice());
        p.lx = event.getAxisValue(MotionEvent.AXIS_X);
        p.ly = event.getAxisValue(MotionEvent.AXIS_Y);
        p.rx = event.getAxisValue(p.rightStickRxRy ? MotionEvent.AXIS_RX : MotionEvent.AXIS_Z);
        p.ry = event.getAxisValue(p.rightStickRxRy ? MotionEvent.AXIS_RY : MotionEvent.AXIS_RZ);
        p.l2 = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
        p.r2 = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
        float hx = event.getAxisValue(MotionEvent.AXIS_HAT_X), hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
        p.hat = (hx < -0.5f ? BIT_LEFT : 0) | (hx > 0.5f ? BIT_RIGHT : 0) | (hy < -0.5f ? BIT_UP : 0) |
                (hy > 0.5f ? BIT_DOWN : 0);
        send(event.getDeviceId(), p);
        // A stick past half way, a trigger past half way or the hat: the player is on the controller
        // (not a stick resting off centre).
        if (p.hat != 0 || Math.max(Math.max(Math.abs(p.lx), Math.abs(p.ly)), Math.max(Math.abs(p.rx), Math.abs(p.ry))) > .5f ||
                Math.max(p.l2, p.r2) > .5f) {
            used = true;
        }
        return true;
    }

    private static void send(int id, Pad p) {
        int bits = p.keys | (p.hat & HAT_BITS);
        if (bits == p.sent && p.lx == p.sentLx && p.ly == p.sentLy && p.rx == p.sentRx && p.ry == p.sentRy &&
                p.l2 == p.sentL2 && p.r2 == p.sentR2) {
            return;
        }
        p.sent = bits;
        p.sentLx = p.lx;
        p.sentLy = p.ly;
        p.sentRx = p.rx;
        p.sentRy = p.ry;
        p.sentL2 = p.l2;
        p.sentR2 = p.r2;
        nativePad(id, p.vendor, bits, p.lx, p.ly, p.rx, p.ry, p.l2, p.r2);
    }

    // Rumble: the levels of the large (left) and small (right) motor, 0..255; 0 and 0 stop. A
    // level holds until the next call (a waveform repeating forever). Returns false when the
    // controller has no vibrator.
    static boolean rumble(int id, int large, int small) {
        InputDevice device = InputDevice.getDevice(id);
        if (device == null) return false;
        if (Build.VERSION.SDK_INT >= 31) {
            VibratorManager manager = device.getVibratorManager();
            int[] ids = manager.getVibratorIds();
            if (ids.length == 0) return false;
            if (large == 0 && small == 0) {
                manager.cancel();
                return true;
            }
            CombinedVibration.ParallelCombination all = CombinedVibration.startParallel();
            if (ids.length >= 2) {
                all.addVibrator(ids[0], level(manager.getVibrator(ids[0]), large));
                all.addVibrator(ids[1], level(manager.getVibrator(ids[1]), small));
            } else {
                all.addVibrator(ids[0], level(manager.getVibrator(ids[0]), Math.max(large, small)));
            }
            manager.vibrate(all.combine());
            return true;
        }
        @SuppressWarnings("deprecation")
        Vibrator vibrator = device.getVibrator();
        if (!vibrator.hasVibrator()) return false;
        if (large == 0 && small == 0) vibrator.cancel();
        else vibrator.vibrate(level(vibrator, Math.max(large, small)));
        return true;
    }

    private static VibrationEffect level(Vibrator vibrator, int level) {
        int amplitude = level == 0 ? 0 : vibrator.hasAmplitudeControl() ? level : VibrationEffect.DEFAULT_AMPLITUDE;
        return VibrationEffect.createWaveform(new long[] {1000}, new int[] {amplitude}, 0);
    }

    // The light bar: set the colour of the controller's RGB light, or (set false) give the light
    // back to the system. Returns false when the controller has no RGB light.
    private static LightsManager.LightsSession lightSession;
    private static int lightDevice = Integer.MIN_VALUE; // none (-1 is a device id)

    static synchronized boolean light(int id, boolean set, int r, int g, int b) {
        if (Build.VERSION.SDK_INT < 31) return false;
        if (lightSession != null && (lightDevice != id || !set)) {
            lightSession.close();
            lightSession = null;
            lightDevice = Integer.MIN_VALUE;
        }
        InputDevice device = InputDevice.getDevice(id);
        if (device == null) return false;
        LightsManager manager = device.getLightsManager();
        Light rgb = null;
        for (Light l : manager.getLights()) {
            if (l.hasRgbControl()) {
                rgb = l;
                break;
            }
        }
        if (rgb == null) return false;
        if (!set) return true;
        if (lightSession == null) {
            lightSession = manager.openSession();
            lightDevice = id;
        }
        LightState state = new LightState.Builder().setColor(Color.rgb(r, g, b)).build();
        lightSession.requestLights(new LightsRequest.Builder().addLight(rgb, state).build());
        return true;
    }
}
