/* RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2016 - Daniel De Matteis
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

#include <stdint.h>
#include <math.h>
#include "../../apple_runtime.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include <file/file_path.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>
#include <retro_timers.h>
#include <defines/cocoa_defines.h>

#include "cocoa/cocoa_common.h"
#include "cocoa/apple_platform.h"
#ifdef HAVE_RETROARCH_PLAYLIST_MANAGER
#import "cocoa/RetroArchPlaylistManager.h"
#endif

#ifdef HAVE_METAL
#include "../../gfx/drivers/metal.h"
#endif

#include "../ui_companion_driver.h"
#include "../../audio/audio_driver.h"
#ifdef HAVE_MICROPHONE
#include "../../audio/microphone_driver.h"
#include "cocoa/cocoa_audio_session.h"
#endif
#include "../../gfx/video_display_server.h"
#include "../../gfx/gfx_surface.h"
#include "../../configuration.h"
#include "../../frontend/frontend.h"
#include "../../input/drivers/cocoa_input.h"
#include "../../input/input_driver.h"
#include "../../input/drivers_keyboard/keyboard_event_apple.h"
#include "../../retroarch.h"
#include "../../tasks/task_content.h"
#include "../../verbosity.h"
#include "../../core_info.h"

#if HAVE_SWIFT
#if TARGET_OS_TV
#import "RetroArchTV-Swift.h"
#else
#import "RetroArch-Swift.h"
#endif
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_setting.h"
#endif

#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay_private.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#import <AVFoundation/AVFoundation.h>
#import <CoreFoundation/CoreFoundation.h>

/* MetricKit (iOS 13) and pointer interactions (iOS 13.4) need an SDK
 * that has them; built against an older one, the app has neither and
 * does not register for them. */
#if (defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 130000) \
   || (defined(__TV_OS_VERSION_MAX_ALLOWED) && __TV_OS_VERSION_MAX_ALLOWED >= 130000)
#define RARCH_SDK_METRICKIT 1
#define RARCH_SDK_SCENES 1
#import <MetricKit/MetricKit.h>
#import <MetricKit/MXMetricManager.h>
#endif
#if (defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 130400) \
   || (defined(__TV_OS_VERSION_MAX_ALLOWED) && __TV_OS_VERSION_MAX_ALLOWED >= 130400)
#define RARCH_SDK_POINTER 1
#endif

#import "../../pkg/apple/WebServer/WebServer.h"

#ifdef HAVE_MFI
#import <GameController/GameController.h>
#import <GameController/GCMouse.h>
#import <GameController/GCMouseInput.h>
#endif

#ifdef HAVE_KSCRASH
#import <KSCrash.h>
#import <KSCrashConfiguration.h>
#import <KSCrashReportStore.h>
#import <KSCrashInstallation.h>
#import <KSCrashReport.h>
#endif

#ifdef HAVE_SDL2
#define SDL_MAIN_HANDLED
#include "SDL.h"
#endif

#import "JITSupport.h"

static void ui_companion_cocoatouch_event_command(
      void *data, enum event_command cmd) { }

static struct string_list *ui_companion_cocoatouch_get_app_icons(void)
{
   static struct string_list *list = NULL;
   static dispatch_once_t onceToken;

   dispatch_once(&onceToken, ^{
         union string_list_elem_attr attr;
         attr.i = 0;
         NSDictionary *iconfiles = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleIcons"];
         NSString *primary;
         const char *cstr;
#if TARGET_OS_TV
         primary = iconfiles[@"CFBundlePrimaryIcon"];
#else
         primary = iconfiles[@"CFBundlePrimaryIcon"][@"CFBundleIconName"];
#endif
         list = string_list_new();
         cstr = [primary cStringUsingEncoding:NSUTF8StringEncoding];
         if (cstr)
            string_list_append(list, cstr, attr);

         NSArray<NSString *> *alts;
#if TARGET_OS_TV
         alts = iconfiles[@"CFBundleAlternateIcons"];
#else
         alts = [iconfiles[@"CFBundleAlternateIcons"] allKeys];
#endif
         NSArray<NSString *> *sorted = [alts sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
         for (NSString *str in sorted)
         {
            cstr = [str cStringUsingEncoding:NSUTF8StringEncoding];
            if (cstr)
               string_list_append(list, cstr, attr);
         }
      });

   return list;
}

/* nil restores the primary icon, which is what "Default" means here, so
 * the nil is deliberate - but it has to be written down. ARC
 * zero-initialises a strong local; MRC, which is how the Makefile
 * builds this file, leaves it indeterminate, so asking for "Default"
 * passed whatever was on the stack to setAlternateIconName:. */
static void ui_companion_cocoatouch_set_app_icon(const char *iconName)
{
   NSString *str = nil;
   if (!string_is_equal(iconName, "Default"))
      str = [NSString stringWithCString:iconName encoding:NSUTF8StringEncoding];
   /* Alternate icons are iOS 10.3 / tvOS 10.2 */
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0)))
      ((void (*)(id, SEL, id, id))objc_msgSend)([UIApplication sharedApplication],
            sel_registerName("setAlternateIconName:completionHandler:"), str, nil);
}

/* Main thread only: the sole caller is materialui's icon draw, which
 * runs from the menu's frame.
 *
 * The cache used to be created under dispatch_once, which read as a
 * thread-safety guarantee the rest of the function does not make - the
 * very next lines mutate the dictionary with no synchronisation at
 * all, so were this ever reached from two threads the once would be
 * the one part that was safe. A plain lazy create says what is true:
 * one thread, so neither the create nor the mutation needs guarding.
 *
 * +dictionaryWithCapacity: hands back an autoreleased object, which is
 * wrong for something a static holds across calls: this file is built
 * MRC by the Makefile - it is not in the -fobjc-arc list at Makefile:275
 * - so the pool drains at the end of the run loop pass that created it
 * and every later call messages freed memory. Under Xcode, where
 * griffin_objc.m is ARC, the strong static retains it and the same
 * code is fine, which is why this has sat here. -initWithCapacity: is
 * +1 owned and correct in both: the object is kept for the process
 * lifetime deliberately, as the dock indicator in dispserv_apple.m is. */
static uintptr_t ui_companion_cocoatouch_get_app_icon_texture(const char *icon)
{
   /* Each icon's still, kept for the process lifetime; its texture is
    * read at every call, since an upload under threaded video lands a
    * frame after the submit */
   static NSMutableDictionary<NSString *, NSValue *> *textures = nil;
   NSString *iconName;

   if (!textures)
      textures = [[NSMutableDictionary alloc] initWithCapacity:6];

   iconName = [NSString stringWithUTF8String:icon];
   if (!textures[iconName])
   {
      UIImage *img = [UIImage imageNamed:iconName];
      if (!img)
      {
         RARCH_LOG("[Cocoa] Could not load %s.\n", icon);
         return 0;
      }
      NSData *png = UIImagePNGRepresentation(img);
      if (!png)
      {
         RARCH_LOG("[Cocoa] Could not get png for %s.\n", icon);
         return 0;
      }

      gfx_surface_t *s = gfx_surface_new_still(TEXTURE_FILTER_MIPMAP_LINEAR);
      if (!s)
         return 0;
      gfx_surface_submit_buffer(s, IMAGE_TYPE_PNG, [png bytes],
            (size_t)[png length], gfx_surface_wants_rgba());
      textures[iconName] = [NSValue valueWithPointer:s];
   }

   return GFX_SURFACE_HANDLE((gfx_surface_t*)[textures[iconName] pointerValue]);
}

void get_ios_version(int *major, int *minor)
{
   static int savedMajor, savedMinor;
   static dispatch_once_t onceToken;

   dispatch_once(&onceToken, ^ {
         NSArray *decomposed_os_version = [[UIDevice currentDevice].systemVersion componentsSeparatedByString:@"."];
         if (decomposed_os_version.count > 0)
            savedMajor = (int)[decomposed_os_version[0] integerValue];
         if (decomposed_os_version.count > 1)
            savedMinor = (int)[decomposed_os_version[1] integerValue];
      });
   if (major) *major = savedMajor;
   if (minor) *minor = savedMinor;
}

bool ios_running_on_ipad(void)
{
   return ([[UIDevice currentDevice] userInterfaceIdiom] == UIUserInterfaceIdiomPad);
}

/* Input helpers: This is kept here because it needs ObjC */
/* Main thread only; the next layout pass applies the current settings */
void cocoa_request_layout(void)
{
   [[CocoaView get].view setNeedsLayout];
}

static void handle_touch_event(NSArray* touches)
{
#if !TARGET_OS_TV
   unsigned i;
   UIView *renderView        = [apple_platform renderView];
   float scale               = [renderView contentScaleFactor];

   cocoa_input_touches_begin();

   for (i = 0; i < touches.count; i++)
   {
      UITouch      *touch = [touches objectAtIndex:i];
      CGPoint       coord = [touch locationInView:renderView];
      if (touch.phase != UITouchPhaseEnded && touch.phase != UITouchPhaseCancelled)
         if (!cocoa_input_touch_add((int16_t)(coord.x * scale),
                  (int16_t)(coord.y * scale)))
            break;
   }
#endif
}

