// SPDX-License-Identifier: GPL-2.0-or-later
//
// What libScePad (ps4_pad.c, plain C) needs from the platform it runs on: the controllers of the
// host and their rumble and light, and the quit commands of the PS4_PAD_CTL debug file. macOS
// implements it in ps4_pad_mac.m (GameController, CoreHaptics), Android in
// android/host/ps4_pad_android.c (InputDevice events forwarded by the activity).
//
// Threads: every function below is called with the pad mutex of ps4_pad.c held, from a game
// thread (scePadReadState, scePadSetVibration, ...). A host function
// must not wait for the host's UI thread there; input that the UI thread delivers is kept by the
// host as the latest state of each controller, under a lock of its own taken after the pad mutex.
#ifndef PS4_PAD_HOST_H
#define PS4_PAD_HOST_H

#include <stdbool.h>
#include <stdint.h>

#include "ps4_pad_map.h"
#include "ps4_pad_motion.h"
#include "ps4_pad_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

// scePadInit: start looking for controllers (macOS: wireless discovery).
void ps4_pad_host_init(void);

// One read of the controller the pad follows (the one used last). Returns false when there is
// none; *mapped is then at rest (no buttons, sticks 128). With one, *mapped is its mapped read;
// the finger positions of its touch pad go to touch->pad_x/pad_y (left at 0 when it has none);
// and when motion_on and the controller reports motion, *motion is replaced by its sample (the
// caller passes the virtual pad's sample in). The host also brings the rumble of the controller it
// picked to the levels last given to ps4_pad_host_rumble (a controller swap moves the rumble).
bool ps4_pad_host_read(ps4_pad_mapped *mapped, ps4_pad_touch_input *touch, PadMotionSample *motion, bool motion_on);

// The motor levels the game set (scePadSetVibration; 0 and 0 when the last standard handle is
// closed or the process exits). The host plays them on the controller the pad follows now and
// keeps them until the next call: they last until the game changes them, as on the console. The
// vibration setting (ps4_host_setting_vibration) turns playing on and off.
void ps4_pad_host_rumble(uint8_t large, uint8_t small);

// scePadSetLightBar (set: the colour) and scePadResetLightBar (set false: the controller's own
// colour again). Returns false when the controller the pad follows has no light the host can set
// (the call then changes nothing the player sees; the game is not told, as on a console whose pad
// light is off).
bool ps4_pad_host_lightbar(bool set, uint8_t r, uint8_t g, uint8_t b);

// The capture commands of PS4_PAD_CTL ("shot", "dumprt", "dumpdraws", "trace", "gpucapture"):
// asks the renderer for that capture of the next frame. Returns false when this host's renderer
// has none (the command is then only logged).
typedef enum {
  PS4_PAD_CAPTURE_SCREENSHOT,
  PS4_PAD_CAPTURE_RENDER_TARGETS,
  PS4_PAD_CAPTURE_DRAWS,
  PS4_PAD_CAPTURE_TRACE,
  PS4_PAD_CAPTURE_GPU,
} ps4_pad_capture;
bool ps4_pad_host_capture(ps4_pad_capture what);

// The "close" (terminate false) and "terminate" commands of PS4_PAD_CTL: a quit the user asked
// for, as the game window's close button (Cmd+Q). Returns at once; the quit runs on another
// thread.
void ps4_pad_host_quit(bool terminate);

#ifdef __cplusplus
}
#endif

#endif // PS4_PAD_HOST_H
