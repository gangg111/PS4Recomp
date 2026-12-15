// SPDX-License-Identifier: GPL-2.0-or-later
// Device test of the H.264/HEVC decode core (ps4_h264_vt.c) on Android, where it drives the
// platform decoder through AMediaCodec.
//
// The streams, their display order and the reference pictures come from make_streams.py
// (x264/x265 and FFmpeg on the host), so nothing here is derived from the code under test:
//   - every access unit gives exactly one picture, none is an error picture;
//   - pictures leave in display order (the index stamped into each picture counts up by one), and
//     each carries the pts/attached value of the access unit that FFmpeg says displays it;
//   - every 8-bit picture equals FFmpeg's decode bit for bit; Main10 pictures are within 1 of
//     FFmpeg's 10-bit decode rounded to 8 bits;
//   - the count of pictures a decode call reports ready matches the pictures queued by it;
//   - decoding goes on after h264vt_finish and after h264vt_reset from the next IDR;
//   - a damaged access unit still gives one picture per access unit, in display order.
// With --negative every picture is compared with the reference of the next display index
// instead: the run must then FAIL (the checks can fail).
//
// Build (from the repository root):
//   R=pkg/runtime
//   $NDK/toolchains/llvm/prebuilt/<host>/bin/clang --target=aarch64-linux-android30 -D_GNU_SOURCE \
//     -O2 -Wall -I $R -I $R/core -I $R/modules/libSceVideodec tests/vdec_android_test/main.c \
//     $R/modules/libSceVideodec/ps4_h264_vt.c $R/modules/libSceVideodec/ps4_hevc_parse.c \
//     -lmediandk -ldl -o vdec_android_test
// Run: python tests/vdec_android_test/make_streams.py <dir>, push <dir> and the binary to the
// device, then: vdec_android_test <dir on the device> [--negative]
#include "ps4_h264_vt.h"

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STAMP_BLOCK 32
#define STAMP_BITS 8
#define TEN_BIT_TOLERANCE 1

typedef struct {
    const char *name;
    H264VtCodec codec;
    bool ten_bit;
} StreamInfo;

static const StreamInfo kStreams[] = {
    {"avc.h264", H264VT_CODEC_AVC, false},
    {"hevc.h265", H264VT_CODEC_HEVC, false},
    {"hevc10.h265", H264VT_CODEC_HEVC, true},
};

typedef struct {
    const StreamInfo *info;
    uint8_t *data;
    size_t size;
    size_t *au_start; // n_au + 1 entries
    size_t n_au;
    int *order;       // display index per access unit (decode order)
    uint8_t *ref;
    size_t ref_size;
    size_t *ref_offset; // per display index
    uint32_t *ref_w, *ref_h;
} Stream;

static int g_failures;
static bool g_negative;

#define CHECK(cond, ...)                                                                                  \
    do {                                                                                                  \
        if (!(cond)) {                                                                                    \
            if (g_failures++ < 20) {                                                                      \
                fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                      \
                fprintf(stderr, __VA_ARGS__);                                                             \
                fputc('\n', stderr);                                                                      \
            }                                                                                             \
        }                                                                                                 \
    } while (0)

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc(n > 0 ? (size_t)n : 1);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return d;
}

static bool is_aud(const uint8_t *nal, H264VtCodec codec) {
    return codec == H264VT_CODEC_HEVC ? ((nal[0] >> 1) & 0x3f) == 35 : (nal[0] & 0x1f) == 9;
}

static bool is_idr_au(const Stream *s, size_t k) {
    const uint8_t *p = s->data + s->au_start[k];
    const size_t n = s->au_start[k + 1] - s->au_start[k];
    for (size_t i = 0; i + 3 < n; i++) {
        if (p[i] || p[i + 1] || p[i + 2] != 1) continue;
        const uint8_t h = p[i + 3];
        if (s->info->codec == H264VT_CODEC_HEVC) {
            const int t = (h >> 1) & 0x3f;
            if (t == 19 || t == 20) return true;
        } else if ((h & 0x1f) == 5) {
            return true;
        }
    }
    return false;
}

