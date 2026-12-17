/* RetroArch - A frontend for libretro.
 * Copyright (C) 2013-2014 - Jason Fetters
 * Copyright (C) 2011-2017 - Daniel De Matteis
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#import <objc/objc-runtime.h>
#include "../../apple_runtime.h"
#include <dlfcn.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>

#include <mach/task.h>
#include <mach/mach_init.h>
#include <mach/mach_port.h>

#include <boolean.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <queues/task_queue.h>
#include <retro_timers.h>

#include <defines/cocoa_defines.h>
#include "cocoa/cocoa_common.h"
#include "cocoa/apple_platform.h"

/* The Carbon Process Manager's TransformProcessType(), the fallback for
 * promoting a bare-binary process to a foreground GUI app on a system
 * without -setActivationPolicy:.  See main() below.  Declared in every
 * SDK, deprecated since 10.9 and still present; the choice between the
 * two is made at runtime, not here. */
#include <ApplicationServices/ApplicationServices.h>

/* For NX_DEVICE*KEYMASK - the device-specific L/R modifier-key bits that
 * ride in NSEvent.modifierFlags alongside the coalesced high-order bits. */
#include <IOKit/hidsystem/IOLLEvent.h>

#ifdef HAVE_METAL
#include "../../gfx/drivers/metal.h"
#endif

#include "../ui_companion_driver.h"
#include "../../gfx/video_display_server.h"
#include "../../input/drivers/cocoa_input.h"
#include "../../input/drivers_keyboard/keyboard_event_apple.h"
#include "../../frontend/frontend.h"
#include "../../configuration.h"
#include "../../paths.h"
#include "../../core.h"
#include "../../menu/menu_cbs.h"
#include "../../menu/menu_displaylist.h"
#include "../../retroarch.h"
#include "../../tasks/task_content.h"
#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"
#include "../../defaults.h"
#include "../../playlist.h"
#include "../../core_info.h"

#include "ui_cocoa.h"

#ifdef HAVE_SWIFT
#import "RetroArch-Swift.h"
#endif

#ifdef HAVE_MIST
#include "../../steam/steam.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_setting.h"
#endif

/* Selectors this file names with @selector() for methods newer than an
 * old SDK (each call is behind -respondsToSelector: or a version
 * check): declared for -Wundeclared-selector only where the SDK has
 * none, and never implemented, so @selector() stays a constant. */
#if !defined(MAC_OS_X_VERSION_10_6) || MAC_OS_X_VERSION_MAX_ALLOWED < MAC_OS_X_VERSION_10_6
@interface NSObject (RetroArchSelectors106)
- (void)setDirectoryURL:(NSURL *)url;
- (void)setActivationPolicy:(NSInteger)policy;
@end
#endif
@interface NSObject (RetroArchSelectors107)
- (void)toggleFullScreen:(id)sender;
@end
#if !defined(MAC_OS_X_VERSION_10_9) || MAC_OS_X_VERSION_MAX_ALLOWED < MAC_OS_X_VERSION_10_9
@interface NSObject (RetroArchSelectors109)
- (id)beginActivityWithOptions:(unsigned long long)options reason:(NSString *)reason;
- (void)endActivity:(id)activity;
@end
#endif

typedef struct ui_application_cocoa
{
   void *empty;
} ui_application_cocoa_t;

/* TODO/FIXME - static global variables */
static int waiting_argc;
static char **waiting_argv;
static bool cocoa_termination_pending;
static bool cocoa_window_restored;
static bool cocoa_started;
static bool cocoa_launching;
static bool cocoa_documents_probed;
/* Written once before the probe thread starts, read only by it. */
static char cocoa_documents_dir[PATH_MAX_LENGTH];

extern id<ApplePlatform> apple_platform;

bool frontend_darwin_documents_dir(char *s, size_t len);

static void* ui_window_cocoa_init(void)
{
   return NULL;
}

static void ui_window_cocoa_destroy(void *data)
{
   /* The window is owned by the application delegate for the life of
    * the process; there is nothing to tear down per view here. */
}

static void ui_window_cocoa_set_focused(void *data)
{
    ui_window_cocoa_t *cocoa = (ui_window_cocoa_t*)data;
    CocoaView *cocoa_view    = (BRIDGE CocoaView*)cocoa->data;
    [[cocoa_view window] makeKeyAndOrderFront:nil];
}

static void ui_window_cocoa_set_visible(void *data,
        bool set_visible)
{
    ui_window_cocoa_t *cocoa = (ui_window_cocoa_t*)data;
    CocoaView *cocoa_view    = (BRIDGE CocoaView*)cocoa->data;
    if (set_visible)
        [[cocoa_view window] makeKeyAndOrderFront:nil];
    else
        [[cocoa_view window] orderOut:nil];
}

/* data is video_st->display_userdata, which cocoa_common.m sets to the
 * CocoaView itself - the raw object, not a ui_window_cocoa_t around it -
 * so it is cast straight to the view. The other entry points in this
 * table expect the wrapper; only Win32 calls them, with its own struct,
 * and nothing calls them here. */
static void ui_window_cocoa_set_title(void *data, const char *buf)
{
   CocoaView *cocoa_view = (BRIDGE CocoaView*)data;
   NSString  *title;

   if (!cocoa_view || !buf)
      return;

   /* buf is lent only until the video thread takes the next title,
    * so the string is made here, on the calling thread. Owned
    * rather than autoreleased: under threaded video this runs on the
    * video thread, which has no autorelease pool, and an autoreleased
    * object there is simply leaked under MRC. The title is content and
    * core names, which can carry a filename in whatever encoding a
    * foreign filesystem wrote it in; a byte sequence that is not UTF-8
    * yields nil, and -[NSWindow setTitle:] throws on nil, so fall back
    * to Latin-1, which accepts any bytes. */
   title = [[NSString alloc] initWithUTF8String:buf];
   if (!title)
      title = [[NSString alloc] initWithCString:buf
            encoding:NSISOLatin1StringEncoding];
   if (!title)
      return;

   /* AppKit is main-thread-only. Under threaded video this is reached
    * from the video thread (gl3_frame -> video_driver_update_title), so
    * the set is marshalled onto the main thread without waiting - the
    * video thread's lock must never be held while waiting on main.
    * performSelectorOnMainThread: is the Foundation way, on every OS X
    * back to 10.0, so there is no SDK gate and no GCD; it costs one
    * run-loop source signal, the same as a dispatch to the main queue,
    * for a title that changes a few times a session. The target is the
    * view, whose -setWindowTitle: does the -window lookup on main where
    * that AppKit state belongs. The perform retains title until it has
    * run, so the alloc above is released here under MRC either way; a
    * no-op under ARC. */
   if ([NSThread isMainThread])
      [cocoa_view setWindowTitle:title];
   else
      [cocoa_view performSelectorOnMainThread:@selector(setWindowTitle:)
            withObject:title waitUntilDone:NO];
   RARCH_RELEASE(title);
}

static void ui_window_cocoa_set_droppable(void *data, bool droppable)
{
   ui_window_cocoa_t *cocoa = (ui_window_cocoa_t*)data;
   CocoaView *cocoa_view    = (BRIDGE CocoaView*)cocoa->data;

   if (droppable)
   {
      /* The same two types CocoaView registers for itself and reads
       * back in -draggingEntered:.  The 10.6 NSPasteboardTypeColor
       * and 10.13 NSPasteboardTypeFileURL are different type strings,
       * which the drop handler does not look for. */
      NSArray *types = [[NSArray alloc] initWithObjects:
            RARCH_PBOARD_TYPE_COLOR, RARCH_PBOARD_TYPE_FILENAMES, nil];
      [[cocoa_view window] registerForDraggedTypes:types];
      RARCH_RELEASE(types);
   }
   else
      [[cocoa_view window] unregisterDraggedTypes];
}

static bool ui_window_cocoa_focused(void *data)
{
   ui_window_cocoa_t *cocoa = (ui_window_cocoa_t*)data;
   CocoaView *cocoa_view    = (BRIDGE CocoaView*)cocoa->data;
   return cocoa_view.window.isMainWindow;
}

static ui_window_t ui_window_cocoa = {
   ui_window_cocoa_init,
   ui_window_cocoa_destroy,
   ui_window_cocoa_set_focused,
   ui_window_cocoa_set_visible,
   ui_window_cocoa_set_title,
   ui_window_cocoa_set_droppable,
   ui_window_cocoa_focused,
   "cocoa"
};

static bool ui_browser_window_cocoa_open(ui_browser_window_state_t *state)
{
   NSOpenPanel *panel = [NSOpenPanel openPanel];

   /* filters is the one extension to allow; filters_title labels it
    * where a picker shows filter names, which this panel does not. */
   if (state->filters && *state->filters)
   {
      NSString *ext = BOXSTRING(state->filters);
      id utt;
      /* -setAllowedFileTypes: (10.3) is deprecated in 12.0 for
       * -setAllowedContentTypes: and UTTypes (11.0): 11 on gives the
       * panel a content type, earlier releases the extension; both by
       * selector. */
      if (     apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), 0, 0)
            && (utt = apple_rt_class("UTType")))
      {
         id t = apple_rt_get_id_arg(utt,
               sel_registerName("typeWithFilenameExtension:"), ext);
         if (t)
            apple_rt_send_id(panel, sel_registerName("setAllowedContentTypes:"),
                  [NSArray arrayWithObject:t]);
      }
      else
         apple_rt_send_id(panel, sel_registerName("setAllowedFileTypes:"),
               [NSArray arrayWithObject:ext]);
   }

   /* The panel's directory and result moved from paths to URLs in 10.6
    * (-setDirectoryURL: / -URL for -runModalForDirectory:file: /
    * -filename). Which generation this system has is asked at runtime,
    * not decided by the build SDK, and each generation's calls are sent
    * in a form the compiler accepts whether or not the SDK declares
    * them: performSelector: for an object argument or result,
    * objc_msgSend for an integer result. Everything else the panel is
    * told is 10.0 API. */
   {
      NSString *startdir = BOXSTRING(state->startdir);
      NSString *path     = nil;
      NSInteger response;

      [panel setTitle:NSLocalizedString(BOXSTRING(state->title), @"open panel")];
      [panel setCanChooseDirectories:NO];
      [panel setCanChooseFiles:YES];
      [panel setAllowsMultipleSelection:NO];
      [panel setTreatsFilePackagesAsDirectories:NO];

      if ([panel respondsToSelector:@selector(setDirectoryURL:)])
      {
         [panel performSelector:@selector(setDirectoryURL:)
               withObject:[NSURL fileURLWithPath:startdir]];
         response = [panel runModal];
         if (response == 1)
            path = [[panel performSelector:@selector(URL)] path];
      }
      else
      {
         response = ((NSInteger (*)(id, SEL, id, id))objc_msgSend)(panel,
               @selector(runModalForDirectory:file:), startdir, nil);
         if (response == 1)
            path = ((id (*)(id, SEL))objc_msgSend)(panel, @selector(filename));
      }

      if (response != 1 || !path)
         return false;
      state->result = strdup([path UTF8String]);
   }

   return true;
}

