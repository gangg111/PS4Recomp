#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs a recompiled title's APK (ps4-recomp -target android-arm64) on a connected device and
checks its log.

    run.py <title.apk> <package> <pattern>...

The device must be awake and unlocked. The APK is installed with its data cleared, so the first
launch shows the startup settings window, which is confirmed with OK. Then each pattern (a Python
regular expression) must appear in the runtime's log (logcat tag ps4recomp), in order, within
30 seconds; the runtime must have mapped the guest image from the APK and logged no fatal error.
For hello_world.elf:

    run.py build/hello_world.apk org.ps4recomp.hello_world "Hello world!"
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from android_adb import adb, check, find_node, finish, install_clean, log, require_awake, wait_log  # noqa: E402


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    apk, pkg, patterns = sys.argv[1], sys.argv[2], sys.argv[3:]
    require_awake()
    install_clean(apk, pkg)
    adb("logcat", "-c")
    adb("shell", "am", "start", "-n", pkg + "/org.ps4recomp.host.GameActivity")

    ok_button = find_node(pkg, "android:id/button1")
    check(ok_button is not None, "first launch shows the settings window")
    if ok_button:
        adb("shell", "input", "tap", str(ok_button[0]), str(ok_button[1]))

    m = wait_log(r"Loading guest memory image \((\d+) bytes at offset 0x([0-9a-f]+)\)")
    check(m is not None, f"guest image mapped from the APK: {m.group(0) if m else 'no'}")
    since = m.end() if m else 0
    for p in patterns:
        m = wait_log(p, timeout=30.0)
        found = m is not None and m.start() >= since
        check(found, f"log line /{p}/")
        if found:
            since = m.end()
    fatal = re.findall(r".*(?:FATAL|Failed to|Unresolved).*", log())
    check(not fatal, "no fatal error logged" + ("".join("\n    " + f for f in fatal[:5]) if fatal else ""))

    adb("shell", "am", "force-stop", pkg)
    finish()


if __name__ == "__main__":
    main()
