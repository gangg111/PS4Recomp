#!/usr/bin/env bash
# Builds the Spike A triangle APK (NativeActivity, no Gradle): glslc -> clang -> aapt2 -> zipalign -> apksigner.
# Usage: ./build.sh            (output: _build/spikea.apk)
set -euo pipefail
SDK=/c/Android/sdk
NDK=$SDK/ndk/28.2.13676358
BT=$SDK/build-tools/35.0.0
JAR=$SDK/platforms/android-35/android.jar
TC=$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin
GLUE=$NDK/sources/android/native_app_glue
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$HERE/_build
rm -rf "$OUT"
mkdir -p "$OUT/lib/arm64-v8a"

for s in vert frag; do
    "$NDK/shader-tools/windows-x86_64/glslc.exe" -mfmt=c -o "$OUT/tri.$s.inc" "$HERE/shaders/tri.$s"
done

"$TC/clang.exe" --target=aarch64-linux-android30 -O2 -fPIC -shared -Wall -Wextra \
    -Wno-unused-parameter -Wno-missing-field-initializers \
    -I"$GLUE" -I"$OUT" -u ANativeActivity_onCreate \
    -Wl,-z,max-page-size=16384 -Wl,--no-undefined \
    -o "$OUT/libspikea.so" "$HERE/triangle.c" "$GLUE/android_native_app_glue.c" \
    -lvulkan -landroid -llog
"$TC/llvm-strip.exe" --strip-unneeded -o "$OUT/lib/arm64-v8a/libspikea.so" "$OUT/libspikea.so"

"$BT/aapt2.exe" link -o "$OUT/base.apk" -I "$JAR" --manifest "$HERE/AndroidManifest.xml"
(cd "$OUT" && py -3.12 -I -c "import sys, zipfile; z = zipfile.ZipFile(sys.argv[1], 'a'); z.write(sys.argv[2], sys.argv[2], zipfile.ZIP_STORED); z.close()" base.apk lib/arm64-v8a/libspikea.so)
"$BT/zipalign.exe" -f -P 16 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$BT/apksigner.bat" sign --ks "$USERPROFILE/.android/debug.keystore" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT/spikea.apk" "$OUT/aligned.apk"
"$BT/apksigner.bat" verify "$OUT/spikea.apk"
ls -la "$OUT/spikea.apk"
