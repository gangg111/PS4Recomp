// SPDX-License-Identifier: GPL-2.0-or-later
//
// libScePad: pad handles, the merge of every input source into ScePadData, the motion sensors of
// the virtual pad, the touch pad, and the debug aids that drive a run without a person
// (PS4_PAD_SCRIPT, PS4_PAD_AUTOPRESS, PS4_PAD_CTL). Plain C: the controllers of the host, their
// rumble and light come through ps4_pad_host.h (ps4_pad_mac.m on macOS, ps4_pad_android.c on
// Android).
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ps4_pad.h"
#include "ps4_pad_host.h"
#include "ps4_pad_map.h"
#include "ps4_pad_motion.h"

_Static_assert(PS4_PADMAP_CROSS == ORBIS_PAD_BUTTON_CROSS && PS4_PADMAP_CIRCLE == ORBIS_PAD_BUTTON_CIRCLE &&
                   PS4_PADMAP_SQUARE == ORBIS_PAD_BUTTON_SQUARE && PS4_PADMAP_TRIANGLE == ORBIS_PAD_BUTTON_TRIANGLE &&
                   PS4_PADMAP_L1 == ORBIS_PAD_BUTTON_L1 && PS4_PADMAP_R1 == ORBIS_PAD_BUTTON_R1 &&
                   PS4_PADMAP_L2 == ORBIS_PAD_BUTTON_L2 && PS4_PADMAP_R2 == ORBIS_PAD_BUTTON_R2 &&
                   PS4_PADMAP_L3 == ORBIS_PAD_BUTTON_L3 && PS4_PADMAP_R3 == ORBIS_PAD_BUTTON_R3 &&
                   PS4_PADMAP_OPTIONS == ORBIS_PAD_BUTTON_OPTIONS && PS4_PADMAP_UP == ORBIS_PAD_BUTTON_UP &&
                   PS4_PADMAP_DOWN == ORBIS_PAD_BUTTON_DOWN && PS4_PADMAP_LEFT == ORBIS_PAD_BUTTON_LEFT &&
                   PS4_PADMAP_RIGHT == ORBIS_PAD_BUTTON_RIGHT && PS4_PADMAP_TOUCH_PAD == ORBIS_PAD_BUTTON_TOUCH_PAD,
               "ps4_pad_map.h button bits match ScePadButton");

#define MAX_PAD_HANDLES 4
#define ORBIS_PAD_PORT_TYPE_SPECIAL 2

// Motion sensors: see ps4_pad_motion.h.

typedef struct {
  int in_use;
  int32_t handle;
  int32_t userId;
  int32_t port_type;
  PadMotionState motion;
  unsigned motion_calls_seen; // bit per PadMotionSetting: the game has called it on this handle
} PadHandleSlot;

static PadHandleSlot g_pad_slots[MAX_PAD_HANDLES];
static pthread_mutex_t g_pad_mutex = PTHREAD_MUTEX_INITIALIZER;
static int32_t g_next_pad_handle = 1;
static int g_pad_inited = 0;

static uint32_t g_key_buttons = 0;
static uint8_t g_key_l2 = 0;
static uint8_t g_key_r2 = 0;
static uint8_t g_key_lx = 128;
static uint8_t g_key_ly = 128;
static uint8_t g_key_rx = 128;
static uint8_t g_key_ry = 128;
static int g_key_touch_right = 0; // the right-half touch pad key is held
static ps4_pad_touch_tracker g_touch = {.next_id = 1};

// The on-screen controls of a touch screen host (ps4_pad_screen_controls): merged like the
// keyboard, so they never take the pad from a controller.
static ps4_pad_mapped g_screen = {0, 0, 0, 128, 128, 128, 128};
// Buttons the on-screen controls pressed since the game last read the pad: a tap shorter than
// the game's polling interval is still read once.
static uint32_t g_screen_latch;

