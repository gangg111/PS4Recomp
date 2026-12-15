// SPDX-License-Identifier: GPL-2.0-or-later
// Host test of the non-Apple backends of the media and crypto modules: libSceJpegDec (stb_image),
// libSceJpegEnc (stb_image_write), the P2P payload protection (mbedTLS), libSceAudiodec (FFmpeg
// AAC) and the libSceMusicPlayerService file decoder (FFmpeg). Known answers come from outside
// the runtime (vectors.h); the AAC stream is encoded in the test by FFmpeg's AAC encoder.
//
// Build for Android (from the repository root, deps from scripts/build-android-deps.sh):
//   P=3rdparty/android-arm64 R=pkg/runtime
//   $NDK/toolchains/llvm/prebuilt/<host>/bin/clang --target=aarch64-linux-android30 -D_GNU_SOURCE \
//     -std=gnu11 -O1 -I $R/core -I $R/modules/libSceJpegDec -I $R/modules/libSceJpegEnc \
//     -I $R/modules/libSceNet -I $R/modules/libSceAudiodec -I $R/modules/libSceMusicPlayerService \
//     -I $P/include tests/media_port_test/main.c $R/modules/libSceJpegDec/ps4_jpegdec.c \
//     $R/modules/libSceJpegEnc/ps4_jpegenc.c $R/modules/libSceNet/ps4_net_p2p_crypto.c \
//     $R/modules/libSceAudiodec/ps4_audiodec.c \
//     $R/modules/libSceMusicPlayerService/ps4_music_player_audio.c -L $P/lib -lavformat -lavcodec \
//     -lswresample -lavutil -lmbedcrypto -lz -laaudio -lm -o media_port_test
// Run it with TMPDIR set to a writable directory (adb shell: /data/local/tmp).

#include "ps4_audiodec.h"
#include "ps4_jpegdec.h"
#include "ps4_jpegenc.h"
#include "ps4_music_player_audio.h"
#include "ps4_net_p2p_crypto.h"
#include "vectors.h"

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (cond) {                                                                                \
            printf("ok   ");                                                                       \
        } else {                                                                                   \
            printf("FAIL ");                                                                       \
            g_failed++;                                                                            \
        }                                                                                          \
        printf(__VA_ARGS__);                                                                       \
        printf("\n");                                                                              \
    } while (0)

#define MEM_SIZE (16u << 20)
static uint8_t *g_mem; // guest memory: guest addresses are offsets into it

// ------------------------------------------------------------------------------------- P2P

static void test_p2p(void) {
    uint8_t key[PS4_P2P_KEY_SIZE];
    for (int i = 0; i < PS4_P2P_KEY_SIZE; i++) key[i] = (uint8_t)i;
    const size_t plain_len = strlen(k_p2p_plain);

    uint8_t out[128];
    size_t out_len = 0;
    bool ok = ps4_p2p_unprotect(k_p2p_packet, sizeof(k_p2p_packet), true, true, key, out, &out_len);
    CHECK(ok && out_len == plain_len && memcmp(out, k_p2p_plain, plain_len) == 0,
          "p2p: independently built packet decrypts and verifies (len %zu)", out_len);

    uint8_t tampered[sizeof(k_p2p_packet)];
    memcpy(tampered, k_p2p_packet, sizeof(tampered));
    tampered[sizeof(tampered) - 1] ^= 1;
    CHECK(!ps4_p2p_unprotect(tampered, sizeof(tampered), true, true, key, out, &out_len),
          "p2p: a flipped ciphertext bit fails the signature");

    uint8_t wire[128];
    size_t wire_len = 0;
    ok = ps4_p2p_protect((const uint8_t *)k_p2p_plain, plain_len, true, true, key, wire, &wire_len);
    ok = ok && ps4_p2p_unprotect(wire, wire_len, true, true, key, out, &out_len);
    CHECK(ok && wire_len == plain_len + 8 && out_len == plain_len && memcmp(out, k_p2p_plain, plain_len) == 0,
          "p2p: protect then unprotect round trip");

    uint8_t value[16], id[4];
    for (int i = 0; i < 16; i++) value[i] = (uint8_t)(0x10 + i);
    ps4_p2p_derive_communication_id(value, id);
    CHECK(memcmp(id, k_p2p_comm_id, 4) == 0, "p2p: communication id %02x%02x%02x%02x", id[0], id[1], id[2], id[3]);
}

// ------------------------------------------------------------------------------------ JPEG

enum { JPEG_IN = 0x100000, JPEG_OUT = 0x200000, JPEG_WORK = 0x300000, JPEG_IMAGE = 0x400000 };

