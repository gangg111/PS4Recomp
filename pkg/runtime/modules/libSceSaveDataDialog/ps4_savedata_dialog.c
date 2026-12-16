// libSceSaveDataDialog: the system save data dialog (save slot list, system /
// user messages, error codes, progress bar).
//
// Struct layouts, button/result semantics and system message texts follow
// shadPS4 (core/libraries/save_data/dialog, GPL-2.0-or-later). The dialog is
// shown in a host window (ps4_savedata_dialog_ui_show: AppKit alerts and panels
// on macOS, an activity panel on Android) while it stays RUNNING, so the game
// keeps rendering and polling sceSaveDataDialogUpdateStatus as on the console.
// When no window can be shown (PS4_RECOMP_HEADLESS, PS4_SAVEDATA_DIALOG=auto, a
// macOS run without a terminal or app bundle, Android before the activity exists)
// the dialog is answered automatically; PS4_SAVEDATA_DIALOG=ui forces the window
// and PS4_SAVEDATA_DIALOG_PICK=first|new|latest|<dirName> selects the automatic
// list answer (default: see sdd_auto_pick); a comma-separated sequence answers the
// lists in the order they open (the last choice repeats), e.g. "new,gameUser0" for a
// game that offers a save list before its load list.
//
// The common dialog rules follow shadPS4 savedatadialog.cpp: Initialize needs
// sceCommonDialogInitialize and takes the common dialog slot (BUSY while another dialog holds
// it), Terminate closes a running dialog and frees the slot, Close / ProgressBarInc /
// ProgressBarSetValue need a RUNNING dialog. Dialogs that stay up until the game closes them
// (progress bar, "Saving..." message, user message without buttons) have no button; the
// progress bar mode adds a bar fed by the ProgressBar calls (percent).
#include "ps4_savedata_dialog.h"
#include "ps4_common_dialog.h"
#include "ps4_savedata.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int ps4_host_choose_language(void); // libSceSystemService/ps4_settings.c

#define SDD_MAX_ITEMS 256

// Guest structures (PS4 SysV layout).
typedef struct SddItems {
    int32_t userId;
    int32_t _pad0;
    uint64_t titleId;         // const OrbisSaveDataTitleId*
    uint64_t dirName;         // const OrbisSaveDataDirName* (array)
    uint32_t dirNameNum;
    int32_t _pad1;
    uint64_t newItem;         // const SaveDialogNewItem*
    uint32_t focusPos;
    int32_t _pad2;
    uint64_t focusPosDirName; // const OrbisSaveDataDirName*
    uint32_t itemStyle;
    uint8_t _reserved[32];
} SddItems;

typedef struct SddNewItem {
    uint64_t title;           // const char*
    uint64_t iconBuf;
    uint64_t iconSize;
    uint8_t _reserved[32];
} SddNewItem;

typedef struct SddUserMsg {
    uint32_t buttonType;
    uint32_t msgType;
    uint64_t msg;             // const char*
    uint8_t _reserved[32];
} SddUserMsg;

typedef struct SddSystemMsg {
    uint32_t msgType;
    int32_t _pad0;
    uint64_t value;
    uint8_t _reserved[32];
} SddSystemMsg;

typedef struct SddProgressBar {
    uint32_t barType;
    int32_t _pad0;
    uint64_t msg;             // const char*
    uint32_t sysMsgType;
    uint8_t _reserved[28];
} SddProgressBar;

enum { SDD_FOCUS_LISTHEAD = 0, SDD_FOCUS_LISTTAIL = 1, SDD_FOCUS_DATAHEAD = 2,
       SDD_FOCUS_DATATAIL = 3, SDD_FOCUS_DATALATEST = 4, SDD_FOCUS_DATAOLDEST = 5,
       SDD_FOCUS_DIRNAME = 6 };
enum { SDD_BUTTON_INVALID = 0, SDD_BUTTON_OK = 1, SDD_BUTTON_YES = 1, SDD_BUTTON_NO = 2 };
enum { SDD_BTN_OK = 0, SDD_BTN_YESNO = 1, SDD_BTN_NONE = 2, SDD_BTN_OKCANCEL = 3 };
enum { SDD_PROGRESS_SYS_INVALID = 0, SDD_PROGRESS_SYS_PROGRESS = 1, SDD_PROGRESS_SYS_RESTORE = 2 };
#define SDD_PROGRESS_BAR_TARGET_DEFAULT 0u
enum { SDD_SYS_NODATA = 1, SDD_SYS_CONFIRM = 2, SDD_SYS_OVERWRITE = 3, SDD_SYS_NOSPACE = 4,
       SDD_SYS_PROGRESS = 5, SDD_SYS_FILE_CORRUPTED = 6, SDD_SYS_FINISHED = 7,
       SDD_SYS_NOSPACE_CONTINUABLE = 8, SDD_SYS_CORRUPTED_AND_DELETED = 10,
       SDD_SYS_CORRUPTED_AND_CREATED = 11, SDD_SYS_CORRUPTED_AND_RESTORE = 13,
       SDD_SYS_TOTAL_SIZE_EXCEEDED = 14 };

#define SDD_SDK_450 0x4500000u // SDK 4.50: NO / plain OK stop mapping to USER_CANCELED

static pthread_mutex_t g_sdd_mutex = PTHREAD_MUTEX_INITIALIZER;
static OrbisCommonDialogStatus g_sdd_status = ORBIS_COMMON_DIALOG_STATUS_NONE;
static OrbisSaveDataDialogParam g_sdd_param;
static OrbisSaveDataDialogResult g_sdd_result;
static SddSpec g_sdd_spec;
static uint32_t g_sdd_generation; // the dialog serial, bumped on every Open/Close/Terminate
static bool g_sdd_ui;             // the running dialog is shown in a window
static char g_sdd_sel_dir[SDD_DIRNAME_SIZE];
static bool g_sdd_sel_has_param;
static Ps4SaveDataParam g_sdd_sel_param;
static uint32_t g_sdd_sdk_version;