static bool ui_browser_window_cocoa_save(ui_browser_window_state_t *state)
{
   return false;
}

static ui_browser_window_t ui_browser_window_cocoa = {
   ui_browser_window_cocoa_open,
   ui_browser_window_cocoa_save,
   "cocoa"
};

static enum ui_msg_window_response ui_msg_window_cocoa_dialog(ui_msg_window_state *state, enum ui_msg_window_type type)
{
   NSInteger response;
   NSWindow *main_window = (BRIDGE NSWindow *)ui_companion_driver_get_main_window();
   NSAlert *alert        = [NSAlert new];
   RARCH_AUTORELEASE(alert);

   if (state->title && *state->title)
      [alert setMessageText:BOXSTRING(state->title)];
   [alert setInformativeText:BOXSTRING(state->text)];

   switch (state->buttons)
   {
      case UI_MSG_WINDOW_OK:
         [alert addButtonWithTitle:@"OK"];
         break;
      case UI_MSG_WINDOW_YESNO:
         [alert addButtonWithTitle:@"Yes"];
         [alert addButtonWithTitle:@"No"];
         break;
      case UI_MSG_WINDOW_OKCANCEL:
         [alert addButtonWithTitle:@"OK"];
         [alert addButtonWithTitle:@"Cancel"];
         break;
      case UI_MSG_WINDOW_YESNOCANCEL:
         [alert addButtonWithTitle:@"Yes"];
         [alert addButtonWithTitle:@"No"];
         [alert addButtonWithTitle:@"Cancel"];
         break;
   }

   switch (type)
   {
      case UI_MSG_WINDOW_TYPE_ERROR:
         [alert setAlertStyle:NSAlertStyleCritical];
         break;
      case UI_MSG_WINDOW_TYPE_WARNING:
         [alert setAlertStyle:NSAlertStyleWarning];
         break;
      case UI_MSG_WINDOW_TYPE_QUESTION:
         [alert setAlertStyle:NSAlertStyleInformational];
         break;
      case UI_MSG_WINDOW_TYPE_INFORMATION:
         [alert setAlertStyle:NSAlertStyleInformational];
         break;
   }

   /* The sheet is run as a modal loop either way.  The block form of
    * -beginSheetModalForWindow: is 10.9; it needs a compiler with
    * blocks and an SDK that declares it, and the system is then asked
    * whether it has it.  Everything else takes the 10.3 delegate form,
    * which every release still honours: -alertDidEnd:returnCode:
    * contextInfo: below stops the modal loop and -runModalForWindow:
    * returns the button. */
#if defined(__BLOCKS__) && defined(MAC_OS_X_VERSION_MAX_ALLOWED) && (MAC_OS_X_VERSION_MAX_ALLOWED >= 1090)
   if ([alert respondsToSelector:@selector(beginSheetModalForWindow:completionHandler:)])
   {
      [alert beginSheetModalForWindow:main_window
                    completionHandler:^(NSModalResponse returnCode) {
                       [[NSApplication sharedApplication] stopModalWithCode:returnCode];
                    }];
      response = [alert runModal];
   }
   else
#endif
   {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
      [alert beginSheetModalForWindow:main_window
                        modalDelegate:apple_platform
                       didEndSelector:sel_registerName("alertDidEnd:returnCode:contextInfo:")
                          contextInfo:nil];
#pragma GCC diagnostic pop
      response = [[NSApplication sharedApplication] runModalForWindow:[alert window]];
   }

   switch (state->buttons)
   {
      case UI_MSG_WINDOW_OKCANCEL:
         if (response == NSAlertSecondButtonReturn)
            return UI_MSG_RESPONSE_CANCEL;
         /* fall-through */
      case UI_MSG_WINDOW_OK:
         if (response == NSAlertFirstButtonReturn)
            return UI_MSG_RESPONSE_OK;
         break;
      case UI_MSG_WINDOW_YESNOCANCEL:
         if (response == NSAlertThirdButtonReturn)
            return UI_MSG_RESPONSE_CANCEL;
         /* fall-through */
      case UI_MSG_WINDOW_YESNO:
         if (response == NSAlertFirstButtonReturn)
            return UI_MSG_RESPONSE_YES;
         if (response == NSAlertSecondButtonReturn)
            return UI_MSG_RESPONSE_NO;
         break;
   }

   return UI_MSG_RESPONSE_NA;
}

static enum ui_msg_window_response ui_msg_window_cocoa_error(ui_msg_window_state *state)
{
   return ui_msg_window_cocoa_dialog(state, UI_MSG_WINDOW_TYPE_ERROR);
}

static enum ui_msg_window_response ui_msg_window_cocoa_information(ui_msg_window_state *state)
{
   return ui_msg_window_cocoa_dialog(state, UI_MSG_WINDOW_TYPE_INFORMATION);
}

static enum ui_msg_window_response ui_msg_window_cocoa_question(ui_msg_window_state *state)
{
   return ui_msg_window_cocoa_dialog(state, UI_MSG_WINDOW_TYPE_QUESTION);
}

static enum ui_msg_window_response ui_msg_window_cocoa_warning(ui_msg_window_state *state)
{
   return ui_msg_window_cocoa_dialog(state, UI_MSG_WINDOW_TYPE_WARNING);
}

static ui_msg_window_t ui_msg_window_cocoa = {
   ui_msg_window_cocoa_error,
   ui_msg_window_cocoa_information,
   ui_msg_window_cocoa_question,
   ui_msg_window_cocoa_warning,
   "cocoa"
};

static void* ui_application_cocoa_initialize(void)
{
   return NULL;
}

static void ui_application_cocoa_process_events(void)
{
   /* Intentionally empty. The CFRunLoopObserver (kCFRunLoopBeforeWaiting)
    * fires after the run loop has already processed pending events, so
    * manual event polling here is unnecessary and just adds overhead. */
}

static ui_application_t ui_application_cocoa = {
   ui_application_cocoa_initialize,
   ui_application_cocoa_process_events,
   NULL,
   false,
   "cocoa"
};

@interface CommandPerformer : NSObject
{
   void *data;
   enum event_command cmd;
}
@end /* @interface CommandPerformer */

@implementation CommandPerformer

- (id)initWithData:(void *)userdata command:(enum event_command)command
{
   self = [super init];
   if (!self)
      return self;

   self->data = userdata;
   self->cmd  = command;

   return self;
}

- (void)perform
{
   command_event(self->cmd, self->data);
}

@end /* @implementation CommandPerformer */

/* RAWindow : NSWindow override.  This is the NSWindow-level sendEvent:
 * hook that AppKit calls unconditionally for every event destined for
 * this window.  Doing it here (rather than subclassing NSApplication)
 * means we don't depend on NSPrincipalClass being set in Info.plist,
 * and every video driver shares one event-dispatch architecture. */
@interface RAWindow : NSWindow
@end

@implementation RAWindow

/* A borderless NSWindow (no NSWindowStyleMaskTitled) cannot become
 * the key window by default - titled is an implicit prerequisite
 * unless this returns YES explicitly.  The windowed-mode RAWindow
 * is titled so this has no effect there, but the borderless
 * full-screen RAWindow made by -[RetroArch_OSX
 * enterBorderlessFullScreen] needs it to receive keystrokes. */
- (BOOL)canBecomeKeyWindow { return YES; }
/* Likewise main: -makeMainWindow asserts on a window that cannot. */
- (BOOL)canBecomeMainWindow { return YES; }

#define CONVERT_POINT() [[apple_platform renderView] convertPoint:[event locationInWindow] fromView:nil]

- (void)keyDown:(NSEvent *)theEvent
{
   switch([theEvent keyCode])
   {
      case 0x35: /* Escape */
         break;
      default:
         [super keyDown:theEvent];
   }
}

