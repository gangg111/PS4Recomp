// SPDX-License-Identifier: GPL-2.0-or-later
// macOS host layer of the settings (ps4_settings.c, ps4_settings.h): a Cocoa window asks for them
// on the first launch and whenever Option is held at startup, and Cmd+, opens it as a sheet of the
// game window (ps4_host_settings_show). The window is in the macOS user language; it offers the
// languages the game's data has.

#import <Cocoa/Cocoa.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps4_language.h"
#include "ps4_settings.h"
#include "ps4_settings_text.h"
#include "recomp_runtime.h"

int ps4_host_system_language(uint32_t set) {
    @autoreleasepool {
        const char *locales[32];
        int n = 0;
        for (NSString *l in [NSLocale preferredLanguages]) {
            if (n < 32) locales[n++] = l.UTF8String;
        }
        return ps4_language_pick(locales, n, set);
    }
}

static NSString *text(Ps4SettingsText id) { return @(ps4_settings_text(ps4_host_ui_language(), id)); }

void ps4_host_settings_default_dir(char *out, size_t n) {
    const char *home = getenv("HOME");
    snprintf(out, n, "%s/Library/Application Support/PS4Recomp/settings", home ? home : ".");
}

static NSAlert *notice(Ps4SettingsText id) {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = text(id);
    [alert addButtonWithTitle:text(ST_OK)];
    return alert;
}

@interface PS4SettingsForm : NSObject
@property(nonatomic) NSAlert *alert;
@property(nonatomic) NSPopUpButton *lang; // the items' tags are Orbis codes
@property(nonatomic) NSPopUpButton *metal; 
@property(nonatomic) NSButton *pro, *upscale, *hud, *vibration, *remember;
@end

@implementation PS4SettingsForm
@end

static NSButton *checkbox(Ps4SettingsText id, bool on, bool locked) {
    NSButton *b = [NSButton checkboxWithTitle:text(id) target:nil action:nil];
    b.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    b.enabled = !locked;
    return b;
}

// The settings window showing s; in_game adds what only applies while the game runs.
static PS4SettingsForm *make_form(const Ps4SettingsFile *s, bool in_game) {
    PS4SettingsForm *f = [[PS4SettingsForm alloc] init];
    f.alert = [[NSAlert alloc] init];
    f.alert.messageText = text(ST_TITLE);
    f.alert.informativeText = in_game ? text(ST_RUNNING) : text(ST_HINT);

    f.lang = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    // A language chosen before stays selectable even when the game's data does not name it.
    const Ps4SettingsLocks *locked = ps4_settings_locks();
    uint32_t set = ps4_settings_available_langs();
    if (s->lang >= 0 && s->lang < PS4_LANG_COUNT) set |= 1u << s->lang;
    for (int i = 0; i < PS4_LANG_COUNT; i++) {
        if (!(set >> i & 1)) continue;
        [f.lang addItemWithTitle:@(ps4_languages[i].title)];
        f.lang.lastItem.tag = i;
    }
    [f.lang selectItemWithTag:s->lang];
    f.lang.enabled = !locked->lang;
    f.lang.accessibilityLabel = text(ST_LANGUAGE);

    f.pro = checkbox(ST_PRO, s->pro, locked->pro);
    f.metal = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [f.metal addItemWithTitle:text(ST_METAL3)];
    f.metal.lastItem.tag = 3;
    [f.metal addItemWithTitle:text(ST_METAL4)];
    f.metal.lastItem.tag = 4;
    [f.metal selectItemWithTag:s->metal];
    f.metal.enabled = !locked->metal;
    f.metal.accessibilityLabel = text(ST_GFX_BACKEND);

    f.upscale = checkbox(ST_UPSCALE, s->upscale, locked->upscale);
    f.hud = checkbox(ST_HUD, s->hud, locked->hud);
    f.vibration = checkbox(ST_VIBRATION, s->vibration, locked->vibration);
    f.remember = checkbox(ST_REMEMBER, true, false);
    NSStackView *stack = [NSStackView stackViewWithViews:@[
        [NSTextField labelWithString:text(ST_LANGUAGE)], f.lang, [NSTextField labelWithString:text(ST_GFX_BACKEND)], f.metal, f.pro, f.upscale, f.hud, f.vibration, f.remember
    ]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 8;
    if (ps4_host_ui_language() == PS4_LANG_ARABIC) {
        stack.userInterfaceLayoutDirection = NSUserInterfaceLayoutDirectionRightToLeft;
        for (NSView *v in stack.arrangedSubviews) {
            v.userInterfaceLayoutDirection = NSUserInterfaceLayoutDirectionRightToLeft;
        }
    }
    const NSSize size = stack.fittingSize;
    stack.frame = NSMakeRect(0, 0, MAX(size.width, 300), size.height);
    f.alert.accessoryView = stack;
    [f.alert addButtonWithTitle:text(ST_OK)];
    if (in_game) {
        NSButton *cancel = [f.alert addButtonWithTitle:text(ST_CANCEL)];
        cancel.keyEquivalent = @"\033";
    }
    return f;
}

// s with what the user chose in the form. Options set by the environment keep the stored value.
static void read_form(PS4SettingsForm *f, Ps4SettingsFile *s) {
    const Ps4SettingsLocks *locked = ps4_settings_locks();
    if (!locked->lang) s->lang = (int)f.lang.selectedTag;
    if (!locked->pro) s->pro = f.pro.state == NSControlStateValueOn;
    if (!locked->metal) s->metal = (int)f.metal.selectedTag;
    if (!locked->upscale) s->upscale = f.upscale.state == NSControlStateValueOn;
    if (!locked->hud) s->hud = f.hud.state == NSControlStateValueOn;
    if (!locked->vibration) s->vibration = f.vibration.state == NSControlStateValueOn;
}

static void show_startup_dialog(Ps4SettingsFile *s) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        const Ps4SettingsFile shown = ps4_settings_shown(s);
        PS4SettingsForm *f = make_form(&shown, false);
        [NSApp activateIgnoringOtherApps:YES];
        [f.alert runModal];
        read_form(f, s);
        if (f.remember.state == NSControlStateValueOn && !ps4_settings_save(s)) [notice(ST_SAVE_FAILED) runModal];
    }
}

