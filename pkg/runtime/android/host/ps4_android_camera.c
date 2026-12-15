// SPDX-License-Identifier: GPL-2.0-or-later
//
// libSceCamera capture backend on Android: the NDK camera (Camera2) in place of shadPS4's SDL
// camera and of AVFoundation on macOS (ps4_camera_capture.m). The device streams YUV_420_888
// frames into an AImageReader; each frame is scaled (nearest sample) to CAMERA_FRAME_WIDTH x
// CAMERA_FRAME_HEIGHT and packed as YUY2 (Y0 U Y1 V), as shadPS4 asks SDL and AVFoundation
// scales. The reader's callback keeps the newest frame in a buffer allocated once, and acquire
// hands it out once, like SDL_AcquireCameraFrame.
//
// Android asks the player for the CAMERA permission the first time a game starts the camera
// (GameActivity.cameraPermission); without it the device cannot be opened.

#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <jni.h>
#include <media/NdkImageReader.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps4_android_host.h"
#include "ps4_camera.h"

#define FRAME_ROW_BYTES ((size_t)CAMERA_FRAME_WIDTH * 2)
#define FRAME_BYTES (FRAME_ROW_BYTES * CAMERA_FRAME_HEIGHT)

static pthread_mutex_t g_frame_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_frame; // newest frame, packed rows
static bool g_frame_new;

static jmethodID g_camera_permission;

static ACameraManager *g_manager;
static ACameraDevice *g_device;
static AImageReader *g_reader;
static ACaptureSessionOutputContainer *g_outputs;
static ACaptureSessionOutput *g_output;
static ACameraOutputTarget *g_target;
static ACaptureRequest *g_request;
static ACameraCaptureSession *g_session;

// The camera ids in a stable order: built-in (front, back) first, then external ones, as the
// macOS backend lists built-in cameras before external ones. Free with ACameraManager_deleteCameraIdList.
static ACameraIdList *camera_ids(int32_t *order) {
    if (!g_manager) g_manager = ACameraManager_create();
    ACameraIdList *ids = NULL;
    if (ACameraManager_getCameraIdList(g_manager, &ids) != ACAMERA_OK || !ids) return NULL;
    int32_t n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < ids->numCameras; i++) {
            ACameraMetadata *meta = NULL;
            bool external = false;
            if (ACameraManager_getCameraCharacteristics(g_manager, ids->cameraIds[i], &meta) == ACAMERA_OK) {
                ACameraMetadata_const_entry e;
                if (ACameraMetadata_getConstEntry(meta, ACAMERA_LENS_FACING, &e) == ACAMERA_OK && e.count) {
                    external = e.data.u8[0] == ACAMERA_LENS_FACING_EXTERNAL;
                }
                ACameraMetadata_free(meta);
            }
            if (external == (pass == 1) && order && n < 64) order[n++] = i;
        }
    }
    return ids;
}

int32_t ps4_camera_capture_device_count(void) {
    ACameraIdList *ids = camera_ids(NULL);
    if (!ids) return 0;
    const int32_t n = ids->numCameras;
    ACameraManager_deleteCameraIdList(ids);
    return n;
}

// Waits for the player's answer when Android has not asked yet.
static bool camera_permission(void) {
    jobject activity = ps4_android_activity();
    if (!activity) return false;
    JNIEnv *env = ps4_android_env();
    const jboolean granted = (*env)->CallBooleanMethod(env, activity, g_camera_permission);
    ps4_android_check(env);
    return granted;
}

// The YUV_420_888 output size to stream: the smallest that covers the frame, else the largest.
static bool pick_size(const char *id, int32_t *w, int32_t *h) {
    ACameraMetadata *meta = NULL;
    if (ACameraManager_getCameraCharacteristics(g_manager, id, &meta) != ACAMERA_OK) return false;
    ACameraMetadata_const_entry e;
    int64_t best_cover = 0, best_any = 0;
    int32_t cw = 0, ch = 0, aw = 0, ah = 0;
    if (ACameraMetadata_getConstEntry(meta, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == ACAMERA_OK) {
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int32_t format = e.data.i32[i], sw = e.data.i32[i + 1], sh = e.data.i32[i + 2];
            if (format != AIMAGE_FORMAT_YUV_420_888 || e.data.i32[i + 3] != 0) continue; // outputs only
            const int64_t area = (int64_t)sw * sh;
            if (sw >= CAMERA_FRAME_WIDTH && sh >= CAMERA_FRAME_HEIGHT && (!best_cover || area < best_cover)) {
                best_cover = area;
                cw = sw;
                ch = sh;
            }
            if (area > best_any) {
                best_any = area;
                aw = sw;
                ah = sh;
            }
        }
    }
    ACameraMetadata_free(meta);
    *w = best_cover ? cw : aw;
    *h = best_cover ? ch : ah;
    return *w > 0 && *h > 0;
}