#ifndef HAVE_APPLE_STORE
/* iOS7 Keyboard support */
@interface UIEvent(iOS7Keyboard)
@property(readonly, nonatomic) long long _keyCode;
@property(readonly, nonatomic) _Bool _isKeyDown;
@property(retain, nonatomic) NSString *_privateInput;
@property(nonatomic) long long _modifierFlags;
- (struct __IOHIDEvent { }*)_hidEvent;
@end

@interface UIApplication(iOS7Keyboard)
- (void)handleKeyUIEvent:(UIEvent*)event;
- (id)_keyCommandForEvent:(UIEvent*)event;
@end
#endif

@interface RApplication : UIApplication
@end

@implementation RApplication

#ifndef HAVE_APPLE_STORE
/* Keyboard handler for iOS 7. */

/* This is copied here as it isn't
 * defined in any standard iOS header */
enum
{
   NSAlphaShiftKeyMask                  = 1 << 16,
   NSShiftKeyMask                       = 1 << 17,
   NSControlKeyMask                     = 1 << 18,
   NSAlternateKeyMask                   = 1 << 19,
   NSCommandKeyMask                     = 1 << 20,
   NSNumericPadKeyMask                  = 1 << 21,
   NSHelpKeyMask                        = 1 << 22,
   NSFunctionKeyMask                    = 1 << 23,
   NSDeviceIndependentModifierFlagsMask = 0xffff0000U
};

/* This is specifically for iOS 9, according to the private headers */
-(void)handleKeyUIEvent:(UIEvent *)event
{
    /* UIKit hands every key event over twice. Polling does not care,
     * the event path does, so one event per (key, direction) pair is
     * accepted per timestamp and the rest go straight to super.
     * The record is a bitmap rather than a single slot because any
     * number of keys can change state within one frame and they all
     * carry that frame's timestamp - a single slot only keeps the
     * key that happened to arrive last, and the others are either
     * dropped or let through twice depending on the order UIKit
     * chose. */
    static double   last_time_stamp;
    static uint32_t seen[2][MAX_KEYS / 32];
    NSString       *ch;
    uint32_t       *row;
    NSUInteger      mods;
    long long       code;
    uint32_t        character = 0;
    uint32_t        mod       = 0;

    /* If the _hidEvent is NULL, [event _keyCode] will crash.
     * (This happens with the on screen keyboard). */
    if (!event._hidEvent)
       return [super handleKeyUIEvent:event];

    /* apple_input_keyboard_event() indexes its key state with the
     * keycode and ignores anything outside it. */
    code = event._keyCode;
    if (code <= 0 || code >= MAX_KEYS)
       return [super handleKeyUIEvent:event];

    if (last_time_stamp != event.timestamp)
    {
        last_time_stamp = event.timestamp;
        memset(seen, 0, sizeof(seen));
    }

    row = seen[event._isKeyDown ? 1 : 0];
    if (row[code >> 5] & (1u << (code & 31)))
       return [super handleKeyUIEvent:event];
    row[code >> 5] |= 1u << (code & 31);

    ch   = (NSString*)event._privateInput;
    mods = event._modifierFlags;

    if (mods & NSAlphaShiftKeyMask)
       mod |= RETROKMOD_CAPSLOCK;
    if (mods & NSShiftKeyMask)
       mod |= RETROKMOD_SHIFT;
    if (mods & NSControlKeyMask)
       mod |= RETROKMOD_CTRL;
    if (mods & NSAlternateKeyMask)
       mod |= RETROKMOD_ALT;
    if (mods & NSCommandKeyMask)
       mod |= RETROKMOD_META;
    if (mods & NSNumericPadKeyMask)
       mod |= RETROKMOD_NUMLOCK;

    if (ch && ch.length != 0)
    {
        unsigned i;
        character = [ch characterAtIndex:0];

        if (!(mod & RETROKMOD_META))
           apple_input_keyboard_event(event._isKeyDown,
                 (uint32_t)code, 0, mod,
                 RETRO_DEVICE_KEYBOARD);

        for (i = 1; i < ch.length; i++)
            apple_input_keyboard_event(event._isKeyDown,
                  0, [ch characterAtIndex:i], mod,
                  RETRO_DEVICE_KEYBOARD);
    }

    apple_input_keyboard_event(event._isKeyDown,
          (uint32_t)code, character, mod,
          RETRO_DEVICE_KEYBOARD);

    [super handleKeyUIEvent:event];
}

/* This is for iOS versions < 9.0 */
- (id)_keyCommandForEvent:(UIEvent*)event
{
   /* Same per (key, direction) record as -handleKeyUIEvent:, kept
    * separately because only one of the two paths is live on any
    * given iOS version. */
   static double   last_time_stamp;
   static uint32_t seen[2][MAX_KEYS / 32];
   NSString       *ch = nil;
   uint32_t       *row;
   NSUInteger      mods;
   long long       code;
   uint32_t        character = 0;
   uint32_t        mod       = 0;

   /* If the _hidEvent is null, [event _keyCode] will crash.
    * (This happens with the on screen keyboard). */
   if (!event._hidEvent)
      return [super _keyCommandForEvent:event];

   code = event._keyCode;
   if (code <= 0 || code >= MAX_KEYS)
      return [super _keyCommandForEvent:event];

   if (last_time_stamp != event.timestamp)
   {
      last_time_stamp = event.timestamp;
      memset(seen, 0, sizeof(seen));
   }

   row = seen[event._isKeyDown ? 1 : 0];
   if (row[code >> 5] & (1u << (code & 31)))
      return [super _keyCommandForEvent:event];
   row[code >> 5] |= 1u << (code & 31);

   ch   = (NSString*)event._privateInput;
   mods = event._modifierFlags;

   if (mods & NSAlphaShiftKeyMask)
      mod |= RETROKMOD_CAPSLOCK;
   if (mods & NSShiftKeyMask)
      mod |= RETROKMOD_SHIFT;
   if (mods & NSControlKeyMask)
      mod |= RETROKMOD_CTRL;
   if (mods & NSAlternateKeyMask)
      mod |= RETROKMOD_ALT;
   if (mods & NSCommandKeyMask)
      mod |= RETROKMOD_META;
   if (mods & NSNumericPadKeyMask)
      mod |= RETROKMOD_NUMLOCK;

   if (ch && ch.length != 0)
   {
      unsigned i;
      character = [ch characterAtIndex:0];

      if (!(mod & RETROKMOD_META))
         apple_input_keyboard_event(event._isKeyDown,
               (uint32_t)code, 0, mod,
               RETRO_DEVICE_KEYBOARD);

      for (i = 1; i < ch.length; i++)
         apple_input_keyboard_event(event._isKeyDown,
               0, [ch characterAtIndex:i], mod,
               RETRO_DEVICE_KEYBOARD);
   }

   apple_input_keyboard_event(event._isKeyDown,
         (uint32_t)code, character, mod,
         RETRO_DEVICE_KEYBOARD);

   return [super _keyCommandForEvent:event];
}
#else
- (void)handleUIPress:(UIPress *)press withEvent:(UIPressesEvent *)event down:(BOOL)down
{
   NSString       *ch = nil;
   uint32_t character = 0;
   uint32_t mod       = 0;
   NSUInteger mods    = 0;
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(13, 4, 0), APPLE_RUNTIME_VER(13, 4, 0)))
   {
      ch = (NSString*)press.key.characters;
      /* -[UIEvent modifierFlags], iOS / tvOS 13.4 */
      mods = (NSUInteger)apple_rt_get_long(event, sel_registerName("modifierFlags"));
   }

   if (mods & UIKeyModifierAlphaShift)
      mod |= RETROKMOD_CAPSLOCK;
   if (mods & UIKeyModifierShift)
      mod |= RETROKMOD_SHIFT;
   if (mods & UIKeyModifierControl)
      mod |= RETROKMOD_CTRL;
   if (mods & UIKeyModifierAlternate)
      mod |= RETROKMOD_ALT;
   if (mods & UIKeyModifierCommand)
      mod |= RETROKMOD_META;
   if (mods & UIKeyModifierNumericPad)
      mod |= RETROKMOD_NUMLOCK;

   if (ch && ch.length != 0)
   {
      unsigned i;
      character = [ch characterAtIndex:0];

      if (!(mod & RETROKMOD_META))
         apple_input_keyboard_event(down,
                                    (uint32_t)press.key.keyCode, 0, mod,
                                    RETRO_DEVICE_KEYBOARD);

      for (i = 1; i < ch.length; i++)
         apple_input_keyboard_event(down,
                                    0, [ch characterAtIndex:i], mod,
                                    RETRO_DEVICE_KEYBOARD);
   }

   if (apple_runtime_available(0, APPLE_RUNTIME_VER(13, 4, 0), APPLE_RUNTIME_VER(13, 4, 0)))
      apple_input_keyboard_event(down,
                                 (uint32_t)press.key.keyCode, character, mod,
                                 RETRO_DEVICE_KEYBOARD);
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
   /* Skip processing if iOS native keyboard (UITextField) is active
    * to prevent double-processing and memory corruption in UIKit's string formatting */
   if (ios_keyboard_active())
      return [super pressesBegan:presses withEvent:event];

   for (UIPress *press in presses)
      [self handleUIPress:press withEvent:event down:YES];
   [super pressesBegan:presses withEvent:event];
}

- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
   /* Skip processing if iOS native keyboard (UITextField) is active
    * to prevent double-processing and memory corruption in UIKit's string formatting */
   if (ios_keyboard_active())
      return [super pressesEnded:presses withEvent:event];

   for (UIPress *press in presses)
      [self handleUIPress:press withEvent:event down:NO];
   [super pressesEnded:presses withEvent:event];
}

- (void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
   /* UIKit delivers pressesCancelled instead of pressesEnded when the
    * system interrupts a press (incoming call, app switcher, keyboard
    * shortcut HUD, ...). Without treating it as a release the key stays
    * latched in the input driver's key state until it is pressed again. */
   if (ios_keyboard_active())
      return [super pressesCancelled:presses withEvent:event];

   for (UIPress *press in presses)
      [self handleUIPress:press withEvent:event down:NO];
   [super pressesCancelled:presses withEvent:event];
}
#endif

#define GSEVENT_TYPE_KEYDOWN 10
#define GSEVENT_TYPE_KEYUP 11

- (void)sendEvent:(UIEvent *)event
{
   [super sendEvent:event];
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(13, 4, 0), APPLE_RUNTIME_VER(13, 4, 0)))
   {
      /* UIEventTypeHover (iOS / tvOS 13.4), by value */
      if (event.type == (UIEventType)11)
         return;
   }
   if (event.allTouches.count)
      handle_touch_event(event.allTouches.allObjects);

#if __IPHONE_OS_VERSION_MAX_ALLOWED < 70000
   {
      int major, minor;
      get_ios_version(&major, &minor);

      if ((major < 7) && [event respondsToSelector:@selector(_gsEvent)])
      {
         /* Keyboard event hack for iOS versions prior to iOS 7.
          *
          * Derived from:
                  * http://nacho4d-nacho4d.blogspot.com/2012/01/
                  * catching-keyboard-events-in-ios.html
                  */
         const uint8_t *eventMem = objc_unretainedPointer([event performSelector:@selector(_gsEvent)]);
         int           eventType = eventMem ? *(int*)&eventMem[8] : 0;

         switch (eventType)
         {
            case GSEVENT_TYPE_KEYDOWN:
              case GSEVENT_TYPE_KEYUP:
               apple_input_keyboard_event(eventType == GSEVENT_TYPE_KEYDOWN,
                     *(uint16_t*)&eventMem[0x3C], 0, 0, RETRO_DEVICE_KEYBOARD);
               break;
         }
      }
   }
#endif
}

@end

#ifdef HAVE_VULKAN
@implementation MetalLayerView

+ (Class)layerClass {
    return [CAMetalLayer class];
}

- (instancetype)init {
    self = [super init];
    if (self)
        [self setupMetalLayer];
    return self;
}

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self)
        [self setupMetalLayer];
    return self;
}

- (CAMetalLayer *)metalLayer {
    return (CAMetalLayer *)self.layer;
}

- (void)setupMetalLayer {
    self.metalLayer.device = MTLCreateSystemDefaultDevice();
    self.metalLayer.contentsScale = cocoa_screen_get_native_scale();
    self.metalLayer.opaque = YES;
}

@end
#endif

/* Scenes need an iOS 13 SDK; an app built against an older one is run
 * by UIKit without them, through the app delegate. */
#ifdef RARCH_SDK_SCENES
API_AVAILABLE(ios(13.0), tvos(13.0))
@interface RetroArchSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end
@implementation RetroArchSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)connectionOptions {
   RetroArch_iOS *app      = [RetroArch_iOS get];
   UIWindowScene *ws       = (UIWindowScene *)scene;
   UIWindow      *previous = app.window;

   /* The window made at launch, before any scene existed, does not
    * follow the scene's interface orientation: in landscape it still
    * reports the portrait safe area (a bar across the top, nothing
    * clear at the sides). Give the scene a window of its own and move
    * the game view onto it, so what was running carries over; the
    * same happens when the scene reconnects with a new window scene. */
   if (!previous || previous.windowScene != ws)
   {
      UIViewController *root = previous ? previous.rootViewController : nil;
      UIWindow         *win  = [[UIWindow alloc] initWithWindowScene:ws];
      RARCH_AUTORELEASE(win);
      if (previous)
      {
         previous.rootViewController = nil;
         previous.hidden             = YES;
      }
      win.rootViewController = root;
      app.window             = win;
   }
   [app.window makeKeyAndVisible];

   /* A URL that launched the app comes here, not to
    * scene:openURLContexts:; RetroArch is up by now
    * (applicationDidFinishLaunching ran rarch_main) */
   for (UIOpenURLContext *urlContext in connectionOptions.URLContexts)
      [app application:[UIApplication sharedApplication] openURL:urlContext.URL options:@{}];
}

- (void)sceneDidBecomeActive:(UIScene *)scene {
   RetroArch_iOS *app = [RetroArch_iOS get];
   [app applicationDidBecomeActive:[UIApplication sharedApplication]];
}

- (void)sceneWillResignActive:(UIScene *)scene {
   RetroArch_iOS *app = [RetroArch_iOS get];
   [app applicationWillResignActive:[UIApplication sharedApplication]];
}

- (void)sceneDidEnterBackground:(UIScene *)scene {
   RetroArch_iOS *app = [RetroArch_iOS get];
   [app applicationDidEnterBackground:[UIApplication sharedApplication]];
}

- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)URLContexts {
   RetroArch_iOS *app = [RetroArch_iOS get];
   for (UIOpenURLContext *urlContext in URLContexts)
      [app application:[UIApplication sharedApplication] openURL:urlContext.URL options:@{}];
}

@end
#endif

#if TARGET_OS_IOS && defined(RARCH_SDK_METRICKIT)
@interface RetroArch_iOS () <MXMetricManagerSubscriber>
@end
#endif
#if TARGET_OS_IOS && defined(RARCH_SDK_POINTER)
@interface RetroArch_iOS () <UIPointerInteractionDelegate>
@end
#endif

@interface RetroArch_iOS () <UITextFieldDelegate>
/* 'retain' works identically to 'strong' under ARC but unlike 'strong'
 * is also accepted by the pre-ARC compiler - so the file remains
 * buildable under MRR without a separate code path. */
@property (nonatomic, retain) UITextField *keyboardTextField;
@property (nonatomic, copy) void(^keyboardCompletionCallback)(const char *);
@property (nonatomic, assign) char **keyboardBufferPtr;
@property (nonatomic, assign) size_t *keyboardSizePtr;
@property (nonatomic, assign) size_t *keyboardPtrPtr;
@property (nonatomic, assign) char *keyboardAllocatedBuffer;
@end

@implementation RetroArch_iOS

#pragma mark - ApplePlatform
-(id)renderView { return _renderView; }
-(bool)hasFocus
{
    return [[UIApplication sharedApplication] applicationState] == UIApplicationStateActive;
}

- (void)setViewType:(apple_view_type_t)vt
{
   if (vt == _vt)
      return;

   _vt = vt;
   if (_renderView != nil)
   {
      [_renderView removeFromSuperview];
      /* _renderView holds a +1 retain regardless of which path below
       * created it (the Metal / Vulkan branches take +1 directly from
       * +new; the OPENGL_ES branch retains the singleton returned by
       * glkitview_init()).  Release it here so the ownership invariant
       * is balanced before we nil the ivar.  Under ARC this is a
       * no-op and the implicit __strong ivar handles the release when
       * _renderView is assigned nil. */
      RARCH_RELEASE(_renderView);
      _renderView = nil;
   }

   switch (vt)
   {
#ifdef HAVE_VULKAN
       case APPLE_VIEW_TYPE_VULKAN:
         /* +new returns a +1 object; that retain transfers into
          * _renderView and satisfies the ivar's ownership invariant
          * directly.  No extra RARCH_RETAIN needed. */
         _renderView = [MetalLayerView new];
#if TARGET_OS_IOS
         _renderView.multipleTouchEnabled = YES;
#endif
         break;
#endif
#ifdef HAVE_METAL
       case APPLE_VIEW_TYPE_METAL:
         {
            MetalView *v = [MetalView new];
            v.paused                = YES;
            v.enableSetNeedsDisplay = NO;
#if TARGET_OS_IOS
            v.multipleTouchEnabled  = YES;
#endif
            _renderView = v;
         }
         break;
#endif
       case APPLE_VIEW_TYPE_OPENGL_ES:
         /* glkitview_init() returns an unretained pointer to the
          * cocoa_gl_ctx.m singleton.  Retain explicitly so _renderView
          * matches the +1 invariant the Metal / Vulkan paths get from
          * +new.  Under ARC RARCH_RETAIN is a no-op and the implicit
          * __strong ivar assignment takes the retain via objc_storeStrong. */
         _renderView = RARCH_RETAIN((BRIDGE GLKView*)glkitview_init());
         break;

       case APPLE_VIEW_TYPE_NONE:
       default:
         return;
   }

   UIView *rootView = [CocoaView get].view;
   [rootView addSubview:_renderView];
#if TARGET_OS_IOS && defined(RARCH_SDK_POINTER)
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(13, 4, 0), 0))
   {
      /* +[UIPointerInteraction alloc] initWithDelegate: returns +1.
       * -addInteraction: retains internally, so autorelease our own
       * +1 to balance under MRR.  ARC already releases on scope
       * exit; the macro is a no-op there.  RARCH_AUTORELEASE is a
       * statement-only macro (it expands to ((void)0) under ARC)
       * so it must appear on its own line rather than wrapping the
       * rvalue. */
      id interaction = apple_rt_init_id(
            apple_rt_get_id(apple_rt_class("UIPointerInteraction"), @selector(alloc)),
            sel_registerName("initWithDelegate:"), self);
      RARCH_AUTORELEASE(interaction);
      apple_rt_send_id(_renderView, sel_registerName("addInteraction:"),
            interaction);
      _renderView.userInteractionEnabled = YES;
   }