static bool sdd_russian(void) { return ps4_host_choose_language() == 8; }
#define TR(en, ru) (sdd_russian() ? ru : en)

// PS4_SAVEDATA_DIALOG=auto, or a headless run without PS4_SAVEDATA_DIALOG=ui, answers every
// dialog automatically; otherwise the window decides whether it can be shown.
static bool sdd_auto_forced(void) {
    const char *e = getenv("PS4_SAVEDATA_DIALOG");
    if (e && strcmp(e, "ui") == 0) return false;
    if (e && strcmp(e, "auto") == 0) return true;
    return getenv("PS4_RECOMP_HEADLESS") != NULL;
}

static void sdd_spec_free(SddSpec *s) {
    free(s->entries);
    free(s->msg);
    memset(s, 0, sizeof(*s));
}

static void *sdd_guest(const GuestContext *ctx, uint64_t gaddr, size_t bytes) {
    if (!ctx || !ctx->mem_base || gaddr == 0) return NULL;
    if (gaddr >= (uintptr_t)ctx->mem_base && gaddr - (uintptr_t)ctx->mem_base + bytes <= ctx->mem_size)
        return (void *)gaddr;
    if (gaddr < ctx->mem_size && bytes <= ctx->mem_size - gaddr) return ctx->mem_base + gaddr;
    return NULL;
}

