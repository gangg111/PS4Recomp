// SPDX-License-Identifier: GPL-2.0-or-later
//
// The system dialogs of a title on Android: the host functions the macOS host layer implements as
// AppKit panels (ps4_msg_dialog_ui.m, ps4_error_dialog_ui.m, ps4_ime_ui.m, ps4_ime_dialog_ui.m,
// ps4_invitation_dialog_ui.m, ps4_np_commerce_ui.m, ps4_np_profile_dialog_ui.m,
// ps4_game_custom_data_dialog_ui.m, ps4_savedata_dialog_ui.m), with the same texts, buttons and results.
//
// Each dialog is a panel of the activity (GameActivity.showPanel): a non-modal window over the
// game with a title, a text, a row of buttons and, as the dialog needs, a progress bar, an image,
// a text field, a list to choose from and a note line. The game keeps running and polls the library's status while it is
// up. A dialog kind has one panel at a time: a new one replaces a panel the game left open.
// The panel reports a button, the back gesture (as one of the buttons, or nothing) and text
// edits to the native methods below with the dialog's serial; the button tells whether the panel
// closes.

#include <jni.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps4_android_host.h"
#include "ps4_error_dialog.h"
#include "ps4_game_custom_data_dialog.h"
#include "ps4_ime.h"
#include "ps4_ime_dialog.h"
#include "ps4_ime_dialog_ui.h"
#include "ps4_ime_ui.h"
#include "ps4_invitation_dialog.h"
#include "ps4_msg_dialog.h"
#include "ps4_np_commerce.h"
#include "ps4_np_profile_dialog.h"
#include "ps4_savedata_dialog.h"

// The dialog kinds (GameActivity keeps one panel per kind).
enum {
    KIND_MSG,
    KIND_ERROR,
    KIND_IME,
    KIND_IME_DIALOG,
    KIND_INVITATION,
    KIND_COMMERCE,
    KIND_PROFILE,
    KIND_GCDD,
    KIND_SAVEDATA,
    KIND_COUNT
};

// GameActivity.showPanel edit flags.
#define EDIT_FIELD 1
#define EDIT_MULTILINE 2
#define EDIT_PASSWORD 4

#define MAX_BUTTONS 3

// What a button of a shown panel does, by kind.
enum {
    MSG_FIRST,         // OK, Yes, Wait, BUTTON1, OK of a system message
    MSG_SECOND,        // No, BUTTON2
    MSG_SECOND_CANCEL, // the Cancel of OK_CANCEL, WAIT_CANCEL and OK_CANCEL_FOCUS_CANCEL
    MSG_CANCEL_PROGRESS,
    INVITATION_SEND,
    INVITATION_CANCEL,
    INVITATION_DISABLED,
    COMMERCE_ACTION,
    COMMERCE_CLOSE,
    GCDD_SEND,
    GCDD_CANCEL,
    IME_ENTER,
    IME_CLOSE,
    DIALOG_OK,
    DIALOG_CANCEL,
    SDD_FIRST,         // the confirming button of a save data message
    SDD_SECOND,        // its No
    SDD_SECOND_CANCEL, // its Cancel
    SDD_LIST_CONFIRM,  // Save / Load / Delete the chosen entry
    SDD_LIST_BACK,
};

typedef struct Panel {
    int kind;
    uint32_t serial;
    const char *title; // UTF-8
    const char *text;
    int button_count;
    const char *buttons[MAX_BUTTONS]; // left to right
    int actions[MAX_BUTTONS];
    bool enabled[MAX_BUTTONS];
    int focus; // the button Enter presses
    int back;  // the button the back gesture presses, -1: none
    int progress; // percent, -1: no progress bar
    int edit;     // EDIT_* flags
    const uint16_t *edit_text, *hint; // UTF-16
    uint32_t edit_len, hint_len, max_length, caret;
    const uint8_t *image; // PNG or JPEG
    uint32_t image_size;
    char *const *items; // a list to choose one from (UTF-8), NULL: none
    int item_count;
    int selected; // the item chosen at first, -1: none
} Panel;

static jmethodID g_show_panel, g_dismiss_panel, g_panel_text, g_panel_note, g_panel_progress, g_panel_edit,
    g_store_icon;

// Java strings from UTF-8, invalid sequences replaced (NewStringUTF takes modified UTF-8 only).
static jstring utf8_string(JNIEnv *env, const char *s) {
    if (!s) s = "";
    const size_t n = strlen(s);
    jchar stack[512];
    jchar *u = n <= 512 ? stack : malloc(n * sizeof(jchar));
    if (!u) abort();
    size_t len = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t c = (uint8_t)s[i];
        uint32_t cp = 0xFFFD;
        size_t k = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80) {
            cp = ((c & 0x1Fu) << 6) | ((uint8_t)s[i + 1] & 0x3Fu);
            k = cp >= 0x80 ? 2 : 1;
            if (k == 1) cp = 0xFFFD;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
                   ((uint8_t)s[i + 2] & 0xC0) == 0x80) {
            cp = ((c & 0x0Fu) << 12) | (((uint8_t)s[i + 1] & 0x3Fu) << 6) | ((uint8_t)s[i + 2] & 0x3Fu);
            k = 3;
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
                   ((uint8_t)s[i + 2] & 0xC0) == 0x80 && ((uint8_t)s[i + 3] & 0xC0) == 0x80) {
            cp = ((c & 0x07u) << 18) | (((uint8_t)s[i + 1] & 0x3Fu) << 12) | (((uint8_t)s[i + 2] & 0x3Fu) << 6) |
                 ((uint8_t)s[i + 3] & 0x3Fu);
            k = 4;
            if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFD;
        }
        i += k;
        if (cp >= 0x10000) { // a surrogate pair takes the place of four bytes
            cp -= 0x10000;
            u[len++] = (jchar)(0xD800 + (cp >> 10));
            u[len++] = (jchar)(0xDC00 + (cp & 0x3FF));
        } else {
            u[len++] = (jchar)cp;
        }
    }
    jstring r = (*env)->NewString(env, u, (jsize)len);
    if (u != stack) free(u);
    return r;
}