static uint64_t get_time_micros(void) {
  struct timespec ts;
#ifdef __APPLE__
  clock_gettime(CLOCK_UPTIME_RAW, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

// The virtual pad of PS4_PAD_SCRIPT tilt steps and the sideways key: a pose (pad -> world, world
// y up) that turns at a constant body rate from one pose to the next.
typedef struct {
  uint64_t start_us, dur_us;
  PadQuat from, to;
  PadVec rate; // body frame, rad/s, while turning
} PadTurn;
static PadTurn g_turn = {0, 0, {0, 0, 0, 1}, {0, 0, 0, 1}, {0, 0, 0}};

static PadQuat turn_pose(uint64_t t_us) {
  if (t_us <= g_turn.start_us) return g_turn.from;
  if (t_us >= g_turn.start_us + g_turn.dur_us) return g_turn.to;
  return pad_quat_mul(g_turn.from, pad_quat_exp(pad_vec_scale(g_turn.rate, (double)(t_us - g_turn.start_us) / 1e6)));
}

static PadVec turn_rate(uint64_t t_us) {
  if (t_us > g_turn.start_us && t_us < g_turn.start_us + g_turn.dur_us) return g_turn.rate;
  return (PadVec){0, 0, 0};
}

// Pose of a pad, from lying flat: rolled about z (positive raises the right side), then
// pitched about its own x (positive tilts the top face toward the player), then yawed about its
// own y (the top face's normal; positive turns counter-clockwise seen from above). Held sideways
// (roll 90), pitch turns the pad left and right and yaw turns it up and down.
static PadQuat pose_from_angles(double roll_deg, double pitch_deg, double yaw_deg) {
  PadQuat roll = pad_quat_exp((PadVec){0, 0, roll_deg * M_PI / 180});
  PadQuat pitch = pad_quat_exp((PadVec){pitch_deg * M_PI / 180, 0, 0});
  PadQuat yaw = pad_quat_exp((PadVec){0, yaw_deg * M_PI / 180, 0});
  return pad_quat_mul(pad_quat_mul(roll, pitch), yaw);
}

static void start_turn(uint64_t t_us, PadQuat target, uint64_t dur_us) {
  PadQuat from = turn_pose(t_us);
  g_turn.start_us = t_us;
  g_turn.from = from;
  g_turn.to = target;
  g_turn.dur_us = dur_us;
  PadVec r = pad_quat_log(pad_quat_mul(pad_quat_conj(from), target));
  g_turn.rate = dur_us ? pad_vec_scale(r, 1e6 / (double)dur_us) : (PadVec){0, 0, 0};
  if (!dur_us) g_turn.from = target;
}

// Clock of the debug scripts and the virtual pad (call with g_pad_mutex held): microseconds since
// the first pad read (0 before it, so scePadOpen and the motion calls before that read do not move
// the origin of existing scripts), or with PS4_PAD_CLOCK=frames, submitted video flips at 30 fps.
extern volatile uint64_t g_ps4_videoout_flip_count;
static int g_pad_clock_frames = -1;
static uint64_t g_pad_clock_t0;
static int g_pad_clock_started;

static void pad_clock_start(void) {
  if (!g_pad_clock_started) {
    g_pad_clock_started = 1;
    g_pad_clock_t0 = get_time_micros();
  }
}

static uint64_t pad_script_clock_us(void) {
  if (g_pad_clock_frames < 0) {
    const char *c = getenv("PS4_PAD_CLOCK");
    g_pad_clock_frames = (c && strcmp(c, "frames") == 0) ? 1 : 0;
  }
  if (g_pad_clock_frames) return __atomic_load_n(&g_ps4_videoout_flip_count, __ATOMIC_RELAXED) * 1000000ULL / 30;
  if (!g_pad_clock_started) return 0;
  const uint64_t now = get_time_micros();
  const uint64_t t0 = g_pad_clock_t0;
  return now - t0;
}

// A shake of the virtual pad (PS4_PAD_SCRIPT shake steps, the N key): a vertical linear
// acceleration of amp_g * sin(2 pi hz t) on top of gravity, as when a pad is rattled up and down.
typedef struct {
  uint64_t start_us, end_us; // end UINT64_MAX: until the key is released
  double amp_g, hz;
} PadShake;
static PadShake g_shake;

static void start_shake(uint64_t t_us, uint64_t dur_us, double amp_g, double hz) {
  g_shake.start_us = t_us;
  g_shake.end_us = dur_us == UINT64_MAX ? UINT64_MAX : t_us + dur_us;
  g_shake.amp_g = amp_g;
  g_shake.hz = hz;
}

// Virtual pad sample at t_us: rate of its turn, and gravity plus the shake's acceleration seen in
// the pad's axes (a turn at a constant rate about the pad's centre adds none).
static PadMotionSample virtual_sample(uint64_t t_us) {
  PadMotionSample s;
  s.device = 0;
  s.pose = turn_pose(t_us);
  s.rate = turn_rate(t_us);
  double up = 1;
  if (t_us >= g_shake.start_us && t_us < g_shake.end_us) {
    up += g_shake.amp_g * sin(2 * M_PI * g_shake.hz * (double)(t_us - g_shake.start_us) / 1e6);
  }
  s.accel = pad_quat_rotate_inv(s.pose, (PadVec){0, up, 0});
  return s;
}

static PadHandleSlot *find_slot(int32_t handle) {
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (g_pad_slots[i].in_use && g_pad_slots[i].handle == handle) return &g_pad_slots[i];
  }
  return NULL;
}

int32_t scePadInit(void) {
  pthread_mutex_lock(&g_pad_mutex);
  if (!g_pad_inited) {
    g_pad_inited = 1;
    memset(g_pad_slots, 0, sizeof(g_pad_slots));
    ps4_pad_host_init();
  }
  pthread_mutex_unlock(&g_pad_mutex);
  return 0;
}

int32_t scePadOpen(int32_t userID, int32_t type, int32_t index, void *param) {
  (void)index;
  (void)param;

  pthread_mutex_lock(&g_pad_mutex);
  if (!g_pad_inited) {
    g_pad_inited = 1;
    memset(g_pad_slots, 0, sizeof(g_pad_slots));
  }

  PadHandleSlot *slot = NULL;
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (!g_pad_slots[i].in_use) {
      slot = &g_pad_slots[i];
      break;
    }
  }

  if (!slot) {
    pthread_mutex_unlock(&g_pad_mutex);
    return -ENOMEM;
  }

  slot->handle = g_next_pad_handle++;
  slot->userId = userID;
  slot->port_type = type;
  slot->in_use = 1;
  // A new handle starts with the motion sensor on, and tilt correction and deadband off. The
  // orientation starts at the identity (as after scePadResetOrientation).
  memset(&slot->motion, 0, sizeof(slot->motion));
  slot->motion_calls_seen = 0;
  slot->motion.on = 1;
  const uint64_t now = pad_script_clock_us();
  PadMotionSample rest = virtual_sample(now);
  pad_motion_reset(&slot->motion, &rest, now);
  int32_t assignedHandle = slot->handle;

  pthread_mutex_unlock(&g_pad_mutex);
  return assignedHandle;
}

int32_t scePadClose(int32_t handle) {
  if (handle <= 0)
    return -EINVAL;

  pthread_mutex_lock(&g_pad_mutex);
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (g_pad_slots[i].in_use && g_pad_slots[i].handle == handle) {
      g_pad_slots[i].in_use = 0;
      int standard_open = 0;
      for (int k = 0; k < MAX_PAD_HANDLES; k++) {
        standard_open |= g_pad_slots[k].in_use && g_pad_slots[k].port_type != ORBIS_PAD_PORT_TYPE_SPECIAL;
      }
      if (!standard_open) ps4_pad_host_rumble(0, 0); // nobody left to stop the motors
      pthread_mutex_unlock(&g_pad_mutex);
      return 0;
    }
  }
  pthread_mutex_unlock(&g_pad_mutex);
  return -EINVAL;
}

// Keyboard to pad layout (README "Keyboard to DualShock 4 Mapping"), made for a laptop keyboard:
// the left hand holds WASD and the buttons around it, the right hand holds the arrow keys (right
// stick) and the keys next to them. No input needs Fn, the numeric keypad or a key combination,
// and every input has exactly one key, so releasing a key never drops an input another key still
// holds. Codes are USB HID usages (page 7); the host translates its own key codes.
typedef enum {
  PAD_KEY_LS_UP, PAD_KEY_LS_DOWN, PAD_KEY_LS_LEFT, PAD_KEY_LS_RIGHT,
  PAD_KEY_RS_UP, PAD_KEY_RS_DOWN, PAD_KEY_RS_LEFT, PAD_KEY_RS_RIGHT,
  PAD_KEY_BUTTON,      // a digital button (L2/R2 also pull their analog trigger fully)
  PAD_KEY_TOUCH_RIGHT, // touch pad click with a finger on the right half (ps4_pad_touch.h)
  PAD_KEY_TILT,        // hold the pad sideways (rolled 90 degrees, right side up)
  PAD_KEY_SHAKE,       // rattle the pad (1 g at 6 Hz, up and down) while held
} PadKeyKind;

typedef struct {
  uint16_t code;
  uint8_t kind; // PadKeyKind
  uint32_t button;
} PadKeyBinding;

static const PadKeyBinding k_pad_keys[] = {
    // Left stick: W A S D.
    {0x1A, PAD_KEY_LS_UP, 0},    // W
    {0x16, PAD_KEY_LS_DOWN, 0},  // S
    {0x04, PAD_KEY_LS_LEFT, 0},  // A
    {0x07, PAD_KEY_LS_RIGHT, 0}, // D
    // Right stick: arrow keys.
    {0x52, PAD_KEY_RS_UP, 0},    // Up Arrow
    {0x51, PAD_KEY_RS_DOWN, 0},  // Down Arrow
    {0x50, PAD_KEY_RS_LEFT, 0},  // Left Arrow
    {0x4F, PAD_KEY_RS_RIGHT, 0}, // Right Arrow
    // Face buttons: a diamond right of WASD shaped like the pad's, Space for Cross.
    {0x2C, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_CROSS},    // Space
    {0x0A, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_CIRCLE},   // G
    {0x09, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_SQUARE},   // F
    {0x17, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_TRIANGLE}, // T
    // Shoulders: Q and E beside W; triggers: the Shift key on the same side.
    {0x14, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_L1}, // Q
    {0x08, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_R1}, // E
    {0xE1, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_L2}, // Left Shift
    {0xE5, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_R2}, // Right Shift
    // Stick clicks: the Option key on the same side, pressed by the thumb as on the pad.
    {0xE2, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_L3}, // Left Option (Alt)
    {0xE6, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_R3}, // Right Option (Alt)
    // D-pad: 1 2 3 4 in the order of a MacBook's arrow row (left, up, down, right).
    {0x1E, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_LEFT},  // 1
    {0x1F, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_UP},    // 2
    {0x20, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_DOWN},  // 3
    {0x21, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_RIGHT}, // 4
    // Options and the touch pad click.
    {0x29, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_OPTIONS},   // Escape
    {0x2B, PAD_KEY_BUTTON, ORBIS_PAD_BUTTON_TOUCH_PAD}, // Tab (finger on the left half)
    {0x35, PAD_KEY_TOUCH_RIGHT, 0},                     // ` (finger on the right half)
    // Motion.
    {0x0B, PAD_KEY_TILT, 0},  // H
    {0x11, PAD_KEY_SHAKE, 0}, // N
};