- (void)sendEvent:(NSEvent *)event {
   /* Bracket syntax throughout - GCC 4.0 on the pre-Obj-C-2.0 10.5
    * SDK doesn't accept dot-syntax on NSEvent's plain getter methods
    * (they aren't declared as @property there).  Modern clang emits
    * identical code for either form. */
   NSEventType event_type = [event type];

   [super sendEvent:event];

   if (!cocoa_started)
      return;

   switch ((int32_t)event_type)
   {
      case NSEventTypeKeyDown:
      case NSEventTypeKeyUp:
         {
            /* A key event carries one character, a few after a dead
             * key; past what fits here the rest is dropped. */
            uint16_t units[16];
            uint32_t chars[16];
            size_t i, n;
            NSString* ch              = [event characters];
            NSUInteger len            = [ch length];
            uint32_t mod              = 0;
            bool down                 = (event_type == NSEventTypeKeyDown);
            NSUInteger mods           = [event modifierFlags];
            uint16_t keycode          = [event keyCode];

            if (len > sizeof(units) / sizeof(units[0]))
               len = sizeof(units) / sizeof(units[0]);
            [ch getCharacters:units range:NSMakeRange(0, len)];
            n = utf16_conv_utf32(chars, sizeof(chars) / sizeof(chars[0]),
                  units, len);
            /* Function keys (arrows, F1-F35, forward delete...) report a
             * private-use character, U+F700-U+F8FF; they type nothing. */
            for (i = 0; i < n; i++)
               if (chars[i] >= 0xF700 && chars[i] <= 0xF8FF)
                  chars[i] = 0;

            if (mods & NSEventModifierFlagCapsLock)
               mod |= RETROKMOD_CAPSLOCK;
            if (mods & NSEventModifierFlagShift)
               mod |=  RETROKMOD_SHIFT;
            if (mods & NSEventModifierFlagControl)
               mod |=  RETROKMOD_CTRL;
            if (mods & NSEventModifierFlagOption)
               mod |= RETROKMOD_ALT;
            if (mods & NSEventModifierFlagCommand)
               mod |= RETROKMOD_META;
            if (mods & NSEventModifierFlagNumericPad)
               mod |=  RETROKMOD_NUMLOCK;

            /* The key with the first character, then the rest in text
             * order as character-only events. Key code 0 is the A key
             * here, so those go past apple_input_keyboard_event. */
            apple_input_keyboard_event(down,
                  keycode, n ? chars[0] : 0, mod, RETRO_DEVICE_KEYBOARD);
            if ((mod & RETROKMOD_META) && down)
               apple_input_keyboard_event(false,
                     keycode, n ? chars[0] : 0, mod, RETRO_DEVICE_KEYBOARD);

            for (i = 1; i < n; i++)
               if (chars[i])
                  input_keyboard_event(down, RETROK_UNKNOWN,
                        chars[i], mod, RETRO_DEVICE_KEYBOARD);
         }
         break;
      case NSEventTypeFlagsChanged:
         {
            /* Bits we treat as modifier-key transitions: the eight device-
             * specific L/R masks from IOKit plus CapsLock (which has no
             * device-specific bit).  Everything else in modifierFlags is
             * metadata - notably kCGEventFlagMaskNonCoalesced (0x100) - and
             * must not be interpreted as a key press, or we end up
             * synthesising phantom events (a toggle of 0x100 with kc=0 used
             * to translate to MAC_NATIVE_TO_HID[0]==KEY_A, stuck forever). */
            static const NSUInteger mod_mask =
                    NX_DEVICELCTLKEYMASK
                  | NX_DEVICELSHIFTKEYMASK
                  | NX_DEVICERSHIFTKEYMASK
                  | NX_DEVICELCMDKEYMASK
                  | NX_DEVICERCMDKEYMASK
                  | NX_DEVICELALTKEYMASK
                  | NX_DEVICERALTKEYMASK
                  | NX_DEVICERCTLKEYMASK
                  | NSEventModifierFlagCapsLock;
            static NSUInteger old_flags           = 0;
            NSUInteger new_flags                  = [event modifierFlags];
            NSUInteger changed_flags              = (new_flags ^ old_flags) & mod_mask;
            uint16_t keycode                      = [event keyCode];
            bool down                             = false;

            /* Determine if the changed modifier is being pressed or released
             * by checking if it's set in the new flags */
            if (changed_flags != 0)
            {
               /* Find which specific modifier changed and its new state */
               NSUInteger single_change = changed_flags & -changed_flags; /* Isolate rightmost bit */
               down = (new_flags & single_change) != 0;

               apple_input_keyboard_event(down, keycode,
                     0, (uint32_t)new_flags, RETRO_DEVICE_KEYBOARD);
            }

            old_flags = new_flags;
         }
         break;
        case NSEventTypeMouseMoved:
        case NSEventTypeLeftMouseDragged:
        case NSEventTypeRightMouseDragged:
        case NSEventTypeOtherMouseDragged:
         {
            CGFloat delta_x             = [event deltaX];
            CGFloat delta_y             = [event deltaY];
            NSPoint pos                 = CONVERT_POINT();
            cocoa_input_mouse_moved((int16_t)delta_x, (int16_t)delta_y,
                  (int16_t)pos.x, (int16_t)pos.y);
         }
         break;
      case NSEventTypeScrollWheel:
         /* TODO/FIXME - properly implement. */
         break;
       case NSEventTypeLeftMouseDown:
       case NSEventTypeRightMouseDown:
       case NSEventTypeOtherMouseDown:
       {
           NSInteger number      = [event buttonNumber];
           NSPoint pos           = CONVERT_POINT();
           if (pos.y < 0)
               return;
           cocoa_input_mouse_button((unsigned)number, true, true);
       }
           break;
      case NSEventTypeLeftMouseUp:
      case NSEventTypeRightMouseUp:
      case NSEventTypeOtherMouseUp:
         {
            NSInteger number      = [event buttonNumber];
            NSPoint pos           = CONVERT_POINT();
            if (pos.y < 0)
               return;
            cocoa_input_mouse_button((unsigned)number, false, true);
         }
         break;
      default:
         break;
   }
}

@end

@implementation WindowListener

@synthesize window = _window;

/* Similarly to SDL, we'll respond to key events
 * by doing nothing so we don't beep.
 */
- (void)flagsChanged:(NSEvent *)event { }
- (void)keyDown:(NSEvent *)event { }
- (void)keyUp:(NSEvent *)event { }

/* Another window of this app took the keyboard - the desktop companion,
 * a panel. Every key that is down right now will be released into that
 * window, so this window never sees the key-up: the key stays "held" in
 * the input driver's key state, and a held key is exactly what the menu's flush-and-
 * wait-for-release (input_driver_hold_held_input()) waits on -
 * for ever, since the release never arrives. That was the desktop
 * companion's "keyboard does not come back after closing it": the hotkey
 * that opened it was still down when the companion took the keyboard.
 * Same treatment as losing the application's active state. */
- (void)windowDidResignKey:(NSNotification *)notification
{
   apple_input_keyboard_reset();
}

- (void)windowDidBecomeKey:(NSNotification *)notification
{
   settings_t *settings             = config_get_ptr();
   video_display_server_set_window_opacity(settings->uints.video_window_opacity);
   video_display_server_set_window_decorations(settings->bools.video_window_show_decorations);
}

/* Records the windowed geometry for the remember-position setting.
 * Bracket syntax throughout: -styleMask and -frame are plain methods
 * on the 10.5 SDK, where GCC 4.0 has no dot syntax for them.  The
 * full-screen bit is tested as a number for the same reason (see
 * RARCH_NSWINDOWSTYLEMASK_FULLSCREEN); the pre-10.7 borderless
 * full-screen mode never moves or resizes this window, so it needs no
 * test here. */
- (void)rememberWindowGeometry
{
   settings_t *settings             = config_get_ptr();
   bool window_save_positions       = settings->bools.video_window_save_positions;
   NSRect contentRect;

   if (!window_save_positions)
      return;
   if ([_window styleMask] & RARCH_NSWINDOWSTYLEMASK_FULLSCREEN)
      return;

   contentRect                            = [_window contentRectForFrameRect:[_window frame]];
   settings->uints.window_position_pos    = VIDEO_POS_PACK(
         (int)contentRect.origin.x,
         (int)contentRect.origin.y);
   settings->uints.window_position_dims   = VIDEO_SCALE_PACK(
         (unsigned)contentRect.size.width,
         (unsigned)contentRect.size.height);
}

- (void)windowDidMove:(NSNotification *)notification   { [self rememberWindowGeometry]; }
- (void)windowDidResize:(NSNotification *)notification { [self rememberWindowGeometry]; }

@end

static NSStatusItem *statusBarItem = nil;

@implementation RetroArch_OSX

#if defined(__BLOCKS__)
+ (void)restoreWindowWithIdentifier:(NSString *)identifier
                             state:(NSCoder *)state
                 completionHandler:(void (^)(NSWindow *, NSError *))completionHandler
{
   RetroArch_OSX *delegate = (RetroArch_OSX *)[NSApp delegate];
   (void)state;
   if ([identifier isEqualToString:@"RetroArchMainWindow"] && delegate.window)
   {
      cocoa_window_restored = true;
      completionHandler(delegate.window, nil);
   }
   else
      completionHandler(nil, nil);
}
#endif

/* Written out rather than synthesized: a synthesized retain property
 * calls objc_setProperty / objc_getProperty, which the 10.4 runtime
 * does not have, and this is what keeps a 10.4-target binary from
 * launching on Tiger. */
- (NSWindow *)window { return _window; }

- (void)setWindow:(NSWindow *)window
{
   if (window == _window)
      return;
   (void)RARCH_RETAIN(window);
   RARCH_RELEASE(_window);
   _window = window;
}

#if !__has_feature(objc_arc)
/* ARC auto-generates -dealloc from strong ivars and forbids explicit
 * overrides that just call [super dealloc].  On MRR we have to release
 * _window manually.  See cocoa_defines.h for the ARC/MRR macro story. */
- (void)dealloc
{
   /* Make sure any outstanding NSProcessInfo activity is ended and
    * released.  Without this, quitting while the screensaver is
    * suspended would leak both the activity assertion (leaving
    * display-sleep disabled system-wide until reboot) and the
    * retained token itself. */
   if (_sleepActivity)
   {
      NSProcessInfo *pi = [NSProcessInfo processInfo];
      id token          = _sleepActivity;
      _sleepActivity    = nil;
      if ([pi respondsToSelector:@selector(endActivity:)])
         [pi performSelector:@selector(endActivity:) withObject:token];
      RARCH_RELEASE(token);
   }
   /* _renderView is kept at +1 by setViewType:; release the balance
    * here so the last view-type's render view does not leak at
    * shutdown.  Safe when nil. */
   RARCH_RELEASE(_renderView);
   /* _listener was created with +new (+1) in applicationDidFinishLaunching:
    * and installed as the window's delegate / nextResponder, which are
    * unretained relationships.  Release our own retain so the listener
    * does not leak at shutdown. */
   RARCH_RELEASE(_listener);
   RARCH_RELEASE(_fullscreenWindow);
   RARCH_RELEASE(_window);
   RARCH_SUPER_DEALLOC();
}
#endif

#define NS_WINDOW_COLLECTION_BEHAVIOR_FULLSCREEN_PRIMARY (1 << 7)

- (void)probeDocuments:(id)unused
{
   DIR *dir;
   RARCH_AUTORELEASEPOOL_BEGIN
   if ((dir = opendir(cocoa_documents_dir)))
      closedir(dir);
   [self performSelectorOnMainThread:@selector(documentsProbed)
                          withObject:nil
                       waitUntilDone:NO];
   RARCH_AUTORELEASEPOOL_END
}

