// SPDX-License-Identifier: GPL-2.0-or-later

// libSceContentExport sessions: Start hands out the ten session IDs, FromData pulls a PNG
// through the title's data callback in several pieces and writes it, byte for byte, to
// <PS4RECOMP_DATA_DIR>/Exported, named after the export's title, and returns its guest path;
// a length mismatch, a bad callback return and a content type outside the four are refused and
// leave no file.
#include "ps4_content_export.h"
#include "ps4_vfs.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
#define DATA 0x41000ull
#define PATH 0x42000ull
#define FN_PROVIDE 0x500000ull
#define INIT_PARAM 0x43000ull // {malloc, free, user data, buffer size, reserved[2]}
#define USER_DATA 0x99ull
#define E_NOINIT ((int32_t)0x809D3004)
#define E_INVALID_PARAM ((int32_t)0x809D3016)
#define E_TYPE ((int32_t)0x809D3012)
#define E_MAX ((int32_t)0x809D3018)
#define E_CALLBACK ((int32_t)0x809D301B)

static GuestContext guest;
static GuestContext *const ctx = &guest;
static char g_dir[512];
static int g_piece, g_bad_return;

uint32_t ps4_compiled_sdk_version(const GuestContext *c) { return 0x05050000u; }

// The content: 300 bytes, handed over as 128 + 128 + 44.
static uint8_t content(int i) { return (uint8_t)(i * 7 + 3); }

static void provide(GuestContext *c) {
    CHECK(c->rdx == USER_DATA);
    const uint64_t size = g_piece < 2 ? 128 : 44;
    for (uint64_t i = 0; i < size; i++) MEM_U8(DATA + i) = content(g_piece * 128 + (int)i);
    MEM_U64(c->rdi) = DATA;
    MEM_U64(c->rsi) = size;
    c->rax = g_bad_return ? 2 : (g_piece == 2 ? 1 : 0);
    g_piece++;
    c->rsp += 8;
}

static int32_t call(void (*shim)(GuestContext *), uint64_t a0) {
    const uint64_t rsp = ctx->rsp;
    ctx->rsp -= 8;
    ctx->rdi = a0;
    shim(ctx);
    CHECK(ctx->rsp == rsp);
    return (int32_t)ctx->rax;
}

static int32_t from_data(int32_t id, uint64_t length) {
    g_piece = 0;
    const uint64_t rsp = ctx->rsp;
    ctx->rsp -= 16; // the seventh argument, then the return address
    MEM_U64(ctx->rsp + 8) = 0x400;
    ctx->rdi = (uint64_t)id, ctx->rsi = PARAM, ctx->rdx = length, ctx->rcx = FN_PROVIDE;
    ctx->r8 = USER_DATA, ctx->r9 = PATH;
    shim_sceContentExportFromData(ctx);
    CHECK(ctx->rsp == rsp - 8);
    ctx->rsp = rsp;
    return (int32_t)ctx->rax;
}

static void export_param(const char *title, const char *type) {
    memset(&MEM_U8(PARAM), 0, 579);
    strcpy((char *)&MEM_U8(PARAM), title);
    strcpy((char *)&MEM_U8(PARAM + 257), "comment");
    strcpy((char *)&MEM_U8(PARAM + 514), type);
}

static int files_in_dir(void) {
    DIR *d = opendir(g_dir);
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d));) n += e->d_name[0] != '.';
    if (d) closedir(d);
    return n;
}

static void case_export(void) {
    CHECK(call(shim_sceContentExportStart, 0) == E_NOINIT);
    CHECK(call(shim_sceContentExportInit, INIT_PARAM) == 0);
    int32_t ids[10];
    for (int i = 0; i < 10; i++) CHECK((ids[i] = call(shim_sceContentExportStart, 0)) == i);
    CHECK(call(shim_sceContentExportStart, 0) == E_MAX);
    for (int i = 1; i < 10; i++) CHECK(call(shim_sceContentExportFinish, ids[i]) == 0);
    CHECK(call(shim_sceContentExportFinish, 5) == E_INVALID_PARAM);

    export_param("Photo: lap 1/2", "image/png");
    CHECK(from_data(0, 300) == 0);
    char host[700];
    snprintf(host, sizeof(host), "%s/Photo_ lap 1_2.png", g_dir);
    FILE *f = fopen(host, "rb");
    CHECK(f != NULL);
    uint8_t buf[400];
    CHECK(fread(buf, 1, sizeof(buf), f) == 300);
    fclose(f);
    for (int i = 0; i < 300; i++) CHECK(buf[i] == content(i));
    CHECK(strcmp((const char *)&MEM_U8(PATH), "/av_contents/content/Photo_ lap 1_2.png") == 0);
    char resolved[700];
    CHECK(ps4_vfs_resolve((const char *)&MEM_U8(PATH), resolved, sizeof(resolved)) == 0);
    CHECK(access(resolved, R_OK) == 0);

    CHECK(from_data(0, 300) == 0); // the same title again: a second file
    snprintf(host, sizeof(host), "%s/Photo_ lap 1_2 (1).png", g_dir);
    CHECK(access(host, R_OK) == 0);
    CHECK(files_in_dir() == 2);
    CHECK(call(shim_sceContentExportFinish, 0) == 0);
    CHECK(call(shim_sceContentExportTerm, 0) == 0);
}

static void case_refused(void) {
    CHECK(call(shim_sceContentExportInit, INIT_PARAM) == 0);
    const int32_t id = call(shim_sceContentExportStart, 0);
    CHECK(id == 0);
    CHECK(call(shim_sceContentExportTerm, 0) == (int32_t)0x809D3003); // a session is open (busy)
    export_param("clip", "video/mp4");
    CHECK(from_data(id, 299) == E_INVALID_PARAM); // the callback gave 300 bytes
    g_bad_return = 1;
    CHECK(from_data(id, 300) == E_CALLBACK);
    g_bad_return = 0;
    export_param("doc", "application/pdf");
    CHECK(from_data(id, 300) == E_TYPE);
    CHECK(from_data(7, 300) == E_INVALID_PARAM); // not a started session
    CHECK(files_in_dir() == 0);
    CHECK(call(shim_sceContentExportFinish, id) == 0);
    CHECK(call(shim_sceContentExportTerm, 0) == 0);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    const char *tmp = getenv("TMPDIR");
    char data[256];
    snprintf(data, sizeof(data), "%s/content_export_%d", tmp && *tmp ? tmp : "/tmp", (int)getpid());
    setenv("PS4RECOMP_DATA_DIR", data, 1);
    snprintf(g_dir, sizeof(g_dir), "%s/Exported", data);
    ps4_vfs_init(data, false);
    ctx->mem_base = calloc(1, MEM_SIZE);
    ctx->mem_size = MEM_SIZE;
    ctx->rsp = STACK_TOP;
    recomp_dispatch_set(FN_PROVIDE, provide);
    MEM_U64(INIT_PARAM) = 0x500100; // allocation functions the library never calls here
    MEM_U64(INIT_PARAM + 8) = 0x500200;
    if (strcmp(argv[1], "export") == 0) {
        case_export();
    } else if (strcmp(argv[1], "refused") == 0) {
        case_refused();
    } else {
        return 2;
    }
    printf("PASS %s\n", argv[1]);
    return 0;
}
