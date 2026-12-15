#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs the Android host test title (tests/android_host_test/title.c) on a connected device.

    run.py <hosttest.apk>

The device must be awake, unlocked and unfolded or folded as it will be tested. The APK
(scripts/build-android-apk.py, package org.ps4recomp.hosttest) is installed with its data cleared,
so the first launch shows the startup settings window. The checks:

  1. first launch: the settings window is shown; OK stores the choice, and the title logs settings
     the runtime then reports (language, Pro mode on, vibration off);
  2. the 1280x720 frame (left half red, right half blue) is on the screen, letterboxed: read back
     with screencap; the pixel checker is shown to reject the frame with its halves swapped;
  3. hardware keyboard keys reach sceKeyboardReadState as USB HID codes: A (0x04), Shift+A with the
     left Shift modifier bit; B makes the title present a 2520x1080 (21:9) frame, which is fitted
     to the display and, on a 21:9 display (the folded Fold7's outer one), fills all of it;
  4. a second launch shows no settings window (the choice is stored) and logs the same settings;
  5. leaving the activity (HOME) quits the game: the host logs it and the process ends.
"""

import io
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

from PIL import Image

PKG = "org.ps4recomp.hosttest"
ACTIVITY = PKG + "/org.ps4recomp.host.GameActivity"
failures = []


def adb(*args, check=True, binary=False):
    r = subprocess.run(["adb", *args], capture_output=True, check=False)
    if check and r.returncode != 0:
        sys.exit(f"adb {' '.join(args)} failed: {r.stderr.decode(errors='replace')}")
    return r.stdout if binary else r.stdout.decode(errors="replace")


def check(ok, what):
    print(("PASS " if ok else "FAIL ") + what, flush=True)
    if not ok:
        failures.append(what)


def log():
    return adb("logcat", "-d", "-s", "ps4recomp:*")


def wait_log(pattern, timeout=20.0):
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, log())
        if m:
            return m
        time.sleep(0.25)
    return None


def find_node(resource_id, timeout=15.0):
    end = time.time() + timeout
    while time.time() < end:
        adb("shell", "uiautomator", "dump", "/data/local/tmp/ps4_ui.xml", check=False)
        xml = adb("shell", "cat", "/data/local/tmp/ps4_ui.xml", check=False)
        if "<hierarchy" in xml:
            for node in ET.fromstring(xml[xml.index("<hierarchy"):]).iter("node"):
                if node.get("resource-id") == resource_id and node.get("package") == PKG:
                    x0, y0, x1, y1 = map(int, re.findall(r"\d+", node.get("bounds")))
                    return (x0 + x1) // 2, (y0 + y1) // 2
        time.sleep(0.5)
    return None


def pid():
    return adb("shell", "pidof", PKG, check=False).strip()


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
    if x0 >= 4:  # bars left and right
        ok &= near(img.getpixel((int(x0 / 2), h // 2)), (0, 0, 0))
    if y0 >= 4:  # bars above and below
        ok &= near(img.getpixel((w // 2, int(y0 / 2))), (0, 0, 0))
    if x0 < 4 and y0 < 4:  # the frame fills the display: its colours reach every edge
        for x, y, c in ((2, h // 2, left), (w - 3, h // 2, right), (w // 4, 2, left), (w // 4, h - 3, left),
                        (w * 3 // 4, 2, right), (w * 3 // 4, h - 3, right)):
            ok &= near(img.getpixel((x, y)), c)
    return ok


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if "mWakefulness=Awake" not in adb("shell", "dumpsys", "power") or \
            "isKeyguardShowing=true" in adb("shell", "dumpsys", "window"):
        sys.exit("the device must be awake and unlocked")
    print(adb("install", "-r", sys.argv[1]).strip().splitlines()[-1])
    adb("shell", "am", "force-stop", PKG)
    adb("shell", "pm", "clear", PKG)

    # 1. First launch: the settings window.
    adb("logcat", "-c")
    adb("shell", "am", "start", "-n", ACTIVITY)
    ok_button = find_node("android:id/button1")
    check(ok_button is not None, "first launch shows the settings window")
    if ok_button:
        adb("shell", "input", "tap", str(ok_button[0]), str(ok_button[1]))
    m = wait_log(r"\[host-test\] settings: language (\d+), pro (\d), vibration (\d)")
    check(m is not None and m.group(2) == "1" and m.group(3) == "0",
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

    print("FAIL" if failures else "PASS", f"({len(failures)} failed)" if failures else "")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