static jstring utf16_string(JNIEnv *env, const uint16_t *s, uint32_t len) {
    return (*env)->NewString(env, s ? (const jchar *)s : (const jchar *)u"", s ? (jsize)len : 0);
}

static void delete_ref(JNIEnv *env, jobject o) {
    if (o) (*env)->DeleteLocalRef(env, o);
}

// Shows panel p; false before the activity exists.
static bool panel_show(const Panel *p) {
    jobject activity = ps4_android_activity();
    if (!activity) return false;
    JNIEnv *env = ps4_android_env();

    jclass string_class = (*env)->FindClass(env, "java/lang/String");
    jobjectArray buttons = (*env)->NewObjectArray(env, p->button_count, string_class, NULL);
    jbooleanArray enabled = (*env)->NewBooleanArray(env, p->button_count);
    jintArray actions = (*env)->NewIntArray(env, p->button_count);
    (*env)->SetIntArrayRegion(env, actions, 0, p->button_count, p->actions);
    for (int i = 0; i < p->button_count; i++) {
        jstring b = utf8_string(env, p->buttons[i]);
        (*env)->SetObjectArrayElement(env, buttons, i, b);
        delete_ref(env, b);
        const jboolean on = p->enabled[i];
        (*env)->SetBooleanArrayRegion(env, enabled, i, 1, &on);
    }
    jbyteArray image = NULL;
    if (p->image && p->image_size) {
        image = (*env)->NewByteArray(env, (jsize)p->image_size);
        (*env)->SetByteArrayRegion(env, image, 0, (jsize)p->image_size, (const jbyte *)p->image);
    }
    jstring title = utf8_string(env, p->title), text = utf8_string(env, p->text);
    jstring edit = utf16_string(env, p->edit_text, p->edit_len), hint = utf16_string(env, p->hint, p->hint_len);
    jobjectArray items = NULL;
    if (p->items) {
        items = (*env)->NewObjectArray(env, p->item_count, string_class, NULL);
        for (int i = 0; i < p->item_count; i++) {
            jstring it = utf8_string(env, p->items[i]);
            (*env)->SetObjectArrayElement(env, items, i, it);
            delete_ref(env, it);
        }
    }
    (*env)->CallVoidMethod(env, activity, g_show_panel, (jint)p->kind, (jint)p->serial, title, text, buttons, enabled, actions,
                           (jint)p->focus, (jint)p->back, (jint)p->progress, image, (jint)p->edit, edit, hint,
                           (jint)p->max_length, (jint)p->caret, items, (jint)p->selected);
    ps4_android_check(env);
    delete_ref(env, items);
    delete_ref(env, title);
    delete_ref(env, text);
    delete_ref(env, edit);
    delete_ref(env, hint);
    delete_ref(env, image);
    delete_ref(env, buttons);
    delete_ref(env, enabled);
    delete_ref(env, actions);
    delete_ref(env, string_class);
    return true;
}

static void panel_dismiss(int kind) {
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    (*env)->CallVoidMethod(env, activity, g_dismiss_panel, (jint)kind);
    ps4_android_check(env);
}

// A panel's text, note line or progress value; ignored unless the panel shows dialog serial.
static void panel_set_string(jmethodID m, int kind, uint32_t serial, const char *s) {
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    jstring j = utf8_string(env, s);
    (*env)->CallVoidMethod(env, activity, m, (jint)kind, (jint)serial, j);
    ps4_android_check(env);
    delete_ref(env, j);
}

// The panel's text field: the text (NULL: unchanged) and the caret; not reported back.
static void panel_set_edit(int kind, uint32_t serial, const uint16_t *text, uint32_t len, uint32_t caret) {
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    jstring j = text ? utf16_string(env, text, len) : NULL;
    (*env)->CallVoidMethod(env, activity, g_panel_edit, (jint)kind, (jint)serial, j, (jint)caret);
    ps4_android_check(env);
    delete_ref(env, j);
}

// A growing UTF-8 string.
typedef struct Text {
    char *s;
    size_t len, cap;
} Text;

static void text_add(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void text_add(Text *t, const char *fmt, ...) {
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        const int n = vsnprintf(t->s ? t->s + t->len : NULL, t->s ? t->cap - t->len : 0, fmt, ap);
        va_end(ap);
        if (n < 0) abort();
        if (t->s && t->len + (size_t)n < t->cap) {
            t->len += (size_t)n;
            return;
        }
        t->cap = (t->len + (size_t)n + 1) * 2;
        t->s = realloc(t->s, t->cap);
        if (!t->s) abort();
        t->s[t->len] = 0;
    }
}

// ---- MsgDialog (ps4_msg_dialog_ui.m) ----