- (void)startRetroArch
{
   cocoa_launching = true;

   _listener = [WindowListener new];
   [_listener setWindow:self.window];

   [self.window setNextResponder:_listener];
   [self.window setDelegate:_listener];

   if (rarch_main(waiting_argc, waiting_argv, NULL))
   {
      /* AppKit ends the process with exit(0); the flag makes
       * -applicationWillTerminate: report the failure instead. */
      retroarch_main_quit_failure();
      [[NSApplication sharedApplication] terminate:nil];
      return;
   }
   cocoa_started         = true;

   cocoa_window_restored = false;
   waiting_argc = 0;

   [self setupMainWindow];

#if HAVE_SWIFT
   if (apple_runtime_available(APPLE_RUNTIME_VER(13, 0, 0), 0, 0))
      apple_rt_send_void(apple_rt_class("RetroArchAppShortcuts"),
            sel_registerName("updateAppShortcuts"));
#endif

#ifdef HAVE_QT
   /* I think the draw observer should be absolutely fine for qt but I'm not testing it;
    * whoever does test it and confirm it works can just delete this */
   [self performSelectorOnMainThread:@selector(rarch_main) withObject:nil waitUntilDone:NO];
#else
   rarch_start_draw_observer();
#endif

   settings_t *settings = config_get_ptr();
   if (!statusBarItem) {
           statusBarItem = RARCH_RETAIN([[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength]);
           NSImage *invaderImg = nil;
           if (settings && *settings->paths.directory_assets) {
               NSString *assetsDir = [NSString stringWithUTF8String:settings->paths.directory_assets];
               NSString *invaderPath = [assetsDir stringByAppendingPathComponent:@"xmb/monochrome/png/retroarch.png"];
               invaderImg = [[NSImage alloc] initWithContentsOfFile:invaderPath];
           }
           
           if (invaderImg) {
               [invaderImg setSize:NSMakeSize(18, 18)];
               [invaderImg setTemplate:YES];
               statusBarItem.button.image = invaderImg;
               statusBarItem.button.title = @"";
               RARCH_RELEASE(invaderImg);
           } else {
               NSImage *appIcon = [NSApp applicationIconImage];
               if (appIcon) {
                   NSImage *resizedIcon = [[NSImage alloc] initWithSize:NSMakeSize(18, 18)];
                   [resizedIcon lockFocus];
                   [appIcon drawInRect:NSMakeRect(0, 0, 18, 18) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
                   [resizedIcon unlockFocus];
                   statusBarItem.button.image = resizedIcon;
                   statusBarItem.button.title = @"";
                   RARCH_RELEASE(resizedIcon);
               } else {
                   statusBarItem.button.title = @"RetroArch";
               }
           }
           
           NSMenu *menu = [[NSMenu alloc] initWithTitle:@"RetroArch"];
           NSMenu *coreMenu = [[NSMenu alloc] initWithTitle:@"Load Core"];
           if (settings && *settings->paths.directory_libretro) {
               NSString *coreDir = [NSString stringWithUTF8String:settings->paths.directory_libretro];
               NSFileManager *fm = [NSFileManager defaultManager];
               NSArray *files = [fm contentsOfDirectoryAtPath:coreDir error:nil];
               for (NSString *file in files) {
                   if ([file hasSuffix:@"_libretro.dylib"]) {
                       NSString *coreName = [file stringByReplacingOccurrencesOfString:@"_libretro.dylib" withString:@""];
                       NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:coreName action:@selector(loadSpecificCore:) keyEquivalent:@""];
                       item.representedObject = [coreDir stringByAppendingPathComponent:file];
                       [item setTarget:self];
                       [coreMenu addItem:item];
                       RARCH_RELEASE(item);
                   }
               }
           }
           NSMenuItem *coreParentItem = [[NSMenuItem alloc] initWithTitle:@"Load Core" action:NULL keyEquivalent:@""];
           [menu setSubmenu:coreMenu forItem:coreParentItem];
           [menu addItem:coreParentItem];
           RARCH_RELEASE(coreMenu);
           RARCH_RELEASE(coreParentItem);
           
           NSMenuItem *contentItem = [[NSMenuItem alloc] initWithTitle:@"Load Content" action:@selector(loadContentClicked:) keyEquivalent:@""];
           [contentItem setTarget:self];
           [menu addItem:contentItem];
           RARCH_RELEASE(contentItem);
           
           NSMenuItem *favItem = [[NSMenuItem alloc] initWithTitle:@"Favorites" action:NULL keyEquivalent:@""];
           NSMenu *favMenu = [[NSMenu alloc] initWithTitle:@"Favorites"];
           if (g_defaults.content_favorites && playlist_size(g_defaults.content_favorites) > 0) {
               for (size_t i = 0; i < playlist_size(g_defaults.content_favorites); i++) {
                   const struct playlist_entry *entry = NULL;
                   playlist_get_index(g_defaults.content_favorites, i, &entry);
                   if (entry) {
                       NSString *label = [NSString stringWithUTF8String:(entry->label && *entry->label) ? entry->label : entry->path];
                       NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:label action:@selector(loadFavoriteItem:) keyEquivalent:@""];
                       [item setTag:i];
                       [item setTarget:self];
                       [favMenu addItem:item];
                       RARCH_RELEASE(item);
                   }
               }
           } else {
               NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"No Favorites" action:nil keyEquivalent:@""];
               [item setEnabled:NO];
               [favMenu addItem:item];
               RARCH_RELEASE(item);
           }
           [menu setSubmenu:favMenu forItem:favItem];
           [menu addItem:favItem];
           RARCH_RELEASE(favItem);
           
           NSMenuItem *histItem = [[NSMenuItem alloc] initWithTitle:@"History" action:NULL keyEquivalent:@""];
           NSMenu *histMenu = [[NSMenu alloc] initWithTitle:@"History"];
           if (g_defaults.content_history && playlist_size(g_defaults.content_history) > 0) {
               for (size_t i = 0; i < playlist_size(g_defaults.content_history); i++) {
                   const struct playlist_entry *entry = NULL;
                   playlist_get_index(g_defaults.content_history, i, &entry);
                   if (entry) {
                       NSString *label = [NSString stringWithUTF8String:(entry->label && *entry->label) ? entry->label : entry->path];
                       NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:label action:@selector(loadHistoryItem:) keyEquivalent:@""];
                       [item setTag:i];
                       [item setTarget:self];
                       [histMenu addItem:item];
                       RARCH_RELEASE(item);
                   }
               }
           } else {
               NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"No History" action:nil keyEquivalent:@""];
               [item setEnabled:NO];
               [histMenu addItem:item];
               RARCH_RELEASE(item);
           }
           [menu setSubmenu:histMenu forItem:histItem];
           [menu addItem:histItem];
           RARCH_RELEASE(histItem);
           
           [menu addItem:[NSMenuItem separatorItem]];
           
           NSMenuItem *helpItem = [[NSMenuItem alloc] initWithTitle:@"Help" action:NULL keyEquivalent:@""];
           NSMenu *helpMenu = [[NSMenu alloc] initWithTitle:@"Help"];
           
           NSMenuItem *websiteItem = [[NSMenuItem alloc] initWithTitle:@"Website" action:@selector(openWebsiteClicked:) keyEquivalent:@""];
           [websiteItem setTarget:self];
           [helpMenu addItem:websiteItem];
           RARCH_RELEASE(websiteItem);

           NSMenuItem *docsItem = [[NSMenuItem alloc] initWithTitle:@"Docs" action:@selector(openDocsClicked:) keyEquivalent:@""];
           [docsItem setTarget:self];
           [helpMenu addItem:docsItem];
           RARCH_RELEASE(docsItem);
           
           NSMenuItem *forumItem = [[NSMenuItem alloc] initWithTitle:@"Forum" action:@selector(openForumClicked:) keyEquivalent:@""];
           [forumItem setTarget:self];
           [helpMenu addItem:forumItem];
           RARCH_RELEASE(forumItem);
           
           NSMenuItem *discordItem = [[NSMenuItem alloc] initWithTitle:@"Discord" action:@selector(openDiscordClicked:) keyEquivalent:@""];
           [discordItem setTarget:self];
           [helpMenu addItem:discordItem];
           RARCH_RELEASE(discordItem);
           
           [menu setSubmenu:helpMenu forItem:helpItem];
           [menu addItem:helpItem];
           RARCH_RELEASE(helpItem);
           RARCH_RELEASE(helpMenu);
           
           [menu addItem:[NSMenuItem separatorItem]];
           
           NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
           [quitItem setTarget:NSApp];
           [menu addItem:quitItem];
           RARCH_RELEASE(quitItem);
           
           statusBarItem.menu = menu;
           RARCH_RELEASE(menu);
       }
}

- (void)documentsProbed
{
   cocoa_documents_probed = true;
   if (cocoa_launching)
      retroarch_user_dirs_release();
   else
   {
      [NSObject cancelPreviousPerformRequestsWithTarget:self
                                               selector:@selector(startWhileProbing)
                                                 object:nil];
      [self startRetroArch];
   }
}

/* The probe is still out, so the access prompt is up: start without
 * the user directories and let the probe's return release them. */
- (void)startWhileProbing
{
   if (cocoa_launching || cocoa_documents_probed)
      return;
   retroarch_user_dirs_hold();
   [self startRetroArch];
}

- (void)applicationDidFinishLaunching:(NSNotification *)aNotification
{
   int i;
   apple_platform   = self;
   [self.window setAcceptsMouseMovedEvents: YES];

   if (!cocoa_window_restored)
      [self.window makeKeyAndOrderFront:nil];
   [NSApp activateIgnoringOtherApps:YES];

   [[self.window contentView] setAutoresizesSubviews:YES];

   /* Xcode's flag and its value, wherever they sit, closed up in
    * place so the arguments around them stay contiguous. */
   for (i = 0; i < waiting_argc; )
   {
      if (string_is_equal(waiting_argv[i], "-NSDocumentRevisionsDebugMode"))
      {
         int drop = (i + 1 < waiting_argc) ? 2 : 1;
         memmove(&waiting_argv[i], &waiting_argv[i + drop],
               (waiting_argc - i - drop) * sizeof(*waiting_argv));
         waiting_argc              -= drop;
         waiting_argv[waiting_argc] = NULL;
      }
      else
         i++;
   }

   /* The first touch of Documents raises the system's access prompt
    * and blocks the touching thread until it is answered, so it is
    * made on a thread of its own while the main one keeps running. */
   if (frontend_darwin_documents_dir(cocoa_documents_dir,
            sizeof(cocoa_documents_dir)))
   {
      [NSThread detachNewThreadSelector:@selector(probeDocuments:)
                               toTarget:self
                             withObject:nil];
      [self performSelector:@selector(startWhileProbing)
                 withObject:nil
                 afterDelay:0.25];
   }
   else
      [self startRetroArch];
}

#pragma mark - ApplePlatform

- (void)setupMainWindow
{
   /* The borderless window in full screen; the titled one is not on
    * screen then, and -makeMainWindow on it is an assertion. */
   NSWindow *host = [self hostWindow];
   if ([host canBecomeMainWindow])
      [host makeMainWindow];
   if ([host canBecomeKeyWindow])
      [host makeKeyWindow];
}

- (NSWindow *)hostWindow
{
   if (_fullscreenWindow)
      return _fullscreenWindow;
   return self.window;
}