#endif
#if TARGET_OS_IOS
   _renderView.autoresizingMask = UIViewAutoresizingNone;
   [self layoutRenderView];
#else
   /* Layout anchors are iOS 9; the view is asked whether it has them
    * and pinned to the container's edges either way. The anchors, the
    * constraint between them and its activation (iOS 8) go by selector,
    * so any SDK builds this. */
   if ([_renderView respondsToSelector:sel_registerName("topAnchor")])
   {
      static const char *const edges[4] = {
         "topAnchor", "bottomAnchor", "leadingAnchor", "trailingAnchor" };
      SEL set_active = sel_registerName("setActive:");
      SEL equal_to   = sel_registerName("constraintEqualToAnchor:");
      int i;
      _renderView.translatesAutoresizingMaskIntoConstraints = NO;
      for (i = 0; i < 4; i++)
      {
         SEL edge = sel_registerName(edges[i]);
         id  c    = apple_rt_get_id_arg(apple_rt_get_id(_renderView, edge),
               equal_to, apple_rt_get_id(rootView, edge));
         apple_rt_send_bool(c, set_active, YES);
      }
   }
   else
   {
      _renderView.frame            = rootView.bounds;
      _renderView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
   }
#endif
   [_renderView layoutIfNeeded];
}

#if TARGET_OS_IOS
/* Whole device pixels, so the layer is not resampled at a fractional
 * position or size. Config files are not range checked; clamp here. */
static CGFloat cocoa_margin_points(float percent, CGFloat extent, CGFloat scale)
{
   return round(extent * fminf(fmaxf(percent, 0), 25) / 100 * scale) / scale;
}

- (void)layoutRenderView
{
   CGRect bounds;
   UIEdgeInsets safe;
   CGFloat scale, left, right, top, bottom;
   settings_t *settings = config_get_ptr();
   CocoaView *cv        = [CocoaView get];
   if (!_renderView || !settings)
      return;
   /* The root view fills the window; the render view keeps clear of
    * the notch / Dynamic Island, and the screen margins are taken
    * from what is left */
   bounds = cv.view.bounds;
   safe   = [cv renderViewSafeAreaInsets];
   bounds.origin.x    += safe.left;
   bounds.origin.y    += safe.top;
   bounds.size.width  -= safe.left + safe.right;
   bounds.size.height -= safe.top  + safe.bottom;
   if (bounds.size.width <= 0 || bounds.size.height <= 0)
      return;
   scale  = [_renderView contentScaleFactor];
   if (scale <= 0)
      scale = 1;
   left   = cocoa_margin_points(settings->floats.video_ios_margin_left,   bounds.size.width,  scale);
   right  = cocoa_margin_points(settings->floats.video_ios_margin_right,  bounds.size.width,  scale);
   top    = cocoa_margin_points(settings->floats.video_ios_margin_top,    bounds.size.height, scale);
   bottom = cocoa_margin_points(settings->floats.video_ios_margin_bottom, bounds.size.height, scale);
   _renderView.frame = CGRectMake(bounds.origin.x + left,
         bounds.origin.y + top, bounds.size.width - left - right,
         bounds.size.height - top - bottom);
}
#endif

- (apple_view_type_t)viewType { return _vt; }

- (void)setVideoMode:(gfx_ctx_mode_t)mode
{
#ifdef HAVE_METAL
   /* Only the MTKView has a drawable size to set; the GLKView and
    * the CAMetalLayer-backed Vulkan view size themselves. */
   if (_vt == APPLE_VIEW_TYPE_METAL)
   {
      MetalView *metalView = (MetalView*) _renderView;
      CGFloat scale        = [[UIScreen mainScreen] scale];
      [metalView setDrawableSize:CGSizeMake(
            _renderView.bounds.size.width * scale,
            _renderView.bounds.size.height * scale
            )];
   }
#endif
}

- (void)setCursorVisible:(bool)v { /* no-op for iOS */ }
- (bool)setDisableDisplaySleep:(bool)disable
{
#if TARGET_OS_TV
   [[UIApplication sharedApplication] setIdleTimerDisabled:disable];
   return YES;
#else
   return NO;
#endif
}
+ (RetroArch_iOS*)get { return (RetroArch_iOS*)[[UIApplication sharedApplication] delegate]; }

-(NSString*)documentsDirectory
{
   if (_documentsDirectory == nil)
   {
#if TARGET_OS_IOS
      NSArray *paths      = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
#elif TARGET_OS_TV
      NSArray *paths      = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
#endif
      _documentsDirectory = paths.firstObject;
   }
   return _documentsDirectory;
}

/* The record-category half of the session, for the microphone driver;
 * see cocoa_audio_session.h. Moved here from the driver, which is C. */
bool cocoa_audio_session_begin_record(unsigned preferred_rate,
      unsigned *actual_rate)
{
   AVAudioSession *session = [AVAudioSession sharedInstance];
   NSError *error = nil;
   /* AVAudioSessionCategoryOptionAllowBluetoothA2DP (0x20) is iOS /
    * tvOS 10; an older system is not handed a bit it does not know. */
   AVAudioSessionCategoryOptions options =
      apple_runtime_available(0, APPLE_RUNTIME_VER(10, 0, 0), APPLE_RUNTIME_VER(10, 0, 0))
      ? (AVAudioSessionCategoryOptions)0x20 : (AVAudioSessionCategoryOptions)0;

#if TARGET_OS_IOS
   /* PlayAndRecord routes output to the receiver on iPhone unless
    * DefaultToSpeaker is set, which would make game audio quiet and thin
    * the moment a core asks for a microphone. tvOS has no receiver to be
    * routed to and marks the option unavailable, so it is iOS-only -
    * TARGET_OS_IPHONE covers tvOS as well and is too broad to gate it. */
   options |= AVAudioSessionCategoryOptionDefaultToSpeaker;
#endif

   /* AllowBluetooth (HFP) is deliberately not requested: it would make a
    * paired headset's microphone available, but only by dragging the whole
    * route down to narrowband mono. Keeping A2DP alone leaves game audio
    * at full quality on the headset and takes input from the built-in mic,
    * which is the better trade for an emulator. It is also the option
    * deprecated in the iOS 26 SDK in favour of AllowBluetoothHFP. */
   [session setCategory:AVAudioSessionCategoryPlayAndRecord
            withOptions:options
                  error:&error];
   if (error)
   {
      RARCH_ERR("[Cocoa] AVAudioSession record category: %s\n",
            [[error localizedDescription] UTF8String]);
      return false;
   }

   /* Let the system negotiate the rate rather than restricting it. */
   [session setPreferredSampleRate:preferred_rate error:&error];
   if (error)
      RARCH_WARN("[Cocoa] AVAudioSession preferred sample rate %u: %s\n",
            preferred_rate, [[error localizedDescription] UTF8String]);

   if (actual_rate)
      *actual_rate = (unsigned)[session sampleRate];
   return true;
}

- (void)handleAudioSessionInterruption:(NSNotification *)notification
{
   NSNumber *type = notification.userInfo[AVAudioSessionInterruptionTypeKey];
   if (![type isKindOfClass:[NSNumber class]])
      return;

   if ([type unsignedIntegerValue] == AVAudioSessionInterruptionTypeBegan)
   {
      RARCH_DBG("[Cocoa] AudioSession Interruption Began.\n");
      audio_driver_stop();
#ifdef HAVE_MICROPHONE
      /* The system has already stopped our audio units; without this the
       * microphone stays silent for the rest of the session. */
      microphone_driver_stop();
#endif
   }
   else if ([type unsignedIntegerValue] == AVAudioSessionInterruptionTypeEnded)
   {
      /* The system deactivated the session when the interruption
       * began - a call, Siri, another app's playback - and does not
       * reactivate it for us; the units must not be restarted into a
       * dead session. Resume only when the system says to, and make
       * the session active first. */
      NSNumber *opts = notification.userInfo[AVAudioSessionInterruptionOptionKey];
      NSError  *error = nil;
      RARCH_DBG("[Cocoa] AudioSession Interruption Ended.\n");
      if (     [opts isKindOfClass:[NSNumber class]]
            && !([opts unsignedIntegerValue] & AVAudioSessionInterruptionOptionShouldResume))
      {
         RARCH_DBG("[Cocoa] AudioSession Interruption Ended without ShouldResume; leaving audio stopped.\n");
         return;
      }
      if (![[AVAudioSession sharedInstance] setActive:YES error:&error])
         RARCH_ERR("[Cocoa] AVAudioSession setActive:YES after interruption: %s\n",
               [[error localizedDescription] UTF8String]);
      audio_driver_start(false);
#ifdef HAVE_MICROPHONE
      microphone_driver_start();
#endif
   }
}

