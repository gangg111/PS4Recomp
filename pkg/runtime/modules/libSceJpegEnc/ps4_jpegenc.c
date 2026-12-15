// SPDX-License-Identifier: GPL-2.0-or-later

// libSceJpegEnc, ported from shadPS4 (src/core/libraries/jpeg/jpegenc.cpp): the same create and
// encode parameter checks, handle layout and memory size. shadPS4 stops after the checks and
// reports the whole output buffer as the JPEG without writing it; this port encodes with the
// macOS ImageIO JPEG encoder there and stb_image_write elsewhere:
//  * compression_ratio is used as the quality in percent (1..100, 0 counts as 100);
//  * the encoder chooses its own chroma subsampling (stb_image_write: 4:4:4 from quality 90,
//    4:2:0 below), and restart_interval / the MJPEG mode
//    are not applied;
//  * a JPEG larger than jpeg_size fails with INVALID_SIZE and nothing is written.

#include "ps4_jpegenc.h"
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#else
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
// The static stb build leaves the API functions this file does not call unused.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include <stb_image_write.h>
#pragma clang diagnostic pop
#endif
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define JPEG_ENC_MAX_IMAGE_DIMENSION 0xFFFFu
#define JPEG_ENC_MAX_IMAGE_PITCH 0xFFFFFFFu
#define JPEG_ENC_MAX_IMAGE_SIZE 0x7FFFFFFFu

static void *gaddr(uint8_t *mem, uint64_t addr) {
    return addr ? (void *)((uintptr_t)mem + addr) : NULL;
}

static int32_t validate_create_param(const OrbisJpegEncCreateParam *param) {
    if (!param) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    if (param->size != sizeof(OrbisJpegEncCreateParam)) return ORBIS_JPEG_ENC_ERROR_INVALID_SIZE;
    if (param->attr != ORBIS_JPEG_ENC_ATTRIBUTE_NONE) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    return 0;
}