// Button labels per ButtonType (shadPS4 user_button_texts); NULL label = no button.
static const struct {
    const char *text1;
    const char *text2;
} k_msg_buttons[] = {
    {"OK", NULL},       // OK
    {"Yes", "No"},      // YESNO
    {NULL, NULL},       // NONE
    {"OK", "Cancel"},   // OK_CANCEL
    {NULL, NULL},       // 4: undefined
    {"Wait", NULL},     // WAIT
    {"Wait", "Cancel"}, // WAIT_CANCEL
    {"Yes", "No"},      // YESNO_FOCUS_NO
    {"OK", "Cancel"},   // OK_CANCEL_FOCUS_CANCEL
    {NULL, NULL},       // 2BUTTONS: the game's labels
};

// shadPS4 system_message_texts, by SystemMessageType.
static const char *const k_msg_system_texts[] = {
    "No product available in the store.",
    "PSN chat restriction.",
    "User-generated Media restriction",
    NULL,
    "Camera not connected.",
    "Warning: profile picture and name are not set",
};

bool ps4_msg_dialog_ui_show(const MsgDialogView *v) {
    Panel p = {.kind = KIND_MSG, .serial = v->serial, .title = "Message", .focus = -1, .back = -1, .progress = -1};
    p.text = v->msg;
    if (v->mode == MSG_DIALOG_MODE_SYSTEM_MSG) {
        p.text = v->type < sizeof(k_msg_system_texts) / sizeof(k_msg_system_texts[0]) ? k_msg_system_texts[v->type]
                                                                                       : NULL;
        p.buttons[0] = "OK";
        p.actions[0] = MSG_FIRST;
        p.button_count = 1;
        p.focus = 0;
    } else if (v->mode == MSG_DIALOG_MODE_PROGRESS_BAR) {
        p.progress = 0;
        if (v->type == MSG_DIALOG_PROGRESSBAR_TYPE_PERCENTAGE_CANCEL) {
            p.buttons[0] = "Cancel";
            p.actions[0] = MSG_CANCEL_PROGRESS;
            p.button_count = 1;
            p.focus = 0;
        }
    } else if (v->type < sizeof(k_msg_buttons) / sizeof(k_msg_buttons[0])) {
        const char *t1 = k_msg_buttons[v->type].text1, *t2 = k_msg_buttons[v->type].text2;
        if (v->type == MSG_DIALOG_BUTTON_TYPE_2BUTTONS) {
            t1 = v->button1 ? v->button1 : "";
            t2 = v->button2 ? v->button2 : "";
        }
        int first = -1, second = -1;
        if (t2) { // the first button sits at the right
            second = p.button_count++;
            p.buttons[second] = t2;
            const bool cancels = v->type == MSG_DIALOG_BUTTON_TYPE_OK_CANCEL ||
                                 v->type == MSG_DIALOG_BUTTON_TYPE_WAIT_CANCEL ||
                                 v->type == MSG_DIALOG_BUTTON_TYPE_OK_CANCEL_FOCUS_CANCEL;
            p.actions[second] = cancels ? MSG_SECOND_CANCEL : MSG_SECOND;
        }
        if (t1) {
            first = p.button_count++;
            p.buttons[first] = t1;
            p.actions[first] = MSG_FIRST;
        }
        const bool focus_first = v->type < MSG_DIALOG_BUTTON_TYPE_YESNO_FOCUS_NO;
        p.focus = (focus_first || second < 0) ? first : second;
    }
    for (int i = 0; i < p.button_count; i++) p.enabled[i] = true;
    return panel_show(&p);
}

static bool msg_press(uint32_t serial, int action) {
    switch (action) {
    case MSG_FIRST:
        ps4_msg_dialog_finish(serial, MSG_DIALOG_BUTTON_ID_BUTTON1, MSG_DIALOG_RESULT_OK);
        return true;
    case MSG_SECOND:
        ps4_msg_dialog_finish(serial, MSG_DIALOG_BUTTON_ID_BUTTON2, MSG_DIALOG_RESULT_OK);
        return true;
    case MSG_SECOND_CANCEL:
    case MSG_CANCEL_PROGRESS:
        ps4_msg_dialog_finish(serial, MSG_DIALOG_BUTTON_ID_INVALID, MSG_DIALOG_RESULT_USER_CANCELED);
        return true;
    }
    return false;
}

void ps4_msg_dialog_ui_progress(uint32_t serial, const char *msg, uint32_t value) {
    panel_set_string(g_panel_text, KIND_MSG, serial, msg);
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    (*env)->CallVoidMethod(env, activity, g_panel_progress, (jint)KIND_MSG, (jint)serial,
                           (jint)(value > 100 ? 100 : value));
    ps4_android_check(env);
}

void ps4_msg_dialog_ui_dismiss(void) { panel_dismiss(KIND_MSG); }

// ---- ErrorDialog (ps4_error_dialog_ui.m) ----

bool ps4_error_dialog_ui_show(uint32_t serial, const char *message) {
    Panel p = {.kind = KIND_ERROR, .serial = serial, .title = "Error", .text = message, .button_count = 1,
               .buttons = {"OK"}, .actions = {DIALOG_OK}, .enabled = {true}, .focus = 0, .back = 0, .progress = -1};
    return panel_show(&p);
}

void ps4_error_dialog_ui_dismiss(void) { panel_dismiss(KIND_ERROR); }