static uint8_t g_key_held[PAD_KEY_RS_RIGHT + 1]; // stick direction keys held, by PadKeyKind
static int g_key_sideways = 0;
static int g_key_shake = 0;

// One stick axis from its two direction keys: both or neither held centers it.
static uint8_t key_axis(uint8_t negative, uint8_t positive) {
  if (negative == positive) return 128;
  return negative ? 0 : 255;
}

// Applies one key press or release; g_pad_mutex must be held.
static void pad_key_apply(uint16_t keyCode, int isDown) {
  const PadKeyBinding *b = NULL;
  for (size_t i = 0; i < sizeof(k_pad_keys) / sizeof(k_pad_keys[0]); i++) {
    if (k_pad_keys[i].code == keyCode) {
      b = &k_pad_keys[i];
      break;
    }
  }
  if (!b) return;
  isDown = isDown ? 1 : 0;

  switch ((PadKeyKind)b->kind) {
  case PAD_KEY_LS_UP: case PAD_KEY_LS_DOWN: case PAD_KEY_LS_LEFT: case PAD_KEY_LS_RIGHT:
  case PAD_KEY_RS_UP: case PAD_KEY_RS_DOWN: case PAD_KEY_RS_LEFT: case PAD_KEY_RS_RIGHT:
    g_key_held[b->kind] = (uint8_t)isDown;
    g_key_lx = key_axis(g_key_held[PAD_KEY_LS_LEFT], g_key_held[PAD_KEY_LS_RIGHT]);
    g_key_ly = key_axis(g_key_held[PAD_KEY_LS_UP], g_key_held[PAD_KEY_LS_DOWN]);
    g_key_rx = key_axis(g_key_held[PAD_KEY_RS_LEFT], g_key_held[PAD_KEY_RS_RIGHT]);
    g_key_ry = key_axis(g_key_held[PAD_KEY_RS_UP], g_key_held[PAD_KEY_RS_DOWN]);
    break;
  case PAD_KEY_BUTTON:
    if (isDown) g_key_buttons |= b->button;
    else g_key_buttons &= ~b->button;
    if (b->button == ORBIS_PAD_BUTTON_L2) g_key_l2 = isDown ? 255 : 0;
    if (b->button == ORBIS_PAD_BUTTON_R2) g_key_r2 = isDown ? 255 : 0;
    break;
  case PAD_KEY_TOUCH_RIGHT:
    g_key_touch_right = isDown;
    if (isDown) g_key_buttons |= ORBIS_PAD_BUTTON_TOUCH_PAD;
    else g_key_buttons &= ~ORBIS_PAD_BUTTON_TOUCH_PAD;
    break;
  case PAD_KEY_TILT:
    if (isDown != g_key_sideways) {
      g_key_sideways = isDown;
      start_turn(pad_script_clock_us(), pose_from_angles(isDown ? 90 : 0, 0, 0), 300000);
    }
    break;
  case PAD_KEY_SHAKE:
    if (isDown != g_key_shake) {
      g_key_shake = isDown;
      const uint64_t now = pad_script_clock_us();
      if (isDown) start_shake(now, UINT64_MAX, 1.0, 6.0);
      else g_shake.end_us = now;
    }
    break;
  }
}

void ps4_pad_key_hid(uint16_t usage, int isDown) {
  pthread_mutex_lock(&g_pad_mutex);
  pad_key_apply(usage, isDown);
  pthread_mutex_unlock(&g_pad_mutex);
}

void ps4_pad_release_keys(void) {
  pthread_mutex_lock(&g_pad_mutex);
  for (size_t i = 0; i < sizeof(k_pad_keys) / sizeof(k_pad_keys[0]); i++) {
    pad_key_apply(k_pad_keys[i].code, 0);
  }
  pthread_mutex_unlock(&g_pad_mutex);
}

void ps4_pad_screen_controls(const ps4_pad_mapped *controls) {
  pthread_mutex_lock(&g_pad_mutex);
  g_screen_latch |= controls->buttons & ~g_screen.buttons;
  g_screen = *controls;
  pthread_mutex_unlock(&g_pad_mutex);
}

// Debug aid for driving headless runs interactively: PS4_PAD_CTL=<file> is polled
// for appended lines while the game runs. Commands are executed one after another, in file
// order (a "shot" after a "w" is taken when the wait has ended):
//   p <hexmask> <dur_ms> [<lx> <ly> [<rx> <ry>]]  hold buttons/sticks for dur_ms
//   w <ms>                                       wait (neutral pad)
//   pf <hexmask> <flips> [<lx> <ly> [<rx> <ry>]]  hold buttons/sticks for submitted video flips
//   wf <flips>                                    wait for submitted video flips (neutral pad)
//   shot                                         save a screenshot of the next frame
//                                                (needs PS4_SCREENSHOT_DIR)
//   dumprt / dumpdraws                           write the GPU render targets of the next
//                                                frame / the color target after each of its
//                                                draws (needs PS4_SCREENSHOT_DIR)
//   trace                                        log the GPU work of the next frame
//   gpucapture                                   write the next sync-path guest memory dispatch as
//                                                a Metal GPU trace (needs PS4_SCREENSHOT_DIR and
//                                                MTL_CAPTURE_ENABLED=1)
//   close / terminate                            quit through the window close button / Cmd+Q
//                                                (ps4_pad_host_quit)
// Stick values are 0..255 (128 = center); -1 keeps the stick untouched.
// Menus auto-repeat a held direction: Uncharted 4's menus move twice for a 300 ms hold and
// once for 100 ms, so taps should be short.
typedef enum {
  PAD_CTL_HOLD, PAD_CTL_SHOT, PAD_CTL_DUMPRT, PAD_CTL_DUMPDRAWS, PAD_CTL_TRACE, PAD_CTL_GPUCAPTURE, PAD_CTL_CLOSE,
  PAD_CTL_TERMINATE
} PadCtlKind;
typedef struct { PadCtlKind kind; long dur; uint32_t mask; int lx, ly, rx, ry, in_flips; } PadCtlCmd;

static void pad_capture(ps4_pad_capture what, const char *command) {
  if (!ps4_pad_host_capture(what)) fprintf(stderr, "[pad] control: \"%s\" is not available on this host\n", command);
}