#ifdef HAVE_KSCRASH
- (NSString *)crashReportsPath
{
   /* Store crash reports in Documents directory for user access */
   NSArray *paths = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
   NSString *documentsPath = [paths firstObject];
   return [documentsPath stringByAppendingPathComponent:@"CrashReports"];
}

- (void)initKSCrash
{
   NSString *crashReportsPath = [self crashReportsPath];

   /* Create the crash reports directory if it doesn't exist */
   NSFileManager *fileManager = [NSFileManager defaultManager];
   NSError *createError = nil;
   if (![fileManager fileExistsAtPath:crashReportsPath])
   {
      [fileManager createDirectoryAtPath:crashReportsPath
             withIntermediateDirectories:YES
                              attributes:nil
                                   error:&createError];
      if (createError)
      {
         NSLog(@"[KSCrash] Failed to create crash reports directory: %@\n", createError);
         return;
      }
   }

   /* Configure KSCrash for local storage only.
    * Autorelease the +1 from +new: -installWithConfiguration: keeps
    * its own reference via config.reportStoreConfiguration retain and
    * KSCrash's own retain of the config, so our local can be released
    * at autorelease-pool drain without dangling any of those.
    * RARCH_AUTORELEASE is a statement-only macro; call it on its own
    * line after the assignment.  No-op under ARC. */
   KSCrashConfiguration *config = [KSCrashConfiguration new];
   RARCH_AUTORELEASE(config);
   config.installPath = crashReportsPath;
   KSCrashReportStoreConfiguration *storeConfig = [KSCrashReportStoreConfiguration new];
   RARCH_AUTORELEASE(storeConfig);
   storeConfig.reportsPath = crashReportsPath;
   storeConfig.appName = @"RetroArch";
   storeConfig.maxReportCount = 10; /* Keep last 10 crash reports */
   config.reportStoreConfiguration = storeConfig;

   /* Set appropriate monitors */
   if (jit_available() || jit_possible())
      config.monitors = KSCrashMonitorTypeDebuggerSafe;
   else
      config.monitors = KSCrashMonitorTypeProductionSafe;
   /* Enable useful debugging features */
   config.enableMemoryIntrospection = YES;
   config.enableQueueNameSearch = YES;
   config.addConsoleLogToReport = YES;
   /* The __cxa_throw rebinding breaks exceptions cores catch themselves. */
   config.enableSwapCxaThrow = NO;

   /* Install KSCrash without any network sink */
   NSError *installError = nil;
   if (![[KSCrash sharedInstance] installWithConfiguration:config error:&installError])
   {
      NSLog(@"[KSCrash] Failed to install crash reporter: %@\n", installError);
      return;
   }

   NSLog(@"[KSCrash] reports will be stored in: %@\n", crashReportsPath);
}

- (void)processKSCrashReports
{
   /* Check if we crashed last launch */
   if (![[KSCrash sharedInstance] crashedLastLaunch])
       return;

   if ([[[KSCrash sharedInstance] reportStore] reportCount] <= 0)
      return;

   RARCH_LOG("[KSCrash] crash report available in Documents/CrashReports\n");

   /* Process crash reports to strip binary_images section */
   KSCrashReportStore *store = [[KSCrash sharedInstance] reportStore];
   NSArray<NSNumber *> *reportIDs = [store reportIDs];
   for (NSNumber *reportIDNum in reportIDs)
   {
      int64_t reportID = [reportIDNum longLongValue];
      KSCrashReportDictionary *report = [store reportForID:reportID];
      if (!report)
         continue;

      /* -mutableCopy returns +1.  Inside a for-loop that's a
       * per-iteration leak under MRR; autorelease so it is cleaned up
       * when the pool drains at the next run-loop iteration.
       * Statement-only macro, so on its own line.  No-op under ARC. */
      NSMutableDictionary *mutableReport = [report.value mutableCopy];
      RARCH_AUTORELEASE(mutableReport);

      /* Remove binary_images to reduce file size */
      if ([mutableReport objectForKey:@"binary_images"])
         [mutableReport removeObjectForKey:@"binary_images"];

      /* Save pretty-printed version as standalone file */
      NSData *prettyData = [NSJSONSerialization dataWithJSONObject:mutableReport
                                                           options:NSJSONWritingPrettyPrinted
                                                             error:nil];
      if (prettyData)
      {
         NSString *reportPath = [NSString stringWithFormat:@"%@/report-%lld.json",
                                 [self crashReportsPath], reportID];
         [prettyData writeToFile:reportPath options:NSDataWritingAtomic error:nil];
         RARCH_LOG("[KSCrash] Saved stripped report %lld to: %s\n",
                   reportID, [reportPath UTF8String]);
      }

      /* Log minified JSON on a single line for easy extraction */
      NSData *minifiedData = [NSJSONSerialization dataWithJSONObject:mutableReport
                                                             options:0  /* no pretty printing */
                                                               error:nil];
      if (minifiedData)
      {
         /* +1 from alloc+init; per-iteration leak inside the for-loop
          * under MRR without an autorelease.  Statement-only macro, so
          * on its own line.  No-op under ARC. */
         NSString *jsonString = [[NSString alloc] initWithData:minifiedData
                                                      encoding:NSUTF8StringEncoding];
         RARCH_AUTORELEASE(jsonString);
         if (jsonString)
         {
            /* Log with a unique marker that can be extracted with grep/sed */
            RARCH_LOG("[KSCrash] Report %lld follows on next line\n", reportID);
            RARCH_LOG("%s\n", [jsonString UTF8String]);
         }
      }

      /* Delete the report from KSCrash store to prevent re-logging on next launch */
      [store deleteReportWithID:reportID];
   }

   if (reportIDs.count > 0)
      RARCH_LOG("[KSCrash] Processed and removed %lu report(s) from store\n", (unsigned long)reportIDs.count);
}
#endif

- (void)applicationDidFinishLaunching:(UIApplication *)application
{
#ifdef HAVE_KSCRASH
   [self initKSCrash];
#endif

   char arguments[]   = "retroarch";
   char       *argv[] = {arguments,   NULL};
   int argc           = 1;
   apple_platform     = self;

   if ([NSUserDefaults.standardUserDefaults boolForKey:@"restore_default_config"])
   {
      [NSUserDefaults.standardUserDefaults setBool:NO forKey:@"restore_default_config"];
      [NSUserDefaults.standardUserDefaults setObject:@"" forKey:@FILE_PATH_MAIN_CONFIG];

      // Get the Caches directory path
      NSArray *paths = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
      NSString *cachesDirectory = [paths firstObject];

      // Define the original and new file paths
      NSString *originalPath = [cachesDirectory stringByAppendingPathComponent:@"RetroArch/config/retroarch.cfg"];
      /* +1 from alloc+init; autorelease so scope-exit cleans up under
       * MRR the same way ARC does.  Statement-only macro, so on its
       * own line.  No-op under ARC. */
      NSDateFormatter *dateFormatter = [[NSDateFormatter alloc] init];
      RARCH_AUTORELEASE(dateFormatter);
      [dateFormatter setDateFormat:@"HHmm-yyMMdd"];
      NSString *timestamp = [dateFormatter stringFromDate:[NSDate date]];
      NSString *newPath = [cachesDirectory stringByAppendingPathComponent:[NSString stringWithFormat:@"RetroArch/config/RetroArch-%@.cfg", timestamp]];

      // File manager instance
      NSFileManager *fileManager = [NSFileManager defaultManager];

      // Check if the file exists and rename it
      if ([fileManager fileExistsAtPath:originalPath])
      {
          NSError *error = nil;
          if ([fileManager moveItemAtPath:originalPath toPath:newPath error:&error])
              NSLog(@"File renamed to %@", newPath);
          else
              NSLog(@"Error renaming file: %@", error.localizedDescription);
      }
      else
          NSLog(@"File does not exist at path %@", originalPath);
   }

   [self setDelegate:self];

   /* Setup window.
    * self.window is a retain property (see apple_platform.h); the
    * setter takes its own retain.  Autorelease the +1 from alloc+init
    * via a temp so the setter's retain is the sole owner under MRR.
    * Under ARC the strong setter retains and ARC scope-releases the
    * temp.  Statement-only macro, so RARCH_AUTORELEASE goes on its
    * own line. */
   UIWindow *win      = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
   RARCH_AUTORELEASE(win);
   self.window        = win;
   [self.window makeKeyAndVisible];

   [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(handleAudioSessionInterruption:) name:AVAudioSessionInterruptionNotification object:[AVAudioSession sharedInstance]];

   [self showGameView];

   rarch_main(argc, argv, NULL);

#ifdef HAVE_KSCRASH
   [self processKSCrashReports];
#endif

   uico_driver_state_t *uico_st     = uico_state_get_ptr();
   rarch_setting_t *appicon_setting = menu_setting_find_enum(MENU_ENUM_LABEL_APPICON_SETTINGS);
   struct string_list *icons;
   if (               appicon_setting
           && uico_st->drv
           && uico_st->drv->get_app_icons
           && (icons = uico_st->drv->get_app_icons())
           && icons->size > 1)
   {
      int i;
      size_t _len    = 0;
      char *options = NULL;
      const char *icon_name;

      appicon_setting->default_value.string = icons->elems[0].data;
      /* need to ask uico_st for this; alternate icons are iOS 10.3 / tvOS 10.2 */
      icon_name = apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0))
         ? [(NSString *)apple_rt_get_id(application, sel_registerName("alternateIconName"))
               cStringUsingEncoding:NSUTF8StringEncoding]
         : NULL;
      for (i = 0; i < (int)icons->size; i++)
      {
         _len += strlen(icons->elems[i].data) + 1;
         if (string_is_equal(icon_name, icons->elems[i].data))
            appicon_setting->value.target.string = icons->elems[i].data;
      }
      if ((options = (char*)malloc(_len)))
      {
         options[0] = '\0';
         string_list_join_concat(options, _len, icons, "|");
         /* The initial empty option string is borrowed. */
         if (appicon_setting->free_flags & SD_FREE_FLAG_VALUES)
            free((void*)appicon_setting->aux.values);
         appicon_setting->aux.values = options;
         appicon_setting->free_flags |= SD_FREE_FLAG_VALUES;
      }
   }