static char *sdd_guest_strdup(const GuestContext *ctx, uint64_t gaddr, size_t max) {
    const char *s = (const char *)sdd_guest(ctx, gaddr, 1);
    if (!s) return NULL;
    size_t n = strnlen(s, max);
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

static uint32_t sdd_read_sdk_version(const GuestContext *ctx) {
    if (!ctx) return 0;
    uint64_t pp = ctx->proc_param_addr;
    if (!pp && ctx->process_ctx) pp = ctx->process_ctx->proc_param_addr;
    // SceProcParam: u64 size; u32 magic; u32 entryCount; u64 sdkVersion; ...
    const uint8_t *p = (const uint8_t *)sdd_guest(ctx, pp, 0x18);
    if (!p || *(const uint64_t *)p < 0x18) return 0;
    return *(const uint32_t *)(p + 0x10);
}

// Builds the host-side description of the dialog from the guest parameters.
static void sdd_build_spec(const GuestContext *ctx, const OrbisSaveDataDialogParam *param, SddSpec *s) {
    memset(s, 0, sizeof(*s));
    s->mode = param->mode;
    s->type = param->dispType;
    s->first_save = -1;
    s->back_enabled = true;
    const uint32_t *opt = (const uint32_t *)sdd_guest(ctx, (uint64_t)param->optionParam, 4);
    if (opt) s->back_enabled = (*opt == 0); // OptionBack: ENABLE = 0, DISABLE = 1

    const SddItems *items = (const SddItems *)sdd_guest(ctx, (uint64_t)param->items, sizeof(SddItems));
    if (items) {
        uint32_t n = items->dirNameNum < SDD_MAX_ITEMS ? items->dirNameNum : SDD_MAX_ITEMS;
        const char *names = (const char *)sdd_guest(ctx, items->dirName, (size_t)n * SDD_DIRNAME_SIZE);
        if (!names) n = 0;
        const SddNewItem *nitem = (const SddNewItem *)sdd_guest(ctx, items->newItem, sizeof(SddNewItem));
        bool with_new = nitem && s->type == ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE;
        s->entries = (SddEntry *)calloc((size_t)n + 1, sizeof(SddEntry));
        if (s->entries) {
            if (with_new) {
                SddEntry *e = &s->entries[s->entry_count++];
                e->is_new = true;
                char *title = sdd_guest_strdup(ctx, nitem->title, sizeof(e->param.title) - 1);
                if (title) {
                    snprintf(e->param.title, sizeof(e->param.title), "%s", title);
                    free(title);
                }
            }
            for (uint32_t i = 0; i < n; i++) {
                char dir[SDD_DIRNAME_SIZE] = {0};
                memcpy(dir, names + (size_t)i * SDD_DIRNAME_SIZE, SDD_DIRNAME_SIZE - 1);
                if (!dir[0]) continue;
                SddEntry *e = &s->entries[s->entry_count];
                // Like the console, list only directories that exist.
                if (!ps4_savedata_read_dir_info(items->userId, dir, &e->param, &e->bytes)) continue;
                snprintf(e->dir, sizeof(e->dir), "%s", dir);
                if (s->first_save < 0) s->first_save = s->entry_count;
                s->entry_count++;
            }
        }
        // Initial focus.
        s->focus_pos = items->focusPos;
        int last = s->entry_count - 1;
        switch (items->focusPos) {
        case SDD_FOCUS_LISTTAIL: s->focus = last; break;
        case SDD_FOCUS_DATAHEAD: s->focus = s->first_save; break;
        case SDD_FOCUS_DATATAIL: s->focus = s->first_save >= 0 ? last : -1; break;
        case SDD_FOCUS_DATALATEST:
        case SDD_FOCUS_DATAOLDEST: {
            int best = -1;
            for (int i = 0; i < s->entry_count; i++) {
                if (s->entries[i].is_new) continue;
                int64_t t = s->entries[i].param.mtime;
                if (best < 0 || (items->focusPos == SDD_FOCUS_DATALATEST ? t > s->entries[best].param.mtime
                                                                         : t < s->entries[best].param.mtime))
                    best = i;
            }
            s->focus = best;
            break;
        }
        case SDD_FOCUS_DIRNAME: {
            s->focus = -1;
            const char *fd = (const char *)sdd_guest(ctx, items->focusPosDirName, SDD_DIRNAME_SIZE);
            for (int i = 0; fd && i < s->entry_count; i++) {
                if (strncmp(s->entries[i].dir, fd, SDD_DIRNAME_SIZE - 1) == 0) s->focus = i;
            }
            break;
        }
        default: s->focus = 0; break;
        }
        if (s->focus < 0 || s->focus >= s->entry_count) s->focus = 0;
    }

    const SddSystemMsg *sys = (const SddSystemMsg *)sdd_guest(ctx, (uint64_t)param->sysMsgParam, sizeof(SddSystemMsg));
    if (sys) {
        s->sys_type = sys->msgType;
        s->sys_value = sys->value;
    }
    const SddUserMsg *user = (const SddUserMsg *)sdd_guest(ctx, (uint64_t)param->userMsgParam, sizeof(SddUserMsg));
    if (user) {
        s->user_btn = user->buttonType;
        s->msg = sdd_guest_strdup(ctx, user->msg, 4096);
    }
    const uint32_t *err = (const uint32_t *)sdd_guest(ctx, (uint64_t)param->errorCodeParam, 4);
    if (err) s->error_code = *err;
    const SddProgressBar *bar = (const SddProgressBar *)sdd_guest(ctx, (uint64_t)param->progressBarParam, sizeof(SddProgressBar));
    if (bar && !s->msg) {
        s->msg = sdd_guest_strdup(ctx, bar->msg, 4096);
        s->bar_sys_type = bar->sysMsgType;
    }
}

// True when the dialog has no confirming button and stays up until the game closes it
// (progress bar, "Saving..." system message, user message without buttons).
bool ps4_savedata_dialog_waits_for_close(const SddSpec *s) {
    switch (s->mode) {
    case ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR: return true;
    case ORBIS_SAVE_DATA_DIALOG_MODE_SYSTEM_MSG: return s->sys_type == SDD_SYS_PROGRESS;
    case ORBIS_SAVE_DATA_DIALOG_MODE_USER_MSG: return s->user_btn == SDD_BTN_NONE;
    default: return false;
    }
}

// System messages whose OK button reports USER_CANCELED before SDK 4.50.
static bool sdd_sys_returns_cancel(uint32_t t) {
    return t == SDD_SYS_NODATA || t == SDD_SYS_NOSPACE || t == SDD_SYS_FILE_CORRUPTED ||
           t == SDD_SYS_FINISHED || t == SDD_SYS_NOSPACE_CONTINUABLE;
}

static bool sdd_old_sdk(void) { return g_sdd_sdk_version != 0 && g_sdd_sdk_version < SDD_SDK_450; }

// Completes the running dialog (caller holds g_sdd_mutex).
static void sdd_finish_locked(OrbisCommonDialogResult r, int32_t button, int sel) {
    g_sdd_result.mode = g_sdd_spec.mode;
    g_sdd_result.result = r;
    g_sdd_result.buttonId = button;
    memset(g_sdd_sel_dir, 0, sizeof(g_sdd_sel_dir));
    g_sdd_sel_has_param = false;
    if (sel >= 0 && sel < g_sdd_spec.entry_count) {
        const SddEntry *e = &g_sdd_spec.entries[sel];
        snprintf(g_sdd_sel_dir, sizeof(g_sdd_sel_dir), "%s", e->dir);
        if (!e->is_new) {
            g_sdd_sel_param = e->param;
            g_sdd_sel_has_param = true;
        }
    }
    g_sdd_status = ORBIS_COMMON_DIALOG_STATUS_FINISHED;
    fprintf(stderr, "[ps4-savedata-dialog] finished: mode=%d result=%d button=%d dir='%s'\n",
            (int)g_sdd_result.mode, (int)r, (int)button, g_sdd_sel_dir);
}

// Answer of the affirmative (first) button, the second button or cancel, for every
// mode except LIST.
static void sdd_answer_locked(bool affirmative, bool cancel) {
    const SddSpec *s = &g_sdd_spec;
    int sel = s->first_save >= 0 ? s->first_save : -1; // non-list modes report the listed save
    if (cancel) {
        sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
        return;
    }
    bool old = sdd_old_sdk();
    switch (s->mode) {
    case ORBIS_SAVE_DATA_DIALOG_MODE_SYSTEM_MSG:
        if (affirmative) {
            if (sdd_sys_returns_cancel(s->sys_type) && old)
                sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
            else
                sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_YES, sel);
        } else if (old) {
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
        } else {
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_NO, sel);
        }
        break;
    case ORBIS_SAVE_DATA_DIALOG_MODE_USER_MSG:
        if (s->user_btn == SDD_BTN_YESNO) {
            if (affirmative) sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_YES, sel);
            else if (old) sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
            else sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_NO, sel);
        } else if (s->user_btn == SDD_BTN_OK && old) {
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
        } else {
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_OK, sel);
        }
        break;
    case ORBIS_SAVE_DATA_DIALOG_MODE_ERROR_CODE:
        if (old) sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, sel);
        else sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_OK, sel);
        break;
    default:
        sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_OK, sel);
        break;
    }
}

static uint32_t g_sdd_lists_answered; // automatically answered list dialogs (index into the PICK sequence)