// ---- SaveDataDialog (ps4_savedata_dialog_ui.m) ----
//
// The texts and buttons come from the library (ps4_savedata_dialog_describe). A save list is a
// list of radio buttons with the game's focused entry chosen; a dialog without buttons stays up
// until the game closes it.

bool ps4_savedata_dialog_ui_show(const SddSpec *s, uint32_t serial) {
    SddContent *c = malloc(sizeof(*c));
    if (!c) abort();
    ps4_savedata_dialog_describe(s, c);
    Text text = {0};
    text_add(&text, "%s", c->text);
    if (c->info[0]) text_add(&text, "\n\n%s", c->info);
    Panel p = {.kind = KIND_SAVEDATA, .serial = serial, .title = c->title, .text = text.s, .focus = -1, .back = -1,
               .progress = c->with_bar ? (int)(s->progress > 100 ? 100 : s->progress) : -1, .selected = -1};
    char **labels = NULL;
    if (c->list) {
        labels = calloc((size_t)s->entry_count, sizeof(*labels));
        if (!labels) abort();
        for (int i = 0; i < s->entry_count; i++) {
            labels[i] = malloc(1536);
            if (!labels[i]) abort();
            ps4_savedata_dialog_entry_label(&s->entries[i], labels[i], 1536);
        }
        p.items = labels;
        p.item_count = s->entry_count;
        p.selected = s->focus;
    }
    const bool list_mode = s->mode == ORBIS_SAVE_DATA_DIALOG_MODE_LIST;
    // The confirming button sits at the right, Back / No / Cancel at its left.
    if (c->button_count == 2) {
        p.buttons[p.button_count] = c->buttons[1];
        p.actions[p.button_count] = list_mode ? SDD_LIST_BACK : c->second_cancels ? SDD_SECOND_CANCEL : SDD_SECOND;
        p.back = p.button_count++;
    }
    if (c->button_count >= 1) {
        p.buttons[p.button_count] = c->buttons[0];
        // A list without saves offers only Back.
        p.actions[p.button_count] = list_mode ? (c->list ? SDD_LIST_CONFIRM : SDD_LIST_BACK) : SDD_FIRST;
        if (list_mode && !c->list) p.back = p.button_count;
        p.focus = p.button_count++;
    }
    for (int i = 0; i < p.button_count; i++) p.enabled[i] = true;
    const bool shown = panel_show(&p);
    for (int i = 0; labels && i < s->entry_count; i++) free(labels[i]);
    free(labels);
    free(text.s);
    free(c);
    return shown;
}

static bool sdd_press(uint32_t serial, int action, int selected) {
    switch (action) {
    case SDD_FIRST: ps4_savedata_dialog_answer(serial, true, false); return true;
    case SDD_SECOND: ps4_savedata_dialog_answer(serial, false, false); return true;
    case SDD_SECOND_CANCEL: ps4_savedata_dialog_answer(serial, false, true); return true;
    case SDD_LIST_CONFIRM:
        if (selected < 0) return false; // nothing chosen yet
        ps4_savedata_dialog_choose(serial, selected);
        return true;
    case SDD_LIST_BACK: ps4_savedata_dialog_choose(serial, -1); return true;
    }
    return false;
}

void ps4_savedata_dialog_ui_progress(uint32_t serial, uint32_t percent) {
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    (*env)->CallVoidMethod(env, activity, g_panel_progress, (jint)KIND_SAVEDATA, (jint)serial,
                           (jint)(percent > 100 ? 100 : percent));
    ps4_android_check(env);
}

void ps4_savedata_dialog_ui_dismiss(void) { panel_dismiss(KIND_SAVEDATA); }

// ---- InvitationDialog (ps4_invitation_dialog_ui.m) ----
//
// SEND mode shows the session and the message with Send and Cancel. With a player-editable
// recipient list (USERENABLE) the friend picker is empty, since the friend list comes from a
// signed-in NP client, so Send stays disabled as in shadPS4 without a selection. RECV mode lists
// the pending invitations, of which there are none for the same reason, so Accept and Decline
// stay disabled and only Cancel finishes the dialog.

bool ps4_invitation_dialog_ui_show(const InvitationDialogView *v) {
    const bool send_mode = v->mode == INVITATION_DIALOG_MODE_SEND;
    Text t = {0};
    Panel p = {.kind = KIND_INVITATION, .serial = v->serial, .title = "Invitation Dialog", .progress = -1};
    text_add(&t, "%s\n", send_mode ? "Send Invitation" : "Invitations");
    if (send_mode) {
        if (v->sessionId[0]) text_add(&t, "\nSession: %s", v->sessionId);
        if (v->userEditable) {
            text_add(&t, "\nSelect friends to invite:\nNo friends available. Add friends from the friends overlay.");
        }
        if (v->message[0]) text_add(&t, "\nMessage: %s", v->message);
        p.button_count = 2;
        p.buttons[0] = "Send";
        p.actions[0] = INVITATION_SEND;
        p.enabled[0] = !v->userEditable; // Send needs a recipient: one the player selected (none can be)
        p.buttons[1] = "Cancel";
        p.actions[1] = INVITATION_CANCEL;
        p.enabled[1] = true;
        p.focus = v->userEditable ? 1 : 0;
        p.back = 1;
    } else {
        text_add(&t, "\nYou have no pending invitations.");
        p.button_count = 3;
        p.buttons[0] = "Accept";
        p.actions[0] = INVITATION_DISABLED;
        p.buttons[1] = "Decline";
        p.actions[1] = INVITATION_DISABLED;
        p.buttons[2] = "Cancel";
        p.actions[2] = INVITATION_CANCEL;
        p.enabled[2] = true;
        p.focus = 2;
        p.back = 2;
    }
    p.text = t.s;
    const bool shown = panel_show(&p);
    free(t.s);
    return shown;
}