- (void)setViewType:(apple_view_type_t)vt
{
   NSWindow *host = [self hostWindow];

   if (vt == _vt)
      return;

   _vt                              = vt;

   if (_renderView)
   {
      [_renderView setWantsLayer:NO];
      [_renderView setLayer:nil];
      [_renderView removeFromSuperview];
      [host setContentView:nil];
      /* _renderView holds a +1 retain regardless of which path created
       * it below (see the RARCH_RETAIN on the [CocoaView get] paths,
       * and the inherent +1 from +new on the Metal path).  Release it
       * here so the ownership invariant is balanced before we nil the
       * ivar.  Under ARC this is a no-op and the implicit __strong
       * ivar handles the release when _renderView is assigned nil. */
      RARCH_RELEASE(_renderView);
      _renderView                   = nil;
   }

   switch (vt)
   {
#ifdef HAVE_VULKAN
      case APPLE_VIEW_TYPE_VULKAN:
         {
            /* [CocoaView get] returns an unretained pointer to a
             * singleton.  Retain explicitly so _renderView's +1
             * ownership invariant matches the Metal path below. */
            CAMetalLayer *metal_layer   = [[CAMetalLayer alloc] init];
            _renderView                 = RARCH_RETAIN([CocoaView get]);
            metal_layer.device          = MTLCreateSystemDefaultDevice();
            metal_layer.framebufferOnly = YES;
            metal_layer.contentsScale   = [[NSScreen mainScreen] backingScaleFactor];
            /* CALayer.layer is a strong reference, so the view takes
             * its own retain.  Autorelease our +1 from +alloc/+init
             * so we don't leak the layer on every view-type switch. */
            [_renderView setLayer:metal_layer];
            RARCH_AUTORELEASE(metal_layer);
            [_renderView setWantsLayer:YES];
         }
         break;
#endif
#ifdef HAVE_METAL
      case APPLE_VIEW_TYPE_METAL:
         {
            /* +new returns a +1 object; that retain transfers into
             * _renderView and satisfies the ivar's ownership
             * invariant directly.  No extra RARCH_RETAIN needed. */
            MetalView *v            = [MetalView new];
            v.paused                = YES;
            v.enableSetNeedsDisplay = NO;
            _renderView             = v;
         }
         break;
#endif
      case APPLE_VIEW_TYPE_OPENGL:
         /* Same singleton-retain story as the VULKAN case. */
         _renderView                = RARCH_RETAIN([CocoaView get]);
         break;
      case APPLE_VIEW_TYPE_NONE:
      default:
         return;
   }

   /* Sized from the window's content rectangle rather than from the
    * previous content view, which is gone by now. */
   {
      NSRect content = [host contentRectForFrameRect:[host frame]];
      [_renderView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
      [_renderView setFrame:NSMakeRect(0, 0, content.size.width, content.size.height)];
   }

   [host setContentView:_renderView];
   [_renderView setNextResponder:_listener];
   [host makeFirstResponder:_renderView];
}

- (apple_view_type_t)viewType { return _vt; }
- (id)renderView { return _renderView; }
- (bool)hasFocus { return [NSApp isActive]; }

/* Native full-screen (-toggleFullScreen:) is 10.7.  The system in
 * front of us is asked, not the build SDK; the window was given the
 * full-screen-primary collection behaviour in
 * -applicationDidFinishLaunching: under the same test. */
- (BOOL)hasNativeFullScreen
{
   return NSAppKitVersionNumber >= 1138.0
      && [self.window respondsToSelector:@selector(toggleFullScreen:)];
}

- (BOOL)isFullScreen
{
   if (_fullscreenWindow)
      return YES;
   return ([self.window styleMask] & RARCH_NSWINDOWSTYLEMASK_FULLSCREEN) != 0;
}

/* Pre-10.7 full-screen: a borderless RAWindow covering the chosen
 * screen, hosting the render view above the menu bar.
 *
 * -[NSView enterFullScreenMode:withOptions:] is not used because it
 * captures the displays and moves the view into an AppKit-made plain
 * NSWindow, so -[RAWindow sendEvent:], which feeds keyboard and mouse
 * events to cocoa_input, stops firing.  A window of our own class
 * keeps it firing; SDL and GLFW take the same route for pre-Lion
 * full-screen.  The main window's style mask cannot be toggled between
 * titled and borderless instead: -[NSWindow setStyleMask:] is 10.6. */
- (void)enterBorderlessFullScreen
{
   NSScreen *screen        = (BRIDGE NSScreen *)cocoa_screen_get_chosen();
   NSRect    screen_frame  = [screen frame];
   NSView   *view          = _renderView;

   if (_fullscreenWindow || !view)
      return;

   /* NSBorderlessWindowMask is 0 on every release, so the style is
    * spelled out rather than named.  The level above the menu bar is
    * belt and braces once the bar is hidden below. */
   _fullscreenWindow = [[RAWindow alloc]
         initWithContentRect:screen_frame
                   styleMask:0
                     backing:NSBackingStoreBuffered
                       defer:NO];
   [_fullscreenWindow setLevel:NSMainMenuWindowLevel + 1];
   [_fullscreenWindow setOpaque:YES];
   [_fullscreenWindow setHidesOnDeactivate:YES];
   [_fullscreenWindow setReleasedWhenClosed:NO];
   [_fullscreenWindow setNextResponder:_listener];

   /* Hide the menu bar and Dock only when going full screen on the
    * screen that owns the menu bar; hiding it for a secondary screen
    * would mangle the primary one. */
   if ([[NSScreen screens] count] > 0
         && [screen isEqual:[[NSScreen screens] objectAtIndex:0]])
      [NSMenu setMenuBarVisible:NO];

   /* Move the render view over.  The view is retained across the move
    * so that giving up its slot in the main window cannot drop the
    * last reference; the content view of a window fills it, so no
    * frame bookkeeping is needed in either direction. */
   (void)RARCH_RETAIN(view);
   [self.window setContentView:nil];
   [_fullscreenWindow setContentView:view];
   RARCH_RELEASE(view);

   [self.window orderOut:nil];
   [_fullscreenWindow makeKeyAndOrderFront:nil];
   [_fullscreenWindow makeFirstResponder:view];
}

- (void)exitBorderlessFullScreen
{
   NSView *view = _renderView;

   if (!_fullscreenWindow)
      return;

   (void)RARCH_RETAIN(view);
   [_fullscreenWindow setContentView:nil];
   [self.window setContentView:view];
   RARCH_RELEASE(view);

   [NSMenu setMenuBarVisible:YES];

   [_fullscreenWindow orderOut:nil];
   RARCH_RELEASE(_fullscreenWindow);
   _fullscreenWindow = nil;

   [self.window makeKeyAndOrderFront:nil];
   [self.window makeFirstResponder:view];
}

- (void)setVideoMode:(gfx_ctx_mode_t)mode
{
   BOOL is_fullscreen = [self isFullScreen];

   /* AppKit owns the restored frame and full-screen transition at launch. */
   if (cocoa_window_restored)
      return;

   if (mode.fullscreen)
   {
      if (!is_fullscreen)
      {
         if ([self hasNativeFullScreen])
         {
            /* Sent through objc_msgSend so the 10.5 and 10.6 SDKs,
             * which do not declare -toggleFullScreen:, still build. */
            ((void (*)(id, SEL, id))objc_msgSend)(self.window,
                  @selector(toggleFullScreen:), self);
            [self.window setAlphaValue:1];
         }
         else
            [self enterBorderlessFullScreen];
         return;
      }
   }
   else
   {
      if (is_fullscreen)
      {
         if (_fullscreenWindow)
            [self exitBorderlessFullScreen];
         else
            ((void (*)(id, SEL, id))objc_msgSend)(self.window,
                  @selector(toggleFullScreen:), self);
      }
      [self updateWindowedSize:mode];
   }

   /* HACK(sgc): ensure MTKView posts a drawable resize event */
   if (VIDEO_SCALE_W(mode.dims) > 0)
       [self.window setContentSize:NSMakeSize(VIDEO_SCALE_W(mode.dims) - 1,
             VIDEO_SCALE_H(mode.dims))];
   [self.window setContentSize:NSMakeSize(VIDEO_SCALE_W(mode.dims),
         VIDEO_SCALE_H(mode.dims))];
   [self.window displayIfNeeded];
}

- (void)updateWindowedSize:(gfx_ctx_mode_t)mode
{
   settings_t *settings             = config_get_ptr();
   BOOL is_fullscreen               = [self isFullScreen];
   bool windowed_full               = settings->bools.video_fullscreen && settings->bools.video_windowed_fullscreen;
   bool window_save_positions       = settings->bools.video_window_save_positions;

   if (is_fullscreen || windowed_full)
       return;

   if (window_save_positions)
   {
      NSRect contentRect;
      NSRect frame;
      contentRect.origin.x    =
            VIDEO_POS_X(settings->uints.window_position_pos);
      contentRect.origin.y    =
            VIDEO_POS_Y(settings->uints.window_position_pos);
      /* A window fitted to the display keeps the fitted size; only
       * its position is remembered */
      if (settings->bools.video_window_fit_display)
      {
         contentRect.size.width  = VIDEO_SCALE_W(mode.dims);
         contentRect.size.height = VIDEO_SCALE_H(mode.dims);
      }
      else
      {
         contentRect.size.width  =
               VIDEO_SCALE_W(settings->uints.window_position_dims);
         contentRect.size.height =
               VIDEO_SCALE_H(settings->uints.window_position_dims);
      }
      frame                   = [self.window frameRectForContentRect:contentRect];
      [self.window setFrame:frame display:YES];
   }
   else
      [self.window setContentSize:NSMakeSize(VIDEO_SCALE_W(mode.dims),
            VIDEO_SCALE_H(mode.dims))];
}

- (void)setCursorVisible:(bool)v
{
   if (v)
      [NSCursor unhide];
   else
      [NSCursor hide];
}

- (bool)setDisableDisplaySleep:(bool)disable
{
   /* beginActivityWithOptions:reason: / endActivity: were added in
    * macOS 10.9.  Guard at compile time so builds against older SDKs
    * (notably 10.5 via Xcode 3.1 / GCC 4.0, which predate both App
    * Nap and ARC) still compile, and guard at runtime so a binary
    * built against a 10.9+ SDK but deployed onto 10.5-10.8 gracefully
    * no-ops instead of crashing on an unrecognized selector. */
   NSProcessInfo *pi = [NSProcessInfo processInfo];
   /* beginActivityWithOptions:reason: and endActivity: are 10.9. The
    * system is asked whether it has them; the options constant is an
    * integer (NSActivityIdleDisplaySleepDisabled is 1 << 40) and the
    * calls go through objc_msgSend and performSelector:, so no SDK
    * needs to declare either for this to compile. */
   if (![pi respondsToSelector:@selector(beginActivityWithOptions:reason:)])
      return NO;

   if (disable)
   {
      if (_sleepActivity == nil)
      {
         /* The token comes back autoreleased and owned by the system.
          * It MUST be retained or, under MRC, it is deallocated when
          * the current pool drains, leaving _sleepActivity dangling;
          * the next endActivity: then messages freed memory. Under
          * ARC a plain id ivar is __strong and RARCH_RETAIN is a
          * no-op. */
         id token = ((id (*)(id, SEL, unsigned long long, id))objc_msgSend)(
               pi, @selector(beginActivityWithOptions:reason:),
               (unsigned long long)(1ULL << 40),
               @"disable screen saver");
         _sleepActivity = RARCH_RETAIN(token);
      }
   }
   else
   {
      if (_sleepActivity)
      {
         /* Captured and nil'd BEFORE ending it, so a re-entrant call -
          * from a menu write handler while AppKit is dispatching, say -
          * cannot see a stale pointer and end the same activity twice. */
         id token       = _sleepActivity;
         _sleepActivity = nil;
         [pi performSelector:@selector(endActivity:) withObject:token];
         RARCH_RELEASE(token);
      }
   }
   return YES;
}

#ifdef HAVE_QT
- (void) rarch_main
{
    for (;;)
    {
       int ret;
#ifdef HAVE_QT
       const ui_application_t *application = uico_state_get_ptr()->drv->application;
#else
       const ui_application_t *application = &ui_application_cocoa;
#endif
       if (application)
          application->process_events();
       ui_companion_driver_wimp_iterate();

       ret = runloop_iterate();

       task_queue_check();

#ifdef HAVE_MIST
       steam_poll();
#endif

#ifdef HAVE_MENU
       /* Qt's widgets paint in this pump too */
       menu_setting_video_screens_shown();
#endif
       while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, FALSE)
             == kCFRunLoopRunHandledSource);
       if (ret == -1 || ui_companion_driver_wimp_exiting())
       {
          ui_companion_driver_wimp_quit();
          break;
       }
    }

    ui_companion_driver_wimp_deinit();
    main_exit(NULL);
}
#endif