// Copies the PICK choice for the list dialog number `index` (0-based) into out ("" = none).
// Every automatically answered list consumes one entry, an empty list (no saves, answered
// with a cancel) too. Entries are taken verbatim: no whitespace is trimmed, so "new, x" names
// the directory " x"; an empty entry ("new,,x") means the default answer.
static void sdd_pick_choice(uint32_t index, char *out, size_t out_size) {
    out[0] = '\0';
    const char *seq = getenv("PS4_SAVEDATA_DIALOG_PICK");
    if (!seq) return;
    const char *item = seq;
    for (uint32_t i = 0; i < index; i++) {
        const char *comma = strchr(item, ',');
        if (!comma) break; // past the end: the last choice repeats
        item = comma + 1;
    }
    size_t n = strcspn(item, ",");
    if (n >= out_size) n = out_size - 1;
    memcpy(out, item, n);
    out[n] = '\0';
}

// Automatic list answer for non-interactive runs. Without PS4_SAVEDATA_DIALOG_PICK it
// never destroys existing data: a save list takes the "new saved data" item when offered
// (else the first save), a load list the save the game focused (what X confirms on the
// console, e.g. the latest save for FOCUS_DATALATEST), and a delete list is canceled.
static int sdd_auto_pick(const SddSpec *s) {
    char choice[SDD_DIRNAME_SIZE + 8];
    sdd_pick_choice(g_sdd_lists_answered++, choice, sizeof(choice));
    if (s->entry_count == 0) return -1;
    const char *pick = choice;
    if (!*pick) {
        if (s->type == ORBIS_SAVE_DATA_DIALOG_TYPE_DELETE) return -1;
        if (s->type == ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE && s->entries[0].is_new) return 0;
        if (s->type == ORBIS_SAVE_DATA_DIALOG_TYPE_LOAD && !s->entries[s->focus].is_new) return s->focus;
        return s->first_save >= 0 ? s->first_save : 0;
    }
    if (strcmp(pick, "new") == 0) {
        return s->entries[0].is_new ? 0 : s->first_save;
    }
    if (strcmp(pick, "latest") == 0) {
        int best = -1;
        for (int i = 0; i < s->entry_count; i++) {
            if (!s->entries[i].is_new && (best < 0 || s->entries[i].param.mtime > s->entries[best].param.mtime))
                best = i;
        }
        return best >= 0 ? best : 0;
    }
    if (strcmp(pick, "first") != 0) {
        for (int i = 0; i < s->entry_count; i++) {
            if (strcmp(s->entries[i].dir, pick) == 0) return i;
        }
    }
    return s->first_save >= 0 ? s->first_save : 0;
}

//----------------------------------------------------------------------------
// What the window shows, and the answers it reports
//----------------------------------------------------------------------------

// A size in the units of a file manager (decimal: 1 KB = 1000 bytes).
static void sdd_size_string(uint64_t bytes, char *out, size_t out_size) {
    if (bytes < 1000) {
        snprintf(out, out_size, "%llu bytes", (unsigned long long)bytes);
        return;
    }
    static const char *const units[] = {"KB", "MB", "GB", "TB"};
    double v = (double)bytes / 1000.0;
    int u = 0;
    while (v >= 1000.0 && u < 3) {
        v /= 1000.0;
        u++;
    }
    snprintf(out, out_size, v < 10.0 ? "%.1f %s" : "%.0f %s", v, units[u]);
}

void ps4_savedata_dialog_entry_label(const SddEntry *e, char *out, size_t out_size) {
    if (e->is_new) {
        snprintf(out, out_size, "+ %s", e->param.title[0] ? e->param.title : TR("New saved data", "Новое сохранение"));
        return;
    }
    const char *title = e->param.subTitle[0] ? e->param.subTitle : e->param.title[0] ? e->param.title : e->dir;
    snprintf(out, out_size, "%s", title);
    size_t n = strlen(out);
    // The detail lines, joined.
    const char *d = e->param.detail;
    const size_t dlen = strnlen(d, sizeof(e->param.detail));
    bool line_start = true, first_line = true;
    for (size_t i = 0; i < dlen && n + 8 < out_size; i++) {
        if (d[i] == '\n' || d[i] == '\r') {
            line_start = true;
            continue;
        }
        if (line_start) {
            snprintf(out + n, out_size - n, "%s", first_line ? "  ·  " : " · ");
            n = strlen(out);
            line_start = first_line = false;
        }
        if (n + 1 < out_size) {
            out[n++] = d[i];
            out[n] = '\0';
        }
    }
    char date[32] = "";
    const time_t t = (time_t)e->param.mtime;
    struct tm tm;
    if (localtime_r(&t, &tm)) strftime(date, sizeof(date), "%d.%m.%Y %H:%M", &tm);
    char size[32];
    sdd_size_string(e->bytes, size, sizeof(size));
    if (n < out_size) snprintf(out + n, out_size - n, "  ·  %s, %s", date, size);
}

