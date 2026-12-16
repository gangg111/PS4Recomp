// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android host of libScePad (ps4_pad_host.h). The activity (Gamepads.java) forwards the key
// and joystick events of every game controller as that controller's whole state; this file keeps
// the latest state of each one, maps it (ps4_pad_map.h), follows the one used last, and plays the
// game's rumble and light bar on it through the controller's own vibrators and lights
// (InputDevice.getVibratorManager, InputDevice.getLightsManager).
//
// Facts:
// - Android names a controller's face buttons by position, whatever their labels: the key layout
//   files of AOSP (frameworks/base/data/keyboards) put the bottom button on BUTTON_A, right on
//   BUTTON_B, left on BUTTON_X and top on BUTTON_Y for a DualSense (Vendor_054c_Product_0ce6.kl:
//   Cross 0x130 BUTTON_A, Circle 0x131 BUTTON_B, Triangle 0x133 BUTTON_Y, Square 0x134 BUTTON_X),
//   a DualShock 4 (Vendor_054c_Product_09cc.kl) and a Switch Pro Controller
//   (Vendor_057e_Product_2009.kl). So a read maps like GameController's "label" names of an Xbox
//   pad: BUTTON_A is Cross. For PS4_PAD_LAYOUT=label on a Nintendo pad the labels are put back
//   (its label A is the right button, BUTTON_B).
// - The DualSense / DualShock 4 touch pad is a device of its own on Linux (hid-playstation); its
//   fingers and click do not arrive with the controller's events, so they are not read here.
// - Two vibrators of a controller (a kernel FF_RUMBLE device): id 0 plays the strong (large, left
//   grip) motor and id 1 the weak (small, right grip) one.
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps4_android_host.h"
#include "ps4_pad.h"
#include "ps4_pad_host.h"
#include "recomp_runtime.h"

// Bits of a controller's buttons, as Gamepads.java sends them (its BIT_* constants).
enum {
    PAD_BIT_A = 1 << 0,
    PAD_BIT_B = 1 << 1,
    PAD_BIT_X = 1 << 2,
    PAD_BIT_Y = 1 << 3,
    PAD_BIT_L1 = 1 << 4,
    PAD_BIT_R1 = 1 << 5,
    PAD_BIT_L3 = 1 << 6,
    PAD_BIT_R3 = 1 << 7,
    PAD_BIT_START = 1 << 8,  // Options on a PlayStation pad, "+" on a Nintendo one
    PAD_BIT_SELECT = 1 << 9, // Share / Create, "-"
    PAD_BIT_UP = 1 << 10,
    PAD_BIT_DOWN = 1 << 11,
    PAD_BIT_LEFT = 1 << 12,
    PAD_BIT_RIGHT = 1 << 13,
    PAD_BIT_TOUCH = 1 << 14, // the touch pad click (the on-screen controls' touch pad button)
    PAD_BIT_L2 = 1 << 15,    // the trigger's key (a digital trigger, or a pulled analog one)
    PAD_BIT_R2 = 1 << 16,
};

#define PAD_MAX_DEVICES 8
#define NINTENDO_VENDOR 0x057e
// No controller. Not -1: that is a real InputDevice id (KeyCharacterMap.VIRTUAL_KEYBOARD, the device
// of events injected with "adb shell input").
#define PAD_NONE INT_MIN

typedef struct {
    int id; // InputDevice id
    bool nintendo;
    ps4_pad_gc_input in; // latest state, under g_in_mu
    ps4_pad_cal cal;     // below: under the pad mutex
    ps4_pad_mapped mapped;
    bool mapped_valid; // mapped holds a read (fresh_use needs a previous one)
    uint64_t last_active;
} PadDevice;

static pthread_mutex_t g_in_mu = PTHREAD_MUTEX_INITIALIZER; // taken after the pad mutex
static PadDevice g_dev[PAD_MAX_DEVICES];
static int g_dev_count;
static uint64_t g_activity;
static int g_selected = PAD_NONE; // device id the pad follows
static ps4_pad_layout g_layout;
static int g_layout_read;

// Rumble and light: what the game set, and what the followed controller plays now.
static uint8_t g_want[2];
static uint8_t g_played[2];
static int g_played_device = PAD_NONE;
static bool g_light_set;
static uint8_t g_light_rgb[3];
static int g_light_device = PAD_NONE;

static jclass g_gamepads;
static jmethodID g_rumble, g_light;

static void input_from_bits(ps4_pad_gc_input *in, int bits, float lx, float ly, float rx, float ry, float l2,
                            float r2) {
    in->a = bits & PAD_BIT_A;
    in->b = bits & PAD_BIT_B;
    in->x = bits & PAD_BIT_X;
    in->y = bits & PAD_BIT_Y;
    in->l1 = bits & PAD_BIT_L1;
    in->r1 = bits & PAD_BIT_R1;
    in->l3 = bits & PAD_BIT_L3;
    in->r3 = bits & PAD_BIT_R3;
    in->menu = bits & PAD_BIT_START;
    in->options = bits & PAD_BIT_SELECT;
    in->up = bits & PAD_BIT_UP;
    in->down = bits & PAD_BIT_DOWN;
    in->left = bits & PAD_BIT_LEFT;
    in->right = bits & PAD_BIT_RIGHT;
    in->touch_click = bits & PAD_BIT_TOUCH;
    in->l2_pressed = bits & PAD_BIT_L2;
    in->r2_pressed = bits & PAD_BIT_R2;
    // Android's sticks have y down; ps4_pad_gc_input has GameController's y up.
    in->lx = lx;
    in->ly = -ly;
    in->rx = rx;
    in->ry = -ry;
    in->l2 = l2;
    in->r2 = r2;
}