static void ps4_pad_control_action(PadCtlKind kind) {
  switch (kind) {
  case PAD_CTL_SHOT: pad_capture(PS4_PAD_CAPTURE_SCREENSHOT, "shot"); break;
  case PAD_CTL_DUMPRT: pad_capture(PS4_PAD_CAPTURE_RENDER_TARGETS, "dumprt"); break;
  case PAD_CTL_DUMPDRAWS: pad_capture(PS4_PAD_CAPTURE_DRAWS, "dumpdraws"); break;
  case PAD_CTL_TRACE: pad_capture(PS4_PAD_CAPTURE_TRACE, "trace"); break;
  case PAD_CTL_GPUCAPTURE: pad_capture(PS4_PAD_CAPTURE_GPU, "gpucapture"); break;
  case PAD_CTL_CLOSE: ps4_pad_host_quit(false); break;
  case PAD_CTL_TERMINATE: ps4_pad_host_quit(true); break;
  case PAD_CTL_HOLD: break;
  }
}

static void ps4_pad_control_file(uint32_t *buttons, uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry) {
  static int init;
  static FILE *f;
  static char line[256];
  static size_t line_len;
  static PadCtlCmd queue[512];
  static int q_head, q_tail;
  static int active;
  static PadCtlCmd cur;
  static uint64_t cur_end;
  if (!init) {
    init = 1;
    const char *path = getenv("PS4_PAD_CTL");
    if (path) {
      f = fopen(path, "a+");
      if (f) fseek(f, 0, SEEK_END);
      else fprintf(stderr, "[pad] cannot open control file %s\n", path);
    }
  }
  if (!f) return;
  int c;
  clearerr(f);
  while ((c = fgetc(f)) != EOF) {
    if (c != '\n') {
      if (line_len + 1 < sizeof(line)) line[line_len++] = (char)c;
      continue;
    }
    line[line_len] = 0;
    line_len = 0;
    const int in_flips = line[1] == 'f' && (line[2] == ' ' || line[2] == '\t');
    PadCtlCmd cmd = {PAD_CTL_HOLD, 0, 0, -1, -1, -1, -1, in_flips};
    if (strncmp(line, "shot", 4) == 0) {
      cmd.kind = PAD_CTL_SHOT;
    } else if (strncmp(line, "dumprt", 6) == 0) {
      cmd.kind = PAD_CTL_DUMPRT;
    } else if (strncmp(line, "dumpdraws", 9) == 0) {
      cmd.kind = PAD_CTL_DUMPDRAWS;
    } else if (strncmp(line, "trace", 5) == 0) {
      cmd.kind = PAD_CTL_TRACE;
    } else if (strncmp(line, "gpucapture", 10) == 0) {
      cmd.kind = PAD_CTL_GPUCAPTURE;
    } else if (strncmp(line, "close", 5) == 0) {
      cmd.kind = PAD_CTL_CLOSE;
    } else if (strncmp(line, "terminate", 9) == 0) {
      cmd.kind = PAD_CTL_TERMINATE;
    } else if (line[0] == 'w') {
      cmd.dur = strtol(line + 1 + in_flips, NULL, 10);
    } else if (line[0] == 'p') {
      char *e = line + 1 + in_flips;
      cmd.mask = (uint32_t)strtoul(e, &e, 16);
      cmd.dur = strtol(e, &e, 10);
      int v[4] = {-1, -1, -1, -1};
      for (int k = 0; k < 4; k++) {
        char *e2;
        long x = strtol(e, &e2, 10);
        if (e2 == e) break;
        v[k] = (int)x;
        e = e2;
      }
      cmd.lx = v[0]; cmd.ly = v[1]; cmd.rx = v[2]; cmd.ry = v[3];
    } else {
      continue;
    }
    if ((q_tail + 1) % 512 != q_head) {
      queue[q_tail] = cmd;
      q_tail = (q_tail + 1) % 512;
    } else {
      fprintf(stderr, "[pad] control queue full, dropped: %s\n", line);
    }
  }
  const uint64_t now = get_time_micros();
  const uint64_t flips = __atomic_load_n(&g_ps4_videoout_flip_count, __ATOMIC_RELAXED);
  if (active && (cur.in_flips ? flips : now) >= cur_end) active = 0;
  // Actions take no time: run every action that is due, up to the next hold or wait.
  while (!active && q_head != q_tail) {
    cur = queue[q_head];
    q_head = (q_head + 1) % 512;
    if (cur.kind != PAD_CTL_HOLD) {
      ps4_pad_control_action(cur.kind);
      continue;
    }
    const uint64_t duration = (uint64_t)(cur.dur > 0 ? cur.dur : 0);
    cur_end = cur.in_flips ? flips + duration : now + duration * 1000;
    active = 1;
  }
  if (!active) return;
  *buttons |= cur.mask;
  if (cur.lx >= 0) *lx = (uint8_t)cur.lx;
  if (cur.ly >= 0) *ly = (uint8_t)cur.ly;
  if (cur.rx >= 0) *rx = (uint8_t)cur.rx;
  if (cur.ry >= 0) *ry = (uint8_t)cur.ry;
}

