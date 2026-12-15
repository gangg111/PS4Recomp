// Device test for the libSceAudioOut host output on Android (AAudio). One MAIN float stereo port
// plays 4 s of a known signal through the real output stream, with PS4_AUDIO_DUMP recording what
// the data callback handed to AAudio. The run checks that the stream came up, that output calls
// are paced by the device clock (4 s of grains take 4 s of wall time, less the ring's head start),
// that the producer was never late and that AAudio counted no underrun. A second run (--verify)
// reads the dump and checks that the signal reached the stream bit for bit and in order;
// --verify --negative compares against the signal one frame late and must fail.
//
// Build (from the repository root, NDK clang; R=pkg/runtime, A=$R/modules/libSceAudioOut):
//   clang --target=aarch64-linux-android30 -D_GNU_SOURCE -O2 -Wall -I $R -I $R/core -I $A \
//     tests/audioout_android_test/main.c $A/ps4_audioout.c $A/ps4_audioout_mastering.c \
//     -laaudio -lm -o audioout_android_test
// Run on the device:
//   ./audioout_android_test /data/local/tmp/ao.wav
//   ./audioout_android_test --verify /data/local/tmp/ao.wav
//   ./audioout_android_test --verify --negative /data/local/tmp/ao.wav   (must fail)

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ps4_audioout_internal.h"

#define LEN 256
#define RATE 48000
#define SECONDS 4
#define GRAINS (SECONDS * RATE / LEN)
#define FRAMES (GRAINS * LEN)

static int g_fails = 0;
#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "[audioout-android] FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
      g_fails++;                                                                                   \
    }                                                                                              \
  } while (0)

// Frame n of the signal: a 440 Hz sine on the left, a sawtooth of exact binary fractions on the
// right (every frame of a 4096-frame cycle differs, and frame 0 is not silent).
static void signal_frame(int64_t n, float *l, float *r) {
  if (n < 0 || n >= FRAMES) {
    *l = 0.0f;
    *r = 0.0f;
    return;
  }
  *l = 0.25f * sinf(2.0f * 3.14159265f * 440.0f * (float)n / (float)RATE);
  *r = (float)((int)(n % 4096) - 2048) / 8192.0f;
}

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int play(const char *dump) {
  setenv("PS4_AUDIO_DUMP", dump, 1);
  int32_t h = ps4_audioout_port_open(255, PS4_AUDIO_OUT_PORT_MAIN, 0, LEN, RATE,
                                     PS4_AUDIO_OUT_FMT_FLOAT_STEREO);
  CHECK(h > 0);
  if (h <= 0) return 1;
  Ps4AudioDeviceStats dev0, dev;
  ps4_audioout_device_stats(&dev0);
  CHECK(dev0.running);
  if (!dev0.running) return 1;

  static float grain[LEN * 2];
  double t0 = 0.0;
  for (int g = 0; g < GRAINS; g++) {
    for (int f = 0; f < LEN; f++) {
      signal_frame((int64_t)g * LEN + f, &grain[f * 2], &grain[f * 2 + 1]);
    }
    if (g == 0) t0 = now_s();
    CHECK(ps4_audioout_port_output(h, grain) == LEN);
  }
  double elapsed = now_s() - t0;
  Ps4AudioPortStats st;
  CHECK(ps4_audioout_port_stats(h, &st) == 0);
  ps4_audioout_device_stats(&dev);

  // The first grains fill the ring without blocking (its limit, 2 * LEN + 1024 frames, is the
  // head start); from then on each call returns when the device has taken a grain's worth.
  double expect = (double)(FRAMES - (2 * LEN + 1024)) / RATE;
  printf("[+] %d grains in %.4f s (device clock predicts %.4f s, %+.2f%%)\n", GRAINS, elapsed,
         expect, 100.0 * (elapsed - expect) / expect);
  printf("[+] device: %llu periods, %llu starved, %llu device xruns; port: %llu late, %llu "
         "underrun frames, min queued %u, max gap %.2f ms\n",
         (unsigned long long)(dev.periods - dev0.periods), (unsigned long long)dev.starved_periods,
         (unsigned long long)dev.device_xruns, (unsigned long long)st.late_outputs,
         (unsigned long long)st.underrun_frames, st.min_queued, st.max_gap_us / 1000.0);
  CHECK(fabs(elapsed - expect) / expect < 0.01);
  CHECK(dev.periods - dev0.periods > (uint64_t)(SECONDS * RATE / 1024));
  CHECK(st.outputs == GRAINS);
  CHECK(st.late_outputs == 0);
  CHECK(dev.device_xruns == 0);

  // Let the ring play out (its frames reach the dump), then close.
  usleep(200000);
  CHECK(ps4_audioout_port_close(h) == 0);
  usleep(100000);
  return g_fails ? 1 : 0; // exit() writes the dump's final header (atexit)
}