// The text of a system message; *yesno: Yes/No buttons, *show_cancel: a Cancel button.
static void sdd_system_text(const SddSpec *s, char *out, size_t out_size, bool *yesno, bool *show_cancel) {
    *yesno = false;
    *show_cancel = false;
    const OrbisSaveDataDialogType t = s->type;
#define M(save, load, del) (t == ORBIS_SAVE_DATA_DIALOG_TYPE_LOAD ? (load) : t == ORBIS_SAVE_DATA_DIALOG_TYPE_DELETE ? (del) : (save))
    const char *text = NULL;
    switch (s->sys_type) {
    case SDD_SYS_NODATA: text = TR("There is no saved data.", "Нет сохраненных данных."); break;
    case SDD_SYS_PROGRESS:
        text = M(TR("Saving...", "Сохранение..."), TR("Loading...", "Загрузка..."), TR("Deleting...", "Удаление..."));
        break;
    case SDD_SYS_CONFIRM:
        *yesno = true;
        text = M(TR("Do you want to save?", "Сохранить?"),
                 TR("Do you want to load this saved data?", "Загрузить эти сохраненные данные?"),
                 TR("Do you want to delete this saved data?", "Удалить эти сохраненные данные?"));
        break;
    case SDD_SYS_OVERWRITE:
        *yesno = true;
        text = TR("Do you want to overwrite the existing saved data?", "Перезаписать существующие сохраненные данные?");
        break;
    case SDD_SYS_NOSPACE:
    case SDD_SYS_NOSPACE_CONTINUABLE: {
        char need[32];
        sdd_size_string(s->sys_value * 32768ULL, need, sizeof(need));
        snprintf(out, out_size,
                 TR("There is not enough space to save the data. %s of free space is required.",
                    "Недостаточно места для сохранения. Требуется свободного места: %s."),
                 need);
        return;
    }
    case SDD_SYS_FILE_CORRUPTED: text = TR("The saved data is corrupted.", "Сохраненные данные повреждены."); break;
    case SDD_SYS_FINISHED:
        text = M(TR("Saved successfully.", "Сохранение завершено."), TR("Loading complete.", "Загрузка завершена."),
                 TR("Deletion complete.", "Удаление завершено."));
        break;
    case SDD_SYS_CORRUPTED_AND_DELETED:
        *show_cancel = s->back_enabled;
        text = TR("The saved data is corrupted and will be deleted.", "Сохраненные данные повреждены и будут удалены.");
        break;
    case SDD_SYS_CORRUPTED_AND_CREATED:
        *show_cancel = s->back_enabled;
        text = TR("The saved data is corrupted. It will be deleted and new saved data will be created.",
                  "Сохраненные данные повреждены. Они будут удалены, и будут созданы новые.");
        break;
    case SDD_SYS_CORRUPTED_AND_RESTORE:
        *show_cancel = s->back_enabled;
        text = TR("The saved data is corrupted. The data backed up by the system will be restored.",
                  "Сохраненные данные повреждены. Будет восстановлена резервная копия.");
        break;
    case SDD_SYS_TOTAL_SIZE_EXCEEDED:
        text = TR("Cannot create more saved data.", "Невозможно создать больше сохраненных данных.");
        break;
    default: snprintf(out, out_size, "(system message %u)", s->sys_type); return;
    }
#undef M
    snprintf(out, out_size, "%s", text);
}

// Text of a progress bar dialog: its message, else the system message it asks for (shadPS4
// ProgressBarState).
static void sdd_progress_text(const SddSpec *s, char *out, size_t out_size) {
    if (s->msg) {
        snprintf(out, out_size, "%s", s->msg);
        return;
    }
    switch (s->bar_sys_type) {
    case SDD_PROGRESS_SYS_PROGRESS: {
        bool yesno, show_cancel;
        SddSpec sys = *s;
        sys.sys_type = SDD_SYS_PROGRESS;
        sdd_system_text(&sys, out, out_size, &yesno, &show_cancel);
        return;
    }
    case SDD_PROGRESS_SYS_RESTORE:
        snprintf(out, out_size, "%s", TR("Restoring saved data...", "Восстановление сохраненных данных..."));
        return;
    default: out[0] = '\0'; return;
    }
}

void ps4_savedata_dialog_describe(const SddSpec *s, SddContent *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->title, sizeof(c->title), "%s", TR("Saved Data", "Сохраненные данные"));
    // The save a message is about: the listed one, else the only entry.
    const int item = s->first_save >= 0 ? s->first_save : (s->entry_count > 0 ? 0 : -1);
    if (s->mode != ORBIS_SAVE_DATA_DIALOG_MODE_LIST && item >= 0)
        ps4_savedata_dialog_entry_label(&s->entries[item], c->info, sizeof(c->info));
    bool yesno = false, show_cancel = false;

    if (ps4_savedata_dialog_waits_for_close(s)) { // no button: the game closes it
        if (s->mode == ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR) {
            c->with_bar = true;
            sdd_progress_text(s, c->text, sizeof(c->text));
        } else if (s->mode == ORBIS_SAVE_DATA_DIALOG_MODE_SYSTEM_MSG) {
            sdd_system_text(s, c->text, sizeof(c->text), &yesno, &show_cancel);
        } else {
            snprintf(c->text, sizeof(c->text), "%s", s->msg ? s->msg : "");
        }
        return;
    }

    switch (s->mode) {
    case ORBIS_SAVE_DATA_DIALOG_MODE_LIST: {
        const OrbisSaveDataDialogType t = s->type;
        snprintf(c->title, sizeof(c->title), "%s",
                 t == ORBIS_SAVE_DATA_DIALOG_TYPE_LOAD     ? TR("Load Game", "Загрузка игры")
                 : t == ORBIS_SAVE_DATA_DIALOG_TYPE_DELETE ? TR("Delete Saved Data", "Удаление сохранений")
                                                           : TR("Save Game", "Сохранение игры"));
        if (s->entry_count == 0) {
            snprintf(c->text, sizeof(c->text), "%s", TR("There is no saved data.", "Нет сохраненных данных."));
            c->buttons[c->button_count++] = TR("Back", "Назад");
            break;
        }
        c->list = true;
        snprintf(c->text, sizeof(c->text), "%s", TR("Choose saved data:", "Выберите сохранение:"));
        c->buttons[c->button_count++] = t == ORBIS_SAVE_DATA_DIALOG_TYPE_LOAD     ? TR("Load", "Загрузить")
                                        : t == ORBIS_SAVE_DATA_DIALOG_TYPE_DELETE ? TR("Delete", "Удалить")
                                                                                  : TR("Save", "Сохранить");
        if (s->back_enabled) {
            c->buttons[c->button_count++] = TR("Back", "Назад");
            c->second_cancels = true;
        }
        break;
    }
    case ORBIS_SAVE_DATA_DIALOG_MODE_SYSTEM_MSG:
        sdd_system_text(s, c->text, sizeof(c->text), &yesno, &show_cancel);
        c->buttons[c->button_count++] = yesno ? TR("Yes", "Да") : "OK";
        if (yesno) {
            c->buttons[c->button_count++] = TR("No", "Нет");
        } else if (show_cancel) {
            c->buttons[c->button_count++] = TR("Cancel", "Отмена");
            c->second_cancels = true;
        }
        break;
    case ORBIS_SAVE_DATA_DIALOG_MODE_USER_MSG:
        snprintf(c->text, sizeof(c->text), "%s", s->msg ? s->msg : "");
        if (s->user_btn == SDD_BTN_YESNO) {
            c->buttons[c->button_count++] = TR("Yes", "Да");
            c->buttons[c->button_count++] = TR("No", "Нет");
        } else {
            c->buttons[c->button_count++] = "OK";
            if (s->user_btn == SDD_BTN_OKCANCEL) {
                c->buttons[c->button_count++] = TR("Cancel", "Отмена");
                c->second_cancels = true;
            }
        }
        break;
    case ORBIS_SAVE_DATA_DIALOG_MODE_ERROR_CODE:
        if (s->error_code == 0x809F0008u) {
            snprintf(c->text, sizeof(c->text), "%s", TR("There is no saved data.", "Нет сохраненных данных."));
        } else if (s->error_code == 0x809F000Fu) {
            snprintf(c->text, sizeof(c->text), "%s", TR("The saved data is corrupted.", "Сохраненные данные повреждены."));
        } else {
            snprintf(c->text, sizeof(c->text), TR("An error has occurred. (%08X)", "Произошла ошибка. (%08X)"),
                     s->error_code);
        }
        c->buttons[c->button_count++] = "OK";
        break;
    default:
        c->buttons[c->button_count++] = "OK";
        break;
    }
}