void ps4_host_startup_settings(Ps4SettingsFile *s, bool stored) {
    const bool option_held = ([NSEvent modifierFlags] & NSEventModifierFlagOption) != 0;
    if (stored && !option_held) return;
    if ([NSThread isMainThread]) {
        show_startup_dialog(s);
    } else {
        __block Ps4SettingsFile bs = *s;
        dispatch_sync(dispatch_get_main_queue(), ^{ show_startup_dialog(&bs); });
        *s = bs;
    }
}

static void begin_sheet(NSAlert *alert, NSWindow *window, void (^done)(NSModalResponse)) {
    alert.window.preventsApplicationTerminationWhenModal = NO;
    [alert beginSheetModalForWindow:window
                  completionHandler:^(NSModalResponse r) {
                      [alert.window orderOut:nil];
                      done(r);
                  }];
}

static void ask_restart(NSWindow *window, void (*closed)(void)) {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = text(ST_RESTART_TITLE);
    alert.informativeText = text(ST_RESTART_TEXT);
    [alert addButtonWithTitle:text(ST_LATER)]; // the default: a restart loses unsaved progress
    [alert addButtonWithTitle:text(ST_RESTART_NOW)];
    begin_sheet(alert, window, ^(NSModalResponse r) {
        if (r == NSAlertSecondButtonReturn) {
            const int err = ps4_host_restart();
            fprintf(stderr, "[ps4-settings] restart failed: %s\n", strerror(err));
            begin_sheet(notice(ST_RESTART_FAILED), window, ^(NSModalResponse r2) {
                (void)r2;
                closed();
            });
            return;
        }
        closed();
    });
}

void ps4_host_settings_show(void *ns_window, void (*closed)(void)) {
    ps4_host_settings_init();
    NSWindow *window = (__bridge NSWindow *)ns_window;
    const Ps4SettingsFile stored_now = ps4_settings_stored();
    const Ps4SettingsFile shown = ps4_settings_shown(&stored_now);
    PS4SettingsForm *f = make_form(&shown, true);
    begin_sheet(f.alert, window, ^(NSModalResponse r) {
        if (r != NSAlertFirstButtonReturn) {
            closed();
            return;
        }
        const Ps4SettingsFile stored = ps4_settings_stored();
        Ps4SettingsFile s = stored;
        read_form(f, &s);
        ps4_settings_apply_live(&s);
        if (f.remember.state != NSControlStateValueOn) {
            // Only for this run: the language and Pro mode cannot change in it.
            s.lang = stored.lang;
            s.pro = stored.pro;
            s.metal = stored.metal;
            ps4_settings_set_stored(&s);
            closed();
            return;
        }
        if (!ps4_settings_save(&s)) {
            begin_sheet(notice(ST_SAVE_FAILED), window, ^(NSModalResponse r2) {
                (void)r2;
                closed();
            });
            return;
        }
        ps4_settings_set_stored(&s);
        if (ps4_settings_needs_restart(&s)) {
            ask_restart(window, closed);
        } else {
            closed();
        }
    });
}