static int verify(const char *dump, bool negative) {
  FILE *f = fopen(dump, "rb");
  CHECK(f != NULL);
  if (!f) return 1;
  uint8_t hdr[12];
  CHECK(fread(hdr, 1, 12, f) == 12 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WAVE", 4) == 0);
  uint32_t data_bytes = 0;
  bool have_fmt = false;
  for (;;) {
    uint8_t ck[8];
    if (fread(ck, 1, 8, f) != 8) break;
    uint32_t size;
    memcpy(&size, ck + 4, 4);
    if (memcmp(ck, "fmt ", 4) == 0) {
      uint8_t fmt[16];
      CHECK(size >= 16 && fread(fmt, 1, 16, f) == 16);
      uint16_t tag, ch, bits;
      uint32_t rate;
      memcpy(&tag, fmt, 2);
      memcpy(&ch, fmt + 2, 2);
      memcpy(&rate, fmt + 4, 4);
      memcpy(&bits, fmt + 14, 2);
      CHECK(tag == 3 && ch == 2 && rate == RATE && bits == 32);
      have_fmt = true;
      if (size > 16) fseek(f, (long)(size - 16), SEEK_CUR);
    } else if (memcmp(ck, "data", 4) == 0) {
      data_bytes = size;
      break;
    } else {
      fseek(f, (long)size, SEEK_CUR);
    }
  }
  CHECK(have_fmt && data_bytes > 0);
  size_t n = data_bytes / 8;
  float *d = (float *)malloc(n * 8);
  CHECK(d && fread(d, 8, n, f) == n);
  fclose(f);
  if (g_fails) return 1;

  size_t start = 0;
  while (start < n && d[start * 2] == 0.0f && d[start * 2 + 1] == 0.0f) start++;
  CHECK(start + FRAMES <= n);
  if (g_fails) return 1;
  int64_t shift = negative ? 1 : 0;
  size_t bad = 0, first_bad = 0;
  for (size_t i = 0; i < FRAMES + 2048 && start + i < n; i++) {
    float l, r;
    signal_frame((int64_t)i - shift, &l, &r);
    if (memcmp(&d[(start + i) * 2], &l, 4) != 0 || memcmp(&d[(start + i) * 2 + 1], &r, 4) != 0) {
      if (bad++ == 0) first_bad = i;
    }
  }
  printf("[+] dump: %zu frames, signal starts at frame %zu (%.1f ms), %zu of %d frames differ "
         "(first at %zu)\n",
         n, start, start * 1000.0 / RATE, bad, FRAMES + 2048, bad ? first_bad : 0);
  CHECK(bad == 0);
  free(d);
  return g_fails ? 1 : 0;
}

int main(int argc, char **argv) {
  bool do_verify = false, negative = false;
  const char *path = NULL;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--verify") == 0) do_verify = true;
    else if (strcmp(argv[i], "--negative") == 0) negative = true;
    else path = argv[i];
  }
  if (!path) {
    fprintf(stderr, "usage: %s [--verify [--negative]] <dump.wav>\n", argv[0]);
    return 2;
  }
  int rc = do_verify ? verify(path, negative) : play(path);
  printf("[audioout-android] %s\n", rc == 0 ? "all passed" : "FAILED");
  return rc;
}