int32_t scePadReadState(int32_t handle, OrbisPadData *data) {
  if (!data)
    return -EINVAL;

  pthread_mutex_lock(&g_pad_mutex);

  PadHandleSlot *slot = find_slot(handle);
  if (!slot) {
    pthread_mutex_unlock(&g_pad_mutex);
    return -EINVAL;
  }

  memset(data, 0, sizeof(OrbisPadData));
  // Opening a special port must not mirror the standard controller into that port.
  if (slot->port_type == ORBIS_PAD_PORT_TYPE_SPECIAL) {
    data->quat = (vec_float4){0, 0, 0, 1};
    pthread_mutex_unlock(&g_pad_mutex);
    return 0;
  }

  uint32_t buttons = g_key_buttons;
  // Debug clock for AUTOPRESS/SCRIPT: wall time since the first pad read, or with
  // PS4_PAD_CLOCK=frames, submitted video flips converted to ms at 30 fps (so scripts
  // stay in sync with the game when the host runs slowly).
  pad_clock_start();
  const uint64_t script_us = pad_script_clock_us();
  {
    // Debug aid for headless runs: PS4_PAD_AUTOPRESS=<hex button mask> holds
    // those buttons for 300 ms every 4 s (e.g. 0x4000 = Cross).
    static int autopress_init;
    static uint32_t autopress_mask;
    static long autopress_until = -1;
    if (!autopress_init) {
      autopress_init = 1;
      const char *env = getenv("PS4_PAD_AUTOPRESS");
      if (env) autopress_mask = (uint32_t)strtoul(env, NULL, 16);
      // PS4_PAD_AUTOPRESS_UNTIL=<ms>: stop auto-pressing after this time (lets a
      // PS4_PAD_SCRIPT drive menus afterwards without stray presses).
      const char *until = getenv("PS4_PAD_AUTOPRESS_UNTIL");
      if (until) autopress_until = strtol(until, NULL, 10);
    }
    if (autopress_mask) {
      long ms = (long)(script_us / 1000);
      if (ms % 4000 < 300 && (autopress_until < 0 || ms < autopress_until)) buttons |= autopress_mask;
    }
  }
  uint8_t lx = g_key_lx;
  uint8_t ly = g_key_ly;
  uint8_t rx = g_key_rx;
  uint8_t ry = g_key_ry;
  {
    // Debug aid: PS4_PAD_SCRIPT="<step>,<step>,..." with steps at absolute times since the first
    // pad read:
    //   <t_ms>:<hex mask>[:<dur_ms>[:<lx>:<ly>[:<rx>:<ry>]]]  press the buttons (and optionally set
    //                                                   the sticks) for dur_ms (default 200)
    //   <t_ms>:shake:<amp_g>[:<dur_ms>[:<hz>]]          rattle the virtual pad up and down:
    //                                                   amp_g * sin(2 pi hz t) of vertical
    //                                                   acceleration for dur_ms (default 1000, 6 Hz)
    //   <t_ms>:tilt:<roll>[:<pitch>[:<yaw>[:<turn_ms>]]]  turn the virtual pad's motion sensors,
    //                                                   from wherever it is, to this pose (degrees,
    //                                                   see pose_from_angles) over turn_ms
    //                                                   (default 500; 0 = at once) and hold it
    // e.g. "60000:8:200,61000:4000" = Options at 60 s, Cross at 61 s, and
    // "90000:tilt:90,120000:tilt:0" = held sideways (right side up) from 90 s to 120 s.
    // A connected motion-capable controller takes precedence over the virtual pad.
    // Menus auto-repeat a held direction, so use about 100 ms for one menu step (see PS4_PAD_CTL
    // above). PS4_PAD_AUTOPRESS keeps pressing for the whole run unless PS4_PAD_AUTOPRESS_UNTIL
    // ends it, and its presses then confirm whatever a menu has selected.
    typedef struct { long t, dur; uint32_t mask; int lx, ly, rx, ry; int tilt, shake, done; double roll, pitch, yaw, amp, hz; } PadStep;
    static PadStep steps[256];
    static int nsteps = -1;
    if (nsteps < 0) {
      nsteps = 0;
      const char *env = getenv("PS4_PAD_SCRIPT");
      while (env && *env && nsteps < 256) {
        PadStep st = {0, 200, 0, -1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0};
        char *end;
        st.t = strtol(env, &end, 10);
        if (strncmp(end, ":shake:", 7) == 0) {
          st.shake = 1;
          st.dur = 1000;
          st.hz = 6;
          st.amp = strtod(end + 7, &end);
          if (*end == ':') st.dur = strtol(end + 1, &end, 10);
          if (*end == ':') st.hz = strtod(end + 1, &end);
        } else if (strncmp(end, ":tilt:", 6) == 0) {
          st.tilt = 1;
          st.dur = 500;
          st.roll = strtod(end + 6, &end);
          if (*end == ':') st.pitch = strtod(end + 1, &end);
          if (*end == ':') st.yaw = strtod(end + 1, &end);
          if (*end == ':') st.dur = strtol(end + 1, &end, 10);
        } else {
          if (*end == ':') st.mask = (uint32_t)strtoul(end + 1, &end, 16);
          if (*end == ':') st.dur = strtol(end + 1, &end, 10);
          if (*end == ':') st.lx = (int)strtol(end + 1, &end, 10);
          if (*end == ':') st.ly = (int)strtol(end + 1, &end, 10);
          if (*end == ':') st.rx = (int)strtol(end + 1, &end, 10);
          if (*end == ':') st.ry = (int)strtol(end + 1, &end, 10);
        }
        steps[nsteps++] = st;
        env = strchr(end, ',');
        if (env) env++;
      }
    }
    if (nsteps > 0) {
      long ms = (long)(script_us / 1000);
      // marks the start of the scripted part of a run (the walking benchmark measures after it)
      static int announced = 0;
      if (!announced && ms >= steps[0].t) {
        announced = 1;
        fprintf(stderr, "[pad] script started at %ld ms\n", ms);
      }
      for (int i = 0; i < nsteps; i++) {
        if (steps[i].shake) {
          if (!steps[i].done && ms >= steps[i].t) {
            steps[i].done = 1;
            start_shake((uint64_t)steps[i].t * 1000, (uint64_t)steps[i].dur * 1000, steps[i].amp, steps[i].hz);
          }
          continue;
        }
        if (steps[i].tilt) {
          // Started at its own time, so the pose does not depend on when the pad is read.
          if (!steps[i].done && ms >= steps[i].t) {
            steps[i].done = 1;
            start_turn((uint64_t)steps[i].t * 1000, pose_from_angles(steps[i].roll, steps[i].pitch, steps[i].yaw),
                       (uint64_t)steps[i].dur * 1000);
          }
          continue;
        }
        if (ms >= steps[i].t && ms < steps[i].t + steps[i].dur) {
          buttons |= steps[i].mask;
          if (steps[i].lx >= 0) lx = (uint8_t)steps[i].lx;
          if (steps[i].ly >= 0) ly = (uint8_t)steps[i].ly;
          if (steps[i].rx >= 0) rx = (uint8_t)steps[i].rx;
          if (steps[i].ry >= 0) ry = (uint8_t)steps[i].ry;
        }
      }
    }
  }
  uint8_t l2 = g_key_l2;
  uint8_t r2 = g_key_r2;
  ps4_pad_control_file(&buttons, &lx, &ly, &rx, &ry);

  PadMotionSample motion = virtual_sample(script_us);
  ps4_pad_touch_input touch_in = {{0, 0}, {0, 0}, false, false};
  {
    ps4_pad_mapped pm;
    if (ps4_pad_host_read(&pm, &touch_in, &motion, slot->motion.on != 0)) {
      buttons |= pm.buttons;
      if (pm.l2 > l2) l2 = pm.l2;
      if (pm.r2 > r2) r2 = pm.r2;
      // an axis at rest does not override the keyboard's or a script's value on that axis
      if (pm.lx != 128) lx = pm.lx;
      if (pm.ly != 128) ly = pm.ly;
      if (pm.rx != 128) rx = pm.rx;
      if (pm.ry != 128) ry = pm.ry;
    }
    // The on-screen controls, merged the same way.
    buttons |= g_screen.buttons | g_screen_latch;
    if (g_screen_latch & ORBIS_PAD_BUTTON_L2) l2 = 255; // a tapped trigger reads fully pulled once
    if (g_screen_latch & ORBIS_PAD_BUTTON_R2) r2 = 255;
    g_screen_latch = 0;
    if (g_screen.l2 > l2) l2 = g_screen.l2;
    if (g_screen.r2 > r2) r2 = g_screen.r2;
    if (g_screen.lx != 128) lx = g_screen.lx;
    if (g_screen.ly != 128) ly = g_screen.ly;
    if (g_screen.rx != 128) rx = g_screen.rx;
    if (g_screen.ry != 128) ry = g_screen.ry;
  }
  PadMotionOut mo;
  pad_motion_update(&slot->motion, &motion, script_us, &mo);
  data->quat = (vec_float4){mo.quat[0], mo.quat[1], mo.quat[2], mo.quat[3]};
  data->acell = (vec_float3){mo.accel[0], mo.accel[1], mo.accel[2]};
  data->vel = (vec_float3){mo.vel[0], mo.vel[1], mo.vel[2]};
  // One line every 10 s of what the game reads, and each switch between device and virtual pad.
  static int last_source = -1;
  static uint64_t next_motion_log_us;
  const uint64_t real_us = get_time_micros();
  if (motion.device != last_source || real_us >= next_motion_log_us) {
    fprintf(stderr,
            "[pad] motion (%s, sensor %s): orientation (%.3f %.3f %.3f %.3f) acceleration (%.3f %.3f %.3f) g "
            "angularVelocity (%.3f %.3f %.3f) rad/s\n",
            motion.device ? "controller" : "virtual pad", slot->motion.on ? "on" : "off", mo.quat[0], mo.quat[1],
            mo.quat[2], mo.quat[3], mo.accel[0], mo.accel[1], mo.accel[2], mo.vel[0], mo.vel[1], mo.vel[2]);
    last_source = motion.device;
    next_motion_log_us = real_us + 10000000;
  }

  // The L2/R2 bits of a pad come from its analog triggers: a scripted or auto press of the bit
  // is a fully pulled trigger.
  if ((buttons & ORBIS_PAD_BUTTON_L2) && l2 == 0) l2 = 255;
  if ((buttons & ORBIS_PAD_BUTTON_R2) && r2 == 0) r2 = 255;
  data->buttons = buttons;
  data->leftStick.x = lx;
  data->leftStick.y = ly;
  data->rightStick.x = rx;
  data->rightStick.y = ry;
  data->analogButtons.l2 = l2;
  data->analogButtons.r2 = r2;
  data->connected = 1;
  data->count = 1;
  data->timestamp = get_time_micros();
  touch_in.key_right = g_key_touch_right;
  touch_in.clicked = (buttons & ORBIS_PAD_BUTTON_TOUCH_PAD) != 0;
  ps4_pad_touch_update(&g_touch, &touch_in, data->timestamp, &data->touch);

  pthread_mutex_unlock(&g_pad_mutex);
  return 0;
}

