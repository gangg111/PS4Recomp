// libSceContentExport: Init / Init2 / Term follow shadPS4. The export sessions (Start, FromData,
// Finish) follow AnyPS5 (github.com/boykopovar/AnyPS5, GPL-2.0), which recovered their argument
// lists, checks and error codes from the firmware module: Start takes the lowest free of ten
// sessions, FromData pulls the content from the title's data callback and checks its length.
// On the console the content then goes to the capture gallery; here it is written to
// <data>/Exported (ps4_vfs_host_data_path), named after the export's title, where the player
// finds it, and the title gets its guest path under /av_contents/content.
#include "ps4_content_export.h"
#include "ps4_kernel_sys.h"
#include "ps4_vfs.h"
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifndef ORBIS_OK
#define ORBIS_OK 0
#endif

#define ORBIS_CONTENT_EXPORT_ERROR_CANCELED   0x809D3001
#define ORBIS_CONTENT_EXPORT_ERROR_NOTACCEPT  0x809D3002
#define ORBIS_CONTENT_EXPORT_ERROR_BUSY       0x809D3003
#define ORBIS_CONTENT_EXPORT_ERROR_NOINIT     0x809D3004
#define ORBIS_CONTENT_EXPORT_ERROR_MULTIPLEINIT 0x809D3005
#define ORBIS_CONTENT_EXPORT_ERROR_NOMEM      0x809D3006
#define ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM 0x809D3016
#define ORBIS_CONTENT_EXPORT_ERROR_INVALID_CONTENT_TYPE 0x809D3012
#define ORBIS_CONTENT_EXPORT_ERROR_STORAGE 0x809D3017
#define ORBIS_CONTENT_EXPORT_ERROR_EXECUTION_MAX 0x809D3018
#define ORBIS_CONTENT_EXPORT_ERROR_DATA_CALLBACK 0x809D301B

#define CE_SESSIONS 10
#define CE_PATH_MAX 0x400
#define CE_SDK_CONTENT_TYPES 0x02500000u // from here only video/mp4 and image/jpeg, png, gif
#define CE_SDK_MEMORY_POOL 0x04000000u   // from here FromData needs Init, and the callback returns 0 or 1
#define CE_GUEST_DIR "/av_contents/content"

// OrbisContentExportParam: title[257], comment[257], contenttype[65].
#define CE_PARAM_TITLE 0
#define CE_PARAM_TYPE 514
#define CE_PARAM_SIZE (514 + 65)

typedef struct OrbisContentExportInitParam {
  uint64_t mallocfunc;
  uint64_t freefunc;
  uint64_t userdata;
  uint64_t bufsize;
  int64_t reserved0;
  int64_t reserved1;
} OrbisContentExportInitParam;

static int g_content_export_initialized = 0;
static pthread_mutex_t g_ce_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool g_ce_session[CE_SESSIONS];

static int32_t _sceContentExportInit(GuestContext *ctx, uint64_t param_addr, uint8_t version) {
  if (g_content_export_initialized) {
    return ORBIS_CONTENT_EXPORT_ERROR_MULTIPLEINIT;
  }
  if (!param_addr || !ctx || !ctx->mem_base) {
    return ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM;
  }
  OrbisContentExportInitParam *param =
      (OrbisContentExportInitParam *)(ctx->mem_base + param_addr);
  if (!param->mallocfunc || !param->freefunc) {
    return ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM;
  }
  if (version == 1 && (param->reserved0 != 0 || param->reserved1 != 0 ||
                       (param->bufsize != 0 && param->bufsize < 0x100))) {
    return ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM;
  }
  g_content_export_initialized = 1;
  char dir[1024];
  if (ps4_vfs_host_data_path("Exported", dir, sizeof(dir)) == 0) ps4_vfs_mount(CE_GUEST_DIR, dir);
  return ORBIS_OK;
}

void shim_sceContentExportInit(GuestContext *ctx) {
  ctx->rax = (uint64_t)_sceContentExportInit(ctx, ctx->rdi, 0);
  SHIM_RETURN();
}

void shim_sceContentExportInit2(GuestContext *ctx) {
  ctx->rax = (uint64_t)_sceContentExportInit(ctx, ctx->rdi, 1);
  SHIM_RETURN();
}