void ps4_invitation_dialog_ui_dismiss(void) { panel_dismiss(KIND_INVITATION); }

// ---- NpCommerce (ps4_np_commerce_ui.m) ----

static const char *commerce_title(int32_t mode) {
    switch (mode) {
    case NP_COMMERCE_MODE_PRODUCT: return "Product";
    case NP_COMMERCE_MODE_PRODUCT_CODE: return "Redeem Code";
    case NP_COMMERCE_MODE_CHECKOUT: return "Purchase Confirmation";
    case NP_COMMERCE_MODE_DOWNLOADLIST: return "My Downloads";
    case NP_COMMERCE_MODE_PLUS: return "Plus Membership";
    default: return "Store";
    }
}

// NULL: the mode has no action (DOWNLOADLIST), only Close.
static const char *commerce_action(int32_t mode) {
    switch (mode) {
    case NP_COMMERCE_MODE_CATEGORY:
    case NP_COMMERCE_MODE_PRODUCT:
    case NP_COMMERCE_MODE_CHECKOUT: return "Simulate purchase";
    case NP_COMMERCE_MODE_PRODUCT_CODE: return "Redeem code";
    case NP_COMMERCE_MODE_PLUS: return "Join Plus";
    default: return NULL;
    }
}

static const char *commerce_empty_text(int32_t mode) {
    switch (mode) {
    case NP_COMMERCE_MODE_CATEGORY: return "Top store category.";
    case NP_COMMERCE_MODE_PRODUCT_CODE: return "Enter a promotion code.";
    case NP_COMMERCE_MODE_DOWNLOADLIST: return "All downloadable content.";
    case NP_COMMERCE_MODE_PLUS: return "Join Plus.";
    default: return "No product specified.";
    }
}

static const char *commerce_description(int32_t mode) {
    switch (mode) {
    case NP_COMMERCE_MODE_CATEGORY: return "Browsing a store category.";
    case NP_COMMERCE_MODE_PRODUCT: return "Viewing a product.";
    case NP_COMMERCE_MODE_PRODUCT_CODE: return "Redeeming a promotion code.";
    case NP_COMMERCE_MODE_CHECKOUT: return "Confirming a purchase.";
    case NP_COMMERCE_MODE_DOWNLOADLIST: return "Viewing owned downloads.";
    case NP_COMMERCE_MODE_PLUS: return "Joining Plus.";
    default: return "";
    }
}

static const char *commerce_features(uint64_t features) {
    if (features == 0) return "none";
    if (features & 0x1) return "Realtime Multiplay"; // ORBIS_NP_PLUS_FEATURE_REALTIME_MULTIPLAY
    return "unknown";
}

// The lines shown for the targets: "service:product-sku" labels are split in CHECKOUT and
// DOWNLOADLIST modes, other labels are shown as they are.
static void commerce_targets(Text *t, const NpCommerceView *v) {
    const bool checkout_form = v->mode == NP_COMMERCE_MODE_CHECKOUT || v->mode == NP_COMMERCE_MODE_DOWNLOADLIST;
    for (uint32_t i = 0; i < v->targetCount && i < NP_COMMERCE_NUM_TARGETS_MAX; i++) {
        const char *label = v->targets[i];
        if (checkout_form) {
            const char *colon = strchr(label, ':');
            const char *product = colon ? colon + 1 : label;
            const char *dash = strchr(product, '-');
            if (colon || dash) {
                const int product_len = dash ? (int)(dash - product) : (int)strlen(product);
                text_add(t, "\n• Product %.*s", product_len, product);
                if (dash && dash[1]) text_add(t, "\n    SKU: %s", dash + 1);
                if (colon && colon != label) text_add(t, "\n    Service: %.*s", (int)(colon - label), label);
                continue;
            }
        }
        text_add(t, "\n• %s", label);
    }
}

bool ps4_np_commerce_ui_show(const NpCommerceView *v) {
    Text title = {0}, t = {0};
    text_add(&title, "%s", commerce_title(v->mode));
    if (v->targetCount == 1 && (v->mode == NP_COMMERCE_MODE_PRODUCT || v->mode == NP_COMMERCE_MODE_CATEGORY)) {
        text_add(&title, ": %s", v->targets[0]);
    }
    text_add(&t, "%s", commerce_description(v->mode));
    if (v->userName[0]) {
        text_add(&t, "\nUser: %s (id %d)", v->userName, v->userId);
    } else {
        text_add(&t, "\nUser id: %d", v->userId);
    }
    if (v->mode != NP_COMMERCE_MODE_PRODUCT_CODE && v->mode != NP_COMMERCE_MODE_PLUS) {
        text_add(&t, "\nService label: %u", v->serviceLabel);
    }
    if (v->mode == NP_COMMERCE_MODE_PLUS) text_add(&t, "\nPlus feature: %s", commerce_features(v->features));
    if (v->targetCount == 0) {
        text_add(&t, "\n%s", commerce_empty_text(v->mode));
    } else {
        text_add(&t, "\n%s", v->targetCount == 1 ? "Target:" : "Targets:");
        commerce_targets(&t, v);
    }
    Panel p = {.kind = KIND_COMMERCE, .serial = v->serial, .title = title.s, .text = t.s, .progress = -1};
    const char *action = commerce_action(v->mode);
    if (action) {
        p.buttons[p.button_count] = action;
        p.actions[p.button_count] = COMMERCE_ACTION;
        p.enabled[p.button_count++] = true;
    }
    p.buttons[p.button_count] = "Close";
    p.actions[p.button_count] = COMMERCE_CLOSE;
    p.enabled[p.button_count] = true;
    p.back = p.button_count++;
    p.focus = 0;
    const bool shown = panel_show(&p);
    free(title.s);
    free(t.s);
    return shown;
}