/* Focus, published for the video worker: see cocoa_has_focus(). */
void cocoa_publish_focus(bool focused);
- (void)applicationDidBecomeActive:(NSNotification *)notification
{
   cocoa_publish_focus(true);
}
- (void)applicationWillResignActive:(NSNotification *)notification
{
   cocoa_publish_focus(false);
   apple_input_keyboard_reset();
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)theApplication {
    return NO;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
   /* Before startup completes no draw observer runs the quit, and
    * nothing would ever reply to NSTerminateLater. */
   if (!cocoa_started || !runloop_is_inited())
      return NSTerminateNow;

   if (!cocoa_termination_pending)
   {
      cocoa_termination_pending = true;
      command_event(CMD_EVENT_QUIT, NULL);
#ifdef HAVE_QT
      /* AppKit's pending termination runs a modal loop, not the Qt loop. */
      rarch_start_draw_observer();
#endif
   }

   return NSTerminateLater;
}

/* AppKit ends a quit with exit(0) */
- (void)applicationWillTerminate:(NSNotification *)notification
{
   if (retroarch_get_flags() & RARCH_FLAGS_QUIT_FAILURE)
      exit(1);
}

- (void)application:(NSApplication *)sender openFiles:(NSArray *)filenames
{
   if ((filenames.count == 1) && [filenames objectAtIndex:0])
   {
      struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;
      NSString *__core                  = [filenames objectAtIndex:0];
      const char *core_name             = sysinfo->library_name;

      if (core_name)
      {
         content_ctx_info_t content_info = {0};
         task_push_load_content_with_current_core_from_companion_ui(
               __core.UTF8String,
               &content_info,
               CORE_TYPE_PLAIN,
               NULL, NULL);
      }
      else
         path_set(RARCH_PATH_CONTENT, __core.UTF8String);

      [sender replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
   }
   else
   {
      const ui_msg_window_t *msg_window =
         ui_companion_driver_get_msg_window_ptr();
      if (msg_window)
      {
         /* The dialog only reads the strings, so they are lent. */
         ui_msg_window_state msg_window_state;
         msg_window_state.buttons = UI_MSG_WINDOW_OK;
         msg_window_state.text    = (char*)"Cannot open multiple files";
         msg_window_state.title   = (char*)msg_hash_to_str(MSG_PROGRAM);
         msg_window_state.window  = NULL;
         msg_window->information(&msg_window_state);
      }
      [sender replyToOpenOrPrint:NSApplicationDelegateReplyFailure];
   }
}

static void open_core_handler(ui_browser_window_state_t *state, bool result)
{
#ifndef HAVE_CORE_LOAD_CHECK
   rarch_system_info_t *sys_info    = &runloop_state_get_ptr()->system;
   settings_t           *settings   = config_get_ptr();
   bool set_supports_no_game_enable =
      settings->bools.set_supports_no_game_enable;
#endif
   if (!state || !state->result || !*state->result)
      return;
   if (!result)
      return;
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(state->result))
      return;
#endif

   path_set(RARCH_PATH_CORE, state->result);
#ifdef HAVE_CORE_LOAD_CHECK
   task_content_load_core_start(state->result);
#else
   ui_companion_event_command(CMD_EVENT_LOAD_CORE);

   if (     sys_info
         && sys_info->load_no_content
         && set_supports_no_game_enable)
   {
      content_ctx_info_t content_info = {0};
      path_clear(RARCH_PATH_CONTENT);
      task_push_load_content_with_current_core_from_companion_ui(
            NULL,
            &content_info,
            CORE_TYPE_PLAIN,
            NULL, NULL);
   }
#endif
}

static void open_document_handler(
      ui_browser_window_state_t *state, bool result)
{
   struct retro_system_info *sysinfo = &runloop_state_get_ptr()->system.info;
   const char            *core_name  = sysinfo ? sysinfo->library_name : NULL;

   if (!state || !state->result || !*state->result)
      return;
   if (!result)
      return;

#ifdef HAVE_MENU
   if (     (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         && action_ok_manual_content_scan_dir_browsing())
      action_ok_manual_content_scan_set_dir(state->result);
   else
#endif
   {
#ifdef HAVE_CORE_LOAD_CHECK
      if (task_content_warning_waits(state->result))
         return;
#endif
      path_set(RARCH_PATH_CONTENT, state->result);

      if (core_name && *core_name)
      {
         content_ctx_info_t content_info = {0};
         task_push_load_content_with_current_core_from_companion_ui(
                                                                    NULL,
                                                                    &content_info,
                                                                    CORE_TYPE_PLAIN,
                                                                    NULL, NULL);
      }
      else
         cocoa_file_load_with_detect_core(state->result);
   }
}

- (IBAction)openCore:(id)sender
{
   const ui_browser_window_t *browser =
      ui_companion_driver_get_browser_window_ptr();

   if (browser)
   {
      /* The picker only reads its inputs, so they are lent; it
       * hands back result allocated. */
      ui_browser_window_state_t
         browser_state              = {NULL};
      bool result                   = false;
      settings_t *settings          = config_get_ptr();

      browser_state.filters         = (char*)"dylib";
      browser_state.filters_title   = (char*)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_SETTINGS);
      browser_state.title           = (char*)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_LIST);
      browser_state.startdir        = settings->paths.directory_libretro;

      result                        = browser->open(&browser_state);
      open_core_handler(&browser_state, result);

      free(browser_state.result);
   }
}

- (void)openDocument:(id)sender
{
   const ui_browser_window_t *browser =
      ui_companion_driver_get_browser_window_ptr();

   if (browser)
   {
      /* Lent inputs, allocated result, as in -openCore:. */
      ui_browser_window_state_t
         browser_state                  = {NULL};
      bool result                       = false;
      settings_t *settings              = config_get_ptr();
      char *path_dir_menu_content       = settings->paths.directory_menu_content;

      browser_state.title               = (char*)msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST);
      browser_state.startdir            = *path_dir_menu_content
            ? path_dir_menu_content : (char*)"/";

      result                            = browser->open(&browser_state);
      open_document_handler(&browser_state, result);

      free(browser_state.result);
   }
}

/* The menu bar's actions need the settings rarch_main sets up. */
- (BOOL)validateMenuItem:(NSMenuItem *)item
{
   return cocoa_started;
}

- (void)unloadingCore { }
- (IBAction)showPreferences:(id)sender { }

- (IBAction)showCoresDirectory:(id)sender
{
   settings_t          *settings = config_get_ptr();
   const char *path_dir_libretro = settings->paths.directory_libretro;
   /* -openFile: is deprecated in 11.0; -openURL: with a file URL opens
    * the folder the same way on every release. */
   [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:BOXSTRING(path_dir_libretro)]];
}

- (IBAction)basicEvent:(id)sender
{
   enum event_command cmd = CMD_EVENT_NONE;
   unsigned    sender_tag = (unsigned)[sender tag];

   switch (sender_tag)
   {
      case 1:
         cmd = CMD_EVENT_RESET;
         break;
      case 2:
         cmd = CMD_EVENT_LOAD_STATE;
         break;
      case 3:
         cmd = CMD_EVENT_SAVE_STATE;
         break;
      case 4:
         cmd = CMD_EVENT_DISK_EJECT_TOGGLE;
         break;
      case 5:
         cmd = CMD_EVENT_DISK_PREV;
         break;
      case 6:
         cmd = CMD_EVENT_DISK_NEXT;
         break;
      case 7:
         cmd = CMD_EVENT_GRAB_MOUSE_TOGGLE;
         break;
      case 8:
         cmd = CMD_EVENT_MENU_TOGGLE;
         break;
      case 9:
         cmd = CMD_EVENT_PAUSE_TOGGLE;
         break;
      case 20:
         cmd = CMD_EVENT_FULLSCREEN_TOGGLE;
         break;
      case 21:
         cmd = CMD_EVENT_TAKE_SCREENSHOT;
         break;
      case 22:
         cmd = CMD_EVENT_AUDIO_MUTE_TOGGLE;
         break;
      default:
         break;
   }

   if (sender_tag >= 10 && sender_tag <= 19)
   {
      unsigned idx = (sender_tag - (10-1));
      retroarch_ctl(RARCH_CTL_SET_WINDOWED_SCALE, &idx);
      cmd = CMD_EVENT_RESIZE_WINDOWED_SCALE;
   }

   ui_companion_event_command(cmd);
}

- (void)alertDidEnd:(NSAlert *)alert returnCode:(int32_t)returnCode contextInfo:(void *)contextInfo
{
   [[NSApplication sharedApplication] stopModal];
}

