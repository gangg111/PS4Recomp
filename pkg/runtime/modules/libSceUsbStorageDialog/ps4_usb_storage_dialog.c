// SPDX-License-Identifier: GPL-2.0-or-later
//
// libSceUsbStorageDialog: the system dialog a title opens for a USB storage directory. The
// structure layouts, the checks of Open and GetResult and the state machine follow AnyPS5
// (github.com/boykopovar/AnyPS5, GPL-2.0, core/libs/prx/libSceUsbStorageDialog), which recovered
// them from the firmware module: Open validates the common dialog base parameter, the user and
// the path and starts the dialog, UpdateStatus finishes it, Close finishes it as closed by the
// title.
//
// What the console's dialog reports when the player confirms a device (the service-specific
// status at offset 12 of the result) is not known, so the dialog reports what a player who backs
// out of it causes: COMMON_DIALOG_RESULT_USER_CANCELED. The title then takes the path it takes
// without a USB device; libSceUsbStorage's device 0 (/mnt/usb0) stays available to it.

#include "ps4_usb_storage_dialog.h"
#include "ps4_common_dialog.h"
#include "ps4_kernel_sys.h"
#include "ps4_user_service.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define USD_PATH_SIZE 1024
#define USD_ERROR_PATH ((int32_t)0x812D0003) // a path character the dialog refuses (SDK 4.50 and later)
#define USD_SDK_450 0x04500000u
#define USD_RESULT_USER_CANCELED 1

// OrbisCommonDialogStatus
enum { USD_STATUS_NONE, USD_STATUS_INITIALIZED, USD_STATUS_RUNNING, USD_STATUS_FINISHED };

// OrbisCommonDialogBaseParam {size, reserved[36], magic} and the dialog parameter after it.
#define USD_PARAM_SIZE 1088
#define USD_PARAM_PATH 56
#define USD_PARAM_USER 1080
#define USD_RESULT_SIZE 80
#define USD_MAGIC_BIAS 1060003575u // magic = (uint32_t)&base - bias, as sceCommonDialog sets it

static pthread_mutex_t g_usd_mutex = PTHREAD_MUTEX_INITIALIZER;
static int32_t g_usd_status = USD_STATUS_NONE;
static bool g_usd_closed; // the title closed the dialog (Close) rather than letting it finish
static uint32_t g_usd_sdk;

#define USD_RET(v)                                 \
    do {                                           \
        ctx->rax = (uint64_t)(int64_t)(int32_t)(v); \
        SHIM_RETURN();                             \
    } while (0)

static bool usd_range(const GuestContext *ctx, uint64_t addr, uint64_t size) {
    return addr && addr <= ctx->mem_size && size <= ctx->mem_size - addr;
}

static bool usd_user_logged_in(int32_t user) {
    OrbisUserServiceLoginUserIdList users;
    if (user == -1 || sceUserServiceGetLoginUserIdList(&users) != 0) return false;
    for (size_t i = 0; i < sizeof(users.userId) / sizeof(users.userId[0]); i++) {
        if (users.userId[i] == user) return true;
    }
    return false;
}

void shim_sceUsbStorageDialogInitialize(GuestContext *ctx) {
    pthread_mutex_lock(&g_usd_mutex);
    int32_t rc = 0;
    if (g_usd_status != USD_STATUS_NONE) {
        rc = ORBIS_COMMON_DIALOG_ERROR_ALREADY_INITIALIZED;
    } else {
        g_usd_status = USD_STATUS_INITIALIZED;
        g_usd_closed = false;
        g_usd_sdk = ps4_compiled_sdk_version(ctx);
    }
    pthread_mutex_unlock(&g_usd_mutex);
    USD_RET(rc);
}

// sceUsbStorageDialogOpen(const OrbisUsbStorageDialogParam *param)
void shim_sceUsbStorageDialogOpen(GuestContext *ctx) {
    const uint64_t p = ctx->rdi;
    if (!p) USD_RET(ORBIS_COMMON_DIALOG_ERROR_ARG_NULL);
    if (!usd_range(ctx, p, USD_PARAM_SIZE)) USD_RET(ORBIS_COMMON_DIALOG_ERROR_ARG_NULL);
    const uint8_t *g = ctx->mem_base + p;
    uint64_t base_size;
    uint32_t magic;
    memcpy(&base_size, g, 8);
    memcpy(&magic, g + 44, 4);
    bool reserved_zero = true;
    for (int i = 8; i < 44; i++) reserved_zero &= g[i] == 0;
    if (base_size != 48 || magic != (uint32_t)p - USD_MAGIC_BIAS || !reserved_zero)
        USD_RET(ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID);
    pthread_mutex_lock(&g_usd_mutex);
    const int32_t status = g_usd_status;
    const uint32_t sdk = g_usd_sdk;
    pthread_mutex_unlock(&g_usd_mutex);
    if (status == USD_STATUS_NONE) USD_RET(ORBIS_COMMON_DIALOG_ERROR_NOT_INITIALIZED);
    int32_t user;
    memcpy(&user, g + USD_PARAM_USER, 4);
    if (!usd_user_logged_in(user)) USD_RET(ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID);
    const char *path = (const char *)g + USD_PARAM_PATH;
    if (path[USD_PATH_SIZE - 1] != 0 || path[0] == 0) USD_RET(ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID);
    if (sdk >= USD_SDK_450 && (strpbrk(path, ",*?\"<>|") || strstr(path, ".."))) USD_RET(USD_ERROR_PATH);
    pthread_mutex_lock(&g_usd_mutex);
    int32_t rc = 0;
    if (g_usd_status == USD_STATUS_RUNNING) {
        rc = ORBIS_COMMON_DIALOG_ERROR_INVALID_STATE;
    } else {
        g_usd_closed = false;
        g_usd_status = USD_STATUS_RUNNING;
    }
    pthread_mutex_unlock(&g_usd_mutex);
    if (rc == 0) fprintf(stderr, "[usb-storage-dialog] Open: user %d path '%s': reported as canceled\n", user, path);
    USD_RET(rc);
}