void ps4_np_commerce_ui_dismiss(void) { panel_dismiss(KIND_COMMERCE); }

// The store icon: a badge near the bottom edge of the game view (GameActivity.storeIcon).
void ps4_np_commerce_ui_icon(bool shown, int32_t pos, int32_t layout) {
    jobject activity = ps4_android_activity();
    if (!activity) return;
    JNIEnv *env = ps4_android_env();
    (*env)->CallVoidMethod(env, activity, g_store_icon, (jboolean)shown, (jint)pos, (jint)layout);
    ps4_android_check(env);
}

// ---- NpProfileDialog (ps4_np_profile_dialog_ui.m) ----
//
// The profile card cannot load without an NP server sign-in (ps4_np_profile_dialog.c), so the
// panel shows shadPS4's load-failure message and no mode action.

static const char *profile_title(uint32_t mode) {
    switch (mode) {
    case NP_PROFILE_DIALOG_MODE_FRIEND_REQUEST: return "Friend Request";
    case NP_PROFILE_DIALOG_MODE_ADD_TO_BLOCK_LIST: return "Block List";
    case NP_PROFILE_DIALOG_MODE_GRIEF_REPORT: return "Report";
    default: return "Profile";
    }
}

static const char *profile_subtitle(uint32_t mode) {
    switch (mode) {
    case NP_PROFILE_DIALOG_MODE_FRIEND_REQUEST: return "Send Friend Request";
    case NP_PROFILE_DIALOG_MODE_ADD_TO_BLOCK_LIST: return "Add to Block List";
    case NP_PROFILE_DIALOG_MODE_GRIEF_REPORT: return "Report Player";
    default: return "Player Profile";
    }
}

bool ps4_np_profile_dialog_ui_show(const NpProfileDialogView *v) {
    Text t = {0};
    text_add(&t, "%.*s\n%s", (int)sizeof(v->target), v->target, profile_subtitle(v->mode));
    Panel p = {.kind = KIND_PROFILE, .serial = v->serial, .title = profile_title(v->mode), .text = t.s,
               .button_count = 1, .buttons = {"Close"}, .actions = {DIALOG_CANCEL}, .enabled = {true}, .focus = 0,
               .back = 0, .progress = -1};
    const bool shown = panel_show(&p);
    if (shown) panel_set_string(g_panel_note, KIND_PROFILE, v->serial, "This player's profile could not be loaded.");
    free(t.s);
    return shown;
}

void ps4_np_profile_dialog_ui_dismiss(void) { panel_dismiss(KIND_PROFILE); }

// ---- GameCustomDataDialog (ps4_game_custom_data_dialog_ui.m) ----
//
// Without an online service the player can read the request and edit the message, but sending or
// listing data reports the missing service.

static const char k_no_service[] = "no online service is available (PlayStation Network is not emulated).";

// "never", "in 2 days", "in 3 hours", "in 45 minutes" (shadPS4 DescribeExpiry).
static void describe_expiry(Text *t, int32_t minutes) {
    if (minutes <= 0) {
        text_add(t, "never");
        return;
    }
    const char *unit = "minute";
    int32_t n = minutes;
    if (minutes % (24 * 60) == 0) {
        n = minutes / (24 * 60);
        unit = "day";
    } else if (minutes % 60 == 0) {
        n = minutes / 60;
        unit = "hour";
    }
    text_add(t, "in %d %s%s", n, unit, n == 1 ? "" : "s");
}

static uint16_t *utf16_of(const char *s, uint32_t *len); // below