void ps4_savedata_dialog_choose(uint32_t serial, int index) {
    pthread_mutex_lock(&g_sdd_mutex);
    if (serial == g_sdd_generation && g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_RUNNING &&
        g_sdd_spec.mode == ORBIS_SAVE_DATA_DIALOG_MODE_LIST) {
        if (index >= 0 && index < g_sdd_spec.entry_count)
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_INVALID, index);
        else
            sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, -1);
    }
    pthread_mutex_unlock(&g_sdd_mutex);
}

void ps4_savedata_dialog_answer(uint32_t serial, bool affirmative, bool cancel) {
    pthread_mutex_lock(&g_sdd_mutex);
    if (serial == g_sdd_generation && g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_RUNNING &&
        g_sdd_spec.mode != ORBIS_SAVE_DATA_DIALOG_MODE_LIST) {
        sdd_answer_locked(affirmative, cancel);
    }
    pthread_mutex_unlock(&g_sdd_mutex);
}

//----------------------------------------------------------------------------
// API
//----------------------------------------------------------------------------

int32_t sceSaveDataDialogInitialize(void) {
    if (!ps4_common_dialog_system_initialized()) return ORBIS_COMMON_DIALOG_ERROR_NOT_SYSTEM_INITIALIZED;
    pthread_mutex_lock(&g_sdd_mutex);
    int32_t rc = 0;
    if (g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_NONE) {
        rc = ORBIS_COMMON_DIALOG_ERROR_ALREADY_INITIALIZED;
    } else if (!ps4_common_dialog_acquire()) {
        rc = ORBIS_COMMON_DIALOG_ERROR_BUSY;
    } else {
        g_sdd_status = ORBIS_COMMON_DIALOG_STATUS_INITIALIZED;
        memset(&g_sdd_result, 0, sizeof(g_sdd_result));
        memset(&g_sdd_param, 0, sizeof(g_sdd_param));
    }
    pthread_mutex_unlock(&g_sdd_mutex);
    return rc;
}

static int32_t sdd_open(const GuestContext *ctx, const OrbisSaveDataDialogParam *param) {
    pthread_mutex_lock(&g_sdd_mutex);
    const bool openable = g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_INITIALIZED ||
                          g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_FINISHED;
    pthread_mutex_unlock(&g_sdd_mutex);
    if (!openable) {
        return ORBIS_COMMON_DIALOG_ERROR_INVALID_STATE;
    }
    if (!param) {
        return ORBIS_COMMON_DIALOG_ERROR_ARG_NULL;
    }
    if (param->mode < ORBIS_SAVE_DATA_DIALOG_MODE_LIST || param->mode > ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR) {
        return ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID;
    }
    SddSpec spec;
    sdd_build_spec(ctx, param, &spec);

    pthread_mutex_lock(&g_sdd_mutex);
    if (g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_INITIALIZED &&
        g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_FINISHED) {
        pthread_mutex_unlock(&g_sdd_mutex);
        sdd_spec_free(&spec);
        return ORBIS_COMMON_DIALOG_ERROR_INVALID_STATE;
    }
    if (!g_sdd_sdk_version) g_sdd_sdk_version = sdd_read_sdk_version(ctx);
    sdd_spec_free(&g_sdd_spec);
    g_sdd_spec = spec;
    g_sdd_param = *param;
    memset(&g_sdd_result, 0, sizeof(g_sdd_result));
    g_sdd_result.mode = param->mode;
    memset(g_sdd_sel_dir, 0, sizeof(g_sdd_sel_dir));
    g_sdd_sel_has_param = false;
    g_sdd_status = ORBIS_COMMON_DIALOG_STATUS_RUNNING;
    const uint32_t gen = ++g_sdd_generation;
    const bool until_close = ps4_savedata_dialog_waits_for_close(&spec);
    g_sdd_ui = !sdd_auto_forced() && ps4_savedata_dialog_ui_show(&g_sdd_spec, gen);
    const bool ui = g_sdd_ui;

    fprintf(stderr, "[ps4-savedata-dialog] Open: mode=%d dispType=%d entries=%d focus=%d(pos %u) sys=%u user_btn=%u err=0x%x sdk=0x%x %s\n",
            (int)param->mode, (int)param->dispType, spec.entry_count, spec.focus, spec.focus_pos, spec.sys_type, spec.user_btn,
            spec.error_code, g_sdd_sdk_version, until_close ? (ui ? "(panel until close)" : "(until close)") : ui ? "(ui)" : "(auto)");
    if (spec.msg) {
        // The question an automatic answer replies to, on one line.
        fprintf(stderr, "[ps4-savedata-dialog]   msg: \"");
        for (const char *c = spec.msg; *c; c++) fputc(*c == '\n' || *c == '\r' ? ' ' : *c, stderr);
        fprintf(stderr, "\"\n");
    }
    for (int i = 0; i < spec.entry_count; i++) {
        fprintf(stderr, "[ps4-savedata-dialog]   [%d] %s '%s' | %s | %s\n", i,
                spec.entries[i].is_new ? "new" : "dir", spec.entries[i].dir,
                spec.entries[i].is_new ? spec.entries[i].param.title : spec.entries[i].param.subTitle,
                spec.entries[i].param.detail);
    }
    pthread_mutex_unlock(&g_sdd_mutex);
    return 0;
}