static PadDevice *device_slot(int id, bool add) {
    for (int i = 0; i < g_dev_count; i++)
        if (g_dev[i].id == id) return &g_dev[i];
    if (!add || g_dev_count >= PAD_MAX_DEVICES) return NULL;
    PadDevice *d = &g_dev[g_dev_count++];
    memset(d, 0, sizeof(*d));
    d->id = id;
    return d;
}

static void JNICALL native_pad(JNIEnv *env, jclass cls, jint device, jint vendor, jint bits, jfloat lx, jfloat ly,
                               jfloat rx, jfloat ry, jfloat l2, jfloat r2) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&g_in_mu);
    PadDevice *d = device_slot(device, true);
    if (d) {
        d->nintendo = vendor == NINTENDO_VENDOR;
        input_from_bits(&d->in, bits, lx, ly, rx, ry, l2, r2);
    }
    pthread_mutex_unlock(&g_in_mu);
    if (!d) fprintf(stderr, "[pad] more than %d controllers: controller %d is not read\n", PAD_MAX_DEVICES, device);
}

static void JNICALL native_pad_gone(JNIEnv *env, jclass cls, jint device) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&g_in_mu);
    for (int i = 0; i < g_dev_count; i++) {
        if (g_dev[i].id != device) continue;
        g_dev[i] = g_dev[--g_dev_count];
        break;
    }
    pthread_mutex_unlock(&g_in_mu);
}

// The activity lost the input focus (paused, another window on top): nothing stays held.
static void JNICALL native_release_input(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&g_in_mu);
    for (int i = 0; i < g_dev_count; i++) input_from_bits(&g_dev[i].in, 0, 0, 0, 0, 0, 0, 0);
    pthread_mutex_unlock(&g_in_mu);
    ps4_pad_release_keys();
    static const ps4_pad_mapped rest = {0, 0, 0, 128, 128, 128, 128};
    ps4_pad_screen_controls(&rest);
}

// The on-screen controls' whole state, in the bits and axes of a controller.
static void JNICALL native_screen_controls(JNIEnv *env, jclass cls, jint bits, jfloat lx, jfloat ly, jfloat rx,
                                           jfloat ry, jfloat l2, jfloat r2) {
    (void)env;
    (void)cls;
    ps4_pad_gc_input in;
    memset(&in, 0, sizeof(in));
    input_from_bits(&in, bits, lx, ly, rx, ry, l2, r2);
    ps4_pad_cal cal = {{1.0f, 1.0f}};
    ps4_pad_mapped m;
    ps4_pad_map(PS4_PAD_KIND_GENERIC, PS4_PAD_LAYOUT_LABEL, &in, &cal, &m);
    ps4_pad_screen_controls(&m);
}

static void play_rumble(int device, uint8_t large, uint8_t small) {
    JNIEnv *env = ps4_android_env();
    const jboolean ok = (*env)->CallStaticBooleanMethod(env, g_gamepads, g_rumble, device, large, small);
    ps4_android_check(env);
    static int logged_device = PAD_NONE;
    if (!ok && (large || small) && logged_device != device) {
        logged_device = device;
        fprintf(stderr, "[pad] rumble: controller %d has no vibrator\n", device);
    }
}

// Brings the followed controller's motors to the game's levels (pad mutex held).
static void rumble_sync(void) {
    const bool on = ps4_host_setting_vibration() != 0;
    const uint8_t want[2] = {on ? g_want[0] : (uint8_t)0, on ? g_want[1] : (uint8_t)0};
    if (g_played_device != g_selected) {
        if (g_played_device != PAD_NONE && (g_played[0] || g_played[1])) play_rumble(g_played_device, 0, 0);
        g_played_device = g_selected;
        g_played[0] = g_played[1] = 0;
    }
    if (g_selected == PAD_NONE || (want[0] == g_played[0] && want[1] == g_played[1])) return;
    play_rumble(g_selected, want[0], want[1]);
    g_played[0] = want[0];
    g_played[1] = want[1];
}

static bool light_apply(int device, bool set) {
    JNIEnv *env = ps4_android_env();
    const jboolean ok = (*env)->CallStaticBooleanMethod(env, g_gamepads, g_light, device, set, g_light_rgb[0],
                                                        g_light_rgb[1], g_light_rgb[2]);
    ps4_android_check(env);
    return ok;
}

