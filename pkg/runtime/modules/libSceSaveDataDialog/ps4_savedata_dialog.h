#ifndef PS4_SAVEDATA_DIALOG_H
#define PS4_SAVEDATA_DIALOG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "recomp_runtime.h"
#include "ps4_savedata.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ORBIS_COMMON_DIALOG_TYPES_DEFINED
#define ORBIS_COMMON_DIALOG_TYPES_DEFINED

typedef enum OrbisCommonDialogResult {
    ORBIS_COMMON_DIALOG_RESULT_OK            = 0,
    ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED = 1
} OrbisCommonDialogResult;

typedef struct OrbisCommonDialogBaseParam {
    size_t size;
    uint8_t reserved[36];
    uint32_t magic;
} OrbisCommonDialogBaseParam;

typedef enum OrbisCommonDialogStatus {
    ORBIS_COMMON_DIALOG_STATUS_NONE        = 0,
    ORBIS_COMMON_DIALOG_STATUS_INITIALIZED = 1,
    ORBIS_COMMON_DIALOG_STATUS_RUNNING     = 2,
    ORBIS_COMMON_DIALOG_STATUS_FINISHED    = 3
} OrbisCommonDialogStatus;

#endif // ORBIS_COMMON_DIALOG_TYPES_DEFINED

typedef enum OrbisSaveDataDialogMode {
    ORBIS_SAVE_DATA_DIALOG_MODE_INVALID      = 0,
    ORBIS_SAVE_DATA_DIALOG_MODE_LIST         = 1,
    ORBIS_SAVE_DATA_DIALOG_MODE_USER_MSG     = 2,
    ORBIS_SAVE_DATA_DIALOG_MODE_SYSTEM_MSG   = 3,
    ORBIS_SAVE_DATA_DIALOG_MODE_ERROR_CODE   = 4,
    ORBIS_SAVE_DATA_DIALOG_MODE_PROGRESS_BAR = 5
} OrbisSaveDataDialogMode;

typedef enum OrbisSaveDataDialogType {
    ORBIS_SAVE_DATA_DIALOG_TYPE_SAVE   = 1,
    ORBIS_SAVE_DATA_DIALOG_TYPE_LOAD   = 2,
    ORBIS_SAVE_DATA_DIALOG_TYPE_DELETE = 3
} OrbisSaveDataDialogType;

typedef struct OrbisSaveDataDialogParam {
    OrbisCommonDialogBaseParam baseParam;
    int32_t size;
    OrbisSaveDataDialogMode mode;
    OrbisSaveDataDialogType dispType;
    int32_t pad;
    void *animParam;
    void *items;
    void *userMsgParam;
    void *sysMsgParam;
    void *errorCodeParam;
    void *progressBarParam;
    void *userData;
    void *optionParam;
    uint8_t reserved[24];
} OrbisSaveDataDialogParam;

typedef struct OrbisSaveDataDialogResult {
    OrbisSaveDataDialogMode mode;
    OrbisCommonDialogResult result;
    int32_t buttonId;
    int32_t pad;
    void *dirName;
    void *param;
    void *userData;
    uint8_t reserved[32];
} OrbisSaveDataDialogResult;

// C API
int32_t sceSaveDataDialogInitialize(void);
int32_t sceSaveDataDialogOpen(const OrbisSaveDataDialogParam *param);
OrbisCommonDialogStatus sceSaveDataDialogUpdateStatus(void);
OrbisCommonDialogStatus sceSaveDataDialogGetStatus(void);
int32_t sceSaveDataDialogGetResult(OrbisSaveDataDialogResult *result);
int32_t sceSaveDataDialogTerminate(void);
int32_t sceSaveDataDialogClose(const void *param);
int32_t sceSaveDataDialogIsReadyToDisplay(void);
int32_t sceSaveDataDialogProgressBarInc(uint32_t target, uint32_t delta);
int32_t sceSaveDataDialogProgressBarSetValue(uint32_t target, uint32_t rate);
// Current progress bar value (percent) of the open dialog, for tests.
uint32_t ps4_savedata_dialog_progress(void);