int32_t scePadRead(int32_t handle, OrbisPadData *data, int32_t count) {
  if (!data || count <= 0)
    return -EINVAL;
  int32_t ret = scePadReadState(handle, data);
  if (ret != 0)
    return ret;
  return 1;
}

// Guest ABI Shims
void shim_scePadInit(GuestContext *ctx) {
  int32_t ret = scePadInit();
  ctx->rax = (uint64_t)(int64_t)ret;
  SHIM_RETURN();
}

void shim_scePadOpen(GuestContext *ctx) {
  int32_t userId = (int32_t)ctx->rdi;
  int32_t type = (int32_t)ctx->rsi;
  int32_t index = (int32_t)ctx->rdx;
  uint64_t paramGuest = ctx->rcx;
  void *param = paramGuest ? (void *)(ctx->mem_base + paramGuest) : NULL;

  int32_t ret = scePadOpen(userId, type, index, param);
  ctx->rax = (uint64_t)(int64_t)ret;
  SHIM_RETURN();
}

void shim_scePadClose(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  int32_t ret = scePadClose(handle);
  ctx->rax = (uint64_t)(int64_t)ret;
  SHIM_RETURN();
}

void shim_scePadReadState(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  uint64_t dataGuest = ctx->rsi;
  OrbisPadData *data =
      dataGuest ? (OrbisPadData *)(ctx->mem_base + dataGuest) : NULL;

  int32_t ret = scePadReadState(handle, data);
  ctx->rax = (uint64_t)(int64_t)ret;
  SHIM_RETURN();
}

void shim_scePadRead(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  uint64_t dataGuest = ctx->rsi;
  int32_t count = (int32_t)ctx->rdx;
  OrbisPadData *data =
      dataGuest ? (OrbisPadData *)(ctx->mem_base + dataGuest) : NULL;

  int32_t ret = scePadRead(handle, data, count);
  ctx->rax = (uint64_t)(int64_t)ret;
  SHIM_RETURN();
}

int32_t scePadGetHandle(int32_t userID, int32_t type, int32_t index) {
  pthread_mutex_lock(&g_pad_mutex);
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (g_pad_slots[i].in_use && g_pad_slots[i].userId == userID) {
      int32_t h = g_pad_slots[i].handle;
      pthread_mutex_unlock(&g_pad_mutex);
      return h;
    }
  }
  pthread_mutex_unlock(&g_pad_mutex);
  return scePadOpen(userID, type, index, NULL);
}

void shim_scePadGetHandle(GuestContext *ctx) {
  int32_t userID = (int32_t)ctx->rdi;
  int32_t type = (int32_t)ctx->rsi;
  int32_t index = (int32_t)ctx->rdx;
  ctx->rax = (uint64_t)(int64_t)scePadGetHandle(userID, type, index);
  SHIM_RETURN();
}

// The three motion state calls and scePadResetOrientation act on one handle (see the motion
// notes in ps4_pad_motion.h). Each logs its first call on a handle and each change of state.
typedef enum { PAD_MOTION_SENSOR, PAD_MOTION_TILT, PAD_MOTION_DEADBAND } PadMotionSetting;

static int32_t pad_set_motion_state(int32_t handle, PadMotionSetting what, int32_t bEnable) {
  static const char *const names[] = {"scePadSetMotionSensorState", "scePadSetTiltCorrectionState",
                                      "scePadSetAngularVelocityDeadbandState"};
  pthread_mutex_lock(&g_pad_mutex);
  PadHandleSlot *slot = find_slot(handle);
  if (!slot) {
    pthread_mutex_unlock(&g_pad_mutex);
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  }
  PadMotionState *m = &slot->motion;
  int on = bEnable != 0;
  int *field = what == PAD_MOTION_SENSOR ? &m->on : what == PAD_MOTION_TILT ? &m->tilt : &m->deadband;
  if (*field != on || !(slot->motion_calls_seen & (1u << what))) {
    slot->motion_calls_seen |= 1u << what;
    fprintf(stderr, "[pad] %s(handle %d, %d)\n", names[what], handle, on);
  }
  if (*field != on) {
    if (what == PAD_MOTION_SENSOR && on) {
      const uint64_t now = pad_script_clock_us();
      PadMotionSample s = virtual_sample(now);
      pad_motion_reset(m, &s, now);
    }
  }
  *field = on;
  pthread_mutex_unlock(&g_pad_mutex);
  return 0;
}

int32_t scePadSetMotionSensorState(int32_t handle, int32_t bEnable) {
  return pad_set_motion_state(handle, PAD_MOTION_SENSOR, bEnable);
}

int32_t scePadSetTiltCorrectionState(int32_t handle, int32_t bEnable) {
  return pad_set_motion_state(handle, PAD_MOTION_TILT, bEnable);
}

int32_t scePadSetAngularVelocityDeadbandState(int32_t handle, int32_t bEnable) {
  return pad_set_motion_state(handle, PAD_MOTION_DEADBAND, bEnable);
}