int32_t sceSaveDataDialogOpen(const OrbisSaveDataDialogParam *param) {
    return sdd_open(NULL, param);
}

OrbisCommonDialogStatus sceSaveDataDialogGetStatus(void) {
    pthread_mutex_lock(&g_sdd_mutex);
    OrbisCommonDialogStatus st = g_sdd_status;
    pthread_mutex_unlock(&g_sdd_mutex);
    return st;
}

OrbisCommonDialogStatus sceSaveDataDialogUpdateStatus(void) {
    pthread_mutex_lock(&g_sdd_mutex);
    if (g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_RUNNING && !ps4_savedata_dialog_waits_for_close(&g_sdd_spec) &&
        !g_sdd_ui) {
        // Automatic answer: the picked list entry, or the affirmative button.
        if (g_sdd_spec.mode == ORBIS_SAVE_DATA_DIALOG_MODE_LIST) {
            int sel = sdd_auto_pick(&g_sdd_spec);
            if (sel >= 0)
                sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_INVALID, sel);
            else
                sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED, SDD_BUTTON_INVALID, -1);
        } else {
            sdd_answer_locked(true, false);
        }
    }
    OrbisCommonDialogStatus st = g_sdd_status;
    pthread_mutex_unlock(&g_sdd_mutex);
    return st;
}

static int32_t sdd_get_result(const GuestContext *ctx, OrbisSaveDataDialogResult *result) {
    pthread_mutex_lock(&g_sdd_mutex);
    if (g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_FINISHED) {
        pthread_mutex_unlock(&g_sdd_mutex);
        return ORBIS_COMMON_DIALOG_ERROR_NOT_FINISHED;
    }
    if (!result) {
        pthread_mutex_unlock(&g_sdd_mutex);
        return ORBIS_COMMON_DIALOG_ERROR_ARG_NULL;
    }
    // dirName/param are guest pointers to caller-owned buffers: write through them,
    // never replace them.
    result->mode = g_sdd_result.mode;
    result->result = g_sdd_result.result;
    result->buttonId = g_sdd_result.buttonId;
    result->userData = g_sdd_param.userData;
    if (ctx) {
        char *dir = (char *)sdd_guest(ctx, (uint64_t)result->dirName, SDD_DIRNAME_SIZE);
        // The list reports the chosen entry ("" = new saved data / canceled); other modes
        // report the save they were opened for, when there was one.
        if (dir && (g_sdd_result.mode == ORBIS_SAVE_DATA_DIALOG_MODE_LIST || g_sdd_sel_dir[0])) {
            memcpy(dir, g_sdd_sel_dir, SDD_DIRNAME_SIZE);
        }
        Ps4SaveDataParam *p = (Ps4SaveDataParam *)sdd_guest(ctx, (uint64_t)result->param, sizeof(Ps4SaveDataParam));
        if (p && g_sdd_sel_has_param) *p = g_sdd_sel_param;
    }
    pthread_mutex_unlock(&g_sdd_mutex);
    return 0;
}

int32_t sceSaveDataDialogGetResult(OrbisSaveDataDialogResult *result) {
    return sdd_get_result(NULL, result);
}

// Finishes a running dialog as closed by the application: OK, no button, the listed save for
// the non-list modes (shadPS4 SaveDialogUi::Finish(ButtonId::INVALID)). Caller holds
// g_sdd_mutex. Returns whether a dialog was running.
static bool sdd_close_locked(void) {
    if (g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_RUNNING) return false;
    g_sdd_generation++;
    int sel = g_sdd_spec.mode != ORBIS_SAVE_DATA_DIALOG_MODE_LIST && g_sdd_spec.first_save >= 0
                  ? g_sdd_spec.first_save : -1;
    sdd_finish_locked(ORBIS_COMMON_DIALOG_RESULT_OK, SDD_BUTTON_INVALID, sel);
    return true;
}

