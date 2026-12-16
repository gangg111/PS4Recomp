#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds the Android APK of a recompiled title from its shared library (libps4title.so) and the
host activity (pkg/runtime/android/app), with the Android SDK's own tools: javac (JDK 11 or newer),
d8, aapt2, zipalign and apksigner. No Gradle.

    build-android-apk.py --lib <libps4title.so> --package org.example.game --label "Game" --out game.apk

The library is stored uncompressed and 16 KiB aligned (zipalign -P 16), so Android maps it from
the APK. A recompiled game's guest memory image (--guest-image, its guest_image.bin) becomes the
asset guest_image.bin, also stored uncompressed and 16 KiB aligned: the runtime maps it from the
APK (pkg/runtime/android/host/ps4_android_host.c). The APK is signed with the given keystore, by default the Android debug keystore
(~/.android/debug.keystore): a test build, not a release.

--icon is the launcher icon's foreground layer, a PNG of 108 dp (ps4-recomp writes one, 432 px,
from the game's icon): it becomes an adaptive icon on a black background.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
APP = REPO / "pkg" / "runtime" / "android" / "app"


def find_sdk(arg):
    for c in (arg, os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT"),
              str(Path.home() / "AppData" / "Local" / "Android" / "Sdk"), str(Path.home() / "Android" / "Sdk")):
        if c and Path(c, "platforms").is_dir():
            return Path(c)
    sys.exit("Android SDK not found: pass --sdk or set ANDROID_HOME")


def newest(directory, prefix=""):
    def key(p):
        return [int(x) if x.isdigit() else x for x in p.name.replace(prefix, "").replace("-", ".").split(".")]
    entries = [p for p in directory.iterdir() if p.is_dir() and p.name.startswith(prefix)]
    if not entries:
        sys.exit(f"nothing in {directory}")
    return max(entries, key=key)


def tool(build_tools, name):
    for ext in ("", ".exe", ".bat"):
        p = build_tools / (name + ext)
        if p.exists():
            return str(p)
    sys.exit(f"{name} not in {build_tools}")


def run(cmd):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--lib", required=True, help="the title's shared library")
    ap.add_argument("--package", required=True, help="Android package name")
    ap.add_argument("--guest-image", help="the title's guest memory image (guest_image.bin)")
    ap.add_argument("--label", required=True, help="application name")
    ap.add_argument("--out", required=True, help="APK to write")
    ap.add_argument("--version-code", default="1")
    ap.add_argument("--version-name", default="1.0")
    ap.add_argument("--sdk", help="Android SDK (default: ANDROID_HOME, then the usual places)")
    ap.add_argument("--keystore", default=str(Path.home() / ".android" / "debug.keystore"))
    ap.add_argument("--ks-pass", default="pass:android", help="apksigner --ks-pass value")
    ap.add_argument("--ks-alias", default="androiddebugkey")
    ap.add_argument("--strip", help="llvm-strip to drop the library's debug sections with")
    ap.add_argument("--icon", help="launcher icon foreground layer (PNG, 108 dp square)")
    a = ap.parse_args()

    sdk = find_sdk(a.sdk)
    platform = newest(sdk / "platforms", "android-")
    android_jar = platform / "android.jar"
    build_tools = newest(sdk / "build-tools")
    javac = shutil.which("javac") or sys.exit("javac (JDK 11 or newer) not on PATH")

    with tempfile.TemporaryDirectory(prefix="ps4apk-") as tmp:
        tmp = Path(tmp)
        manifest = (APP / "AndroidManifest.xml").read_text(encoding="utf-8")
        manifest = manifest.replace("@ICON@", '\n        android:icon="@mipmap/ic_launcher"' if a.icon else "")
        for k, v in {"@PACKAGE@": a.package, "@LABEL@": a.label, "@VERSION_CODE@": a.version_code,
                     "@VERSION_NAME@": a.version_name}.items():
            manifest = manifest.replace(k, v.replace("&", "&amp;").replace('"', "&quot;").replace("<", "&lt;"))
        (tmp / "AndroidManifest.xml").write_text(manifest, encoding="utf-8")

        classes = tmp / "classes"
        classes.mkdir()
        sources = sorted(str(p) for p in (APP / "src").rglob("*.java"))
        run([javac, "--release", "11", "-classpath", android_jar, "-d", classes, "-Xlint:all", "-Werror", *sources])
        dex = tmp / "dex"
        dex.mkdir()
        run([tool(build_tools, "d8"), "--release", "--min-api", "30", "--lib", android_jar, "--output", dex,
             *sorted(classes.rglob("*.class"))])

        flats = []
        if a.icon:
            res = tmp / "res"
            (res / "drawable-nodpi").mkdir(parents=True)
            (res / "mipmap-anydpi").mkdir()
            shutil.copy(a.icon, res / "drawable-nodpi" / "ic_launcher_foreground.png")
            (res / "mipmap-anydpi" / "ic_launcher.xml").write_text(
                '<?xml version="1.0" encoding="utf-8"?>\n'
                '<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">\n'
                '    <background android:drawable="@android:color/black" />\n'
                '    <foreground android:drawable="@drawable/ic_launcher_foreground" />\n'
                '</adaptive-icon>\n', encoding="utf-8")
            compiled = tmp / "compiled"
            compiled.mkdir()
            for f in sorted(p for p in res.rglob("*") if p.is_file()):
                run([tool(build_tools, "aapt2"), "compile", "-o", compiled, f])
            flats = sorted(compiled.glob("*.flat"))

        base = tmp / "base.apk"
        run([tool(build_tools, "aapt2"), "link", "-o", base, "--manifest", tmp / "AndroidManifest.xml",
             "-I", android_jar, *flats])

        lib = Path(a.lib)
        if a.strip:
            stripped = tmp / "libps4title.so"
            run([a.strip, "--strip-debug", "-o", stripped, lib])
            lib = stripped
        unaligned = tmp / "unaligned.apk"
        shutil.copy(base, unaligned)
        with zipfile.ZipFile(unaligned, "a") as z:
            z.write(dex / "classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
            z.write(lib, "lib/arm64-v8a/libps4title.so", compress_type=zipfile.ZIP_STORED)
            # The activity's assets (the on-screen controls' fonts, with their licences).
            for f in sorted((APP / "assets").rglob("*")):
                if f.is_file():
                    z.write(f, "assets/" + f.relative_to(APP / "assets").as_posix(), compress_type=zipfile.ZIP_DEFLATED)
            if a.guest_image:
                z.write(a.guest_image, "assets/guest_image.bin", compress_type=zipfile.ZIP_STORED)

        aligned = tmp / "aligned.apk"
        # Every uncompressed entry 16 KiB aligned: the guest image is mapped at its offset, which
        # must be a multiple of the page size (4 or 16 KiB).
        run([tool(build_tools, "zipalign"), "-f", "-P", "16", "16384", unaligned, aligned])
        out = Path(a.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        # apksigner otherwise aligns every entry but the libraries to 4 bytes again.
        run([tool(build_tools, "apksigner"), "sign", "--alignment-preserved", "--ks", a.keystore,
             "--ks-pass", a.ks_pass, "--ks-key-alias", a.ks_alias, "--out", out, aligned])
        run([tool(build_tools, "apksigner"), "verify", out])
        run([tool(build_tools, "zipalign"), "-c", "-P", "16", "16384", out])
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