bool ps4_gcdd_ui_show(const GcddView *v) {
    const bool receive = v->mode == GCDD_MODE_RECV;
    Text t = {0};
    Panel p = {.kind = KIND_GCDD, .serial = v->serial, .title = receive ? "Received Game Data" : "Send Game Data",
               .progress = -1, .button_count = 2, .focus = 0, .back = 1};
    uint16_t *message = NULL;
    if (receive) {
        text_add(&t, "Couldn't get game data: %s", k_no_service);
    } else {
        text_add(&t, "%s\n%s\n", v->data_name, v->data_detail);
        if (v->mode == GCDD_MODE_SEND_URL) {
            text_add(&t, "\nLink: %s%s", v->data_url, v->with_item_id ? " (+ item ID)" : "");
        } else {
            text_add(&t, "\nAttached game data: %u bytes", v->data_size);
        }
        text_add(&t, "\nExpires: ");
        describe_expiry(&t, v->expire_minutes);
        for (uint32_t i = 0; i < v->platform_count && i < GCDD_MAX_PLATFORMS; i++) {
            text_add(&t, i == 0 ? "\nPlatforms: %s" : ", %s", v->platforms[i]);
        }
        if (v->user_editable) {
            text_add(&t, "\n\nTo: choose up to %u friend%s. No friends available: %s", v->user_max_count,
                     v->user_max_count == 1 ? "" : "s", k_no_service);
        } else {
            text_add(&t, "\n\nTo: ");
            for (uint32_t i = 0; i < v->recipient_count && i < GCDD_ADDRESS_USER_LIST_MAX_SIZE; i++) {
                text_add(&t, i == 0 ? "%s" : ", %s", v->recipients[i]);
            }
        }
        text_add(&t, "\n\nMessage");
        p.image = v->thumbnail;
        p.image_size = v->thumbnail_size;
        p.edit = EDIT_FIELD | EDIT_MULTILINE;
        message = utf16_of(v->message, &p.edit_len);
        p.edit_text = message;
        p.max_length = GCDD_MAX_USER_MSG_SIZE;
        p.caret = p.edit_len;
    }
    p.text = t.s;
    p.buttons[0] = receive ? "Use" : "Send";
    p.actions[0] = GCDD_SEND;
    // Nothing can be received, and a player-chosen recipient list has no friends to choose from.
    p.enabled[0] = !receive && !v->user_editable;
    p.buttons[1] = receive ? "Close" : "Cancel";
    p.actions[1] = GCDD_CANCEL;
    p.enabled[1] = true;
    const bool shown = panel_show(&p);
    free(message);
    free(t.s);
    return shown;
}

void ps4_gcdd_ui_dismiss(void) { panel_dismiss(KIND_GCDD); }

// ---- Ime and ImeDialog (ps4_ime_ui.m, ps4_ime_dialog_ui.m) ----

static const char *enter_title(uint32_t label) {
    switch (label) {
    case 1: return "Send";
    case 2: return "Search";
    case 3: return "Go";
    default: return "OK";
    }
}

static int edit_flags(uint32_t option) {
    int f = EDIT_FIELD;
    if (option & ORBIS_IME_OPTION_MULTILINE) f |= EDIT_MULTILINE;
    if (option & ORBIS_IME_OPTION_PASSWORD) f |= EDIT_PASSWORD;
    return f;
}

// UTF-8 to a malloc'ed UTF-16 string.
static uint16_t *utf16_of(const char *s, uint32_t *len) {
    JNIEnv *env = ps4_android_env();
    jstring j = utf8_string(env, s);
    const jsize n = (*env)->GetStringLength(env, j);
    uint16_t *u = malloc(((size_t)n + 1) * sizeof(uint16_t));
    if (!u) abort();
    (*env)->GetStringRegion(env, j, 0, n, (jchar *)u);
    delete_ref(env, j);
    *len = (uint32_t)n;
    return u;
}

bool ps4_ime_ui_show(const ImeView *v) {
    Panel p = {.kind = KIND_IME, .serial = v->serial, .title = "PlayStation 4 keyboard", .button_count = 2,
               .buttons = {"Close", enter_title(v->enter_label)}, .actions = {IME_CLOSE, IME_ENTER},
               .enabled = {true, true}, .focus = 1, .back = 0, .progress = -1, .edit = edit_flags(v->option),
               .edit_text = v->text, .edit_len = v->text_len, .max_length = v->max_text_length, .caret = v->caret};
    return panel_show(&p);
}

void ps4_ime_ui_set_text(uint32_t serial, const uint16_t *text, uint32_t len, uint32_t caret) {
    panel_set_edit(KIND_IME, serial, text ? text : (const uint16_t *)u"", text ? len : 0, caret);
}

void ps4_ime_ui_set_caret(uint32_t serial, uint32_t caret) { panel_set_edit(KIND_IME, serial, NULL, 0, caret); }

void ps4_ime_ui_dismiss(void) { panel_dismiss(KIND_IME); }

bool ps4_ime_dialog_ui_show(const ImeDialogView *v) {
    Text title = {0};
    if (v->title && v->title_len) {
        JNIEnv *env = ps4_android_env();
        jstring j = utf16_string(env, v->title, v->title_len);
        const char *c = (*env)->GetStringUTFChars(env, j, NULL);
        text_add(&title, "%s", c ? c : "");
        if (c) (*env)->ReleaseStringUTFChars(env, j, c);
        delete_ref(env, j);
    } else {
        text_add(&title, "PlayStation 4 keyboard");
    }
    Panel p = {.kind = KIND_IME_DIALOG, .serial = v->serial, .title = title.s, .button_count = 2,
               .buttons = {"Cancel", enter_title(v->enter_label)}, .actions = {DIALOG_CANCEL, DIALOG_OK},
               .enabled = {true, true}, .focus = 1, .back = 0, .progress = -1, .edit = edit_flags(v->option),
               .edit_text = v->text, .edit_len = v->text_len, .hint = v->placeholder,
               .hint_len = v->placeholder_len, .max_length = v->max_text_length, .caret = v->caret};
    const bool shown = panel_show(&p);
    free(title.s);
    return shown;
}

void ps4_ime_dialog_ui_set_text(uint32_t serial, const uint16_t *text, uint32_t len, uint32_t caret) {
    panel_set_edit(KIND_IME_DIALOG, serial, text ? text : (const uint16_t *)u"", text ? len : 0, caret);
}