int32_t sceSaveDataDialogTerminate(void) {
    pthread_mutex_lock(&g_sdd_mutex);
    const bool was_running = sdd_close_locked();
    int32_t rc = 0;
    if (g_sdd_status == ORBIS_COMMON_DIALOG_STATUS_NONE) {
        rc = ORBIS_COMMON_DIALOG_ERROR_NOT_INITIALIZED;
    } else {
        g_sdd_status = ORBIS_COMMON_DIALOG_STATUS_NONE;
        g_sdd_generation++;
        memset(&g_sdd_result, 0, sizeof(g_sdd_result));
        memset(&g_sdd_param, 0, sizeof(g_sdd_param));
        sdd_spec_free(&g_sdd_spec);
    }
    pthread_mutex_unlock(&g_sdd_mutex);
    if (was_running) ps4_savedata_dialog_ui_dismiss();
    if (rc == 0) ps4_common_dialog_release();
    return rc;
}

// sceSaveDataDialogClose(const OrbisSaveDataDialogCloseParam *param): force-finishes a
// running dialog (games use it to dismiss progress bars once the operation is done).
int32_t sceSaveDataDialogClose(const void *param) {
    (void)param;
    pthread_mutex_lock(&g_sdd_mutex);
    const bool was_running = sdd_close_locked();
    pthread_mutex_unlock(&g_sdd_mutex);
    if (!was_running) return ORBIS_COMMON_DIALOG_ERROR_NOT_RUNNING;
    ps4_savedata_dialog_ui_dismiss();
    return 0;
}

// Returns 1 (true): the host can always display the dialog immediately.
int32_t sceSaveDataDialogIsReadyToDisplay(void) {
    return 1;
}

// The checks the progress bar calls share; on success g_sdd_mutex stays held.
static int32_t sdd_lock_progress_bar(uint32_t target) {
    pthread_mutex_lock(&g_sdd_mutex);
    int32_t rc = 0;
    if (g_sdd_status != ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
        rc = ORBIS_COMMON_DIALOG_ERROR_NOT_RUNNING;
    } else if (g_sdd_spec.mode != ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR) {
        rc = ORBIS_COMMON_DIALOG_ERROR_NOT_SUPPORTED;
    } else if (target != SDD_PROGRESS_BAR_TARGET_DEFAULT) {
        rc = ORBIS_COMMON_DIALOG_ERROR_PARAM_INVALID;
    }
    if (rc != 0) pthread_mutex_unlock(&g_sdd_mutex);
    return rc;
}

// Hands the new value to the window and releases g_sdd_mutex.
static void sdd_unlock_progress_bar(void) {
    const uint32_t gen = g_sdd_generation;
    const uint32_t progress = g_sdd_spec.progress;
    const bool ui = g_sdd_ui;
    pthread_mutex_unlock(&g_sdd_mutex);
    if (ui) ps4_savedata_dialog_ui_progress(gen, progress);
}

int32_t sceSaveDataDialogProgressBarInc(uint32_t target, uint32_t delta) {
    const int32_t rc = sdd_lock_progress_bar(target);
    if (rc != 0) return rc;
    g_sdd_spec.progress += delta;
    sdd_unlock_progress_bar();
    return 0;
}

int32_t sceSaveDataDialogProgressBarSetValue(uint32_t target, uint32_t rate) {
    const int32_t rc = sdd_lock_progress_bar(target);
    if (rc != 0) return rc;
    g_sdd_spec.progress = rate;
    sdd_unlock_progress_bar();
    return 0;
}

uint32_t ps4_savedata_dialog_progress(void) {
    pthread_mutex_lock(&g_sdd_mutex);
    const uint32_t v = g_sdd_spec.progress;
    pthread_mutex_unlock(&g_sdd_mutex);
    return v;
}

//----------------------------------------------------------------------------
// Shims
//----------------------------------------------------------------------------

void shim_sceSaveDataDialogInitialize(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceSaveDataDialogInitialize();
    SHIM_RETURN();
}

void shim_sceSaveDataDialogOpen(GuestContext *ctx) {
    const OrbisSaveDataDialogParam *param =
        (const OrbisSaveDataDialogParam *)sdd_guest(ctx, ctx->rdi, sizeof(OrbisSaveDataDialogParam));
    ctx->rax = (uint64_t)(int64_t)sdd_open(ctx, param);
    SHIM_RETURN();
}

void shim_sceSaveDataDialogUpdateStatus(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceSaveDataDialogUpdateStatus();
    SHIM_RETURN();
}

void shim_sceSaveDataDialogGetStatus(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceSaveDataDialogGetStatus();
    SHIM_RETURN();
}

void shim_sceSaveDataDialogGetResult(GuestContext *ctx) {
    OrbisSaveDataDialogResult *res =
        (OrbisSaveDataDialogResult *)sdd_guest(ctx, ctx->rdi, sizeof(OrbisSaveDataDialogResult));
    ctx->rax = (uint64_t)(int64_t)sdd_get_result(ctx, res);
    SHIM_RETURN();
}

void shim_sceSaveDataDialogTerminate(GuestContext *ctx) {
    ctx->rax = (uint64_t)sceSaveDataDialogTerminate();
    SHIM_RETURN();
}

void shim_sceSaveDataDialogClose(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceSaveDataDialogClose(sdd_guest(ctx, ctx->rdi, 1));
    SHIM_RETURN();
}

void shim_sceSaveDataDialogIsReadyToDisplay(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceSaveDataDialogIsReadyToDisplay();
    SHIM_RETURN();
}

void shim_sceSaveDataDialogProgressBarSetValue(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceSaveDataDialogProgressBarSetValue((uint32_t)ctx->rdi, (uint32_t)ctx->rsi);
    SHIM_RETURN();
}

void shim_sceSaveDataDialogProgressBarInc(GuestContext *ctx) {
    ctx->rax = (uint64_t)(int64_t)sceSaveDataDialogProgressBarInc((uint32_t)ctx->rdi, (uint32_t)ctx->rsi);
    SHIM_RETURN();
}