// Scales a YUV_420_888 image into the YUY2 frame.
static void on_image(void *context, AImageReader *reader) {
    (void)context;
    AImage *image = NULL;
    if (AImageReader_acquireLatestImage(reader, &image) != AMEDIA_OK || !image) return;
    int32_t w = 0, h = 0;
    uint8_t *plane[3] = {0};
    int len[3];
    int32_t row[3], pix[3];
    bool ok = AImage_getWidth(image, &w) == AMEDIA_OK && AImage_getHeight(image, &h) == AMEDIA_OK && w > 1 &&
              h > 1;
    for (int p = 0; ok && p < 3; p++) {
        ok = AImage_getPlaneData(image, p, &plane[p], &len[p]) == AMEDIA_OK &&
             AImage_getPlaneRowStride(image, p, &row[p]) == AMEDIA_OK &&
             AImage_getPlanePixelStride(image, p, &pix[p]) == AMEDIA_OK;
    }
    if (ok) {
        pthread_mutex_lock(&g_frame_mu);
        if (g_frame) {
            for (int32_t y = 0; y < CAMERA_FRAME_HEIGHT; y++) {
                const int32_t sy = (int32_t)((int64_t)y * h / CAMERA_FRAME_HEIGHT);
                const uint8_t *ys = plane[0] + (size_t)sy * row[0];
                const uint8_t *us = plane[1] + (size_t)(sy / 2) * row[1];
                const uint8_t *vs = plane[2] + (size_t)(sy / 2) * row[2];
                uint8_t *out = g_frame + (size_t)y * FRAME_ROW_BYTES;
                for (int32_t x = 0; x < CAMERA_FRAME_WIDTH; x += 2) {
                    const int32_t sx0 = (int32_t)((int64_t)x * w / CAMERA_FRAME_WIDTH);
                    const int32_t sx1 = (int32_t)((int64_t)(x + 1) * w / CAMERA_FRAME_WIDTH);
                    out[0] = ys[(size_t)sx0 * pix[0]];
                    out[1] = us[(size_t)(sx0 / 2) * pix[1]];
                    out[2] = ys[(size_t)sx1 * pix[0]];
                    out[3] = vs[(size_t)(sx0 / 2) * pix[2]];
                    out += 4;
                }
            }
            g_frame_new = true;
        }
        pthread_mutex_unlock(&g_frame_mu);
    }
    AImage_delete(image);
}

static void on_disconnected(void *context, ACameraDevice *device) {
    (void)context;
    fprintf(stderr, "[ps4-camera] camera %s disconnected\n", ACameraDevice_getId(device));
}

static void on_error(void *context, ACameraDevice *device, int error) {
    (void)context;
    fprintf(stderr, "[ps4-camera] camera %s error %d\n", ACameraDevice_getId(device), error);
}

static void session_closed(void *context, ACameraCaptureSession *session) {
    (void)context;
    (void)session;
}

void ps4_camera_capture_close(void) {
    if (g_session) {
        ACameraCaptureSession_stopRepeating(g_session);
        ACameraCaptureSession_close(g_session);
        g_session = NULL;
    }
    if (g_request) ACaptureRequest_free(g_request);
    if (g_target) ACameraOutputTarget_free(g_target);
    if (g_outputs) ACaptureSessionOutputContainer_free(g_outputs);
    if (g_output) ACaptureSessionOutput_free(g_output);
    if (g_device) ACameraDevice_close(g_device);
    if (g_reader) AImageReader_delete(g_reader); // waits for a running callback
    g_request = NULL;
    g_target = NULL;
    g_outputs = NULL;
    g_output = NULL;
    g_device = NULL;
    g_reader = NULL;
    pthread_mutex_lock(&g_frame_mu);
    g_frame_new = false;
    pthread_mutex_unlock(&g_frame_mu);
}