// Decodes the JPEG at guest JPEG_IN to RGBA at JPEG_IMAGE; returns the decode result.
static int32_t jpeg_decode(uint32_t size, uint32_t width, uint32_t height, OrbisJpegDecImageInfo *info) {
    OrbisJpegDecCreateParam cp = {sizeof(cp), 1, width};
    const int32_t need = sceJpegDecQueryMemorySize(&cp);
    if (need < 0) return need;
    uint64_t handle = 0;
    int32_t rc = sceJpegDecCreate(g_mem, &cp, JPEG_WORK, (uint32_t)need + 0x20, &handle);
    if (rc != 0) return rc;
    OrbisJpegDecDecodeParam dp;
    memset(&dp, 0, sizeof(dp));
    dp.jpeg_addr = JPEG_IN;
    dp.image_addr = JPEG_IMAGE;
    dp.jpeg_size = size;
    dp.image_size = width * height * 4;
    dp.downscale_ratio = 1;
    dp.pixel_format = ORBIS_JPEG_DEC_PIXEL_FORMAT_R8G8B8A8;
    memset(info, 0, sizeof(*info));
    rc = sceJpegDecDecode(g_mem, handle, &dp, info);
    sceJpegDecDelete(g_mem, handle);
    return rc;
}

static void test_jpeg_decode(void) {
    memcpy(g_mem + JPEG_IN, k_jpeg, sizeof(k_jpeg));
    OrbisJpegDecImageInfo info;
    const int32_t rc = jpeg_decode(sizeof(k_jpeg), 16, 8, &info);
    int max_diff = 999;
    bool alpha_ok = false;
    if (rc >= 0) {
        max_diff = 0;
        alpha_ok = true;
        for (int i = 0; i < 16 * 8; i++) {
            const uint8_t *px = g_mem + JPEG_IMAGE + i * 4;
            for (int c = 0; c < 3; c++) {
                const int d = abs((int)px[c] - (int)k_jpeg_rgb[i * 3 + c]);
                if (d > max_diff) max_diff = d;
            }
            alpha_ok = alpha_ok && px[3] == 0xFF;
        }
    }
    // stb_image and libjpeg use different IDCT and upsampling arithmetic: a few levels apart.
    CHECK(rc >= 0 && info.output_width == 16 && info.output_height == 8 && max_diff <= 4 && alpha_ok,
          "jpegdec: Pillow-made JPEG decodes to Pillow's pixels (rc %d, %ux%u, max diff %d)", rc,
          info.output_width, info.output_height, max_diff);
}

static void test_jpeg_encode(void) {
    const uint32_t w = 64, h = 48, pitch = w * 4;
    uint8_t *src = g_mem + JPEG_IMAGE;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = src + y * pitch + x * 4;
            p[0] = (uint8_t)(x * 4);
            p[1] = (uint8_t)(y * 5);
            p[2] = (uint8_t)(128 + 60 * sin(x * 0.2) * cos(y * 0.15));
            p[3] = 0x7F; // ignored by the encoder
        }
    }
    uint8_t *ref = malloc((size_t)pitch * h);
    memcpy(ref, src, (size_t)pitch * h);

    OrbisJpegEncCreateParam cp = {sizeof(cp), ORBIS_JPEG_ENC_ATTRIBUTE_NONE};
    uint64_t handle = 0;
    int32_t rc = sceJpegEncCreate(g_mem, &cp, JPEG_WORK, ORBIS_JPEG_ENC_MINIMUM_MEMORY_SIZE, &handle);
    OrbisJpegEncEncodeParam ep;
    memset(&ep, 0, sizeof(ep));
    ep.image = JPEG_IMAGE;
    ep.jpeg = JPEG_OUT;
    ep.image_size = pitch * h;
    ep.jpeg_size = 0x10000;
    ep.image_width = w;
    ep.image_height = h;
    ep.image_pitch = pitch;
    ep.pixel_format = ORBIS_JPEG_ENC_PIXEL_FORMAT_R8G8B8A8;
    ep.encode_mode = ORBIS_JPEG_ENC_ENCODE_MODE_NORMAL;
    ep.color_space = ORBIS_JPEG_ENC_COLOR_SPACE_YCC;
    ep.sampling_type = ORBIS_JPEG_ENC_SAMPLING_TYPE_420;
    ep.compression_ratio = 90;
    OrbisJpegEncOutputInfo oi = {0, 0};
    if (rc == 0) rc = sceJpegEncEncode(g_mem, handle, &ep, &oi);
    const uint8_t *jpg = g_mem + JPEG_OUT;
    CHECK(rc == 0 && oi.size > 4 && oi.height == h && jpg[0] == 0xFF && jpg[1] == 0xD8 && jpg[oi.size - 2] == 0xFF &&
              jpg[oi.size - 1] == 0xD9,
          "jpegenc: RGBA 64x48 encodes to a JPEG of %u bytes (rc %d)", oi.size, rc);

    ep.jpeg_size = 64;
    const int32_t small = sceJpegEncEncode(g_mem, handle, &ep, &oi);
    CHECK(small == ORBIS_JPEG_ENC_ERROR_INVALID_SIZE, "jpegenc: a 64-byte output buffer gives INVALID_SIZE (%#x)",
          (unsigned)small);
    sceJpegEncDelete(g_mem, handle);

    // Decode it back and measure the error against the source.
    memmove(g_mem + JPEG_IN, jpg, 0x10000);
    memset(g_mem + JPEG_IMAGE, 0, (size_t)pitch * h);
    OrbisJpegDecImageInfo info;
    const int32_t drc = jpeg_decode(0x10000 > oi.size ? oi.size : 0x10000, w, h, &info);
    double se = 0;
    for (uint32_t i = 0; i < w * h; i++) {
        for (int c = 0; c < 3; c++) {
            const double d = (double)g_mem[JPEG_IMAGE + i * 4 + c] - ref[i * 4 + c];
            se += d * d;
        }
    }
    const double psnr = 10 * log10(255.0 * 255.0 / (se / (w * h * 3) + 1e-9));
    CHECK(drc >= 0 && psnr > 30.0, "jpegenc: decoded back at %.1f dB PSNR (rc %d)", psnr, drc);
    free(ref);
}