void ps4_ime_dialog_ui_dismiss(void) { panel_dismiss(KIND_IME_DIALOG); }

// ---- What the panels report (UI thread) ----

// A button of panel `kind` showing dialog `serial` was pressed (the action the panel was shown
// with; selected: the chosen item of its list, -1 if none); returns whether the panel closes.
static jboolean JNICALL native_panel_button(JNIEnv *env, jclass cls, jint kind, jint serial, jint action,
                                            jint selected) {
    (void)env;
    (void)cls;
    const uint32_t s = (uint32_t)serial;
    switch (kind) {
    case KIND_MSG: return msg_press(s, action);
    case KIND_SAVEDATA: return sdd_press(s, action, selected);
    case KIND_ERROR: ps4_error_dialog_finish(s); return JNI_TRUE;
    case KIND_INVITATION:
        if (action == INVITATION_SEND) {
            ps4_invitation_dialog_send(s);
            return JNI_TRUE;
        }
        if (action == INVITATION_CANCEL) {
            ps4_invitation_dialog_finish(s, INVITATION_DIALOG_RESULT_USER_CANCELED);
            return JNI_TRUE;
        }
        return JNI_FALSE;
    case KIND_COMMERCE:
        ps4_np_commerce_finish(s, action == COMMERCE_ACTION ? NP_COMMERCE_RESULT_PURCHASED
                                                            : NP_COMMERCE_RESULT_USER_CANCELED);
        return JNI_TRUE;
    case KIND_PROFILE: ps4_np_profile_dialog_finish(s, NP_PROFILE_DIALOG_RESULT_USER_CANCELED); return JNI_TRUE;
    case KIND_GCDD:
        if (action == GCDD_SEND) {
            Text t = {0};
            text_add(&t, "Couldn't send: %s", k_no_service);
            panel_set_string(g_panel_note, KIND_GCDD, s, t.s);
            free(t.s);
            return JNI_FALSE;
        }
        ps4_gcdd_finish(s, GCDD_RESULT_USER_CANCELED);
        return JNI_TRUE;
    case KIND_IME: // the library closes the panel when the title closes the IME
        if (action == IME_ENTER) {
            ps4_ime_enter_pressed(s);
        } else {
            ps4_ime_close_pressed(s);
        }
        return JNI_FALSE;
    case KIND_IME_DIALOG: // the panel closes when the title ends the dialog
        ps4_ime_dialog_finish(s, action == DIALOG_OK);
        return JNI_FALSE;
    }
    return JNI_FALSE;
}

// The player edited the text field (UTF-16 units; the caret after the edit).
static void JNICALL native_panel_edit(JNIEnv *env, jclass cls, jint kind, jint serial, jstring text, jint caret) {
    (void)cls;
    if (kind != KIND_IME && kind != KIND_IME_DIALOG) return; // the GCDD message stays in the panel
    const jsize n = (*env)->GetStringLength(env, text);
    const jchar *u = (*env)->GetStringChars(env, text, NULL);
    if (kind == KIND_IME) {
        ps4_ime_text_edited((uint32_t)serial, (const uint16_t *)u, (uint32_t)n, (uint32_t)caret);
    } else {
        ps4_ime_dialog_text_edited((uint32_t)serial, (const uint16_t *)u, (uint32_t)n, (uint32_t)caret);
    }
    (*env)->ReleaseStringChars(env, text, u);
}

// The player moved the caret without editing.
static void JNICALL native_panel_caret(JNIEnv *env, jclass cls, jint kind, jint serial, jint caret) {
    (void)env;
    (void)cls;
    if (kind == KIND_IME) ps4_ime_caret_moved((uint32_t)serial, (uint32_t)caret);
}

bool ps4_android_ui_register(JNIEnv *env, jclass cls) {
    static const JNINativeMethod methods[] = {
        {"nativePanelButton", "(IIII)Z", (void *)native_panel_button},
        {"nativePanelEdit", "(IILjava/lang/String;I)V", (void *)native_panel_edit},
        {"nativePanelCaret", "(III)V", (void *)native_panel_caret},
    };
    if ((*env)->RegisterNatives(env, cls, methods, sizeof(methods) / sizeof(methods[0])) != 0) return false;
    g_show_panel = (*env)->GetMethodID(env, cls, "showPanel",
                                       "(IILjava/lang/String;Ljava/lang/String;[Ljava/lang/String;[Z[IIII[BI"
                                       "Ljava/lang/String;Ljava/lang/String;II[Ljava/lang/String;I)V");
    g_dismiss_panel = (*env)->GetMethodID(env, cls, "dismissPanel", "(I)V");
    g_panel_text = (*env)->GetMethodID(env, cls, "setPanelText", "(IILjava/lang/String;)V");
    g_panel_note = (*env)->GetMethodID(env, cls, "setPanelNote", "(IILjava/lang/String;)V");
    g_panel_progress = (*env)->GetMethodID(env, cls, "setPanelProgress", "(III)V");
    g_panel_edit = (*env)->GetMethodID(env, cls, "setPanelEdit", "(IILjava/lang/String;I)V");
    g_store_icon = (*env)->GetMethodID(env, cls, "storeIcon", "(ZII)V");
    return g_show_panel && g_dismiss_panel && g_panel_text && g_panel_note && g_panel_progress && g_panel_edit &&
           g_store_icon;
}