bool ps4_camera_capture_open(int32_t index) {
    int32_t order[64];
    ACameraIdList *ids = camera_ids(order);
    if (!ids) return false;
    if (index < 0 || index >= ids->numCameras || ids->numCameras > 64) {
        ACameraManager_deleteCameraIdList(ids);
        return false;
    }
    char id[64];
    snprintf(id, sizeof(id), "%s", ids->cameraIds[order[index]]);
    ACameraManager_deleteCameraIdList(ids);
    if (!camera_permission()) {
        fprintf(stderr, "[ps4-camera] camera access denied (Settings > Apps > Permissions > Camera)\n");
        return false;
    }
    int32_t w, h;
    if (!pick_size(id, &w, &h)) {
        fprintf(stderr, "[ps4-camera] camera %s has no YUV output\n", id);
        return false;
    }

    pthread_mutex_lock(&g_frame_mu);
    if (!g_frame) g_frame = malloc(FRAME_BYTES);
    g_frame_new = false;
    const bool have_buffer = g_frame != NULL;
    pthread_mutex_unlock(&g_frame_mu);
    if (!have_buffer) return false;

    static ACameraDevice_StateCallbacks device_cb = {.onDisconnected = on_disconnected, .onError = on_error};
    static ACameraCaptureSession_stateCallbacks session_cb = {.onClosed = session_closed};
    static AImageReader_ImageListener image_cb = {.onImageAvailable = on_image};
    ANativeWindow *window = NULL;
    camera_status_t st;
    if (AImageReader_new(w, h, AIMAGE_FORMAT_YUV_420_888, 2, &g_reader) != AMEDIA_OK ||
        AImageReader_setImageListener(g_reader, &image_cb) != AMEDIA_OK ||
        AImageReader_getWindow(g_reader, &window) != AMEDIA_OK) {
        fprintf(stderr, "[ps4-camera] cannot create the image reader\n");
        ps4_camera_capture_close();
        return false;
    }
    if ((st = ACameraManager_openCamera(g_manager, id, &device_cb, &g_device)) != ACAMERA_OK ||
        (st = ACaptureSessionOutputContainer_create(&g_outputs)) != ACAMERA_OK ||
        (st = ACaptureSessionOutput_create(window, &g_output)) != ACAMERA_OK ||
        (st = ACaptureSessionOutputContainer_add(g_outputs, g_output)) != ACAMERA_OK ||
        (st = ACameraOutputTarget_create(window, &g_target)) != ACAMERA_OK ||
        (st = ACameraDevice_createCaptureRequest(g_device, TEMPLATE_PREVIEW, &g_request)) != ACAMERA_OK ||
        (st = ACaptureRequest_addTarget(g_request, g_target)) != ACAMERA_OK ||
        (st = ACameraDevice_createCaptureSession(g_device, g_outputs, &session_cb, &g_session)) != ACAMERA_OK ||
        (st = ACameraCaptureSession_setRepeatingRequest(g_session, NULL, 1, &g_request, NULL)) != ACAMERA_OK) {
        fprintf(stderr, "[ps4-camera] cannot open camera %s (status %d)\n", id, st);
        ps4_camera_capture_close();
        return false;
    }
    fprintf(stderr, "[ps4-camera] Android camera %s: %dx%d scaled to %dx%d YUY2\n", id, w, h, CAMERA_FRAME_WIDTH,
            CAMERA_FRAME_HEIGHT);
    return true;
}

bool ps4_camera_capture_acquire(uint8_t *dst) {
    pthread_mutex_lock(&g_frame_mu);
    const bool fresh = g_frame_new && g_frame;
    if (fresh) {
        memcpy(dst, g_frame, FRAME_BYTES);
        g_frame_new = false;
    }
    pthread_mutex_unlock(&g_frame_mu);
    return fresh;
}

bool ps4_android_camera_register(JNIEnv *env, jclass cls) {
    g_camera_permission = (*env)->GetMethodID(env, cls, "cameraPermission", "()Z");
    return g_camera_permission != NULL;
}