// ------------------------------------------------------------------------------------- AAC

#define AAC_RATE 48000
#define AAC_FRAMES 40
#define AAC_SKIP 4 // encoder delay and the decoder's first frame

typedef struct {
    uint8_t *data[AAC_FRAMES + 8];
    int size[AAC_FRAMES + 8];
    int count;
} AdtsStream;

// AAC-LC at 48 kHz, stereo: left a 1 kHz sine at 0.25, right a 1.5 kHz sine at 0.5. Each packet
// gets a 7-byte ADTS header (no CRC).
static bool encode_aac(AdtsStream *s) {
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) return false;
    AVCodecContext *c = avcodec_alloc_context3(codec);
    c->sample_rate = AAC_RATE;
    c->sample_fmt = AV_SAMPLE_FMT_FLTP;
    c->bit_rate = 160000;
    av_channel_layout_default(&c->ch_layout, 2);
    if (avcodec_open2(c, codec, NULL) < 0) return false;
    AVFrame *f = av_frame_alloc();
    f->nb_samples = c->frame_size;
    f->format = c->sample_fmt;
    av_channel_layout_copy(&f->ch_layout, &c->ch_layout);
    av_frame_get_buffer(f, 0);
    AVPacket *pkt = av_packet_alloc();
    s->count = 0;
    int64_t t = 0;
    for (int i = 0; i <= AAC_FRAMES; i++) {
        if (i < AAC_FRAMES) {
            av_frame_make_writable(f);
            for (int n = 0; n < f->nb_samples; n++, t++) {
                ((float *)f->data[0])[n] = 0.25f * (float)sin(2 * M_PI * 1000.0 * t / AAC_RATE);
                ((float *)f->data[1])[n] = 0.5f * (float)sin(2 * M_PI * 1500.0 * t / AAC_RATE);
            }
            f->pts = t - f->nb_samples;
        }
        if (avcodec_send_frame(c, i < AAC_FRAMES ? f : NULL) < 0) return false;
        while (avcodec_receive_packet(c, pkt) == 0) {
            if (s->count < AAC_FRAMES + 8) {
                const int len = pkt->size + 7;
                uint8_t *a = malloc(len);
                a[0] = 0xFF;
                a[1] = 0xF1; // MPEG-4, layer 0, no CRC
                a[2] = (uint8_t)((1 << 6) | (3 << 2) | (2 >> 2)); // AAC-LC, 48 kHz, channels hi bit
                a[3] = (uint8_t)(((2 & 3) << 6) | (len >> 11));
                a[4] = (uint8_t)(len >> 3);
                a[5] = (uint8_t)(((len & 7) << 5) | 0x1F);
                a[6] = 0xFC;
                memcpy(a + 7, pkt->data, pkt->size);
                s->data[s->count] = a;
                s->size[s->count++] = len;
            }
            av_packet_unref(pkt);
        }
    }
    av_packet_free(&pkt);
    av_frame_free(&f);
    avcodec_free_context(&c);
    return s->count >= AAC_FRAMES - 2;
}