static bool load(Stream *s, const char *dir, const StreamInfo *info) {
    memset(s, 0, sizeof(*s));
    s->info = info;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, info->name);
    s->data = read_file(path, &s->size);
    snprintf(path, sizeof(path), "%s/%s.ref", dir, info->name);
    s->ref = read_file(path, &s->ref_size);
    if (!s->data || !s->ref) return false;
    s->au_start = (size_t *)malloc(sizeof(size_t) * (s->size / 4 + 2));
    for (size_t i = 0; i + 4 < s->size; i++)
        if (!s->data[i] && !s->data[i + 1] && !s->data[i + 2] && s->data[i + 3] == 1 &&
            is_aud(s->data + i + 4, info->codec))
            s->au_start[s->n_au++] = i;
    s->au_start[s->n_au] = s->size;
    s->order = (int *)malloc(sizeof(int) * s->n_au);
    snprintf(path, sizeof(path), "%s/%s.order", dir, info->name);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = 0;
    while (n < s->n_au && fscanf(f, "%d", &s->order[n]) == 1) n++;
    fclose(f);
    if (n != s->n_au) {
        fprintf(stderr, "%s: %zu access units but %zu order entries\n", info->name, s->n_au, n);
        return false;
    }
    // Reference picture sizes: the stream's size changes only in avc.h264 (352x288, then 320x240
    // from display index 60 on, see make_streams.py).
    s->ref_offset = (size_t *)malloc(sizeof(size_t) * (s->n_au + 1));
    s->ref_w = (uint32_t *)malloc(sizeof(uint32_t) * s->n_au);
    s->ref_h = (uint32_t *)malloc(sizeof(uint32_t) * s->n_au);
    size_t off = 0;
    for (size_t i = 0; i < s->n_au; i++) {
        const bool second = info->codec == H264VT_CODEC_AVC && i >= 60;
        s->ref_w[i] = second ? 320 : 352;
        s->ref_h[i] = second ? 240 : 288;
        s->ref_offset[i] = off;
        off += (size_t)s->ref_w[i] * s->ref_h[i] * 3 / 2 * (info->ten_bit ? 2 : 1);
    }
    s->ref_offset[s->n_au] = off;
    if (off != s->ref_size) {
        fprintf(stderr, "%s: reference has %zu bytes, expected %zu\n", info->name, s->ref_size, off);
        return false;
    }
    return true;
}

static int read_stamp(const uint8_t *nv12, uint32_t pitch) {
    int v = 0;
    for (int b = 0; b < STAMP_BITS; b++)
        if (nv12[(size_t)(STAMP_BLOCK / 2) * pitch + (size_t)b * STAMP_BLOCK + STAMP_BLOCK / 2] > 128) v |= 1 << b;
    return v;
}

static uint8_t ref_sample(const Stream *s, size_t at) {
    if (!s->info->ten_bit) return s->ref[at];
    const uint32_t w = (uint32_t)s->ref[2 * at] | (uint32_t)s->ref[2 * at + 1] << 8;
    const uint32_t v = (w + 0x80u) >> 8;
    return (uint8_t)(v > 255 ? 255 : v);
}

// Largest difference between a picture and the reference of display index i.
static int compare(const Stream *s, const uint8_t *nv12, uint32_t w, uint32_t h, int i) {
    const uint32_t pitch = h264vt_pitch(w), ah = h264vt_aligned_height(h);
    const size_t base = s->ref_offset[i] / (s->info->ten_bit ? 2 : 1);
    int worst = 0;
    for (uint32_t r = 0; r < h; r++)
        for (uint32_t c = 0; c < w; c++) {
            const int d = abs((int)nv12[(size_t)r * pitch + c] - (int)ref_sample(s, base + (size_t)r * w + c));
            if (d > worst) worst = d;
        }
    const uint8_t *uv = nv12 + (size_t)pitch * ah;
    const size_t ruv = base + (size_t)w * h;
    for (uint32_t r = 0; r < h / 2; r++)
        for (uint32_t c = 0; c < w; c++) {
            const int d = abs((int)uv[(size_t)r * pitch + c] - (int)ref_sample(s, ruv + (size_t)r * w + c));
            if (d > worst) worst = d;
        }
    return worst;
}

