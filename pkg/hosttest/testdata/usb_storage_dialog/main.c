// SPDX-License-Identifier: GPL-2.0-or-later

// libSceUsbStorageDialog: the checks of Open and GetResult (common dialog base parameter, user,
// path, the SDK 4.50 path rule, result size and the RESULT_NONE marker) and the state machine:
// initialized, running, finished as canceled, finished by Close without a result, terminated.
#include "ps4_usb_storage_dialog.h"
#include "ps4_user_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

recomp_fn_t **g_dispatch_l1[DISPATCH_LEVEL_SIZE];

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

#define MEM_SIZE 0x100000ull
#define STACK_TOP 0x20000ull
#define PARAM 0x40000ull
#define RESULT 0x41000ull
#define USER 0x10001
enum { ST_NONE, ST_INITIALIZED, ST_RUNNING, ST_FINISHED };
#define E_NOT_INITIALIZED ((int32_t)0x80B80003)
#define E_ALREADY_INITIALIZED ((int32_t)0x80B80004)
#define E_NOT_FINISHED ((int32_t)0x80B80005)
#define E_INVALID_STATE ((int32_t)0x80B80006)
#define E_RESULT_NONE ((int32_t)0x80B80007)
#define E_PARAM ((int32_t)0x80B8000A)
#define E_NOT_RUNNING ((int32_t)0x80B8000B)
#define E_ARG_NULL ((int32_t)0x80B8000D)
#define E_PATH ((int32_t)0x812D0003)

static GuestContext guest;
static GuestContext *const ctx = &guest;
static uint32_t sdk = 0x05050000u;

uint32_t ps4_compiled_sdk_version(const GuestContext *c) { return sdk; }

int32_t sceUserServiceGetLoginUserIdList(OrbisUserServiceLoginUserIdList *list) {
    for (int i = 0; i < ORBIS_USER_SERVICE_MAX_LOGIN_USERS; i++) list->userId[i] = -1;
    list->userId[0] = USER;
    return 0;
}

static int32_t call(void (*shim)(GuestContext *), uint64_t a0) {
    const uint64_t rsp = ctx->rsp;
    ctx->rsp -= 8;
    ctx->rdi = a0;
    shim(ctx);
    CHECK(ctx->rsp == rsp);
    return (int32_t)ctx->rax;
}

// The parameter as sceUsbStorageDialogParamInitialize builds it.
static void param(const char *path, int32_t user) {
    memset(&MEM_U8(PARAM), 0, 1088);
    MEM_U64(PARAM) = 48;
    MEM_U32(PARAM + 44) = (uint32_t)PARAM - 1060003575u;
    MEM_U64(PARAM + 48) = 1088;
    strcpy((char *)&MEM_U8(PARAM + 56), path);
    MEM_U32(PARAM + 1080) = (uint32_t)user;
}

static void result_init(void) {
    memset(&MEM_U8(RESULT), 0, 80);
    MEM_U64(RESULT) = 80;
    MEM_U32(RESULT + 8) = (uint32_t)E_RESULT_NONE;
}

static void case_flow(void) {
    param("/savedata0/export", USER);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_NOT_INITIALIZED);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_NONE);
    CHECK(call(shim_sceUsbStorageDialogInitialize, 0) == 0);
    CHECK(call(shim_sceUsbStorageDialogInitialize, 0) == E_ALREADY_INITIALIZED);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_INITIALIZED);
    CHECK(call(shim_sceUsbStorageDialogClose, 0) == E_NOT_RUNNING);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == 0);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_INVALID_STATE);
    result_init();
    CHECK(call(shim_sceUsbStorageDialogGetResult, RESULT) == E_NOT_FINISHED);
    CHECK(call(shim_sceUsbStorageDialogUpdateStatus, 0) == ST_FINISHED);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_FINISHED);
    MEM_U64(RESULT) = 72;
    CHECK(call(shim_sceUsbStorageDialogGetResult, RESULT) == E_PARAM);
    result_init();
    CHECK(call(shim_sceUsbStorageDialogGetResult, RESULT) == 1);
    CHECK((int32_t)MEM_U32(RESULT + 8) == 1);
    // Opened again and closed by the title: no result.
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == 0);
    CHECK(call(shim_sceUsbStorageDialogClose, 0) == 0);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_FINISHED);
    result_init();
    CHECK(call(shim_sceUsbStorageDialogGetResult, RESULT) == 0);
    CHECK((int32_t)MEM_U32(RESULT + 8) == E_NOT_FINISHED);
    CHECK(call(shim_sceUsbStorageDialogTerminate, 0) == 0);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_NONE);
    CHECK(call(shim_sceUsbStorageDialogTerminate, 0) == E_NOT_INITIALIZED);
}

static void case_checks(void) {
    CHECK(call(shim_sceUsbStorageDialogInitialize, 0) == 0);
    CHECK(call(shim_sceUsbStorageDialogOpen, 0) == E_ARG_NULL);
    CHECK(call(shim_sceUsbStorageDialogGetResult, 0) == E_ARG_NULL);
    param("/x", USER);
    MEM_U32(PARAM + 44) += 1; // not a parameter sceCommonDialog built here
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PARAM);
    param("/x", USER);
    MEM_U8(PARAM + 20) = 1; // reserved bytes
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PARAM);
    param("/x", 0x777); // a user who is not logged in
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PARAM);
    param("", USER);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PARAM);
    param("/x", USER);
    memset(&MEM_U8(PARAM + 56), 'a', 1024); // no terminator
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PARAM);
    param("/a/../b", USER);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PATH);
    param("/a/b?", USER);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == E_PATH);
    CHECK(call(shim_sceUsbStorageDialogGetStatus, 0) == ST_INITIALIZED);
    CHECK(call(shim_sceUsbStorageDialogTerminate, 0) == 0);
    sdk = 0x04000000u; // before 4.50 the path characters are not checked
    CHECK(call(shim_sceUsbStorageDialogInitialize, 0) == 0);
    param("/a/b?", USER);
    CHECK(call(shim_sceUsbStorageDialogOpen, PARAM) == 0);
    CHECK(call(shim_sceUsbStorageDialogTerminate, 0) == 0);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    ctx->mem_base = calloc(1, MEM_SIZE);
    ctx->mem_size = MEM_SIZE;
    ctx->rsp = STACK_TOP;
    if (strcmp(argv[1], "flow") == 0) {
        case_flow();
    } else if (strcmp(argv[1], "checks") == 0) {
        case_checks();
    } else {
        return 2;
    }
    printf("PASS %s\n", argv[1]);
    return 0;
}