// The light bar: the colour goes to the controller the pad follows (ps4_pad_host_lightbar). A
// special port has no light.
static int32_t pad_lightbar(int32_t handle, bool set, uint8_t r, uint8_t g, uint8_t b) {
  pthread_mutex_lock(&g_pad_mutex);
  const PadHandleSlot *slot = find_slot(handle);
  int32_t ret = 0;
  if (!slot) {
    ret = ORBIS_PAD_ERROR_INVALID_HANDLE;
  } else if (slot->port_type != ORBIS_PAD_PORT_TYPE_SPECIAL && !ps4_pad_host_lightbar(set, r, g, b)) {
    static int logged;
    if (!logged) {
      logged = 1;
      fprintf(stderr, "[pad] light bar %s: the controller has no light the host can set\n", set ? "colour" : "reset");
    }
  }
  pthread_mutex_unlock(&g_pad_mutex);
  return ret;
}

int32_t scePadResetLightBar(int32_t handle) { return pad_lightbar(handle, false, 0, 0, 0); }

int32_t scePadResetOrientation(int32_t handle) {
  pthread_mutex_lock(&g_pad_mutex);
  PadHandleSlot *slot = find_slot(handle);
  if (!slot) {
    pthread_mutex_unlock(&g_pad_mutex);
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  }
  static unsigned reset_calls;
  if (reset_calls++ < 5) fprintf(stderr, "[pad] scePadResetOrientation(handle %d) call %u\n", handle, reset_calls);
  // The current pose becomes the identity. The gravity of the virtual pad (or, with a device,
  // the one last reported) defines the new reference up.
  const uint64_t now = pad_script_clock_us();
  PadMotionSample s = virtual_sample(now);
  if (slot->motion.on) {
    s.accel = slot->motion.last_accel;
  }
  pad_motion_reset(&slot->motion, &s, now);
  pthread_mutex_unlock(&g_pad_mutex);
  return 0;
}

int32_t scePadSetLightBar(int32_t handle, const OrbisPadColor *pParam) {
  if (!pParam) return ORBIS_PAD_ERROR_INVALID_ARG;
  return pad_lightbar(handle, true, pParam->r, pParam->g, pParam->b);
}

// A pad must not keep rumbling after the game quits.
static void rumble_atexit(void) {
  if (pthread_mutex_trylock(&g_pad_mutex) != 0) return;
  ps4_pad_host_rumble(0, 0);
  pthread_mutex_unlock(&g_pad_mutex);
}

int32_t scePadSetVibration(int32_t handle, const OrbisPadVibrationParam *pParam) {
  pthread_mutex_lock(&g_pad_mutex);
  const PadHandleSlot *slot = find_slot(handle);
  int32_t ret = 0;
  if (!slot) {
    ret = ORBIS_PAD_ERROR_INVALID_HANDLE;
  } else if (!pParam) {
    ret = ORBIS_PAD_ERROR_INVALID_ARG;
  } else if (slot->port_type != ORBIS_PAD_PORT_TYPE_SPECIAL) { // a special port has no motors
    static int exit_hook;
    if (!exit_hook && (pParam->largeMotor || pParam->smallMotor)) exit_hook = atexit(rumble_atexit) == 0;
    ps4_pad_host_rumble(pParam->largeMotor, pParam->smallMotor);
  }
  pthread_mutex_unlock(&g_pad_mutex);
  return ret;
}

int32_t scePadDeviceClassGetExtendedInformation(int32_t handle, void *pExtInfo) {
  (void)handle;
  if (pExtInfo) {
    memset(pExtInfo, 0, 64);
  }
  return 0;
}

int32_t scePadDeviceClassParseData(int32_t handle, const OrbisPadData *pData, void *pDeviceClassData) {
  (void)handle;
  (void)pData;
  if (pDeviceClassData) {
    memset(pDeviceClassData, 0, 64);
  }
  return 0;
}

int32_t scePadEnableSpecificDeviceClass(int32_t deviceClass) {
  (void)deviceClass;
  return 0;
}

void shim_scePadSetVibration(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  const OrbisPadVibrationParam *pParam = ctx->rsi ? (const OrbisPadVibrationParam *)(ctx->mem_base + ctx->rsi) : NULL;
  ctx->rax = (uint64_t)(int64_t)scePadSetVibration(handle, pParam);
  SHIM_RETURN();
}

// A standard port has a local DualShock 4. The touch pad values are those of
// ps4_pad_touch.h; the dead zones the ones shadPS4 reports (src/core/libraries/pad/pad.cpp,
// GPL-2.0-or-later).
int32_t scePadGetControllerInformation(int32_t handle, OrbisPadControllerInformation *info) {
  if (!info)
    return ORBIS_PAD_ERROR_INVALID_ARG;
  pthread_mutex_lock(&g_pad_mutex);
  const PadHandleSlot *slot = find_slot(handle);
  const int found = slot != NULL;
  const int connected = found && slot->port_type != ORBIS_PAD_PORT_TYPE_SPECIAL;
  pthread_mutex_unlock(&g_pad_mutex);
  if (!found)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  memset(info, 0, sizeof(*info));
  info->touchPadPixelDensity = PS4_PAD_TOUCH_DENSITY;
  info->touchPadResolutionX = PS4_PAD_TOUCH_RES_X;
  info->touchPadResolutionY = PS4_PAD_TOUCH_RES_Y;
  info->deadZoneLeft = 1;
  info->deadZoneRight = 1;
  info->connectionType = ORBIS_PAD_CONNECTION_TYPE_LOCAL;
  info->connectedCount = connected; // matches OrbisPadData.count
  info->connected = connected;
  info->deviceClass = ORBIS_PAD_DEVICE_CLASS_STANDARD;
  return 0;
}


int32_t scePadOpenExt(int32_t userId, int32_t type, int32_t index, const void *param) {
  (void)param;
  return scePadOpen(userId, type, index, NULL);
}

int32_t scePadOutputReport(int32_t handle, uint8_t reportId, void *buffer, size_t size) {
  if (handle <= 0)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  pthread_mutex_lock(&g_pad_mutex);
  int found = 0;
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (g_pad_slots[i].in_use && g_pad_slots[i].handle == handle) {
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&g_pad_mutex);
  if (!found)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  if (!buffer || size == 0)
    return ORBIS_PAD_ERROR_INVALID_ARG;
  (void)reportId;
  return 0;
}

int32_t scePadGetExtControllerInformation(int32_t handle, OrbisPadExtendedControllerInformation *info) {
  if (!info)
    return ORBIS_PAD_ERROR_INVALID_ARG;
  memset(info, 0, sizeof(*info));
  return scePadGetControllerInformation(handle, &info->base);
}

// A feature report for the controller (a DualShock 4 setting, a wheel's configuration). The host
// pads are Android and macOS game controllers without a HID report path to them, so the report is
// not delivered: the call is checked as the console checks it and the first report of each id is
// logged as dropped.
int32_t scePadSetFeatureReport(int32_t handle, uint8_t reportId, const void *buffer, size_t size) {
  static uint64_t logged[4];
  pthread_mutex_lock(&g_pad_mutex);
  int found = find_slot(handle) != NULL;
  int first = found && !(logged[reportId >> 6] & (1ull << (reportId & 63)));
  if (first) logged[reportId >> 6] |= 1ull << (reportId & 63);
  pthread_mutex_unlock(&g_pad_mutex);
  if (!found)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  if (!buffer || size == 0)
    return ORBIS_PAD_ERROR_INVALID_ARG;
  if (first)
    fprintf(stderr, "[pad] scePadSetFeatureReport(handle %d, report 0x%02x, %zu bytes): not delivered, "
                    "the host controller has no HID report path\n", handle, reportId, size);
  return 0;
}