typedef struct {
    int pictures;
    int errors;
    int next_display; // the display index the next picture must have (-1: not checked)
    int worst;        // largest pixel difference seen
    bool damaged;     // content checks off (damaged stream): count and order only
} Run;

static void take(const Stream *s, H264VtDecoder *d, Run *run) {
    H264VtFrame *f;
    while ((f = h264vt_pop(d)) != NULL) {
        run->pictures++;
        if (f->error) {
            run->errors++;
            CHECK(run->damaged, "%s: error picture for access unit %llu", s->info->name,
                  (unsigned long long)f->attached);
            h264vt_frame_free(f);
            continue;
        }
        const size_t k = (size_t)f->attached;
        CHECK(k < s->n_au, "%s: attached %zu out of range", s->info->name, k);
        if (k >= s->n_au) {
            h264vt_frame_free(f);
            continue;
        }
        CHECK(f->pts == (int64_t)(1000 + k) && f->dts == (int64_t)k, "%s: pts/dts %lld/%lld for access unit %zu",
              s->info->name, (long long)f->pts, (long long)f->dts, k);
        uint8_t *buf = (uint8_t *)malloc((size_t)h264vt_nv12_size(f->width, f->height));
        h264vt_copy_nv12(f, buf);
        const int stamp = read_stamp(buf, h264vt_pitch(f->width));
        if (!run->damaged) {
            const int expect = s->order[k];
            CHECK(stamp == expect, "%s: access unit %zu shows picture %d, FFmpeg says %d", s->info->name, k, stamp,
                  expect);
            CHECK(run->next_display < 0 || stamp == run->next_display, "%s: picture %d out of display order (want %d)",
                  s->info->name, stamp, run->next_display);
            CHECK(f->width == s->ref_w[expect] && f->height == s->ref_h[expect], "%s: picture %d is %ux%u, want %ux%u",
                  s->info->name, expect, f->width, f->height, s->ref_w[expect], s->ref_h[expect]);
            int ref_index = g_negative ? expect + 1 : expect;
            if (ref_index < (int)s->n_au && f->width == s->ref_w[ref_index] && f->height == s->ref_h[ref_index]) {
                const int diff = compare(s, buf, f->width, f->height, ref_index);
                if (diff > run->worst) run->worst = diff;
                const int tolerance = s->info->ten_bit ? TEN_BIT_TOLERANCE : 0;
                CHECK(diff <= tolerance, "%s: picture %d differs from FFmpeg's by %d (tolerance %d)", s->info->name,
                      expect, diff, tolerance);
            }
            run->next_display = stamp + 1;
        } else {
            CHECK(run->next_display < 0 || stamp >= run->next_display - 1,
                  "%s: damaged stream picture %d after %d", s->info->name, stamp, run->next_display - 1);
            run->next_display = stamp + 1;
        }
        free(buf);
        h264vt_frame_free(f);
    }
}

// Decodes access units [first, last) of s (data replaced by `override` for access unit
// damaged_au when non-NULL). Checks the ready counts against the queue.
static void feed(const Stream *s, H264VtDecoder *d, Run *run, size_t first, size_t last, size_t damaged_au) {
    for (size_t k = first; k < last; k++) {
        const uint8_t *au = s->data + s->au_start[k];
        size_t n = s->au_start[k + 1] - s->au_start[k];
        if (k == damaged_au) n = n / 2;
        int ready = -1;
        const int before = h264vt_queued(d);
        const int rc = h264vt_decode(d, au, n, (int64_t)(1000 + k), (int64_t)k, (uint64_t)k, &ready);
        CHECK(rc == 0 || run->damaged, "%s: h264vt_decode(%zu) = %d", s->info->name, k, rc);
        CHECK(h264vt_queued(d) - before == ready, "%s: access unit %zu reported %d ready, queue grew by %d",
              s->info->name, k, ready, h264vt_queued(d) - before);
        take(s, d, run);
    }
}

static void finish(const Stream *s, H264VtDecoder *d, Run *run) {
    const int before = h264vt_queued(d);
    const int n = h264vt_finish(d);
    CHECK(h264vt_queued(d) - before == n, "%s: finish reported %d, queue grew by %d", s->info->name, n,
          h264vt_queued(d) - before);
    take(s, d, run);
}

