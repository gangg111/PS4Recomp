// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the files of the Android host layer share (ps4_android_host.c, ps4_android_ui.c,
// ps4_android_camera.c, ps4_pad_android.c).

#ifndef PS4_ANDROID_HOST_H
#define PS4_ANDROID_HOST_H

#include <jni.h>
#include <stdbool.h>

#define PS4_ANDROID_LOG_TAG "ps4recomp"

// The calling thread's JNI environment: a thread that is not attached to the Java VM is attached,
// and detached again when it exits.
JNIEnv *ps4_android_env(void);
// The game's activity (a global reference), NULL before nativeStart.
jobject ps4_android_activity(void);
// Aborts when a Java call left an exception: the host's Java side does not throw.
void ps4_android_check(JNIEnv *env);

// Registers the native methods of the system dialogs (ps4_android_ui.c) and the camera
// (ps4_android_camera.c) on the activity class, and looks up the Java methods they call.
bool ps4_android_ui_register(JNIEnv *env, jclass activity_class);
bool ps4_android_camera_register(JNIEnv *env, jclass activity_class);
// Registers the native methods of Gamepads.java (ps4_pad_android.c) and looks up the Java methods
// the pad calls.
bool ps4_android_pad_register(JNIEnv *env);

#endif // PS4_ANDROID_HOST_H