#if TARGET_OS_TV
   update_topshelf();
#endif

#if HAVE_SWIFT
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
      apple_rt_send_void(apple_rt_class("RetroArchAppShortcuts"),
            sel_registerName("updateAppShortcuts"));
#endif

#if TARGET_OS_IOS && defined(RARCH_SDK_METRICKIT)
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(13, 0, 0), 0))
      apple_rt_send_id(apple_rt_get_id(apple_rt_class("MXMetricManager"),
               sel_registerName("sharedManager")),
            sel_registerName("addSubscriber:"), self);
#endif

#ifdef HAVE_MFI
   extern void *apple_gamecontroller_joypad_init(void *data);
   apple_gamecontroller_joypad_init(NULL);
   {
      /* GCMouse is macOS 11 / iOS 14: its notification is looked up by
       * name, and the mouse is driven by selector; the buttons are plain
       * GCControllerButtonInputs. */
      void **mouse_note = apple_rt_constant_addr("GCMouseDidConnectNotification");
      if (mouse_note && apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(14, 0, 0), APPLE_RUNTIME_VER(14, 0, 0)))
      {
         [[NSNotificationCenter defaultCenter] addObserverForName:apple_rt_obj_at(mouse_note)
                                                           object:nil
                                                            queue:[NSOperationQueue mainQueue]
                                                       usingBlock:^(NSNotification *note)
          {
            id mouse_input = apple_rt_get_id(note.object, sel_registerName("mouseInput"));
            /* GCMouseMoved: (GCMouseInput *, float, float) */
            apple_rt_send_id(mouse_input, sel_registerName("setMouseMovedHandler:"),
                  ^(id mouse, float delta_x, float delta_y)
            {
               cocoa_input_mouse_moved_by((int16_t)delta_x, -(int16_t)delta_y);
            });
            ((GCControllerButtonInput *)apple_rt_get_id(mouse_input,
                  sel_registerName("leftButton"))).pressedChangedHandler =
               ^(GCControllerButtonInput * _Nonnull button, float value, BOOL pressed)
            {
               cocoa_input_mouse_button(0, pressed, false);
            };
            ((GCControllerButtonInput *)apple_rt_get_id(mouse_input,
                  sel_registerName("rightButton"))).pressedChangedHandler =
               ^(GCControllerButtonInput * _Nonnull button, float value, BOOL pressed)
            {
               cocoa_input_mouse_button(1, pressed, false);
            };
         }];
      }
   }
#endif
}

- (void)applicationDidEnterBackground:(UIApplication *)application
{
   RARCH_LOG("[Lifecycle] applicationDidEnterBackground - stopping services\n");
#if TARGET_OS_TV
   update_topshelf();
#endif
   rarch_stop_draw_observer();
   command_event(CMD_EVENT_SAVE_FILES, NULL);

   /* -applicationWillTerminate: is not guaranteed: a suspended app that
    * the system reclaims, or one the user swipes out of the app switcher,
    * is killed without it ever being delivered. This is therefore the last
    * callback that can be relied upon, and the only place the config can
    * be written back - the 'Quit RetroArch' entry, which is what reaches
    * retroarch_main_quit() elsewhere, is compiled out on Apple targets. */
   {
      settings_t *settings = config_get_ptr();
      if (settings && settings->bools.config_save_on_exit)
         command_event(CMD_EVENT_MENU_SAVE_CURRENT_CONFIG, NULL);
   }

   /* Stop Bonjour services to prevent XPC crashes when connections are
    * invalidated while the app is suspended. Web servers will be restarted
    * when the app becomes active again. Netplay discovery must be
    * re-initiated by the user. */
#if !TARGET_OS_SIMULATOR
   RARCH_LOG("[Lifecycle] Stopping web servers (Bonjour)\n");
   [[WebServer sharedInstance] stopServers];
#endif
#if defined(HAVE_NETWORKING) && defined(HAVE_NETPLAYDISCOVERY) && defined(HAVE_NETPLAYDISCOVERY_NSNET)
   netplay_mdns_suspend();
#endif

   /* Clear any stuck or stale touches when backgrounding */
   cocoa_input_touches_reset();
}

- (void)applicationDidReceiveMemoryWarning:(UIApplication *)application
{
    RARCH_LOG("[Lifecycle] applicationDidReceiveMemoryWarning - XPC connections may be invalidated\n");
}

- (void)applicationWillTerminate:(UIApplication *)application
{
   rarch_stop_draw_observer();
   retroarch_main_quit();
}

- (void)applicationWillResignActive:(UIApplication *)application
{
   RARCH_LOG("[Lifecycle] applicationWillResignActive\n");
   self.bgDate = [NSDate date];
   rarch_stop_draw_observer();

   /* Clear any stuck or stale touches when losing focus */
   cocoa_input_touches_reset();

   /* Hardware keyboard keys held while losing focus never get their
    * release event; drop them like the macOS port does (ui_cocoa.m). */
   apple_input_keyboard_reset();
}

- (void)applicationDidBecomeActive:(UIApplication *)application
{
   NSError *error = nil;
   settings_t *settings            = config_get_ptr();
   bool ui_companion_start_on_boot = settings->bools.ui_companion_start_on_boot;

   RARCH_LOG("[Lifecycle] applicationDidBecomeActive - configuring AVAudioSession\n");
   if (settings->bools.audio_respect_silent_mode)
       [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryAmbient error:&error];
   else
       [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:&error];
   if (error)
       RARCH_ERR("[Lifecycle] AVAudioSession setCategory error: %s\n", [[error localizedDescription] UTF8String]);

   /* Restart Bonjour services that were stopped when backgrounding */
#if !TARGET_OS_SIMULATOR
   RARCH_LOG("[Lifecycle] Restarting web servers (Bonjour)\n");
   [[WebServer sharedInstance] startServers];
#endif

   if (!ui_companion_start_on_boot)
      [self showGameView];

#if TARGET_OS_TV
   rarch_start_draw_observer();
#endif

#ifdef HAVE_CLOUDSYNC
   if (self.bgDate)
   {
      if (   [[NSDate date] timeIntervalSinceDate:self.bgDate] > 60.0f
          && (   !(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
              || retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL)))
         task_push_cloud_sync(NULL, NULL);
      self.bgDate = nil;
   }
#endif

#if TARGET_OS_IOS
   /* Enable CoreMotion and capture rest position for AccelerometerRest.
    * CoreMotion must be active for reads to return non-zero values,
    * so enable first, then start the 30-frame averaging capture. */
   if (settings->bools.input_sensors_enable)
   {
      input_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
      input_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);
      input_sensor_start_rest_capture();
   }
#endif
}

/* NSURLComponents' query items are iOS 8; the one caller checks the
 * OS before it hands a URL here. */
