// The save data dialog window on macOS (ps4_savedata_dialog.c is the library): a modal NSAlert
// for the dialogs the player answers (a pop-up menu for a save list) and a floating, non-modal
// panel for the ones that stay up until the game closes them (with a bar in progress bar mode).
// The alert runs on the host main thread while the game keeps running and polling the
// library's status.
#import <Cocoa/Cocoa.h>
#include "ps4_savedata_dialog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static NSAlert *g_sdd_alert;  // main thread only
static NSPanel *g_sdd_panel;  // main thread only: the panel of a dialog that waits for Close
static NSProgressIndicator *g_sdd_panel_bar;
static uint32_t g_sdd_panel_serial;

// Whether a player sits in front of the window: PS4_SAVEDATA_DIALOG=ui, a terminal, or a
// launch from Finder/Dock/open(1) as an app bundle.
static bool sdd_can_show(void) {
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    const char *e = getenv("PS4_SAVEDATA_DIALOG");
    bool ui;
    if (e && strcmp(e, "ui") == 0) ui = true;
    else if (isatty(fileno(stdin)) || isatty(fileno(stdout))) ui = true;
    else ui = [[[NSBundle mainBundle] bundlePath] hasSuffix:@".app"];
    cached = ui ? 1 : 0;
    return ui;
}

static NSString *sdd_ns(const char *s) {
    NSString *r = s ? [NSString stringWithUTF8String:s] : nil;
    return r ? r : @"";
}

static NSTextField *sdd_label(NSString *text, CGFloat size, bool bold) {
    NSTextField *l = [NSTextField wrappingLabelWithString:text];
    l.font = bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
    l.alignment = NSTextAlignmentCenter;
    [l.widthAnchor constraintEqualToConstant:440].active = YES;
    return l;
}

// Runs the modal alert of dialog `serial` (main thread).
static void sdd_show_alert_main(uint32_t serial, bool list_mode, NSString *title, NSString *text, NSString *info,
                                NSArray<NSString *> *labels, int focus, NSArray<NSString *> *buttons,
                                bool second_cancels) {
    [NSApplication sharedApplication];
    [NSApp activateIgnoringOtherApps:YES];
    NSAlert *alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleInformational;
    if (list_mode) {
        alert.messageText = title;
        alert.informativeText = text;
    } else {
        alert.messageText = text.length ? text : @" ";
        if (info.length) alert.informativeText = info;
    }
    NSPopUpButton *popup = nil;
    if (labels.count) {
        popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 680, 28) pullsDown:NO];
        // Through the menu, so identical labels are kept as separate items.
        for (NSString *l in labels) [popup.menu addItemWithTitle:l action:nil keyEquivalent:@""];
        [popup selectItemAtIndex:focus];
        alert.accessoryView = popup;
    }
    for (NSString *b in buttons) [alert addButtonWithTitle:b];

    g_sdd_alert = alert;
    const NSModalResponse resp = [alert runModal];
    g_sdd_alert = nil;
    if (resp == NSModalResponseAbort) return; // the game closed the dialog
    const bool first = resp == NSAlertFirstButtonReturn;
    if (list_mode) {
        ps4_savedata_dialog_choose(serial, first && popup ? (int)popup.indexOfSelectedItem : -1);
    } else {
        ps4_savedata_dialog_answer(serial, first, !first && (second_cancels || buttons.count < 2));
    }
}

// Shows the panel of dialog `serial`, which stays up until the game closes it (main thread).
static void sdd_show_panel_main(uint32_t serial, NSString *title, NSString *text, NSString *info, bool with_bar,
                                uint32_t progress) {
    if (g_sdd_panel) [g_sdd_panel orderOut:nil];
    [NSApplication sharedApplication];
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 480, 120)
                                                styleMask:NSWindowStyleMaskTitled
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    panel.title = title;
    panel.releasedWhenClosed = NO;
    panel.floatingPanel = YES;
    NSStackView *stack = [[NSStackView alloc] init];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeCenterX;
    stack.spacing = 10;
    stack.edgeInsets = NSEdgeInsetsMake(16, 20, 16, 20);
    if (info.length) [stack addArrangedSubview:sdd_label(info, 11, false)];
    if (text.length) [stack addArrangedSubview:sdd_label(text, 13, true)];
    NSProgressIndicator *bar = nil;
    if (with_bar) {
        bar = [[NSProgressIndicator alloc] init];
        bar.style = NSProgressIndicatorStyleBar;
        bar.indeterminate = NO;
        bar.minValue = 0;
        bar.maxValue = 100;
        bar.doubleValue = progress > 100 ? 100 : progress;
        [bar.widthAnchor constraintEqualToConstant:440].active = YES;
        [stack addArrangedSubview:bar];
    }
    panel.contentView = stack;
    [panel center];
    [panel orderFrontRegardless];
    g_sdd_panel = panel;
    g_sdd_panel_bar = bar;
    g_sdd_panel_serial = serial;
}

bool ps4_savedata_dialog_ui_show(const SddSpec *s, uint32_t serial) {
    if (!sdd_can_show()) return false;
    @autoreleasepool {
        // Everything the window needs is copied now: the spec belongs to the library.
        SddContent *c = malloc(sizeof(*c));
        if (!c) abort();
        ps4_savedata_dialog_describe(s, c);
        NSString *title = sdd_ns(c->title), *text = sdd_ns(c->text), *info = sdd_ns(c->info);
        const bool list_mode = s->mode == ORBIS_SAVE_DATA_DIALOG_MODE_LIST;
        const bool with_bar = c->with_bar, second_cancels = c->second_cancels;
        const uint32_t progress = s->progress;
        const int focus = s->focus;
        NSMutableArray<NSString *> *labels = [NSMutableArray array];
        if (c->list) {
            char label[1536];
            for (int i = 0; i < s->entry_count; i++) {
                ps4_savedata_dialog_entry_label(&s->entries[i], label, sizeof(label));
                [labels addObject:sdd_ns(label)];
            }
        }
        NSMutableArray<NSString *> *buttons = [NSMutableArray array];
        for (int i = 0; i < c->button_count; i++) [buttons addObject:sdd_ns(c->buttons[i])];
        free(c);
        if (buttons.count == 0) {
            dispatch_async(dispatch_get_main_queue(), ^{
                sdd_show_panel_main(serial, title, text, info, with_bar, progress);
            });
        } else {
            dispatch_async(dispatch_get_main_queue(), ^{
                sdd_show_alert_main(serial, list_mode, title, text, info, labels, focus, buttons, second_cancels);
            });
        }
    }
    return true;
}

void ps4_savedata_dialog_ui_progress(uint32_t serial, uint32_t percent) {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_sdd_panel_bar && g_sdd_panel_serial == serial) g_sdd_panel_bar.doubleValue = percent > 100 ? 100 : percent;
    });
}

void ps4_savedata_dialog_ui_dismiss(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (g_sdd_alert) [NSApp abortModal];
        if (g_sdd_panel) {
            [g_sdd_panel orderOut:nil];
            g_sdd_panel = nil;
            g_sdd_panel_bar = nil;
        }
    });
}