void shim_sceContentExportTerm(GuestContext *ctx) {
  if (!g_content_export_initialized) {
    ctx->rax = (uint64_t)(int64_t)(int32_t)ORBIS_CONTENT_EXPORT_ERROR_NOINIT;
    SHIM_RETURN();
  }
  pthread_mutex_lock(&g_ce_mutex);
  bool open = false;
  for (int i = 0; i < CE_SESSIONS; i++) open |= g_ce_session[i];
  pthread_mutex_unlock(&g_ce_mutex);
  if (open) {
    ctx->rax = (uint64_t)(int64_t)(int32_t)ORBIS_CONTENT_EXPORT_ERROR_BUSY;
    SHIM_RETURN();
  }
  g_content_export_initialized = 0;
  ctx->rax = ORBIS_OK;
  SHIM_RETURN();
}

#define CE_RET(v)                                  \
  do {                                             \
    ctx->rax = (uint64_t)(int64_t)(int32_t)(v);    \
    SHIM_RETURN();                                 \
  } while (0)

// sceContentExportStart(void): the ID of a new export session.
void shim_sceContentExportStart(GuestContext *ctx) {
  if (!g_content_export_initialized) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_NOINIT);
  pthread_mutex_lock(&g_ce_mutex);
  int32_t id = (int32_t)ORBIS_CONTENT_EXPORT_ERROR_EXECUTION_MAX;
  for (int i = 0; i < CE_SESSIONS; i++) {
    if (!g_ce_session[i]) {
      g_ce_session[i] = true;
      id = i;
      break;
    }
  }
  pthread_mutex_unlock(&g_ce_mutex);
  CE_RET(id);
}

static bool ce_session_open(int64_t id) {
  pthread_mutex_lock(&g_ce_mutex);
  const bool open = id >= 0 && id < CE_SESSIONS && g_ce_session[id];
  pthread_mutex_unlock(&g_ce_mutex);
  return open;
}

// sceContentExportFinish(int32_t exp_id): ends the session.
void shim_sceContentExportFinish(GuestContext *ctx) {
  const int32_t id = (int32_t)ctx->rdi;
  if (!ce_session_open(id)) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM);
  pthread_mutex_lock(&g_ce_mutex);
  g_ce_session[id] = false;
  pthread_mutex_unlock(&g_ce_mutex);
  CE_RET(ORBIS_OK);
}

static bool ce_guest_range(const GuestContext *ctx, uint64_t addr, uint64_t size) {
  return addr && addr <= ctx->mem_size && size <= ctx->mem_size - addr;
}

// A file name from the export's title: the characters a file system takes, "content" if none.
static void ce_file_name(const char *title, const char *ext, char *out, size_t out_sz, int n) {
  char base[96];
  size_t len = 0;
  for (const char *c = title; *c && len + 1 < sizeof(base); c++) {
    const unsigned char u = (unsigned char)*c;
    base[len++] = (u < 0x20 || strchr("/\\:*?\"<>|", u)) ? '_' : (char)u;
  }
  while (len && (base[len - 1] == ' ' || base[len - 1] == '.')) len--;
  base[len] = '\0';
  if (!len) snprintf(base, sizeof(base), "content");
  if (n) {
    snprintf(out, out_sz, "%s (%d).%s", base, n, ext);
  } else {
    snprintf(out, out_sz, "%s.%s", base, ext);
  }
}

// Pulls the content from the data callback into f; returns 0 and the bytes written, or an error.
static int32_t ce_pull(GuestContext *ctx, uint64_t callback, uint64_t user_data, bool modern, FILE *f,
                       uint64_t *written) {
  // The callback's two out parameters, below the caller's stack, and its stack below them.
  const uint64_t out = (ctx->rsp - 64) & ~(uint64_t)15;
  const uint64_t stack = out - 64;
  for (;;) {
    MEM_U64(out) = 0;
    MEM_U64(out + 8) = 0;
    const int32_t r = (int32_t)recomp_shim_call_guest(ctx, callback, stack, out, out + 8, user_data, 0);
    if (modern && r != 0 && r != 1) return (int32_t)ORBIS_CONTENT_EXPORT_ERROR_DATA_CALLBACK;
    const uint64_t data = MEM_U64(out), size = MEM_U64(out + 8);
    if (size) {
      if (!ce_guest_range(ctx, data, size)) return (int32_t)ORBIS_CONTENT_EXPORT_ERROR_STORAGE;
      if (fwrite(ctx->mem_base + data, 1, size, f) != size) return (int32_t)ORBIS_CONTENT_EXPORT_ERROR_STORAGE;
      *written += size;
    }
    if (r == 1 || (!modern && r < 0)) return 0;
  }
}

