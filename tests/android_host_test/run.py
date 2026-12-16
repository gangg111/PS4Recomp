#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs the Android host test title (tests/android_host_test/title.c) on a connected device.

    run.py <hosttest.apk>

The device must be awake, unlocked and unfolded or folded as it will be tested. The APK
(scripts/build-android-apk.py, package org.ps4recomp.hosttest) is installed with its data cleared,
so the first launch shows the startup settings window. The checks:

  1. first launch: the settings window is shown; vibration is ticked and OK stores the choice, and
     the title logs settings the runtime then reports (language, Pro mode on, vibration on);
  2. the 1280x720 frame (left half red, right half blue) is on the screen, letterboxed: read back
     with screencap; the pixel checker is shown to reject the frame with its halves swapped;
  3. hardware keyboard keys reach sceKeyboardReadState as USB HID codes: A (0x04), Shift+A with the
     left Shift modifier bit; B makes the title present a 2520x1080 (21:9) frame, which is fitted
     to the display and, on a 21:9 display (the folded Fold7's outer one), fills all of it;
     D makes the title open a Yes/No message dialog: it shows the game's text, tapping No finishes
     it with the result the library reports for No (OK, button 2), and the panel closes;
     S makes the title open a save data list: it shows the game's new saved data item and not a
     directory that does not exist, Save finishes it with that item; then a progress bar dialog
     with the game's text stays up until the title closes it, and its panel goes away;
  3a. the on-screen controls (TouchPad) reach scePadReadState: taps and holds on Cross, L2 and the
     touch pad click, a finger between Cross and Circle holding both, the left stick dragged right;
     their spots are computed here from the default layout (distances from the nearest edge in
     units of min(density, width / 820)); the menu button opens the controls' menu, which darkens
     the game, and Back closes it. One finger at a time: "adb shell input" cannot touch with two;
  3b. game controller events reach scePadReadState (injected with "adb shell input gamepad" and
     "input joystick", which go through the activity's dispatch as a controller's do, though not
     through a kernel driver and key layout file): A, B, X, Y as Cross, Circle, Square, Triangle,
     the d-pad, L2 with its trigger fully pulled, Start and Select as Options, the left stick; the
     keyboard's W pushes the left stick up (the keyboard to pad layout); Triangle makes the title set
     a rumble and a light bar colour, which the host sends to the controller the pad follows: the
     injecting device has neither, and the host says so; after the controller is used the on-screen
     controls make way (Cross is no longer drawn) and a touch brings them back;
  4. a second launch shows no settings window (the choice is stored) and logs the same settings;
  5. leaving the activity (HOME) quits the game: the host logs it and the process ends.
"""

import io
import os
import re
import sys
import time

from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from android_adb import adb, check, failures, finish, install_clean, log, require_awake, wait_log  # noqa: E402
from android_adb import find_class, find_node as find_node_of, find_text, pid as pid_of  # noqa: E402

PKG = "org.ps4recomp.hosttest"
ACTIVITY = PKG + "/org.ps4recomp.host.GameActivity"


def find_node(resource_id, timeout=15.0):
    return find_node_of(PKG, resource_id, timeout)


def pid():
    return pid_of(PKG)


def screenshot():
    """The display that is on (a foldable has two; screencap without -d warns into its output)."""
    displays = adb("shell", "dumpsys", "display")
    on = [m.group(1) for m in re.finditer(r'DisplayDeviceInfo\{[^\n]*?uniqueId="local:(\d+)"[^\n]*?, state ON,',
                                          displays)]
    if len(on) != 1:
        sys.exit(f"expected one built-in display on, found {on}")
    return Image.open(io.BytesIO(adb("exec-out", "screencap", "-d", on[0], "-p", binary=True))).convert("RGB")


def frame_ok(img, swapped=False, size=(1280, 720)):
    """The frame's left half red and right half blue (swapped: the other way), fitted to the
    display and letterboxed in black."""
    w, h = img.size
    sx = min(w / size[0], h / size[1])
    fw, fh = size[0] * sx, size[1] * sx
    x0, y0 = (w - fw) / 2, (h - fh) / 2
    red, blue = (255, 0, 0), (0, 0, 255)
    left, right = (blue, red) if swapped else (red, blue)

    def near(p, c):
        return all(abs(a - b) <= 8 for a, b in zip(p[:3], c))

    ok = near(img.getpixel((int(x0 + fw * 0.25), int(y0 + fh / 2))), left)
    ok &= near(img.getpixel((int(x0 + fw * 0.75), int(y0 + fh / 2))), right)
    if x0 >= 4:  # bars left and right (above the on-screen d-pad, which is drawn over the left bar)
        ok &= near(img.getpixel((int(x0 / 2), int(h * 0.3))), (0, 0, 0))
    if y0 >= 4:  # bars above and below
        ok &= near(img.getpixel((w // 2, int(y0 / 2))), (0, 0, 0))
    if x0 < 4 and y0 < 4:  # the frame fills the display: its colours reach every edge
        for x, y, c in ((2, h // 2, left), (w - 3, h // 2, right), (w // 4, 2, left), (w // 4, h - 3, left),
                        (w * 3 // 4, 2, right), (w * 3 // 4, h - 3, right)):
            ok &= near(img.getpixel((x, y)), c)
    return ok


def near_frame(p):
    """A pixel of the bare 21:9 frame or its letterbox (red, blue or black): nothing drawn over it."""
    return any(all(abs(a - b) <= 8 for a, b in zip(p[:3], c)) for c in ((255, 0, 0), (0, 0, 255), (0, 0, 0)))


def layout_scale(size):
    """The on-screen controls' layout unit in pixels: min(density, width / 820) (TouchPad)."""
    density = int(re.findall(r"density: (\d+)", adb("shell", "wm", "density"))[-1]) / 160
    return min(density, size[0] / 820)


def overlay(size, ex, ey):
    """The screen pixel of a spot of the on-screen controls' default layout: ex, ey from the nearest
    edge (negative: from the right or bottom) in layout units (TouchPad.layoutControls)."""
    s = layout_scale(size)
    uw, uh = size[0] / s, size[1] / s
    x = ex if ex >= 0 else uw + ex
    y = ey if ey >= 0 else uh + ey
    return round(x * s), round(y * s)


def touch(point, ms=None):
    """A tap, or a finger held still for ms."""
    if ms is None:
        adb("shell", "input", "tap", str(point[0]), str(point[1]))
    else:
        adb("shell", "input", "swipe", str(point[0]), str(point[1]), str(point[0]), str(point[1]), str(ms))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    require_awake()
    install_clean(sys.argv[1], PKG)

    # 1. First launch: the settings window.
    adb("logcat", "-c")
    adb("shell", "am", "start", "-n", ACTIVITY)
    ok_button = find_node("android:id/button1")
    check(ok_button is not None, "first launch shows the settings window")
    boxes = find_class(PKG, "android.widget.CheckBox", 5)  # Pro mode, vibration, remember
    check(len(boxes) == 3, f"the settings window has three check boxes ({len(boxes)})")
    if len(boxes) == 3:
        adb("shell", "input", "tap", str(boxes[1][0]), str(boxes[1][1]))
    if ok_button:
        adb("shell", "input", "tap", str(ok_button[0]), str(ok_button[1]))
    m = wait_log(r"\[host-test\] settings: language (\d+), pro (\d), vibration (\d)")
    check(m is not None and m.group(2) == "1" and m.group(3) == "1",
          f"settings reported after OK: {m.group(0) if m else 'none'}")
    first = m.group(0) if m else None

    # 2. The frame on the screen.
    check(wait_log(r"\[host-test\] presented 1280x720") is not None, "frame presented")
    time.sleep(1.0)
    img = screenshot()
    check(frame_ok(img), f"frame on the screen ({img.size[0]}x{img.size[1]})")
    check(not frame_ok(img, swapped=True), "the pixel checker rejects a frame with its halves swapped")

    # 3. Keyboard.
    adb("shell", "input", "keyboard", "keyevent", "--duration", "400", "KEYCODE_A")
    check(wait_log(r"keyboard: keys 04 mods 00", 5) is not None, "key A read as HID 0x04")
    check(wait_log(r"keyboard: keys 04 mods 00[^\n]*\n(?:.*\n)*?.*keyboard: keys none", 5) is not None,
          "key A released")
    adb("shell", "input", "keyboard", "keycombination", "-t", "400", "KEYCODE_SHIFT_LEFT", "KEYCODE_A")
    check(wait_log(r"keyboard: keys e1 04 mods 02", 5) is not None, "Shift+A read as HID 0xE1 0x04, left Shift bit")

    adb("shell", "input", "keyboard", "keyevent", "--duration", "200", "KEYCODE_B")
    check(wait_log(r"\[host-test\] presented 2520x1080", 5) is not None, "B: 21:9 frame presented")
    time.sleep(1.0)
    img = screenshot()
    w, h = img.size
    check(frame_ok(img, size=(2520, 1080)), f"21:9 frame on the screen ({w}x{h})")
    if abs(w / h - 2520 / 1080) < 0.01:
        check(not frame_ok(img, size=(1280, 720)), "21:9 display: the frame is not letterboxed as 16:9")
    check(not frame_ok(img, swapped=True, size=(2520, 1080)), "the pixel checker rejects a swapped 21:9 frame")

    # 3a. The on-screen controls.
    size = screenshot().size
    middle = size[0] / layout_scale(size) / 2   # the screen's middle in layout units
    pad = r"\[host-test\] pad: buttons "
    cross = overlay(size, -95, -185 + 52)
    for what, point, ms, bits in (("tap on Cross", cross, None, "04000"), ("Cross held", cross, 500, "04000"),
                                  ("between Cross and Circle", overlay(size, -95 + 26, -185 + 26), 500, "06000"),
                                  ("touch pad click", overlay(size, middle, 34), 500, "100000")):
        adb("logcat", "-c")
        touch(point, ms)
        check(wait_log(pad + bits + r" left 128 128", 5) is not None, f"on-screen {what} read as {bits}")
        check(wait_log(pad + r"00000 left 128 128 right 128 128 l2 0 r2 0", 5) is not None, f"on-screen {what} released")
    adb("logcat", "-c")
    touch(overlay(size, 60, 34), 500)
    check(wait_log(pad + r"00100 left 128 128 right 128 128 l2 255 r2 0", 5) is not None,
          "on-screen L2: the L2 bit and the trigger fully pulled")
    # The left stick (radius 75 units, full deflection at 0.58 of it) dragged 60 units right.
    adb("logcat", "-c")
    x0, y0 = overlay(size, 220, -95)
    x1, _ = overlay(size, 280, -95)
    adb("shell", "input", "swipe", str(x0), str(y0), str(x1), str(y0), "800")
    check(wait_log(pad + r"00000 left 255 128 ", 5) is not None, "on-screen left stick dragged right: x 255")
    check(wait_log(pad + r"00000 left 128 128 right 128 128", 5) is not None, "on-screen left stick back at rest")
    # The menu button: the controls' menu darkens the game; Back closes it and the game goes on.
    frame_px = (size[0] // 2 - size[0] // 8, size[1] // 2)
    before = screenshot().getpixel(frame_px)
    touch(overlay(size, middle - 136, 34))
    time.sleep(1.0)
    dim = screenshot().getpixel(frame_px)
    check(max(dim[:3]) < max(before[:3]) * 0.7, f"the menu button opens the controls' menu over the game ({before} -> {dim})")
    adb("shell", "input", "keyevent", "KEYCODE_BACK")
    time.sleep(1.0)
    after = screenshot().getpixel(frame_px)
    check(abs(max(after[:3]) - max(before[:3])) <= 8 and pid() is not None, f"Back closes the menu, the game stays ({after})")

    # 3b. Game controller.
    pad = r"\[host-test\] pad: buttons "
    for key, bits, what in (("BUTTON_A", "04000", "Cross"), ("BUTTON_B", "02000", "Circle"),
                            ("BUTTON_X", "08000", "Square"), ("DPAD_UP", "00010", "Up"),
                            ("BUTTON_START", "00008", "Options"), ("BUTTON_SELECT", "00008", "Options")):
        adb("logcat", "-c")
        adb("shell", "input", "gamepad", "keyevent", "--duration", "300", "KEYCODE_" + key)
        check(wait_log(pad + bits + r" left 128 128 right 128 128 l2 0 r2 0", 5) is not None,
              f"controller {key} read as {what} ({bits})")
        check(wait_log(pad + r"00000 left 128 128", 5) is not None, f"controller {key} released")
    adb("logcat", "-c")
    adb("shell", "input", "gamepad", "keyevent", "--duration", "300", "KEYCODE_BUTTON_L2")
    check(wait_log(pad + r"00100 left 128 128 right 128 128 l2 255 r2 0", 5) is not None,
          "controller L2: the L2 bit and the trigger fully pulled")
    adb("logcat", "-c")
    adb("shell", "input", "joystick", "motionevent", "MOVE", "1", "0")
    check(wait_log(pad + r"00000 left 255 128 right 128 128", 5) is not None, "left stick right read as x 255")
    adb("shell", "input", "joystick", "motionevent", "MOVE", "0", "0")
    check(wait_log(pad + r"00000 left 128 128 right 128 128", 5) is not None, "left stick back at rest")
    adb("logcat", "-c")
    adb("shell", "input", "keyboard", "keyevent", "--duration", "300", "KEYCODE_W")
    check(wait_log(pad + r"00000 left 128 0 ", 5) is not None, "keyboard W pushes the left stick up")
    adb("logcat", "-c")
    adb("shell", "input", "gamepad", "keyevent", "--duration", "300", "KEYCODE_BUTTON_Y")
    check(wait_log(pad + r"01000 ", 5) is not None, "controller Y read as Triangle")
    check(wait_log(r"\[host-test\] pad: vibration rc 0 light bar rc 0", 5) is not None,
          "scePadSetVibration and scePadSetLightBar succeed")
    check(wait_log(r"\[pad\] rumble: controller -1 has no vibrator", 5) is not None,
          "the rumble went to the controller the pad follows (the injecting device, without a vibrator)")
    check(wait_log(r"\[pad\] light bar colour: the controller has no light the host can set", 5) is not None,
          "the light bar colour went to it too (it has no light)")

    # The controller was used: the on-screen controls made way; a touch brings them back.
    shown_cross = screenshot().getpixel(cross)
    check(near_frame(shown_cross), f"after the controller, Cross is not drawn ({shown_cross})")
    touch(overlay(size, middle, size[1] / layout_scale(size) / 2))
    time.sleep(0.5)
    shown_cross = screenshot().getpixel(cross)
    check(not near_frame(shown_cross), f"a touch brings the on-screen controls back ({shown_cross})")

    adb("shell", "input", "keyboard", "keyevent", "--duration", "200", "KEYCODE_D")
    check(find_text(PKG, "Host test: press No", 10) is not None, "D: the message dialog shows the game's text")
    no = find_text(PKG, "No", 5)
    check(no is not None and find_text(PKG, "Yes", 1) is not None, "the dialog has Yes and No")
    if no:
        adb("shell", "input", "tap", str(no[0]), str(no[1]))
    m = wait_log(r"\[host-test\] msg dialog: rc (-?\d+) result (-?\d+) button (\d+)", 5)
    check(m is not None and m.groups() == ("0", "0", "2"),
          f"No finishes the dialog: result OK, button 2 ({m.group(0) if m else 'none'})")
    check(find_text(PKG, "Host test: press No", 1) is None, "the dialog is closed")

    adb("shell", "input", "keyboard", "keyevent", "--duration", "200", "KEYCODE_S")
    check(find_text(PKG, "Save Game", 10) is not None, "S: the save data list shows its title")
    check(find_text(PKG, "+ Host test save", 3) is not None, "the list offers the game's new saved data item")
    items = find_class(PKG, "android.widget.RadioButton", 3)
    check(len(items) == 1, f"a directory that does not exist is not listed ({len(items)} items)")
    save = find_text(PKG, "Save", 3)
    if save:
        adb("shell", "input", "tap", str(save[0]), str(save[1]))
    m = wait_log(r"\[host-test\] save data list: rc (-?\d+) mode (-?\d+) result (-?\d+) dir '([^']*)'", 5)
    check(m is not None and m.groups() == ("0", "1", "0", ""),
          f"Save chooses the new saved data item: OK, empty directory name ({m.group(0) if m else 'none'})")
    m = wait_log(r"\[host-test\] save data progress: open (-?\d+) set (-?\d+) status (\d+)", 5)
    check(m is not None and m.groups() == ("0", "0", "2"),
          f"the progress bar dialog runs until the game closes it ({m.group(0) if m else 'none'})")
    check(find_text(PKG, "Host test: copying", 3) is not None, "the progress bar dialog shows the game's text")
    m = wait_log(r"\[host-test\] save data progress closed: (-?\d+) status (\d+)", 5)
    check(m is not None and m.groups() == ("0", "3"), f"Close finishes it ({m.group(0) if m else 'none'})")
    time.sleep(0.5)
    check(find_text(PKG, "Host test: copying", 1) is None, "and takes its panel down")

    # 4. Second launch: no window, the same settings.
    adb("shell", "am", "force-stop", PKG)
    adb("logcat", "-c")
    adb("shell", "am", "start", "-n", ACTIVITY)
    m = wait_log(r"\[host-test\] settings: language (\d+), pro (\d), vibration (\d)")
    check(m is not None and m.group(0) == first, f"second launch: stored settings without a window "
                                                 f"({m.group(0) if m else 'none'})")
    check(find_node("android:id/button1", timeout=1.0) is None, "second launch shows no settings window")
    check(wait_log(r"\[host-test\] presented 1280x720") is not None, "second launch: frame presented")

    # 5. Leaving the activity quits the game.
    adb("shell", "input", "keyevent", "KEYCODE_HOME")
    check(wait_log(r"\[ps4-android\] the activity's surface is gone: quitting", 5) is not None,
          "surface lost: the host quits")
    end = time.time() + 10
    while pid() and time.time() < end:
        time.sleep(0.25)
    check(not pid(), "the process has ended")

    finish()


if __name__ == "__main__":
    main()