-(BOOL)openRetroArchURL:(NSURL *)url API_AVAILABLE(ios(8.0), tvos(9.0))
{
   RARCH_LOG("RetroArch URL received: %s\n", [[url absoluteString] UTF8String]);

   // Handle topshelf URLs: retroarch://topshelf?path=...&core_path=...
   if ([url.host isEqualToString:@"topshelf"])
   {
      /* +1 from alloc+init; autorelease so scope-exit balances under
       * MRR.  Statement-only macro, so on its own line.  No-op under
       * ARC. */
      NSURLComponents *comp = [[NSURLComponents alloc] initWithURL:url resolvingAgainstBaseURL:NO];
      RARCH_AUTORELEASE(comp);
      NSString *ns_path, *ns_core_path;
      char path[PATH_MAX_LENGTH];
      char core_path[PATH_MAX_LENGTH];
      content_ctx_info_t content_info = { 0 };
      for (NSURLQueryItem *q in comp.queryItems)
      {
         if ([q.name isEqualToString:@"path"])
            ns_path = q.value;
         else if ([q.name isEqualToString:@"core_path"])
            ns_core_path = q.value;
      }
      if (!ns_path || !ns_core_path)
         return NO;
      fill_pathname_expand_special(path, [ns_path UTF8String], sizeof(path));
      fill_pathname_expand_special(core_path, [ns_core_path UTF8String], sizeof(core_path));
      RARCH_LOG("[Cocoa] TopShelf told us to open \"%s\" with \"%s\".\n", path, core_path);
      return task_push_load_content_with_new_core_from_companion_ui(core_path, path,
                                                                    NULL, NULL, NULL,
                                                                    &content_info, NULL, NULL);
   }

   // Handle simple start URL: retroarch://start
   if ([url.host isEqualToString:@"start"])
   {
      RARCH_LOG("App shortcut: just starting RetroArch\n");
      return YES; // Just bring app to foreground
   }

   // Handle game launch URL: retroarch://game/<filename>
   // The <filename> matches the "titleId" exported by the library query below,
   // so a frontend app can round-trip a fetched game straight back into a
   // launch URL.
   if ([url.host isEqualToString:@"game"])
   {
      NSString *filename = [url.path hasPrefix:@"/"] ? [url.path substringFromIndex:1] : url.path;
      if (filename && filename.length > 0)
      {
         RARCH_LOG("App shortcut: launching game '%s'\n", [filename UTF8String]);
         return cocoa_launch_game_by_filename(filename);
      }
   }

#ifdef HAVE_RETROARCH_PLAYLIST_MANAGER
   // Handle library query URL: retroarch://library?scheme=<callerScheme>
   // Serializes the whole game library and hands it back to the requesting app
   // by opening <callerScheme>://retroarch?games=<base64url-encoded-JSON>.
   if ([url.host isEqualToString:@"library"])
   {
      NSURLComponents *comp = [[NSURLComponents alloc] initWithURL:url resolvingAgainstBaseURL:NO];
      RARCH_AUTORELEASE(comp);
      NSString *caller_scheme = nil;
      for (NSURLQueryItem *q in comp.queryItems)
      {
         if ([q.name isEqualToString:@"scheme"])
            caller_scheme = q.value;
      }

      if (!caller_scheme || caller_scheme.length == 0)
      {
         RARCH_WARN("Library query missing 'scheme' parameter: %s\n", [[url absoluteString] UTF8String]);
         return NO;
      }

      NSString *encoded = [RetroArchPlaylistManager exportAllGamesAsBase64URLString];
      if (!encoded)
      {
         RARCH_WARN("Failed to export game library for '%s'\n", [caller_scheme UTF8String]);
         return NO;
      }

      NSString *reply = [NSString stringWithFormat:@"%@://retroarch?games=%@", caller_scheme, encoded];
      NSURL *replyURL = [NSURL URLWithString:reply];
      if (!replyURL)
      {
         RARCH_WARN("Could not build reply URL for scheme '%s'\n", [caller_scheme UTF8String]);
         return NO;
      }

      RARCH_LOG("Returning game library to '%s'\n", [caller_scheme UTF8String]);
      /* -openURL:options:completionHandler: is iOS 10; -openURL: before it */
      if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 0, 0), APPLE_RUNTIME_VER(10, 0, 0)))
         ((void (*)(id, SEL, id, id, id))objc_msgSend)([UIApplication sharedApplication],
               sel_registerName("openURL:options:completionHandler:"),
               replyURL, [NSDictionary dictionary], nil);
      else
         ((BOOL (*)(id, SEL, id))objc_msgSend)([UIApplication sharedApplication],
               sel_registerName("openURL:"), replyURL);
      return YES;
   }
#endif

   RARCH_LOG("Unknown RetroArch URL format: %s\n", [[url absoluteString] UTF8String]);
   return NO;
}

-(BOOL)application:(UIApplication *)app openURL:(NSURL *)url options:(NSDictionary *)options {
    if ([[url scheme] isEqualToString:@"retroarch"])
        return apple_runtime_available(0, APPLE_RUNTIME_VER(8, 0, 0), APPLE_RUNTIME_VER(9, 0, 0))
           ? ((BOOL (*)(id, SEL, id))objc_msgSend)(self,
                 @selector(openRetroArchURL:), url)
           : NO;

   NSFileManager *manager = [NSFileManager defaultManager];
   NSString     *filename = (NSString*)url.path.lastPathComponent;
   NSError         *error = nil;
   settings_t *settings   = config_get_ptr();
   char fullpath[PATH_MAX_LENGTH] = {0};
   fill_pathname_join_special(fullpath, settings->paths.directory_core_assets, [filename UTF8String], sizeof(fullpath));
   NSString  *destination = [NSString stringWithUTF8String:fullpath];
   /* Copy file to documents directory if it's not already
    * inside Documents directory */
   /* Security-scoped access is iOS 8; before it the file is plain */
   {
      bool scoped = apple_runtime_available(0, APPLE_RUNTIME_VER(8, 0, 0), APPLE_RUNTIME_VER(9, 0, 0));
      if (!scoped || apple_rt_get_bool(url,
               sel_registerName("startAccessingSecurityScopedResource")))
      {
         if ([[url path] rangeOfString:self.documentsDirectory].location == NSNotFound)
            if (![manager fileExistsAtPath:destination])
               [manager copyItemAtPath:[url path] toPath:destination error:&error];
         if (scoped)
            apple_rt_send_void(url,
                  sel_registerName("stopAccessingSecurityScopedResource"));
      }
   }
   task_push_dbscan(fullpath, NULL, NULL);
   return true;
}

- (void)navigationController:(UINavigationController *)navigationController willShowViewController:(UIViewController *)viewController animated:(BOOL)animated
{
#if TARGET_OS_IOS
   [self setToolbarHidden:![[viewController toolbarItems] count] animated:YES];
#endif
}

- (void)showGameView
{
   [self popToRootViewControllerAnimated:NO];

#if TARGET_OS_IOS
   [self setToolbarHidden:true animated:NO];
   [[UIApplication sharedApplication] setIdleTimerDisabled:true];
#endif

   [self.window setRootViewController:[CocoaView get]];

   /* Initialize hidden keyboard text field for iOS native keyboard support */
   if (!self.keyboardTextField)
   {
      /* self.keyboardTextField is a retain property (see private
       * category above); the setter takes its own retain.  Autorelease
       * the +1 from alloc+init via a temp so the setter's retain is
       * the sole owner under MRR.  Statement-only macro, so
       * RARCH_AUTORELEASE goes on its own line.  No-op under ARC. */
      UITextField *tf = [[UITextField alloc] initWithFrame:CGRectMake(0, -100, 1, 1)];
      RARCH_AUTORELEASE(tf);
      self.keyboardTextField = tf;
      self.keyboardTextField.delegate = self;
      self.keyboardTextField.autocapitalizationType = UITextAutocapitalizationTypeNone;
      self.keyboardTextField.autocorrectionType = UITextAutocorrectionTypeNo;
      self.keyboardTextField.spellCheckingType = UITextSpellCheckingTypeNo;
      /* The smart-text traits are iOS 11; 1 is each type's ...No */
      if (apple_runtime_available(0, APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(11, 0, 0)))
      {
         apple_rt_send_long(self.keyboardTextField, sel_registerName("setSmartQuotesType:"), 1);
         apple_rt_send_long(self.keyboardTextField, sel_registerName("setSmartDashesType:"), 1);
         apple_rt_send_long(self.keyboardTextField, sel_registerName("setSmartInsertDeleteType:"), 1);
      }
      self.keyboardTextField.returnKeyType = UIReturnKeyDone;
      [[CocoaView get].view addSubview:self.keyboardTextField];
   }

   dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1.0 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
         command_event(CMD_EVENT_AUDIO_START, NULL);
         });
}

- (void)supportOtherAudioSessions { }

#if TARGET_OS_IOS && defined(RARCH_SDK_METRICKIT)
- (void)didReceiveMetricPayloads:(NSArray<MXMetricPayload *> *)payloads API_AVAILABLE(ios(13.0))
{
    for (MXMetricPayload *payload in payloads)
    {
        /* +1 from alloc+init; per-iteration leak inside the loop under
         * MRR without an autorelease.  Statement-only macro, so on its
         * own line.  No-op under ARC. */
        NSString *json = [[NSString alloc] initWithData:[payload JSONRepresentation] encoding:NSUTF8StringEncoding];
        RARCH_AUTORELEASE(json);
        RARCH_LOG("[Cocoa] Got Metric Payload:\n%s\n", [json cStringUsingEncoding:NSUTF8StringEncoding]);
    }
}

- (void)didReceiveDiagnosticPayloads:(NSArray<MXDiagnosticPayload *> *)payloads API_AVAILABLE(ios(14.0))
{
    for (MXDiagnosticPayload *payload in payloads)
    {
        /* +1 from alloc+init; per-iteration leak inside the loop under
         * MRR without an autorelease.  Statement-only macro, so on its
         * own line.  No-op under ARC. */
        NSString *json = [[NSString alloc] initWithData:[payload JSONRepresentation] encoding:NSUTF8StringEncoding];
        RARCH_AUTORELEASE(json);
        RARCH_LOG("[Cocoa] Got Diagnostic Payload:\n%s\n", [json cStringUsingEncoding:NSUTF8StringEncoding]);
    }
}

#endif

#if TARGET_OS_IOS && defined(RARCH_SDK_POINTER)
- (UIPointerStyle *)pointerInteraction:(UIPointerInteraction *)interaction styleForRegion:(UIPointerRegion *)region API_AVAILABLE(ios(13.4))
{
   if (cocoa_input_mouse_grabbed())
      return [UIPointerStyle hiddenPointerStyle];
   return nil;
}