void shim_sceUsbStorageDialogGetStatus(GuestContext *ctx) {
    pthread_mutex_lock(&g_usd_mutex);
    const int32_t st = g_usd_status;
    pthread_mutex_unlock(&g_usd_mutex);
    USD_RET(st);
}

void shim_sceUsbStorageDialogUpdateStatus(GuestContext *ctx) {
    pthread_mutex_lock(&g_usd_mutex);
    if (g_usd_status == USD_STATUS_RUNNING) g_usd_status = USD_STATUS_FINISHED;
    const int32_t st = g_usd_status;
    pthread_mutex_unlock(&g_usd_mutex);
    USD_RET(st);
}

// sceUsbStorageDialogGetResult(OrbisUsbStorageDialogResult *result): {uint64_t size;
// int32_t result; int32_t status; reserved[64]}.
void shim_sceUsbStorageDialogGetResult(GuestContext *ctx) {
    const uint64_t r = ctx->rdi;
    if (!r) USD_RET(ORBIS_COMMON_DIALOG_ERROR_ARG_NULL);
    if (!usd_range(ctx, r, USD_RESULT_SIZE)) USD_RET(ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID);
    uint8_t *g = ctx->mem_base + r;
    pthread_mutex_lock(&g_usd_mutex);
    const int32_t status = g_usd_status;
    const bool closed = g_usd_closed;
    const uint32_t sdk = g_usd_sdk;
    pthread_mutex_unlock(&g_usd_mutex);
    if (status == USD_STATUS_NONE) USD_RET(ORBIS_COMMON_DIALOG_ERROR_NOT_INITIALIZED);
    if (closed) { // closed by the title: no result
        const int32_t not_finished = ORBIS_COMMON_DIALOG_ERROR_NOT_FINISHED, zero = 0;
        memcpy(g + 8, &not_finished, 4);
        memcpy(g + 12, &zero, 4);
        USD_RET(0);
    }
    if (status != USD_STATUS_FINISHED) USD_RET(ORBIS_COMMON_DIALOG_ERROR_NOT_FINISHED);
    if (sdk >= USD_SDK_450) {
        uint64_t size;
        int32_t current;
        memcpy(&size, g, 8);
        memcpy(&current, g + 8, 4);
        if (size != USD_RESULT_SIZE || current != ORBIS_COMMON_DIALOG_ERROR_RESULT_NONE)
            USD_RET(ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID);
    }
    const int32_t canceled = USD_RESULT_USER_CANCELED;
    memcpy(g + 8, &canceled, 4);
    USD_RET(USD_RESULT_USER_CANCELED);
}

void shim_sceUsbStorageDialogClose(GuestContext *ctx) {
    pthread_mutex_lock(&g_usd_mutex);
    int32_t rc = 0;
    if (g_usd_status == USD_STATUS_NONE) {
        rc = ORBIS_COMMON_DIALOG_ERROR_NOT_INITIALIZED;
    } else if (g_usd_status != USD_STATUS_RUNNING) {
        rc = ORBIS_COMMON_DIALOG_ERROR_NOT_RUNNING;
    } else {
        g_usd_closed = true;
        g_usd_status = USD_STATUS_FINISHED;
    }
    pthread_mutex_unlock(&g_usd_mutex);
    USD_RET(rc);
}

void shim_sceUsbStorageDialogTerminate(GuestContext *ctx) {
    pthread_mutex_lock(&g_usd_mutex);
    const int32_t was = g_usd_status;
    g_usd_status = USD_STATUS_NONE;
    pthread_mutex_unlock(&g_usd_mutex);
    USD_RET(was == USD_STATUS_NONE ? ORBIS_COMMON_DIALOG_ERROR_NOT_INITIALIZED : 0);
}
