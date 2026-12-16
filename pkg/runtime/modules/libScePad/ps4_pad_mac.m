// SPDX-License-Identifier: GPL-2.0-or-later
//
// The macOS host of libScePad (ps4_pad_host.h): GameController controllers, CoreHaptics rumble, the
// controller light, and the keyboard to pad layout by macOS virtual key codes.
#import <Cocoa/Cocoa.h>
#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps4_mac_keycodes.h"
#include "ps4_pad.h"
#include "ps4_pad_host.h"

// Connected controllers: each is polled on every read, and the one used last is the one the pad
// reads come from (a controller plugged in or out while playing, a DualSense and a Switch Pro at
// once). Its stick calibration (ps4_pad_map.h) is kept with it.
#define PAD_MAX_CONTROLLERS 8
typedef struct PadHostController {
  __weak GCController *controller;
  uint64_t last_active;
  ps4_pad_cal cal;
  ps4_pad_mapped mapped;
} PadHostController;
static PadHostController g_host_pads[PAD_MAX_CONTROLLERS];
static int g_host_pad_count;
static __weak GCController *g_host_selected;
static uint64_t g_host_activity; // grows with every use of any controller
static ps4_pad_layout g_pad_layout;

static ps4_pad_gc_input pad_gc_input(GCExtendedGamepad *gp, GCController *controller) {
  ps4_pad_gc_input in;
  memset(&in, 0, sizeof(in));
  in.a = gp.buttonA.isPressed;
  in.b = gp.buttonB.isPressed;
  in.x = gp.buttonX.isPressed;
  in.y = gp.buttonY.isPressed;
  in.l1 = gp.leftShoulder.isPressed;
  in.r1 = gp.rightShoulder.isPressed;
  in.l3 = gp.leftThumbstickButton && gp.leftThumbstickButton.isPressed;
  in.r3 = gp.rightThumbstickButton && gp.rightThumbstickButton.isPressed;
  in.menu = gp.buttonMenu.isPressed;
  in.options = gp.buttonOptions && gp.buttonOptions.isPressed;
  in.up = gp.dpad.up.isPressed;
  in.down = gp.dpad.down.isPressed;
  in.left = gp.dpad.left.isPressed;
  in.right = gp.dpad.right.isPressed;
  in.l2 = gp.leftTrigger.value;
  in.r2 = gp.rightTrigger.value;
  in.l2_pressed = gp.leftTrigger.isPressed;
  in.r2_pressed = gp.rightTrigger.isPressed;
  in.lx = gp.leftThumbstick.xAxis.value;
  in.ly = gp.leftThumbstick.yAxis.value;
  in.rx = gp.rightThumbstick.xAxis.value;
  in.ry = gp.rightThumbstick.yAxis.value;
  // DualShock 4 / DualSense touch pad click
  in.touch_click = controller.physicalInputProfile.buttons[GCInputDualShockTouchpadButton].isPressed;
  return in;
}