- (UIPointerRegion *)pointerInteraction:(UIPointerInteraction *)interaction
                       regionForRequest:(UIPointerRegionRequest *)request
                          defaultRegion:(UIPointerRegion *)defaultRegion API_AVAILABLE(ios(13.4))
{
   CGPoint location;
   CGFloat scale;
   if (cocoa_input_mouse_grabbed())
      return nil;
   location = [request location];
   scale    = [apple_platform.renderView contentScaleFactor];
   cocoa_input_pointer_at(
         (int16_t)(location.x * scale),
         (int16_t)(location.y * scale));
   return [UIPointerRegion regionWithRect:[apple_platform.renderView bounds] identifier:@"game view"];
}
#endif

#pragma mark - UITextFieldDelegate (iOS/tvOS Native Keyboard Support)

- (BOOL)textField:(UITextField *)textField shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)string
{
   if (textField != self.keyboardTextField || !self.keyboardAllocatedBuffer || !self.keyboardSizePtr)
      return YES;

   /* Calculate new text */
   NSString *newText = [textField.text stringByReplacingCharactersInRange:range withString:string];

   /* Update the RetroArch buffer in real-time so the menu can display it */
   const char *utf8Text = [newText UTF8String];
   if (utf8Text)
   {
      size_t newLen;
      strlcpy(self.keyboardAllocatedBuffer, utf8Text, INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
      newLen = strlen(self.keyboardAllocatedBuffer);
      *self.keyboardSizePtr = newLen;
      /* Keep ptr in sync with size to prevent buffer overrun when appending */
      if (self.keyboardPtrPtr)
         *self.keyboardPtrPtr = newLen;
      input_driver_keyboard_line_changed();
   }

   return YES;
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField
{
   if (textField == self.keyboardTextField)
   {
      /* Update buffer with final text before calling callback */
      if (self.keyboardAllocatedBuffer && self.keyboardSizePtr)
      {
         const char *finalText = [textField.text UTF8String];
         if (finalText)
         {
            size_t finalLen;
            strlcpy(self.keyboardAllocatedBuffer, finalText, INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
            finalLen = strlen(self.keyboardAllocatedBuffer);
            *self.keyboardSizePtr = finalLen;
            if (self.keyboardPtrPtr)
               *self.keyboardPtrPtr = finalLen;
            input_driver_keyboard_line_changed();
         }
      }

      /* Store callback and buffer before clearing callback reference */
      void(^callback)(const char *) = self.keyboardCompletionCallback;
      char *buffer = self.keyboardAllocatedBuffer;

      /* Clear callback to prevent double-invoke, but keep buffer references
       * since the callback will free the buffer via input_keyboard_line_free() */
      self.keyboardCompletionCallback = nil;

      /* DON'T dismiss keyboard here - let menu_input_dialog_end() -> ios_keyboard_end() do it
       * This ensures ios_keyboard_active() returns true when the callback checks it */

      /* Call completion callback with buffer pointer
       * The callback will call menu_input_dialog_end() which will call ios_keyboard_end() */
      if (callback && buffer)
         callback(buffer);
      /* Clear our references after callback completes */
      self.keyboardBufferPtr = NULL;
      self.keyboardSizePtr = NULL;
      self.keyboardPtrPtr = NULL;
      self.keyboardAllocatedBuffer = NULL;

      return NO;  /* Return NO to prevent UIKit from processing the return key event further */
   }
   return YES;
}

- (void)textFieldDidEndEditing:(UITextField *)textField
{
   if (textField == self.keyboardTextField)
   {
      /* Only call callback if it wasn't already called (by textFieldShouldReturn) */
      if (self.keyboardCompletionCallback)
      {
         /* User dismissed keyboard without hitting return - treat as cancel */
         void(^callback)(const char *) = self.keyboardCompletionCallback;

         /* Clear callback to prevent double-invoke, but keep buffer references
          * since the callback will free the buffer via input_keyboard_line_free() */
         self.keyboardCompletionCallback = nil;

         /* Call callback with NULL to indicate cancel
          * The callback will handle cleanup via input_keyboard_line_free() */
         callback(NULL);

         /* Clear our references after callback completes */
         self.keyboardBufferPtr = NULL;
         self.keyboardSizePtr = NULL;
         self.keyboardPtrPtr = NULL;
         self.keyboardAllocatedBuffer = NULL;
      }
   }
}

#if !__has_feature(objc_arc)
/* RetroArch_iOS is the UIApplication delegate and therefore a
 * process-lifetime singleton - this dealloc effectively never runs in
 * practice.  Keeping it for symmetry with ui_cocoa.m's dealloc and so
 * the ownership picture is complete for anyone reading the file: every
 * retained ivar / property has a paired release here, and _renderView
 * is released by -setViewType: whenever it is reassigned (see above).
 * No-op under ARC where retained ivars/properties are released
 * automatically. */
- (void)dealloc
{
   RARCH_RELEASE(_renderView);
   RARCH_RELEASE(_window);
   RARCH_RELEASE(_documentsDirectory);
   RARCH_RELEASE(_bgDate);
   RARCH_RELEASE(_keyboardTextField);
   RARCH_RELEASE(_keyboardCompletionCallback);
   RARCH_SUPER_DEALLOC();
}
#endif

@end

ui_companion_driver_t ui_companion_cocoatouch = {
   NULL, /* init */
   NULL, /* deinit */
   NULL, /* toggle */
   NULL, /* iterate */
   ui_companion_cocoatouch_event_command,
   NULL, /* notify_refresh */
   NULL, /* notify_thumbnails */
   NULL, /* notify_core_updater_list */
   NULL, /* notify_core_options */
   NULL, /* msg_queue_push */
   NULL, /* render_messagebox */
   NULL, /* get_main_window */
   NULL, /* log_msg */
   NULL, /* is_active */
   ui_companion_cocoatouch_get_app_icons,
   ui_companion_cocoatouch_set_app_icon,
   ui_companion_cocoatouch_get_app_icon_texture,
   NULL, /* browser_window */
   NULL, /* msg_window */
   NULL, /* window */
   NULL, /* application */
   "cocoatouch",
};

/* C interface for iOS/tvOS native keyboard support */
bool ios_keyboard_start(char **buffer_ptr, size_t *size_ptr, size_t *ptr_ptr,
                       const char *label,
                       input_keyboard_line_complete_t callback, void *userdata)
{
   size_t len;
   RetroArch_iOS *app = [RetroArch_iOS get];
   if (!app || !app.keyboardTextField || !buffer_ptr || !size_ptr)
      return false;

   /* Allocate a fixed-size buffer for keyboard input */
   char *allocated_buffer = (char *)malloc(INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
   if (!allocated_buffer)
      return false;

   /* Initialize buffer with existing content if any */
   if (*buffer_ptr && **buffer_ptr)
      strlcpy(allocated_buffer, *buffer_ptr, INPUT_NATIVE_KEYBOARD_BUFFER_SIZE);
   else
      allocated_buffer[0] = '\0';

   free(*buffer_ptr);

   /* Update the keyboard_line buffer pointer to point to our allocated buffer */
   *buffer_ptr = allocated_buffer;
   len = strlen(allocated_buffer);
   *size_ptr = len;
   if (ptr_ptr)
      *ptr_ptr = len;

   /* Store pointers so we can update them as user types */
   app.keyboardBufferPtr = buffer_ptr;
   app.keyboardSizePtr = size_ptr;
   app.keyboardPtrPtr = ptr_ptr;
   app.keyboardAllocatedBuffer = allocated_buffer;

   /* Set up the text field with initial text from the buffer */
   app.keyboardTextField.text = (allocated_buffer[0] != '\0') ?
      [NSString stringWithUTF8String:allocated_buffer] : @"";

   /* Optionally set placeholder from label */
   if (label)
      app.keyboardTextField.placeholder = [NSString stringWithUTF8String:label];

   /* Store the completion callback */
   app.keyboardCompletionCallback = ^(const char *text) {
      if (callback)
         callback(userdata, text);

      /* Clean up RetroArch's keyboard state, mirroring what the built-in keyboard does */
      RARCH_LOG("[iOS KB] cleaning up input state\n");
      input_driver_keyboard_line_end();
   };

   /* Show the keyboard */
   [app.keyboardTextField becomeFirstResponder];
   if (len)
      [app.keyboardTextField selectAll:nil];
   return true;
}

bool ios_keyboard_active(void)
{
   RetroArch_iOS *app = [RetroArch_iOS get];
   return app && app.keyboardTextField && [app.keyboardTextField isFirstResponder];
}

void ios_keyboard_end(void)
{
   RetroArch_iOS *app = [RetroArch_iOS get];
   if (app && app.keyboardTextField)
   {
      [app.keyboardTextField resignFirstResponder];
      app.keyboardCompletionCallback = nil;

      /* Reset keyboard state to ensure keys aren't stuck after dialog closes */
      apple_input_keyboard_reset();
   }
}

int main(int argc, char *argv[])
{
#if !TARGET_OS_TV
    if (jb_enable_ptrace_hack())
        RARCH_LOG("[Cocoa] Ptrace hack complete, JIT support is enabled.\n");
#endif
    exec_mem_pool_init();
#ifdef HAVE_SDL2
    SDL_SetMainReady();
#endif
   @autoreleasepool {
      return UIApplicationMain(argc, argv, NSStringFromClass([RApplication class]), NSStringFromClass([RetroArch_iOS class]));
   }
}