- (void)loadSpecificCore:(id)sender {
    NSString *path = [sender representedObject];
    if (path) {
        ui_browser_window_state_t state = {0};
        state.result = strdup([path UTF8String]);
        open_core_handler(&state, true);
        free(state.result);
        [self.window makeKeyAndOrderFront:self];
        [NSApp activateIgnoringOtherApps:YES];
    }
}

- (void)loadContentClicked:(id)sender {
    [self.window makeKeyAndOrderFront:self];
    [NSApp activateIgnoringOtherApps:YES];
    [self openDocument:sender];
}

- (void)loadFromPlaylist:(playlist_t *)playlist index:(NSInteger)idx {
    const struct playlist_entry *entry = NULL;
    playlist_get_index(playlist, idx, &entry);
    
    if (!entry)
        return;
    
    char core_path[PATH_MAX_LENGTH];
    char content_path[PATH_MAX_LENGTH];
    char content_label[PATH_MAX_LENGTH];
    core_path[0] = '\0';
    content_path[0] = '\0';
    content_label[0] = '\0';
    
    if (entry->path && *entry->path) {
        strlcpy(content_path, entry->path, sizeof(content_path));
        playlist_resolve_path(PLAYLIST_LOAD, false, content_path, sizeof(content_path));
    }
    if (entry->label && *entry->label) {
        strlcpy(content_label, entry->label, sizeof(content_label));
    }
    
    const core_info_t *core_info = NULL;
    if (!playlist_entry_has_core(entry)) {
        core_info = playlist_get_default_core_info(playlist);
    } else {
        core_info = playlist_entry_get_core_info(entry);
    }
    
    if (core_info && core_info->path && *core_info->path) {
        strlcpy(core_path, core_info->path, sizeof(core_path));
    } else if (entry->core_path && *entry->core_path) {
        strlcpy(core_path, entry->core_path, sizeof(core_path));
        playlist_resolve_path(PLAYLIST_LOAD, true, core_path, sizeof(core_path));
    }
    
    if (*core_path && *content_path) {
        content_ctx_info_t content_info;
        content_info.argc = 0;
        content_info.argv = NULL;
        content_info.args = NULL;
        content_info.environ_get = NULL;
        task_push_load_content_from_playlist_from_menu(
            core_path, content_path, *content_label ? content_label : NULL,
            &content_info, NULL, NULL);
        [self.window makeKeyAndOrderFront:self];
        [NSApp activateIgnoringOtherApps:YES];
    }
}

- (void)loadFavoriteItem:(id)sender {
    [self loadFromPlaylist:g_defaults.content_favorites index:[sender tag]];
}

- (void)loadHistoryItem:(id)sender {
    [self loadFromPlaylist:g_defaults.content_history index:[sender tag]];
}

- (void)openWebsiteClicked:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://www.retroarch.com/"]];
}

- (void)openDocsClicked:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://docs.libretro.com/"]];
}

- (void)openForumClicked:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://forums.libretro.com/"]];
}

- (void)openDiscordClicked:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://discord.gg/libretro-184109094070779904"]];
}

@end

#pragma mark - Programmatic Menu Creation

static NSMenuItem *cocoa_menu_item_with_action(NSString *title,
      SEL action, NSString *keyEquiv, NSUInteger mods, id target, NSInteger tag)
{
   NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:action
                                           keyEquivalent:keyEquiv];
   if (mods)
      [item setKeyEquivalentModifierMask:mods];
   if (target)
      [item setTarget:target];
   if (tag)
      [item setTag:tag];
   RARCH_AUTORELEASE(item);
   return item;
}

static NSMenu *cocoa_create_app_menu(id delegate)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"RetroArch"];

   [menu addItem:cocoa_menu_item_with_action(@"About RetroArch",
         @selector(orderFrontStandardAboutPanel:), @"", 0, NSApp, 0)];
   [menu addItem:[NSMenuItem separatorItem]];

   NSMenuItem *servicesItem = [[NSMenuItem alloc] initWithTitle:@"Services"
                                                          action:nil
                                                   keyEquivalent:@""];
   NSMenu *servicesMenu = [[NSMenu alloc] initWithTitle:@"Services"];
   [NSApp setServicesMenu:servicesMenu];
   [servicesItem setSubmenu:servicesMenu];
   [menu addItem:servicesItem];
   RARCH_RELEASE(servicesItem);
   RARCH_RELEASE(servicesMenu);

   [menu addItem:[NSMenuItem separatorItem]];
   [menu addItem:cocoa_menu_item_with_action(@"Hide RetroArch",
         @selector(hide:), @"h", NSEventModifierFlagCommand, nil, 0)];
   [menu addItem:cocoa_menu_item_with_action(@"Hide Others",
         @selector(hideOtherApplications:), @"h",
         NSEventModifierFlagOption | NSEventModifierFlagCommand, nil, 0)];
   [menu addItem:cocoa_menu_item_with_action(@"Show All",
         @selector(unhideAllApplications:), @"", 0, nil, 0)];
   [menu addItem:[NSMenuItem separatorItem]];
   [menu addItem:cocoa_menu_item_with_action(@"Quit RetroArch",
         @selector(terminate:), @"q", NSEventModifierFlagCommand, NSApp, 0)];

   RARCH_AUTORELEASE(menu);
   return menu;
}

static NSMenu *cocoa_create_file_menu(id delegate)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"File"];

   [menu addItem:cocoa_menu_item_with_action(@"Load Core...",
         @selector(openCore:), @"", 0, delegate, 0)];
   [menu addItem:cocoa_menu_item_with_action(@"Load Content...",
         @selector(openDocument:), @"o", NSEventModifierFlagCommand, nil, 0)];

   NSMenuItem *recentItem = [[NSMenuItem alloc] initWithTitle:@"Open Recent"
                                                        action:nil
                                                 keyEquivalent:@""];
   NSMenu *recentMenu = [[NSMenu alloc] initWithTitle:@"Open Recent"];
   [recentItem setSubmenu:recentMenu];
   [menu addItem:recentItem];
   NSMenuItem *clearItem = cocoa_menu_item_with_action(@"Clear Menu",
         @selector(clearRecentDocuments:), @"", 0, nil, 0);
   [recentMenu addItem:clearItem];
   RARCH_RELEASE(recentItem);
   RARCH_RELEASE(recentMenu);

   [menu addItem:[NSMenuItem separatorItem]];
   [menu addItem:cocoa_menu_item_with_action(@"Close",
         @selector(performClose:), @"w", NSEventModifierFlagCommand, nil, 0)];

   RARCH_AUTORELEASE(menu);
   return menu;
}

static NSMenu *cocoa_create_command_menu(id delegate)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Command"];

   /* Audio Options submenu */
   NSMenuItem *audioItem = [[NSMenuItem alloc] initWithTitle:@"Audio Options"
                                                       action:nil
                                                keyEquivalent:@""];
   NSMenu *audioMenu = [[NSMenu alloc] initWithTitle:@"Audio Options"];
   [audioMenu addItem:cocoa_menu_item_with_action(@"Mute Toggle",
         @selector(basicEvent:), @"", 0, delegate, 22)];
   [audioItem setSubmenu:audioMenu];
   [menu addItem:audioItem];
   RARCH_RELEASE(audioItem);
   RARCH_RELEASE(audioMenu);

   /* Disk Options submenu */
   NSMenuItem *diskItem = [[NSMenuItem alloc] initWithTitle:@"Disk Options"
                                                      action:nil
                                               keyEquivalent:@""];
   NSMenu *diskMenu = [[NSMenu alloc] initWithTitle:@"Disk Options"];
   [diskMenu addItem:cocoa_menu_item_with_action(@"Cycle Tray",
         @selector(basicEvent:), @"", 0, delegate, 4)];
   [diskMenu addItem:cocoa_menu_item_with_action(@"Next Disk",
         @selector(basicEvent:), @"", 0, delegate, 6)];
   [diskMenu addItem:cocoa_menu_item_with_action(@"Previous Disk",
         @selector(basicEvent:), @"", 0, delegate, 5)];
   [diskItem setSubmenu:diskMenu];
   [menu addItem:diskItem];
   RARCH_RELEASE(diskItem);
   RARCH_RELEASE(diskMenu);

   /* Mouse Options submenu */
   NSMenuItem *mouseItem = [[NSMenuItem alloc] initWithTitle:@"Mouse Options"
                                                       action:nil
                                                keyEquivalent:@""];
   NSMenu *mouseMenu = [[NSMenu alloc] initWithTitle:@"Mouse Options"];
   [mouseMenu addItem:cocoa_menu_item_with_action(@"Mouse Grab Toggle",
         @selector(basicEvent:), @"", 0, delegate, 7)];
   [mouseItem setSubmenu:mouseMenu];
   [menu addItem:mouseItem];
   RARCH_RELEASE(mouseItem);
   RARCH_RELEASE(mouseMenu);

   /* Save State Options submenu */
   NSMenuItem *stateItem = [[NSMenuItem alloc] initWithTitle:@"Save State Options"
                                                       action:nil
                                                keyEquivalent:@""];
   NSMenu *stateMenu = [[NSMenu alloc] initWithTitle:@"Save State Options"];
   [stateMenu addItem:cocoa_menu_item_with_action(@"Load State",
         @selector(basicEvent:), @"", 0, delegate, 2)];
   [stateMenu addItem:cocoa_menu_item_with_action(@"Save State",
         @selector(basicEvent:), @"", 0, delegate, 3)];
   [stateItem setSubmenu:stateMenu];
   [menu addItem:stateItem];
   RARCH_RELEASE(stateItem);
   RARCH_RELEASE(stateMenu);

   [menu addItem:cocoa_menu_item_with_action(@"Reset",
         @selector(basicEvent:), @"", 0, delegate, 1)];
   [menu addItem:cocoa_menu_item_with_action(@"Menu Toggle",
         @selector(basicEvent:), @"", 0, delegate, 8)];
   [menu addItem:cocoa_menu_item_with_action(@"Pause Toggle",
         @selector(basicEvent:), @"", 0, delegate, 9)];
   [menu addItem:cocoa_menu_item_with_action(@"Take Screenshot",
         @selector(basicEvent:), @"", 0, delegate, 21)];

   RARCH_AUTORELEASE(menu);
   return menu;
}

static NSMenu *cocoa_create_paths_menu(id delegate)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Paths"];
   [menu addItem:cocoa_menu_item_with_action(@"Core Directory",
         @selector(showCoresDirectory:), @"", 0, delegate, 0)];
   RARCH_AUTORELEASE(menu);
   return menu;
}