// ---- The window ----
//
// ps4_savedata_dialog.c is the library: the guest structures, the common dialog rules, the
// results, the automatic answers and every text the window shows. The window itself is host
// UI: ps4_savedata_dialog_ui.m (AppKit) on macOS, ps4_android_ui.c (an activity panel) on
// Android.

#define SDD_DIRNAME_SIZE 32

// One item of a save list.
typedef struct SddEntry {
    char dir[SDD_DIRNAME_SIZE]; // "" = the "new saved data" item
    bool is_new;
    Ps4SaveDataParam param;
    uint64_t bytes;
} SddEntry;

// Host copy of everything one open dialog needs (guest memory is not touched from the UI).
typedef struct SddSpec {
    OrbisSaveDataDialogMode mode;
    OrbisSaveDataDialogType type;
    bool back_enabled;
    SddEntry *entries; // new item first, then the listed saves in the game's order
    int entry_count;
    int focus;          // initially selected entry
    uint32_t focus_pos; // the game's OrbisSaveDataDialogFocusPos
    int first_save;     // index of the first existing save, -1 if none
    uint32_t sys_type;
    uint64_t sys_value;
    uint32_t user_btn;
    char *msg;             // user message / progress text (UTF-8), may be NULL
    uint32_t bar_sys_type; // progress bar system message, used when msg is NULL
    uint32_t progress;     // progress bar value, percent (ProgressBarInc / ProgressBarSetValue)
    uint32_t error_code;
} SddSpec;

// What the window shows for a dialog, in the player's language (UTF-8).
typedef struct SddContent {
    char title[64];   // the list's title ("Load Game"), else "Saved Data"
    char text[4224];  // the message; for a list its prompt
    char info[1536];  // the save a message is about, "" if none
    bool list;        // the entries are offered to choose from
    bool with_bar;    // a progress bar under the text
    int button_count; // 0: no button, the dialog stays up until the game closes it
    const char *buttons[2]; // buttons[0] confirms (and takes the focus)
    bool second_cancels;    // the second button cancels instead of answering "no"
} SddContent;

void ps4_savedata_dialog_describe(const SddSpec *s, SddContent *c);
// The label of a list entry: title, details, date and size, on one line.
void ps4_savedata_dialog_entry_label(const SddEntry *e, char *out, size_t out_size);

// Shows dialog `serial` (s is valid during the call only); false when no window can be shown,
// and the library then answers automatically. Called with the library's lock held: it must not
// call back into the library.
bool ps4_savedata_dialog_ui_show(const SddSpec *s, uint32_t serial);
// The progress bar of dialog `serial` moved (percent, not clamped).
void ps4_savedata_dialog_ui_progress(uint32_t serial, uint32_t percent);
// The game closed the dialog: take down the window left open.
void ps4_savedata_dialog_ui_dismiss(void);
// The player's answer to dialog `serial` (ignored for an earlier one). A list reports the chosen
// entry, -1 for Back; the other modes press the confirming button, the second button, or cancel.
void ps4_savedata_dialog_choose(uint32_t serial, int index);
void ps4_savedata_dialog_answer(uint32_t serial, bool affirmative, bool cancel);

// Shims
void shim_sceSaveDataDialogInitialize(GuestContext *ctx);
void shim_sceSaveDataDialogOpen(GuestContext *ctx);
void shim_sceSaveDataDialogUpdateStatus(GuestContext *ctx);
void shim_sceSaveDataDialogGetStatus(GuestContext *ctx);
void shim_sceSaveDataDialogGetResult(GuestContext *ctx);
void shim_sceSaveDataDialogTerminate(GuestContext *ctx);
void shim_sceSaveDataDialogClose(GuestContext *ctx);
void shim_sceSaveDataDialogIsReadyToDisplay(GuestContext *ctx);
void shim_sceSaveDataDialogProgressBarInc(GuestContext *ctx);
void shim_sceSaveDataDialogProgressBarSetValue(GuestContext *ctx);

#ifdef __cplusplus
}
#endif

#endif // PS4_SAVEDATA_DIALOG_H