// Level (RMS) and zero crossings of one channel of interleaved stereo.
static void measure(const float *pcm, size_t frames, int ch, double *rms, size_t *crossings) {
    double sq = 0;
    size_t zc = 0;
    for (size_t i = 0; i < frames; i++) {
        const float v = pcm[i * 2 + ch];
        sq += (double)v * v;
        if (i && (pcm[(i - 1) * 2 + ch] < 0) != (v < 0)) zc++;
    }
    *rms = sqrt(sq / (double)frames);
    *crossings = zc;
}

static bool near(double v, double want, double tol) { return fabs(v - want) <= want * tol; }

enum {
    AD_CTRL = 0x500000,
    AD_PARAM = 0x500100,
    AD_BSI = 0x500200,
    AD_AU = 0x500300,
    AD_PCMITEM = 0x500400,
    AD_AUDATA = 0x510000,
    AD_PCM = 0x520000,
    AD_STACK = 0x5F0000,
};

static int32_t call(void (*shim)(GuestContext *), uint64_t rdi, uint64_t rsi) {
    GuestContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem_base = g_mem;
    ctx.mem_size = MEM_SIZE;
    ctx.rsp = AD_STACK;
    ctx.rdi = rdi;
    ctx.rsi = rsi;
    shim(&ctx);
    return (int32_t)ctx.rax;
}

static void put32(uint64_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }
static uint32_t get32(uint64_t a) {
    uint32_t v;
    memcpy(&v, g_mem + a, 4);
    return v;
}

static void test_audiodec(const AdtsStream *s) {
    put64(AD_CTRL + 0x00, AD_PARAM);
    put64(AD_CTRL + 0x08, AD_BSI);
    put64(AD_CTRL + 0x10, AD_AU);
    put64(AD_CTRL + 0x18, AD_PCMITEM);
    put32(AD_PARAM + 0x00, 0x18);
    put32(AD_PARAM + 0x04, 2); // float
    put32(AD_PARAM + 0x08, 1); // ADTS
    put32(AD_PARAM + 0x0C, 3); // 48 kHz
    put32(AD_PARAM + 0x10, 2);
    put32(AD_PARAM + 0x14, 0);
    put32(AD_BSI, 0x14);
    put32(AD_AU, 0x18);
    put32(AD_PCMITEM, 0x18);

    CHECK(call(shim_sceAudiodecInitLibrary, PS4_AUDIODEC_TYPE_M4AAC, 0) == 0, "audiodec: InitLibrary");
    const int32_t handle = call(shim_sceAudiodecCreateDecoder, AD_CTRL, PS4_AUDIODEC_TYPE_M4AAC);
    CHECK(handle > 0, "audiodec: CreateDecoder -> %d", handle);

    float *pcm = calloc((size_t)s->count * 1024 * 2, sizeof(float));
    size_t frames = 0;
    int bad = 0;
    for (int i = 0; i < s->count; i++) {
        memcpy(g_mem + AD_AUDATA, s->data[i], s->size[i]);
        put64(AD_AU + 0x08, AD_AUDATA);
        put32(AD_AU + 0x10, (uint32_t)s->size[i]);
        put64(AD_PCMITEM + 0x08, AD_PCM);
        put32(AD_PCMITEM + 0x10, 0x4000);
        const int32_t rc = call(shim_sceAudiodecDecode, (uint64_t)handle, AD_CTRL);
        const uint32_t bytes = get32(AD_PCMITEM + 0x10);
        if (rc != 0 || bytes != 1024 * 2 * 4 || get32(AD_AU + 0x10) != (uint32_t)s->size[i]) {
            if (bad++ < 3) printf("     frame %d: rc %#x, pcm %u bytes, consumed %u\n", i, (unsigned)rc, bytes,
                                  get32(AD_AU + 0x10));
            continue;
        }
        if (i >= AAC_SKIP) {
            memcpy(pcm + frames * 2, g_mem + AD_PCM, bytes);
            frames += 1024;
        }
    }
    CHECK(bad == 0 && get32(AD_BSI + 4) == 48000 && get32(AD_BSI + 8) == 2 && get32(AD_BSI + 12) == 1024,
          "audiodec: %d ADTS frames decode to 1024-frame stereo float at %u Hz", s->count, get32(AD_BSI + 4));
    double rl, rr;
    size_t zl, zr;
    measure(pcm, frames, 0, &rl, &zl);
    measure(pcm, frames, 1, &rr, &zr);
    const double sec = (double)frames / AAC_RATE;
    CHECK(near(rl, 0.25 / sqrt(2), 0.1) && near(zl / sec, 2000, 0.02),
          "audiodec: left %.4f RMS, %.0f crossings/s (want 0.1768, 2000)", rl, zl / sec);
    CHECK(near(rr, 0.5 / sqrt(2), 0.1) && near(zr / sec, 3000, 0.02),
          "audiodec: right %.4f RMS, %.0f crossings/s (want 0.3536, 3000)", rr, zr / sec);

    // max channels 1 refuses a stereo stream.
    put32(AD_PARAM + 0x10, 1);
    const int32_t mono = call(shim_sceAudiodecCreateDecoder, AD_CTRL, PS4_AUDIODEC_TYPE_M4AAC);
    memcpy(g_mem + AD_AUDATA, s->data[0], s->size[0]);
    put32(AD_AU + 0x10, (uint32_t)s->size[0]);
    put32(AD_PCMITEM + 0x10, 0x4000);
    const int32_t shortage = call(shim_sceAudiodecDecode, (uint64_t)mono, AD_CTRL);
    CHECK(shortage == PS4_AUDIODEC_ERROR_CH_SHORTAGE, "audiodec: stereo into a mono decoder -> CH_SHORTAGE (%#x)",
          (unsigned)shortage);
    call(shim_sceAudiodecDeleteDecoder, (uint64_t)mono, 0);
    CHECK(call(shim_sceAudiodecDeleteDecoder, (uint64_t)handle, 0) == 0, "audiodec: DeleteDecoder");
    CHECK(call(shim_sceAudiodecTermLibrary, PS4_AUDIODEC_TYPE_M4AAC, 0) == 0, "audiodec: TermLibrary");
    free(pcm);
}