static NSMenu *cocoa_create_window_menu(id delegate)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Window"];

   [menu addItem:cocoa_menu_item_with_action(@"Minimize",
         @selector(performMiniaturize:), @"m", NSEventModifierFlagCommand, nil, 0)];
   [menu addItem:cocoa_menu_item_with_action(@"Zoom",
         @selector(performZoom:), @"", 0, nil, 0)];

   /* Windowed Scale submenu */
   NSMenuItem *scaleItem = [[NSMenuItem alloc] initWithTitle:@"Windowed Scale"
                                                       action:nil
                                                keyEquivalent:@""];
   NSMenu *scaleMenu = [[NSMenu alloc] initWithTitle:@"Windowed Scale"];
   int i;
   for (i = 1; i <= 10; i++)
   {
      NSString *title = [NSString stringWithFormat:@"%dx", i];
      [scaleMenu addItem:cocoa_menu_item_with_action(title,
            @selector(basicEvent:), @"", 0, delegate, 9 + i)];
   }
   [scaleItem setSubmenu:scaleMenu];
   [menu addItem:scaleItem];
   RARCH_RELEASE(scaleItem);
   RARCH_RELEASE(scaleMenu);

   [menu addItem:cocoa_menu_item_with_action(@"Enter Full Screen",
         @selector(toggleFullScreen:), @"f",
         NSEventModifierFlagControl | NSEventModifierFlagCommand, nil, 0)];
   [menu addItem:cocoa_menu_item_with_action(@"Toggle Exclusive Full Screen",
         @selector(basicEvent:), @"", 0, delegate, 20)];
   [menu addItem:[NSMenuItem separatorItem]];
   [menu addItem:cocoa_menu_item_with_action(@"Bring All to Front",
         @selector(arrangeInFront:), @"", 0, nil, 0)];

   [NSApp setWindowsMenu:menu];

   RARCH_AUTORELEASE(menu);
   return menu;
}

static NSMenu *cocoa_create_help_menu(void)
{
   NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Help"];
   [menu addItem:cocoa_menu_item_with_action(@"RetroArch Help",
         @selector(showHelp:), @"?", NSEventModifierFlagCommand, nil, 0)];
   /* -[NSApplication setHelpMenu:] is 10.6+.  Runtime-guard so we
    * don't crash with "unrecognized selector" on 10.5 Leopard.  The
    * help menu still appears in the menu bar via setMainMenu; this
    * call is only about telling AppKit which one to route Spotlight-
    * for-Help into. */
   if ([NSApp respondsToSelector:sel_registerName("setHelpMenu:")])
      ((void (*)(id, SEL, id))objc_msgSend)(NSApp,
            sel_registerName("setHelpMenu:"), menu);
   RARCH_AUTORELEASE(menu);
   return menu;
}

static void cocoa_create_menu_bar(id delegate)
{
   NSMenu *menubar = [[NSMenu alloc] init];
   NSMenuItem *item;
   NSMenu *submenu;

   /* RetroArch (Apple) menu */
   item = [[NSMenuItem alloc] init];
   submenu = cocoa_create_app_menu(delegate);
   [item setSubmenu:submenu];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   /* File menu */
   item = [[NSMenuItem alloc] init];
   [item setSubmenu:cocoa_create_file_menu(delegate)];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   /* Command menu */
   item = [[NSMenuItem alloc] init];
   [item setSubmenu:cocoa_create_command_menu(delegate)];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   /* Paths menu */
   item = [[NSMenuItem alloc] init];
   [item setSubmenu:cocoa_create_paths_menu(delegate)];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   /* Window menu */
   item = [[NSMenuItem alloc] init];
   [item setSubmenu:cocoa_create_window_menu(delegate)];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   /* Help menu */
   item = [[NSMenuItem alloc] init];
   [item setSubmenu:cocoa_create_help_menu()];
   [menubar addItem:item];
   RARCH_RELEASE(item);

   [NSApp setMainMenu:menubar];
   RARCH_RELEASE(menubar);
}

static NSWindow *cocoa_create_main_window(void)
{
   NSUInteger style = NSWindowStyleMaskTitled
                    | NSWindowStyleMaskClosable
                    | NSWindowStyleMaskMiniaturizable
                    | NSWindowStyleMaskResizable;
   NSRect frame = NSMakeRect(0, 0, 480, 360);

   /* RAWindow's -sendEvent: override is what feeds keyboard/mouse
    * events into the cocoa_input driver. */
   NSWindow *window = [[RAWindow alloc] initWithContentRect:frame
                                                  styleMask:style
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
   [window setTitle:@"RetroArch"];
   [window setReleasedWhenClosed:NO];
   [window setAllowsToolTipsWhenApplicationIsInactive:NO];
   [window center];
   /* Set before AppKit restores a native full-screen window (10.7+). */
   if (     [window respondsToSelector:@selector(setCollectionBehavior:)]
         && NSAppKitVersionNumber >= 1138.0)
      [window setCollectionBehavior:
            NS_WINDOW_COLLECTION_BEHAVIOR_FULLSCREEN_PRIMARY];
#if defined(__BLOCKS__)
   SEL set_identifier = sel_registerName("setIdentifier:");
   SEL set_restoration = sel_registerName("setRestorationClass:");
   if (     [window respondsToSelector:set_identifier]
         && [window respondsToSelector:set_restoration])
   {
      Protocol *(*get_protocol)(const char *) =
            (Protocol *(*)(const char *))dlsym(RTLD_DEFAULT, "objc_getProtocol");
      BOOL (*add_protocol)(Class, Protocol *) =
            (BOOL (*)(Class, Protocol *))dlsym(RTLD_DEFAULT, "class_addProtocol");
      Protocol *protocol = get_protocol
            ? get_protocol("NSWindowRestoration") : nil;
      Class restoration_class = [RetroArch_OSX class];
      apple_rt_send_id(window, set_identifier, @"RetroArchMainWindow");
      if (protocol && ([restoration_class conformsToProtocol:protocol]
               || (add_protocol && add_protocol(restoration_class, protocol))))
         apple_rt_send_id(window, set_restoration, restoration_class);
      else
         RARCH_WARN("[Cocoa] Window restoration protocol unavailable.\n");
   }
#endif
   return window;
}

int main(int argc, char *argv[])
{
   RetroArch_OSX *delegate;
   NSWindow *window;

#ifndef NDEBUG
   task_set_exception_ports(mach_task_self(), EXC_MASK_BAD_ACCESS, MACH_PORT_NULL, EXCEPTION_DEFAULT, THREAD_STATE_NONE);
#endif

   if (argc == 2)
   {
       if (argv[1])
           if (!strncmp(argv[1], "-psn", 4))
               argc = 1;
   }

   waiting_argc = argc;
   waiting_argv = argv;

   RARCH_AUTORELEASEPOOL_BEGIN
      [NSApplication sharedApplication];
      /* A bare-binary build - no .app bundle, no Info.plist for the
       * WindowServer to consult - starts as a background-only process
       * and NEVER RECEIVES KEYSTROKES: mouse events reach the window,
       * key events go to whatever is actually frontmost.  It has to be
       * promoted to a regular GUI app.  -setActivationPolicy: is the
       * official way from 10.6; before that the Carbon Process Manager
       * call TransformProcessType() does the same, from 10.3, and
       * still exists today.  Asked at runtime rather than decided by
       * the build SDK, so one binary does the right thing on whatever
       * it lands on.  The message is sent through objc_msgSend with the
       * enum's value spelled out, so the file does not need the SDK to
       * declare the method; NSApplicationActivationPolicyRegular is 0. */
      if ([NSApp respondsToSelector:@selector(setActivationPolicy:)])
         ((void (*)(id, SEL, NSInteger))objc_msgSend)(NSApp,
               @selector(setActivationPolicy:), (NSInteger)0);
      else
      {
         ProcessSerialNumber psn = { 0, kCurrentProcess };
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
         TransformProcessType(&psn, kProcessTransformToForegroundApplication);
#pragma GCC diagnostic pop
      }

      delegate = [[RetroArch_OSX alloc] init];
      window = cocoa_create_main_window();
      [delegate setWindow:window];
      [NSApp setDelegate:delegate];

      cocoa_create_menu_bar(delegate);

      [NSApp run];
   RARCH_AUTORELEASEPOOL_END
   return 0;
}

static void ui_companion_cocoa_deinit(void *data)
{
   if (cocoa_termination_pending)
   {
      cocoa_termination_pending = false;
      [[NSApplication sharedApplication] replyToApplicationShouldTerminate:YES];
   }
   else
      [[NSApplication sharedApplication] terminate:nil];
}

static void *ui_companion_cocoa_init(void) { return (void*)-1; }
static void ui_companion_cocoa_toggle(void *data, bool force) { }
static void ui_companion_cocoa_event_command(void *data, enum event_command cmd)
{
   switch (cmd)
   {
      /* Notifications only: the desktop companion (wimp driver)
       * snapshots its layout on these, nothing is dispatched. */
      case CMD_EVENT_SHADERS_APPLY_CHANGES:
      case CMD_EVENT_SHADER_PRESET_LOADED:
      case CMD_EVENT_QUIT:
      case CMD_EVENT_MENU_SAVE_CURRENT_CONFIG:
         break;
      default: {
         id performer = [[CommandPerformer alloc] initWithData:data command:cmd];
         [performer performSelectorOnMainThread:@selector(perform) withObject:nil waitUntilDone:NO];
         RELEASE(performer);
      }
      break;
   }
}
static void *ui_companion_cocoa_get_main_window(void *data)
{
    return (BRIDGE void *)((RetroArch_OSX*)[[NSApplication sharedApplication] delegate]).window;
}

ui_companion_driver_t ui_companion_cocoa = {
   ui_companion_cocoa_init,
   ui_companion_cocoa_deinit,
   ui_companion_cocoa_toggle,
   NULL, /* iterate */
   ui_companion_cocoa_event_command,
   NULL, /* notify_refresh */
   NULL, /* notify_thumbnails */
   NULL, /* notify_core_updater_list */
   NULL, /* notify_core_options */
   NULL, /* msg_queue_push */
   NULL, /* render_messagebox */
   ui_companion_cocoa_get_main_window,
   NULL, /* log_msg */
   NULL, /* is_active */
   NULL, /* get_app_icons */
   NULL, /* set_app_icon */
   NULL, /* get_app_icon_texture */
   &ui_browser_window_cocoa,
   &ui_msg_window_cocoa,
   &ui_window_cocoa,
   &ui_application_cocoa,
   "cocoa",
};