// Polls every connected controller and picks the one used last. The mapped read of the picked one
// is returned in *mapped (NULL when there is none or it has no extended gamepad). Call inside an
// autorelease pool. Automated background runs (PS4_BACKGROUND_WINDOW) take input only from the
// debug scripts: they must neither react to the user's gamepad nor have it override scripted
// sticks, and they do not rumble it.
static GCController *pad_controller(ps4_pad_mapped *mapped) {
  static int background = -1;
  if (background < 0) {
    background = getenv("PS4_BACKGROUND_WINDOW") != NULL;
    g_pad_layout = ps4_pad_layout_from_string(getenv("PS4_PAD_LAYOUT"));
    // PS4_PAD_BACKGROUND=1: read the gamepad whether or not the window has the focus (a game started
    // from a script can open without becoming the active app, and macOS then keeps the gamepad's
    // input from it). Off by default: the gamepad would also drive the game while another app is used.
    if (!background) {
      const char *bg_input = getenv("PS4_PAD_BACKGROUND");
      if (bg_input && !strcmp(bg_input, "1")) {
        if (@available(macOS 11.3, *)) GCController.shouldMonitorBackgroundEvents = YES;
      }
    }
  }
  if (background) return nil;
  NSArray<GCController *> *list = [GCController controllers];
  PadHostController next[PAD_MAX_CONTROLLERS] = {0}; // ARC: zeroed, weak references nil
  int n = 0;
  for (GCController *c in list) {
    if (n >= PAD_MAX_CONTROLLERS) break;
    bool known = false;
    for (int i = 0; i < g_host_pad_count; i++) {
      if (g_host_pads[i].controller == c) {
        next[n] = g_host_pads[i];
        known = true;
        break;
      }
    }
    next[n].controller = c;
    ps4_pad_kind kind = ps4_pad_kind_from_category(c.productCategory.UTF8String);
    GCExtendedGamepad *gp = c.extendedGamepad;
    if (gp) {
      const ps4_pad_mapped prev = next[n].mapped;
      ps4_pad_gc_input in = pad_gc_input(gp, c);
      ps4_pad_map(kind, g_pad_layout, &in, &next[n].cal, &next[n].mapped);
      if (ps4_pad_fresh_use(known ? &prev : NULL, &next[n].mapped)) next[n].last_active = ++g_host_activity;
    } else {
      memset(&next[n].mapped, 0, sizeof(next[n].mapped)); // no gamepad profile (yet): at rest
      next[n].mapped.lx = next[n].mapped.ly = next[n].mapped.rx = next[n].mapped.ry = 128;
    }
    n++;
  }
  uint64_t last[PAD_MAX_CONTROLLERS];
  int current = -1;
  GCController *prev = g_host_selected;
  for (int i = 0; i < n; i++) {
    last[i] = next[i].last_active;
    if (next[i].controller == prev) current = i;
  }
  int pick = ps4_pad_select(last, n, current);
  for (int i = 0; i < PAD_MAX_CONTROLLERS; i++) g_host_pads[i] = next[i];
  g_host_pad_count = n;
  GCController *chosen = pick >= 0 ? g_host_pads[pick].controller : nil;
  if (chosen != prev) {
    g_host_selected = chosen;
    if (chosen) {
      GCDeviceHaptics *h = chosen.haptics;
      fprintf(stderr, "[pad] controller: %s %s extended=%d haptics=%s motion=%d layout=%s (%d connected)\n",
              chosen.vendorName.UTF8String ?: "?", chosen.productCategory.UTF8String ?: "?",
              chosen.extendedGamepad != nil, h ? [[h.supportedLocalities.allObjects componentsJoinedByString:@","] UTF8String] : "none",
              chosen.motion != nil, g_pad_layout == PS4_PAD_LAYOUT_LABEL ? "label" : "position", n);
    } else {
      fprintf(stderr, "[pad] controller: none connected\n");
    }
  }
  if (pick >= 0 && chosen.extendedGamepad) {
    if (mapped) *mapped = g_host_pads[pick].mapped;
  } else if (mapped) {
    memset(mapped, 0, sizeof(*mapped));
    mapped->lx = mapped->ly = mapped->rx = mapped->ry = 128;
  }
  return chosen;
}

// Rumble (scePadSetVibration). The pad's large motor (left grip, low frequency) and small motor
// (right grip, high frequency) are played as continuous haptic events, one CoreHaptics engine per
// grip, on any controller whose GameController profile has haptics (DualShock 4, DualSense, Xbox).
// A controller with a single haptic locality plays the stronger motor. The levels last until the
// game changes them, as on the console. The settings window's vibration option (PS4_VIBRATION; off
// by default) turns it on and off while the game runs; the game's levels are kept meanwhile.
// All rumble state is guarded by the pad mutex of ps4_pad.c.
static uint8_t g_rumble_want[2];  // large, small as last set by the game (0..255)
static uint8_t g_rumble_level[2]; // what each player plays now (0 = stopped)
static __strong GCController *g_rumble_controller;
static __strong CHHapticEngine *g_rumble_engine[2];
static __strong id<CHHapticPatternPlayer> g_rumble_player[2];
static int g_rumble_built;  // engines were built (or found impossible) for g_rumble_controller
static int g_rumble_split;  // two grips; otherwise engine 0 plays max(large, small)
static int g_rumble_errors; // logged CoreHaptics errors
// Engine resets and stops arrive on a CoreHaptics queue: they only flag a rebuild, for the
// engines of generation g_rumble_gen (stopping old engines must not flag the new ones).
static volatile int g_rumble_reset;
static volatile unsigned g_rumble_gen;