// sceContentExportFromData(int32_t exp_id, const OrbisContentExportParam *param,
// uint64_t content_length, DataProvideFunction callback, void *user_data, char *path,
// uint64_t path_size): callback(void **data, uint64_t *size, void *user_data) hands over the
// content piece by piece and returns 1 with the last one (SDK 4.00 and later: 0 for the others,
// before: a negative value ends it too).
void shim_sceContentExportFromData(GuestContext *ctx) {
  const uint32_t sdk = ps4_compiled_sdk_version(ctx);
  const bool modern = sdk >= CE_SDK_MEMORY_POOL;
  const int32_t id = (int32_t)ctx->rdi;
  const uint64_t param = ctx->rsi, length = ctx->rdx, callback = ctx->rcx, user_data = ctx->r8, path = ctx->r9;
  const uint64_t path_size = MEM_U64(ctx->rsp + 8);
  if (modern && !g_content_export_initialized) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_NOINIT);
  if (!param || !callback || !ce_guest_range(ctx, param, CE_PARAM_SIZE) || !ce_session_open(id))
    CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM);
  const char *type = (const char *)ctx->mem_base + param + CE_PARAM_TYPE;
  if (!memchr(type, 0, 65)) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM);
  if (sdk >= CE_SDK_CONTENT_TYPES && strcmp(type, "video/mp4") != 0 && strcmp(type, "image/jpeg") != 0 &&
      strcmp(type, "image/png") != 0 && strcmp(type, "image/gif") != 0)
    CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALID_CONTENT_TYPE);
  const char *subtype = strrchr(type, '/');
  if (!subtype || strlen(subtype + 1) < 2) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM);
  char title[258];
  memcpy(title, ctx->mem_base + param + CE_PARAM_TITLE, 257);
  title[257] = '\0';

  char dir[1024], name[160], host[1200];
  if (ps4_vfs_host_data_path("Exported", dir, sizeof(dir)) != 0 || ps4_vfs_host_mkdir_p(dir) != 0)
    CE_RET(ORBIS_CONTENT_EXPORT_ERROR_STORAGE);
  FILE *f = NULL;
  for (int n = 0; !f && n < 1000; n++) { // a new file: an earlier export keeps its name
    ce_file_name(title, subtype + 1, name, sizeof(name), n);
    snprintf(host, sizeof(host), "%s/%s", dir, name);
    f = fopen(host, "wbx");
    if (!f && errno != EEXIST) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_CANCELED);
  }
  if (!f) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_STORAGE);
  uint64_t written = 0;
  int32_t rc = ce_pull(ctx, callback, user_data, modern, f, &written);
  if (fclose(f) != 0 && rc == 0) rc = (int32_t)ORBIS_CONTENT_EXPORT_ERROR_STORAGE;
  if (rc == 0 && written != length) rc = (int32_t)ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM;
  if (rc != 0) {
    remove(host);
    fprintf(stderr, "[content-export] %s: not exported (%#x, %llu of %llu bytes)\n", name, (unsigned)rc,
            (unsigned long long)written, (unsigned long long)length);
    CE_RET(rc);
  }
  fprintf(stderr, "[content-export] exported %llu bytes to %s\n", (unsigned long long)written, host);
  if (path) {
    char guest[CE_PATH_MAX + 1] = {0};
    snprintf(guest, sizeof(guest), CE_GUEST_DIR "/%s", name);
    const uint64_t n = path_size < CE_PATH_MAX ? path_size : CE_PATH_MAX;
    if (!ce_guest_range(ctx, path, n)) CE_RET(ORBIS_CONTENT_EXPORT_ERROR_INVALDPARAM);
    memcpy(ctx->mem_base + path, guest, n);
  }
  CE_RET(ORBIS_OK);
}