static void test_music_decode(const AdtsStream *s) {
    const char *dir = getenv("TMPDIR");
    char path[512];
    snprintf(path, sizeof(path), "%s/media_port_test.aac", dir && dir[0] ? dir : "/tmp");
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        CHECK(false, "music: cannot write %s", path);
        return;
    }
    for (int i = 0; i < s->count; i++) fwrite(s->data[i], 1, s->size[i], fp);
    fclose(fp);

    Ps4MpsPcm pcm;
    const bool ok = ps4_mps_decode_file(path, &pcm);
    CHECK(ok && pcm.channels == 2 && pcm.hz == 48000, "music: %s decodes (%u ch, %u Hz, %zu samples)", path,
          pcm.channels, pcm.hz, ok ? pcm.samples : 0);
    if (ok) {
        const size_t frames = pcm.samples / 2;
        CHECK(frames >= (size_t)(AAC_FRAMES - 2) * 1024 && frames <= (size_t)(AAC_FRAMES + 3) * 1024,
              "music: %zu frames for %d encoded frames of 1024", frames, AAC_FRAMES);
        const size_t skip = AAC_SKIP * 1024, n = frames - 2 * skip;
        float *f = malloc(n * 2 * sizeof(float));
        for (size_t i = 0; i < n * 2; i++) f[i] = pcm.buffer[skip * 2 + i] / 32768.0f;
        double rl, rr;
        size_t zl, zr;
        measure(f, n, 0, &rl, &zl);
        measure(f, n, 1, &rr, &zr);
        CHECK(near(rl, 0.25 / sqrt(2), 0.1) && near(rr, 0.5 / sqrt(2), 0.1),
              "music: S16 levels %.4f / %.4f (want 0.1768 / 0.3536)", rl, rr);
        free(f);
        free(pcm.buffer);
    }
    const bool other = ps4_mps_decode_file("/nonexistent/x.wav", &pcm);
    CHECK(!other, "music: an extension shadPS4 does not decode is refused");
    remove(path);
}

int main(void) {
    g_mem = calloc(1, MEM_SIZE);
    if (!g_mem) return 2;
    test_p2p();
    test_jpeg_decode();
    test_jpeg_encode();
    AdtsStream s;
    const bool encoded = encode_aac(&s);
    CHECK(encoded, "aac: FFmpeg encoded %d ADTS frames", encoded ? s.count : 0);
    if (encoded) {
        test_audiodec(&s);
        test_music_decode(&s);
        for (int i = 0; i < s.count; i++) free(s.data[i]);
    }
    printf("%s: %d failed\n", g_failed ? "FAILED" : "PASSED", g_failed);
    free(g_mem);
    return g_failed ? 1 : 0;
}