int32_t scePadReadStateExt(int32_t handle, OrbisPadData *data) {
  return scePadReadState(handle, data);
}

int32_t scePadReadExt(int32_t handle, OrbisPadData *data, int32_t count) {
  return scePadRead(handle, data, count);
}

int32_t scePadGetFeatureReport(int32_t handle, uint8_t reportId, void *buffer, size_t size) {
  if (handle <= 0)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  pthread_mutex_lock(&g_pad_mutex);
  int found = 0;
  for (int i = 0; i < MAX_PAD_HANDLES; i++) {
    if (g_pad_slots[i].in_use && g_pad_slots[i].handle == handle) {
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&g_pad_mutex);
  if (!found)
    return ORBIS_PAD_ERROR_INVALID_HANDLE;
  if (!buffer || size == 0)
    return ORBIS_PAD_ERROR_INVALID_ARG;
  memset(buffer, 0, size);
  (void)reportId;
  return 0;
}
int32_t sceKernelGetOpenPsId(void *psId) {
    if (!psId) return -EINVAL;
    static const uint8_t default_psid[16] = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10
    };
    memcpy(psId, default_psid, sizeof(default_psid));
    return 0;
}


void shim_scePadGetControllerInformation(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  uint64_t info_addr = ctx->rsi;
  OrbisPadControllerInformation *info =
      info_addr ? (OrbisPadControllerInformation *)(ctx->mem_base + info_addr) : NULL;
  ctx->rax = (uint64_t)(int64_t)scePadGetControllerInformation(handle, info);
  SHIM_RETURN();
}

void shim_scePadSetLightBar(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  const OrbisPadColor *pParam = ctx->rsi ? (const OrbisPadColor *)(ctx->mem_base + ctx->rsi) : NULL;
  ctx->rax = (uint64_t)(int64_t)scePadSetLightBar(handle, pParam);
  SHIM_RETURN();
}

void shim_scePadResetOrientation(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  ctx->rax = (uint64_t)(int64_t)scePadResetOrientation(handle);
  SHIM_RETURN();
}

void shim_scePadResetLightBar(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  ctx->rax = (uint64_t)(int64_t)scePadResetLightBar(handle);
  SHIM_RETURN();
}

void shim_scePadSetMotionSensorState(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  int32_t bEnable = (int32_t)ctx->rsi;
  ctx->rax = (uint64_t)(int64_t)scePadSetMotionSensorState(handle, bEnable);
  SHIM_RETURN();
}

void shim_scePadSetTiltCorrectionState(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  int32_t bEnable = (int32_t)ctx->rsi;
  ctx->rax = (uint64_t)(int64_t)scePadSetTiltCorrectionState(handle, bEnable);
  SHIM_RETURN();
}

void shim_scePadSetAngularVelocityDeadbandState(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  int32_t bEnable = (int32_t)ctx->rsi;
  ctx->rax = (uint64_t)(int64_t)scePadSetAngularVelocityDeadbandState(handle, bEnable);
  SHIM_RETURN();
}

void shim_scePadDeviceClassGetExtendedInformation(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  uint64_t info_addr = ctx->rsi;
  void *info = info_addr ? (void *)(ctx->mem_base + info_addr) : NULL;
  ctx->rax = (uint64_t)(int64_t)scePadDeviceClassGetExtendedInformation(handle, info);
  SHIM_RETURN();
}

void shim_scePadDeviceClassParseData(GuestContext *ctx) {
  int32_t handle = (int32_t)ctx->rdi;
  const OrbisPadData *pData = ctx->rsi ? (const OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
  void *outData = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
  ctx->rax = (uint64_t)(int64_t)scePadDeviceClassParseData(handle, pData, outData);
  SHIM_RETURN();
}

void shim_scePadEnableSpecificDeviceClass(GuestContext *ctx) {
  int32_t deviceClass = (int32_t)ctx->rdi;
  ctx->rax = (uint64_t)(int64_t)scePadEnableSpecificDeviceClass(deviceClass);
  SHIM_RETURN();
}




void shim_scePadOpenExt(GuestContext *ctx) {
    int32_t userId = (int32_t)ctx->rdi;
    int32_t type = (int32_t)ctx->rsi;
    int32_t index = (int32_t)ctx->rdx;
    const void *param = ctx->rcx ? (const void *)(ctx->mem_base + ctx->rcx) : NULL;
    ctx->rax = (uint64_t)(int64_t)scePadOpenExt(userId, type, index, param);
    SHIM_RETURN();
}
void shim_scePadOutputReport(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    uint8_t reportId = (uint8_t)ctx->rsi;
    void *buffer = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
    size_t size = (size_t)ctx->rcx;
    ctx->rax = (uint64_t)(int64_t)scePadOutputReport(handle, reportId, buffer, size);
    SHIM_RETURN();
}
void shim_scePadGetExtControllerInformation(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    OrbisPadExtendedControllerInformation *info =
        ctx->rsi ? (OrbisPadExtendedControllerInformation *)(ctx->mem_base + ctx->rsi) : NULL;
    ctx->rax = (uint64_t)(int64_t)scePadGetExtControllerInformation(handle, info);
    SHIM_RETURN();
}
void shim_scePadGetFeatureReport(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    uint8_t reportId = (uint8_t)ctx->rsi;
    void *buffer = ctx->rdx ? (void *)(ctx->mem_base + ctx->rdx) : NULL;
    size_t size = (size_t)ctx->rcx;
    ctx->rax = (uint64_t)(int64_t)scePadGetFeatureReport(handle, reportId, buffer, size);
    SHIM_RETURN();
}
void shim_scePadSetFeatureReport(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    uint8_t reportId = (uint8_t)ctx->rsi;
    const void *buffer = ctx->rdx ? (const void *)(ctx->mem_base + ctx->rdx) : NULL;
    size_t size = (size_t)ctx->rcx;
    ctx->rax = (uint64_t)(int64_t)scePadSetFeatureReport(handle, reportId, buffer, size);
    SHIM_RETURN();
}
void shim_scePadReadStateExt(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    OrbisPadData *data = ctx->rsi ? (OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
    ctx->rax = (uint64_t)(int64_t)scePadReadStateExt(handle, data);
    SHIM_RETURN();
}
void shim_scePadReadExt(GuestContext *ctx) {
    int32_t handle = (int32_t)ctx->rdi;
    OrbisPadData *data = ctx->rsi ? (OrbisPadData *)(ctx->mem_base + ctx->rsi) : NULL;
    int32_t count = (int32_t)ctx->rdx;
    ctx->rax = (uint64_t)(int64_t)scePadReadExt(handle, data, count);
    SHIM_RETURN();
}
void shim_sceKernelGetOpenPsId(GuestContext *ctx) {
    void *psId = ctx->rdi ? (void *)(ctx->mem_base + ctx->rdi) : NULL;
    ctx->rax = (uint64_t)(int64_t)sceKernelGetOpenPsId(psId);
    SHIM_RETURN();
}