static void rumble_error(const char *what, NSError *err) {
  if (g_rumble_errors++ < 8) fprintf(stderr, "[pad] rumble: %s failed: %s\n", what, err.localizedDescription.UTF8String);
}

static void rumble_drop(void) {
  __atomic_add_fetch(&g_rumble_gen, 1, __ATOMIC_ACQ_REL);
  for (int i = 0; i < 2; i++) {
    if (g_rumble_level[i]) [g_rumble_player[i] stopAtTime:CHHapticTimeImmediate error:nil];
    [g_rumble_engine[i] stopWithCompletionHandler:nil];
    g_rumble_player[i] = nil;
    g_rumble_engine[i] = nil;
    g_rumble_level[i] = 0;
  }
}

// An engine at one locality playing a continuous event at full intensity, scaled by the
// intensity control. A plain pattern player, not an advanced one: macOS 27.3's gamecontrollerd
// rejects the sequence an advanced player loads ("unexpected class 'AVHapticEvent'") and drops the
// connection, while a plain player's events reach the controller.
static int rumble_build_motor(int i, GCDeviceHaptics *haptics, GCHapticsLocality locality) {
  CHHapticEngine *engine = [haptics createEngineWithLocality:locality];
  if (!engine) return 0;
  const unsigned gen = __atomic_load_n(&g_rumble_gen, __ATOMIC_ACQUIRE);
  void (^flag)(void) = ^{
    if (__atomic_load_n(&g_rumble_gen, __ATOMIC_ACQUIRE) == gen) __atomic_store_n(&g_rumble_reset, 1, __ATOMIC_RELEASE);
  };
  engine.resetHandler = flag;
  engine.stoppedHandler = ^(CHHapticEngineStoppedReason reason) {
    (void)reason;
    flag();
  };
  NSError *err = nil;
  if (![engine startAndReturnError:&err]) {
    rumble_error("engine start", err);
    return 0;
  }
  CHHapticEventParameter *full = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity
                                                                                value:1.0f];
  CHHapticEvent *event = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
                                                       parameters:@[ full ]
                                                     relativeTime:0
                                                         duration:GCHapticDurationInfinite];
  CHHapticPattern *pattern = [[CHHapticPattern alloc] initWithEvents:@[ event ] parameters:@[] error:&err];
  id<CHHapticPatternPlayer> player = pattern ? [engine createPlayerWithPattern:pattern error:&err] : nil;
  if (!player) {
    rumble_error("pattern player", err);
    [engine stopWithCompletionHandler:nil];
    return 0;
  }
  g_rumble_engine[i] = engine;
  g_rumble_player[i] = player;
  return 1;
}