// The light follows the controller: the one left gets its own colour back.
static void light_sync(void) {
    if (g_light_device == g_selected) return;
    if (g_light_device != PAD_NONE) light_apply(g_light_device, false);
    g_light_device = g_selected;
    if (g_selected != PAD_NONE && g_light_set) light_apply(g_selected, true);
}

void ps4_pad_host_init(void) {
    // Nothing to start: the activity registers every controller Android has and each one connected
    // later (InputManager.InputDeviceListener in Gamepads.java).
}

bool ps4_pad_host_read(ps4_pad_mapped *mapped, ps4_pad_touch_input *touch, PadMotionSample *motion, bool motion_on) {
    (void)touch;     // the touch pad is a separate Linux device (see the facts above)
    (void)motion;    // controller motion sensors are not read: the virtual pad's sample stays
    (void)motion_on;
    if (!g_layout_read) {
        g_layout_read = 1;
        g_layout = ps4_pad_layout_from_string(getenv("PS4_PAD_LAYOUT"));
    }
    uint64_t last[PAD_MAX_DEVICES];
    int current = -1, n;
    pthread_mutex_lock(&g_in_mu);
    n = g_dev_count;
    for (int i = 0; i < n; i++) {
        PadDevice *d = &g_dev[i];
        ps4_pad_gc_input in = d->in;
        if (d->nintendo && g_layout == PS4_PAD_LAYOUT_LABEL) { // label A (right) on Cross
            const bool a = in.a, x = in.x;
            in.a = in.b;
            in.b = a;
            in.x = in.y;
            in.y = x;
        }
        const ps4_pad_mapped prev = d->mapped;
        ps4_pad_map(d->nintendo ? PS4_PAD_KIND_NINTENDO : PS4_PAD_KIND_GENERIC, PS4_PAD_LAYOUT_LABEL, &in, &d->cal,
                    &d->mapped);
        if (ps4_pad_fresh_use(d->mapped_valid ? &prev : NULL, &d->mapped)) d->last_active = ++g_activity;
        d->mapped_valid = true;
        last[i] = d->last_active;
        if (d->id == g_selected) current = i;
    }
    const int pick = ps4_pad_select(last, n, current);
    const int chosen = pick >= 0 ? g_dev[pick].id : PAD_NONE;
    if (pick >= 0) *mapped = g_dev[pick].mapped;
    pthread_mutex_unlock(&g_in_mu);
    if (chosen != g_selected) {
        if (chosen == PAD_NONE) fprintf(stderr, "[pad] controller: none (%d connected)\n", n);
        else fprintf(stderr, "[pad] controller: %d (%d connected)\n", chosen, n);
        g_selected = chosen;
    }
    rumble_sync();
    light_sync();
    if (pick < 0) {
        memset(mapped, 0, sizeof(*mapped));
        mapped->lx = mapped->ly = mapped->rx = mapped->ry = 128;
        return false;
    }
    return true;
}

void ps4_pad_host_rumble(uint8_t large, uint8_t small) {
    g_want[0] = large;
    g_want[1] = small;
    rumble_sync();
}

bool ps4_pad_host_lightbar(bool set, uint8_t r, uint8_t g, uint8_t b) {
    g_light_set = set;
    g_light_rgb[0] = r;
    g_light_rgb[1] = g;
    g_light_rgb[2] = b;
    if (g_light_device != PAD_NONE && g_light_device != g_selected) light_apply(g_light_device, false);
    g_light_device = g_selected;
    return g_selected != PAD_NONE && light_apply(g_selected, set);
}

bool ps4_pad_host_capture(ps4_pad_capture what) {
    (void)what; // the Vulkan renderer has no screenshot, render target dump, trace or GPU capture
    return false;
}

static void *quit_thread(void *arg) {
    (void)arg;
    ps4_host_quit_user(0);
    return NULL;
}

void ps4_pad_host_quit(bool terminate) {
    (void)terminate; // an app has one window: closing it and quitting are the same
    pthread_t t;
    if (pthread_create(&t, NULL, quit_thread, NULL) == 0) pthread_detach(t);
    else fprintf(stderr, "[pad] quit: could not start the quit thread\n");
}

bool ps4_android_pad_register(JNIEnv *env) {
    jclass cls = (*env)->FindClass(env, "org/ps4recomp/host/Gamepads");
    if (!cls) return false;
    static const JNINativeMethod methods[] = {
        {"nativePad", "(IIIFFFFFF)V", (void *)native_pad},
        {"nativePadGone", "(I)V", (void *)native_pad_gone},
        {"nativeReleaseInput", "()V", (void *)native_release_input},
        {"nativeScreenControls", "(IFFFFFF)V", (void *)native_screen_controls},
    };
    if ((*env)->RegisterNatives(env, cls, methods, sizeof(methods) / sizeof(methods[0])) != 0) return false;
    g_rumble = (*env)->GetStaticMethodID(env, cls, "rumble", "(III)Z");
    g_light = (*env)->GetStaticMethodID(env, cls, "light", "(IZIII)Z");
    g_gamepads = (*env)->NewGlobalRef(env, cls);
    return g_rumble && g_light && g_gamepads;
}