static int32_t validate_encode_param(const OrbisJpegEncEncodeParam *p) {
    if (!p) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    const bool y8 = p->pixel_format == ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8;
    if (!p->image || (!y8 && (p->image & 3) != 0)) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    if (!p->jpeg) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    if (p->image_size == 0 || p->jpeg_size == 0) return ORBIS_JPEG_ENC_ERROR_INVALID_SIZE;
    if (p->image_width > JPEG_ENC_MAX_IMAGE_DIMENSION || p->image_height > JPEG_ENC_MAX_IMAGE_DIMENSION) {
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    if (p->image_pitch == 0 || p->image_pitch > JPEG_ENC_MAX_IMAGE_PITCH || (!y8 && (p->image_pitch & 3) != 0)) {
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    const uint64_t calculated = (uint64_t)p->image_height * p->image_pitch;
    if (calculated > JPEG_ENC_MAX_IMAGE_SIZE || calculated > p->image_size) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    if (p->encode_mode != ORBIS_JPEG_ENC_ENCODE_MODE_NORMAL && p->encode_mode != ORBIS_JPEG_ENC_ENCODE_MODE_MJPEG) {
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    if (p->color_space != ORBIS_JPEG_ENC_COLOR_SPACE_YCC && p->color_space != ORBIS_JPEG_ENC_COLOR_SPACE_GRAYSCALE) {
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    if (p->sampling_type > ORBIS_JPEG_ENC_SAMPLING_TYPE_420) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    if (p->restart_interval > (int32_t)JPEG_ENC_MAX_IMAGE_DIMENSION) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    switch (p->pixel_format) {
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_R8G8B8A8:
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_B8G8R8A8:
        if (p->image_pitch >> 2 < p->image_width || p->color_space != ORBIS_JPEG_ENC_COLOR_SPACE_YCC ||
            p->sampling_type == ORBIS_JPEG_ENC_SAMPLING_TYPE_FULL) {
            return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
        }
        break;
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8U8Y8V8:
        if (p->image_pitch >> 1 < ((p->image_width + 1) & ~1u) || p->color_space != ORBIS_JPEG_ENC_COLOR_SPACE_YCC ||
            p->sampling_type == ORBIS_JPEG_ENC_SAMPLING_TYPE_FULL) {
            return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
        }
        break;
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8:
        if (p->image_pitch < p->image_width || p->color_space != ORBIS_JPEG_ENC_COLOR_SPACE_GRAYSCALE ||
            p->sampling_type != ORBIS_JPEG_ENC_SAMPLING_TYPE_FULL) {
            return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
        }
        break;
    default:
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    return 0;
}

static OrbisJpegEncHandleInternal *handle_of(uint8_t *mem, uint64_t handle) {
    if (!handle || (handle & 0x1F) != 0) return NULL;
    OrbisJpegEncHandleInternal *h = gaddr(mem, handle);
    return h->handle == handle ? h : NULL;
}

int32_t sceJpegEncQueryMemorySize(const OrbisJpegEncCreateParam *param) {
    const int32_t rc = validate_create_param(param);
    return rc != 0 ? rc : ORBIS_JPEG_ENC_MINIMUM_MEMORY_SIZE;
}

int32_t sceJpegEncCreate(uint8_t *mem, const OrbisJpegEncCreateParam *param, uint64_t memory, uint32_t memory_size,
                         uint64_t *handle) {
    int32_t rc = validate_create_param(param);
    if (rc != 0) return rc;
    if (!memory) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    if (memory_size < ORBIS_JPEG_ENC_MINIMUM_MEMORY_SIZE) return ORBIS_JPEG_ENC_ERROR_INVALID_SIZE;
    if (!handle) return ORBIS_JPEG_ENC_ERROR_INVALID_ADDR;
    const uint64_t aligned = (memory + 0x1f) & ~0x1fULL;
    OrbisJpegEncHandleInternal *h = gaddr(mem, aligned);
    h->handle = aligned;
    h->handle_size = sizeof(uint64_t);
    *handle = aligned;
    return 0;
}

int32_t sceJpegEncDelete(uint8_t *mem, uint64_t handle) {
    OrbisJpegEncHandleInternal *h = handle_of(mem, handle);
    if (!h) return ORBIS_JPEG_ENC_ERROR_INVALID_HANDLE;
    h->handle = 0;
    return 0;
}

static uint8_t clamp_u8(int32_t v) {
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Y0 U Y1 V pairs (JFIF full-range BT.601) to R,G,B,X.
static void yuyv_to_rgbx(const uint8_t *src, uint32_t pitch, uint32_t width, uint32_t height, uint8_t *dst) {
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *s = src + (size_t)y * pitch;
        uint8_t *d = dst + (size_t)y * width * 4;
        for (uint32_t x = 0; x < width; x++) {
            const uint8_t *pair = s + (x & ~1u) * 2;
            const int32_t yy = pair[(x & 1) * 2] << 16;
            const int32_t u = pair[1] - 128;
            const int32_t v = pair[3] - 128;
            // 16.16 fixed point: 1.402, 0.344136, 0.714136, 1.772; +0x8000 rounds.
            d[x * 4 + 0] = clamp_u8((yy + 91881 * v + 0x8000) >> 16);
            d[x * 4 + 1] = clamp_u8((yy - 22554 * u - 46802 * v + 0x8000) >> 16);
            d[x * 4 + 2] = clamp_u8((yy + 116130 * u + 0x8000) >> 16);
            d[x * 4 + 3] = 0xFF;
        }
    }
}

#if defined(__APPLE__)
// A CGImage over the guest pixels (YUYV goes through *converted, which the caller frees).
static CGImageRef create_source_image(const OrbisJpegEncEncodeParam *p, const uint8_t *pixels, uint8_t **converted) {
    size_t bits_per_pixel = 32;
    size_t pitch = p->image_pitch;
    size_t bytes = (size_t)p->image_height * p->image_pitch;
    CGBitmapInfo info = (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big;
    CGColorSpaceRef cs = NULL;
    switch (p->pixel_format) {
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_B8G8R8A8:
        info = (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little;
        cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        break;
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8:
        bits_per_pixel = 8;
        info = (CGBitmapInfo)kCGImageAlphaNone;
        cs = CGColorSpaceCreateWithName(kCGColorSpaceGenericGrayGamma2_2);
        break;
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8U8Y8V8:
        *converted = malloc((size_t)p->image_width * p->image_height * 4);
        if (!*converted) return NULL;
        yuyv_to_rgbx(pixels, p->image_pitch, p->image_width, p->image_height, *converted);
        pixels = *converted;
        pitch = (size_t)p->image_width * 4;
        bytes = pitch * p->image_height;
        cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        break;
    default:
        cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        break;
    }
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, bytes, NULL);
    CGImageRef img = provider && cs ? CGImageCreate(p->image_width, p->image_height, 8, bits_per_pixel, pitch, cs, info,
                                                    provider, NULL, false, kCGRenderingIntentDefault)
                                    : NULL;
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(cs);
    return img;
}
#else
typedef struct {
    uint8_t *data;
    size_t len, cap;
    bool failed;
} JpegOut;

static void append_out(void *context, void *data, int size) {
    JpegOut *o = context;
    if (o->failed || size <= 0) return;
    if (o->len + (size_t)size > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 65536;
        while (cap < o->len + (size_t)size) cap *= 2;
        uint8_t *grown = realloc(o->data, cap);
        if (!grown) {
            o->failed = true;
            return;
        }
        o->data = grown;
        o->cap = cap;
    }
    memcpy(o->data + o->len, data, (size_t)size);
    o->len += (size_t)size;
}

// The guest pixels as packed R,G,B,X (or Y for Y8) rows, which stb_image_write takes; NULL when
// out of memory. *comp is the number of bytes per pixel.
static uint8_t *packed_pixels(const OrbisJpegEncEncodeParam *p, const uint8_t *pixels, int *comp) {
    const size_t w = p->image_width, h = p->image_height;
    *comp = p->pixel_format == ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8 ? 1 : 4;
    uint8_t *out = malloc(w * h * (size_t)*comp);
    if (!out) return NULL;
    switch (p->pixel_format) {
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8U8Y8V8:
        yuyv_to_rgbx(pixels, p->image_pitch, p->image_width, p->image_height, out);
        break;
    case ORBIS_JPEG_ENC_PIXEL_FORMAT_Y8:
        for (size_t y = 0; y < h; y++) memcpy(out + y * w, pixels + y * p->image_pitch, w);
        break;
    default: {
        const bool bgra = p->pixel_format == ORBIS_JPEG_ENC_PIXEL_FORMAT_B8G8R8A8;
        for (size_t y = 0; y < h; y++) {
            const uint8_t *src = pixels + y * p->image_pitch;
            uint8_t *dst = out + y * w * 4;
            for (size_t x = 0; x < w; x++) {
                dst[x * 4 + 0] = src[x * 4 + (bgra ? 2 : 0)];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + (bgra ? 0 : 2)];
                dst[x * 4 + 3] = 0xFF;
            }
        }
        break;
    }
    }
    return out;
}
#endif

int32_t sceJpegEncEncode(uint8_t *mem, uint64_t handle, const OrbisJpegEncEncodeParam *param,
                         OrbisJpegEncOutputInfo *output_info) {
    if (!handle_of(mem, handle)) return ORBIS_JPEG_ENC_ERROR_INVALID_HANDLE;
    const int32_t valid = validate_encode_param(param);
    if (valid != 0) return valid;
    if (param->image_width == 0 || param->image_height == 0) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;

    const uint32_t ratio = param->compression_ratio == 0 ? 100 : param->compression_ratio;
#if !defined(__APPLE__)
    int comp = 0;
    uint8_t *packed = packed_pixels(param, gaddr(mem, param->image), &comp);
    if (!packed) return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    JpegOut out = {0};
    const bool ok = stbi_write_jpg_to_func(append_out, &out, (int)param->image_width, (int)param->image_height, comp,
                                           packed, ratio > 100 ? 100 : (int)ratio) != 0 &&
                    !out.failed;
    free(packed);
    int32_t rc = ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    if (ok) {
        if (out.len > param->jpeg_size) {
            rc = ORBIS_JPEG_ENC_ERROR_INVALID_SIZE;
        } else {
            memcpy(gaddr(mem, param->jpeg), out.data, out.len);
            if (output_info) {
                output_info->size = (uint32_t)out.len;
                output_info->height = param->image_height;
            }
            rc = 0;
        }
    }
    free(out.data);
    return rc;
#else
    uint8_t *converted = NULL;
    CGImageRef img = create_source_image(param, gaddr(mem, param->image), &converted);
    if (!img) {
        free(converted);
        return ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    }
    CFMutableDataRef out = CFDataCreateMutable(kCFAllocatorDefault, 0);
    CGImageDestinationRef dest = out ? CGImageDestinationCreateWithData(out, CFSTR("public.jpeg"), 1, NULL) : NULL;
    int32_t rc = ORBIS_JPEG_ENC_ERROR_INVALID_PARAM;
    if (dest) {
        const double quality = (ratio > 100 ? 100 : ratio) / 100.0;
        CFNumberRef q = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &quality);
        const void *keys[] = {kCGImageDestinationLossyCompressionQuality};
        const void *vals[] = {q};
        CFDictionaryRef props = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 1, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        CGImageDestinationAddImage(dest, img, props);
        const bool ok = CGImageDestinationFinalize(dest);
        CFRelease(props);
        CFRelease(q);
        CFRelease(dest);
        if (ok) {
            const CFIndex len = CFDataGetLength(out);
            if ((uint64_t)len > param->jpeg_size) {
                rc = ORBIS_JPEG_ENC_ERROR_INVALID_SIZE;
            } else {
                memcpy(gaddr(mem, param->jpeg), CFDataGetBytePtr(out), (size_t)len);
                if (output_info) {
                    output_info->size = (uint32_t)len;
                    output_info->height = param->image_height;
                }
                rc = 0;
            }
        }
    }
    if (out) CFRelease(out);
    CGImageRelease(img);
    free(converted);
    return rc;
#endif
}

// Shims: parameter structures are read from guest memory; NULL pointers stay NULL.
void shim_sceJpegEncQueryMemorySize(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceJpegEncQueryMemorySize(gaddr(ctx->mem_base, ctx->rdi));
    SHIM_RETURN();
}

void shim_sceJpegEncCreate(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceJpegEncCreate(ctx->mem_base, gaddr(ctx->mem_base, ctx->rdi), ctx->rsi,
                                                   (uint32_t)ctx->rdx, gaddr(ctx->mem_base, ctx->rcx));
    SHIM_RETURN();
}

void shim_sceJpegEncDelete(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceJpegEncDelete(ctx->mem_base, ctx->rdi);
    SHIM_RETURN();
}

void shim_sceJpegEncEncode(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceJpegEncEncode(ctx->mem_base, ctx->rdi, gaddr(ctx->mem_base, ctx->rsi),
                                                   gaddr(ctx->mem_base, ctx->rdx));
    SHIM_RETURN();
}