// Brings the controller's motors to g_rumble_want (pad mutex held, inside an autorelease pool).
// Cheap when nothing changed, so it also runs on every pad read: that follows a controller swap or
// an engine reset while the game holds a level.
static void rumble_sync(GCController *controller) {
  if (!ps4_host_setting_vibration()) {
    if (g_rumble_built) {
      rumble_drop();
      g_rumble_built = 0;
    }
    return;
  }
  const int reset = __atomic_exchange_n(&g_rumble_reset, 0, __ATOMIC_ACQ_REL);
  if (controller != g_rumble_controller || reset) {
    rumble_drop();
    g_rumble_controller = controller;
    g_rumble_built = 0;
  }
  if (!g_rumble_built) {
    if (!controller || (!g_rumble_want[0] && !g_rumble_want[1])) return; // no engine before the first rumble
    g_rumble_built = 1;
    GCDeviceHaptics *haptics = controller.haptics;
    NSSet<GCHapticsLocality> *localities = haptics.supportedLocalities;
    g_rumble_split = [localities containsObject:GCHapticsLocalityLeftHandle] &&
                     [localities containsObject:GCHapticsLocalityRightHandle];
    int motors = 0;
    if (g_rumble_split) {
      motors = rumble_build_motor(0, haptics, GCHapticsLocalityLeftHandle) +
               rumble_build_motor(1, haptics, GCHapticsLocalityRightHandle);
    } else if (haptics) {
      motors = rumble_build_motor(0, haptics, GCHapticsLocalityDefault);
    }
    if (!reset) {
      fprintf(stderr, "[pad] rumble on '%s': %d motor(s)%s\n", controller.vendorName.UTF8String, motors,
              haptics ? "" : " (no haptics)");
    }
  }
  const uint8_t big = g_rumble_want[0] > g_rumble_want[1] ? g_rumble_want[0] : g_rumble_want[1];
  const uint8_t want[2] = {g_rumble_split ? g_rumble_want[0] : big, g_rumble_split ? g_rumble_want[1] : 0};
  for (int i = 0; i < 2; i++) {
    id<CHHapticPatternPlayer> player = g_rumble_player[i];
    if (!player || want[i] == g_rumble_level[i]) continue;
    NSError *err = nil;
    if (want[i] == 0) {
      if (![player stopAtTime:CHHapticTimeImmediate error:&err]) rumble_error("stop", err);
      g_rumble_level[i] = 0;
      continue;
    }
    CHHapticDynamicParameter *level =
        [[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl
                                                        value:want[i] / 255.0f
                                                 relativeTime:0];
    if (![player sendParameters:@[ level ] atTime:CHHapticTimeImmediate error:&err]) rumble_error("intensity", err);
    if (!g_rumble_level[i] && ![player startAtTime:CHHapticTimeImmediate error:&err]) {
      rumble_error("start", err);
      continue;
    }
    g_rumble_level[i] = want[i];
  }
}

void ps4_pad_host_init(void) {
  @autoreleasepool {
    [GCController startWirelessControllerDiscoveryWithCompletionHandler:nil];
  }
}

void ps4_pad_host_rumble(uint8_t large, uint8_t small) {
  g_rumble_want[0] = large;
  g_rumble_want[1] = small;
  @autoreleasepool {
    rumble_sync(pad_controller(NULL));
  }
}

// The light bar (GCDeviceLight): the colour the game set follows the controller the pad follows;
// a reset gives a controller back the colour it had before the game's first one.
static int g_light_set;
static uint8_t g_light_rgb[3];
static __strong GCController *g_light_controller;
static __strong GCColor *g_light_own; // the colour of g_light_controller before the game's

static void light_sync(GCController *controller) {
  if (controller != g_light_controller) {
    if (g_light_controller.light && g_light_own) g_light_controller.light.color = g_light_own;
    g_light_controller = controller;
    g_light_own = controller.light.color;
  }
  GCDeviceLight *light = controller.light;
  if (!light) return;
  if (g_light_set) {
    light.color = [[GCColor alloc] initWithRed:g_light_rgb[0] / 255.0f
                                         green:g_light_rgb[1] / 255.0f
                                          blue:g_light_rgb[2] / 255.0f];
  } else if (g_light_own) {
    light.color = g_light_own;
  }
}

bool ps4_pad_host_lightbar(bool set, uint8_t r, uint8_t g, uint8_t b) {
  g_light_set = set;
  g_light_rgb[0] = r;
  g_light_rgb[1] = g;
  g_light_rgb[2] = b;
  @autoreleasepool {
    GCController *controller = pad_controller(NULL);
    light_sync(controller);
    return controller.light != nil;
  }
}

bool ps4_pad_host_read(ps4_pad_mapped *mapped, ps4_pad_touch_input *touch, PadMotionSample *motion, bool motion_on) {
  @autoreleasepool {
    GCController *controller = pad_controller(mapped);
    rumble_sync(controller);
    if (controller != g_light_controller) light_sync(controller);
    if (controller) {
      // DualShock 4 / DualSense touch pad: its click and up to two fingers
      GCPhysicalInputProfile *prof = controller.physicalInputProfile;
      GCControllerDirectionPad *fingers[2] = {prof.dpads[GCInputDualShockTouchpadOne],
                                              prof.dpads[GCInputDualShockTouchpadTwo]};
      for (int i = 0; i < 2; i++) {
        if (!fingers[i]) continue;
        touch->pad_x[i] = fingers[i].xAxis.value;
        touch->pad_y[i] = fingers[i].yAxis.value;
      }
    }
    GCMotion *gm = controller ? controller.motion : nil;
    static GCController *motion_seen; // the controller whose motion profile was last checked
    if (controller != motion_seen) {
      motion_seen = controller;
      if (controller && gm) {
        fprintf(stderr,
                "[pad] controller '%s' (%s): motion yes, sensorsRequireManualActivation %d, sensorsActive %d, "
                "rotationRate %d, gravityAndUserAcceleration %d\n",
                controller.vendorName.UTF8String, controller.productCategory.UTF8String,
                gm.sensorsRequireManualActivation, gm.sensorsActive, gm.hasRotationRate,
                gm.hasGravityAndUserAcceleration);
      } else if (controller) {
        fprintf(stderr, "[pad] controller '%s' (%s): no motion profile, the virtual pad's motion is used\n",
                controller.vendorName.UTF8String, controller.productCategory.UTF8String);
      }
    }
    if (gm && motion_on) {
      // Turn the controller's sensors on once per controller (a controller that refuses stays
      // off, and the virtual pad is used).
      static GCController *sensors_requested;
      if (sensors_requested != controller) {
        sensors_requested = controller;
        gm.sensorsActive = YES;
        fprintf(stderr, "[pad] motion sensors of '%s' requested on: sensorsActive %d\n",
                controller.vendorName.UTF8String, gm.sensorsActive);
      }
      // A DualShock 4 / DualSense reports only the total acceleration (gravity included):
      // hasGravityAndUserAcceleration is 0 for them, and GCMotion.acceleration is the reading.
      if (gm.sensorsActive && gm.hasRotationRate) {
        GCRotationRate r = gm.rotationRate;
        GCAcceleration a = gm.acceleration;
        *motion = pad_motion_from_gc((PadVec){r.x, r.y, r.z}, (PadVec){a.x, a.y, a.z});
      }
    }
    return controller && controller.extendedGamepad;
  }
}

bool ps4_pad_host_capture(ps4_pad_capture what) {
  extern volatile int g_ps4_screenshot_request;
  extern volatile int g_ps4_gnm_dump_request;
  extern volatile int g_ps4_gnm_gpu_capture_request;
  switch (what) {
  case PS4_PAD_CAPTURE_SCREENSHOT: g_ps4_screenshot_request = 1; break;
  case PS4_PAD_CAPTURE_RENDER_TARGETS: g_ps4_gnm_dump_request |= 1; break;
  case PS4_PAD_CAPTURE_DRAWS: g_ps4_gnm_dump_request |= 2; break;
  case PS4_PAD_CAPTURE_TRACE: g_ps4_gnm_dump_request |= 4; break;
  case PS4_PAD_CAPTURE_GPU: g_ps4_gnm_gpu_capture_request = 1; break;
  }
  return true;
}

void ps4_pad_host_quit(bool terminate) {
  extern void ps4_metal_screen_request_close(void);
  extern void ps4_metal_screen_request_terminate(void);
  if (terminate) ps4_metal_screen_request_terminate();
  else ps4_metal_screen_request_close();
}

// The keyboard to pad layout of ps4_pad.c, by macOS virtual key code.
void ps4_pad_handle_key(unsigned short keyCode, int isDown) {
  const uint16_t usage = ps4_mac_keycode_to_hid(keyCode);
  if (usage) ps4_pad_key_hid(usage, isDown);
}

void ps4_pad_handle_flags(unsigned short keyCode, uintptr_t modifierFlags) {
  // Shift and Option arrive as flag changes, not key presses: keyCode names the modifier key
  // that changed, and its device-dependent flag (IOLLEvent.h) says whether that side is down.
  uintptr_t mask;
  switch (keyCode) {
  case 56: mask = NX_DEVICELSHIFTKEYMASK; break; // Left Shift
  case 60: mask = NX_DEVICERSHIFTKEYMASK; break; // Right Shift
  case 58: mask = NX_DEVICELALTKEYMASK; break;   // Left Option
  case 61: mask = NX_DEVICERALTKEYMASK; break;   // Right Option
  default: return;
  }
  ps4_pad_handle_key(keyCode, (modifierFlags & mask) != 0);
}