static void test_stream(const Stream *s) {
    const int start_failures = g_failures;
    H264VtDecoder *d = h264vt_create_codec("vdec_test", s->info->codec);
    CHECK(d != NULL, "%s: h264vt_create_codec", s->info->name);
    if (!d) return;

    // Whole stream, twice on the same decoder: decoding goes on after h264vt_finish.
    for (int pass = 0; pass < 2; pass++) {
        Run run = {0, 0, 0, 0, false};
        feed(s, d, &run, 0, s->n_au, SIZE_MAX);
        finish(s, d, &run);
        CHECK(run.pictures == (int)s->n_au, "%s pass %d: %d pictures for %zu access units", s->info->name, pass,
              run.pictures, s->n_au);
        printf("%s pass %d: %d pictures, %d errors, largest difference %d\n", s->info->name, pass, run.pictures,
               run.errors, run.worst);
    }

    // Reset in the middle, then decode on from the next IDR.
    size_t idr = s->n_au / 2;
    while (idr < s->n_au && !is_idr_au(s, idr)) idr++;
    CHECK(idr < s->n_au, "%s: no IDR after the middle", s->info->name);
    if (idr < s->n_au) {
        Run run = {0, 0, -1, 0, false};
        feed(s, d, &run, 0, s->n_au / 2, SIZE_MAX);
        h264vt_reset(d);
        CHECK(h264vt_queued(d) == 0, "%s: queue not empty after reset", s->info->name);
        run.pictures = 0;
        run.next_display = s->order[idr];
        feed(s, d, &run, idr, s->n_au, SIZE_MAX);
        finish(s, d, &run);
        CHECK(run.pictures == (int)(s->n_au - idr), "%s reset: %d pictures for %zu access units", s->info->name,
              run.pictures, s->n_au - idr);
        printf("%s after reset at access unit %zu: %d pictures\n", s->info->name, idr, run.pictures);
    }

    // A damaged access unit (a P or B picture cut in half): one picture per access unit still.
    size_t damaged = 5;
    while (damaged < s->n_au && is_idr_au(s, damaged)) damaged++;
    {
        Run run = {0, 0, -1, 0, true};
        feed(s, d, &run, 0, s->n_au, damaged);
        finish(s, d, &run);
        CHECK(run.pictures == (int)s->n_au, "%s damaged: %d pictures for %zu access units", s->info->name,
              run.pictures, s->n_au);
        printf("%s with access unit %zu damaged: %d pictures, %d error pictures\n", s->info->name, damaged,
               run.pictures, run.errors);
    }
    h264vt_destroy(d);
    printf("%s: %s\n", s->info->name, g_failures == start_failures ? "ok" : "FAILED");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <stream dir> [--negative]\n", argv[0]);
        return 2;
    }
    g_negative = argc > 2 && !strcmp(argv[2], "--negative");
    // MediaCodec talks to the media services over binder. An app process has the binder thread
    // pool already (zygote starts it); a bare executable must start it itself. The functions are
    // in libbinder_ndk but not in the NDK's stub library, so they are looked up at run time.
    void *binder = dlopen("libbinder_ndk.so", RTLD_NOW);
    void *set_max = binder ? dlsym(binder, "ABinderProcess_setThreadPoolMaxThreadCount") : NULL;
    void *start = binder ? dlsym(binder, "ABinderProcess_startThreadPool") : NULL;
    if (!set_max || !start) {
        fprintf(stderr, "binder thread pool functions not found\n");
        return 2;
    }
    ((bool (*)(uint32_t))set_max)(4);
    ((void (*)(void))start)();

    for (size_t i = 0; i < sizeof(kStreams) / sizeof(kStreams[0]); i++) {
        Stream s;
        if (!load(&s, argv[1], &kStreams[i])) {
            fprintf(stderr, "cannot load %s\n", kStreams[i].name);
            return 2;
        }
        printf("%s: %zu access units\n", s.info->name, s.n_au);
        test_stream(&s);
    }
    printf(g_failures ? "FAILED (%d checks)\n" : "PASSED\n", g_failures);
    return g_failures ? 1 : 0;
}
