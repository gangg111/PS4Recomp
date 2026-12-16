# SPDX-License-Identifier: GPL-2.0-or-later
"""What the Android device tests share: adb, logcat of the runtime (tag ps4recomp), the activity's
windows found with uiautomator, and the PASS/FAIL record."""

import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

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


def _find(pkg, match, timeout):
    """The centres of the views of package pkg on the screen that match (a node predicate), in
    the order of the view tree; polls until there is one or timeout passes (then [])."""
    end = time.time() + timeout
    while True:
        adb("shell", "uiautomator", "dump", "/data/local/tmp/ps4_ui.xml", check=False)
        xml = adb("shell", "cat", "/data/local/tmp/ps4_ui.xml", check=False)
        found = []
        if "<hierarchy" in xml:
            for node in ET.fromstring(xml[xml.index("<hierarchy"):]).iter("node"):
                if node.get("package") == pkg and match(node):
                    x0, y0, x1, y1 = map(int, re.findall(r"\d+", node.get("bounds")))
                    found.append(((x0 + x1) // 2, (y0 + y1) // 2))
        if found or time.time() >= end:
            return found
        time.sleep(0.5)


def find_node(pkg, resource_id, timeout=15.0):
    """The centre of the view resource_id of package pkg on the screen, or None."""
    found = _find(pkg, lambda n: n.get("resource-id") == resource_id, timeout)
    return found[0] if found else None


def find_text(pkg, text, timeout=15.0):
    """The centre of a view of package pkg showing exactly text, or None."""
    found = _find(pkg, lambda n: n.get("text") == text, timeout)
    return found[0] if found else None


def find_class(pkg, cls, timeout=15.0):
    """The centres of the views of class cls (e.g. android.widget.CheckBox) of package pkg."""
    return _find(pkg, lambda n: n.get("class") == cls, timeout)


def pid(pkg):
    return adb("shell", "pidof", pkg, check=False).strip()


def require_awake():
    if "mWakefulness=Awake" not in adb("shell", "dumpsys", "power") or \
            "isKeyguardShowing=true" in adb("shell", "dumpsys", "window"):
        sys.exit("the device must be awake and unlocked")


def install_clean(apk, pkg):
    """Installs apk with the package's data cleared (the next launch is a first launch)."""
    print(adb("install", "-r", apk).strip().splitlines()[-1])
    adb("shell", "am", "force-stop", pkg)
    adb("shell", "pm", "clear", pkg)


def finish():
    print("FAIL" if failures else "PASS", f"({len(failures)} failed)" if failures else "")
    sys.exit(1 if failures else 0)
