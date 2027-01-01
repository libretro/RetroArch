/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2013-2014 - Jason Fetters
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#import <AvailabilityMacros.h>
#include "../../../apple_runtime.h"
#import <objc/message.h>
#include <sys/stat.h>
#ifdef HAVE_COCOATOUCH
/* Grand Central Dispatch is used by the iOS/tvOS code only; the macOS
 * path stays on Foundation and CoreFoundation, which every target
 * release has. */
#include <dispatch/dispatch.h>
#endif
#include <CoreFoundation/CoreFoundation.h>

#include <retro_atomic.h>
#include <features/features_cpu.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <compat/apple_compat.h>
#include <string/stdstring.h>
#include <defines/cocoa_defines.h>

#include "cocoa_common.h"
#include "apple_platform.h"
#include "../ui_cocoa.h"
#ifdef HAVE_RETROARCH_PLAYLIST_MANAGER
#include "RetroArchPlaylistManager.h"
#endif

#ifdef HAVE_COCOATOUCH
#import "../../pkg/apple/WebServer/GCDWebUploader/GCDWebUploader.h"
#import "WebServer.h"
#if TARGET_OS_TV
#import <TVServices/TVServices.h>
#import <CommonCrypto/CommonDigest.h>
#import "../../pkg/apple/RetroArchTopShelfExtension/ContentProvider.h"
#endif
#if TARGET_OS_IOS
#import <MobileCoreServices/MobileCoreServices.h>
#endif
#endif

#include "../../configuration.h"
#include "../../gfx/video_driver.h"
#include "../../content.h"
#include "../../core_info.h"
#include "../../defaults.h"
#include "../../frontend/frontend.h"
#include "../../file_path_special.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#ifdef HAVE_RQR
#include "../../menu/menu_qr.h"
#endif
#include "../../menu/menu_cbs.h"
#include "../../menu/menu_displaylist.h"
#endif

#include "../../paths.h"
#include "../../retroarch.h"
#include "../../tasks/task_content.h"
#include "../../verbosity.h"

#include "../../input/drivers/cocoa_input.h"
#include "../../input/drivers_keyboard/keyboard_event_apple.h"

#ifdef HAVE_MIST
#include "../../steam/steam.h"
#include <compat/strl.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#if TARGET_OS_IPHONE
#import <UIKit/UIAccessibility.h>
extern bool RAIsVoiceOverRunning(void)
{
   return UIAccessibilityIsVoiceOverRunning();
}
#elif TARGET_OS_OSX
#import <AppKit/AppKit.h>
extern bool RAIsVoiceOverRunning(void)
{
#if MAC_OS_X_VERSION_MAX_ALLOWED >= 101300
   /* The runtime check compiles on any toolchain, but the #if stays:
    * isVoiceOverEnabled on NSWorkspace is only declared by 10.13+
    * SDKs, so on older SDKs we skip this block entirely and fall
    * through to the return below. */
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 13, 0), 0, 0))
      return [[NSWorkspace sharedWorkspace] isVoiceOverEnabled];
#endif
   return false;
}
#endif

#if TARGET_OS_OSX
/* <CoreGraphics/CoreGraphics.h> is a 10.8+ umbrella header.  On the
 * 10.5 Leopard SDK the CGDirectDisplay + kCGDisplayRefreshRate
 * symbols come in through <ApplicationServices/ApplicationServices.h>.
 * RARCH_HAS_CGDISPLAYMODE_API (defined in cocoa_common.h) selects
 * between the 10.6+ CGDisplayMode API and the 10.5 CFDictionaryRef
 * path inside cocoa_get_refresh_rate below. */
#if defined(MAC_OS_X_VERSION_10_8) && \
    (!defined(MAC_OS_X_VERSION_MIN_REQUIRED) || \
     MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_X_VERSION_10_8)
#import <CoreGraphics/CoreGraphics.h>
#else
#import <ApplicationServices/ApplicationServices.h>
#endif
#endif /* OSX */

id<ApplePlatform> apple_platform;

static CocoaView* g_instance;

#if TARGET_OS_IPHONE
/* The window's screen, published by the main thread: on iPhone Duo
 * mainScreen stays the outer display. 0 until the first layout. */
static retro_atomic_int_t cocoa_window_screen_points; /* VIDEO_SCALE_PACK */
static retro_atomic_int_t cocoa_window_screen_native; /* VIDEO_SCALE_PACK */
#endif

#ifdef HAVE_COCOATOUCH
void *glkitview_init(void);
void cocoa_file_load_with_detect_core(const char *filename);

/* Not declared a UIDocumentPickerDelegate: SDKs before iOS 11 make
 * -documentPicker:didPickDocumentAtURL: a required method, and the
 * view gives itself that one at run time (see +initialize). The
 * picker asks its delegate with -respondsToSelector:. */
@interface CocoaView()<GCDWebUploaderDelegate, GCDWebDAVServerDelegate, UIGestureRecognizerDelegate>
#if TARGET_OS_IOS
- (void)importDocumentAtURL:(NSURL *)url;
#endif
@end
#endif

/* Methods a release before the deployment target's SDK still calls but
 * the SDK marks deprecated or unavailable: +initialize installs each
 * only on the releases that call it (apple_rt_add_method). */
#if TARGET_OS_OSX
/* NSView's own -layer:shouldInheritContentsScale:fromWindow: (10.7,
 * asked when the view hosts a layer such as the Vulkan CAMetalLayer),
 * deprecated in 11.0 for the NSViewLayerContentScaleDelegate method
 * of the same name. */
static BOOL cocoa_view_inherit_contents_scale(id self, SEL _cmd,
      id layer, CGFloat scale, id window)
{
   return YES;
}
#elif TARGET_OS_IOS
/* Before iOS 6 the only rotation question. */
static BOOL cocoa_view_autorotate_to(id self, SEL _cmd, NSInteger orientation)
{
   return YES;
}

/* The iOS 8 - 10 document picker's answer; 11 sends the URL array. */
static void cocoa_view_picked_document(id self, SEL _cmd,
      id controller, NSURL *url)
{
   [(CocoaView*)self importDocumentAtURL:url];
}
#endif

static CFRunLoopObserverRef iterate_observer;

static void rarch_draw_observer(CFRunLoopObserverRef observer,
    CFRunLoopActivity activity, void *info)
{
   int ret;

   /* The desktop companion's per-frame hook: it lands the playlist
    * parse, the browser's listing, decoded thumbnails and animation
    * frames, and keeps its status current. Only the Qt-era rarch_main
    * loop used to call it; this observer is the whole main loop on a
    * non-Qt build, so without the call the Cocoa companion showed
    * "Loading playlist..." for ever and nothing else. */
   ui_companion_driver_wimp_iterate();

   ret = runloop_iterate();

   if (ret == -1 || ui_companion_driver_wimp_exiting())
   {
      ui_companion_driver_wimp_quit();
      ui_companion_driver_wimp_deinit();
      main_exit(NULL);
      exit((retroarch_get_flags() & RARCH_FLAGS_QUIT_FAILURE) ? 1 : 0);
      return;
   }

   task_queue_check();

#ifdef HAVE_MIST
   steam_poll();
#endif

#if !TARGET_OS_TV && !TARGET_OS_OSX
   if (runloop_get_flags() & RUNLOOP_FLAG_FASTMOTION)
#endif
      CFRunLoopWakeUp(CFRunLoopGetMain());
#if TARGET_OS_IOS
   else
      rarch_stop_draw_observer();
#endif
}

void rarch_start_draw_observer(void)
{
   if (iterate_observer && CFRunLoopObserverIsValid(iterate_observer))
       return;

   RARCH_LOG("[NS] starting draw observer\n");
   if (iterate_observer != NULL)
      CFRelease(iterate_observer);
   iterate_observer = CFRunLoopObserverCreate(0, kCFRunLoopBeforeWaiting,
                                              true, 0, rarch_draw_observer, 0);
   CFRunLoopAddObserver(CFRunLoopGetMain(), iterate_observer, kCFRunLoopCommonModes);
}

void rarch_stop_draw_observer(void)
{
    if (!iterate_observer || !CFRunLoopObserverIsValid(iterate_observer))
        return;
    RARCH_LOG("[NS] stopping draw observer\n");
    CFRunLoopObserverInvalidate(iterate_observer);
    CFRelease(iterate_observer);
    iterate_observer = NULL;
}

#if TARGET_OS_OSX
#if defined(HAVE_MENU) && defined(HAVE_RQR)
/* One image may be scanning, one pending and one replacing it. The
 * menu returns each slot on completion, rejection or supersession. */
struct cocoa_qr_drop
{
   struct menu_file_drop drop;
   CFDataRef image;
   retro_atomic_int_t busy;
};

static void cocoa_qr_drop_release(struct menu_file_drop *drop)
{
   struct cocoa_qr_drop *slot = (struct cocoa_qr_drop*)drop;
   CFRelease(slot->image);
   slot->image = NULL;
   slot->drop.data = NULL;
   retro_atomic_store_release_int(&slot->busy, 0);
}

static bool cocoa_qr_drop_image(NSData *bytes, int x, int y)
{
   static struct cocoa_qr_drop slots[3];
   unsigned i;
   size_t size = [bytes length];
   if (!size || size > 64u * 1024u * 1024u || x < 0 || y < 0)
      return false;
   for (i = 0; i < 3; i++)
   {
      struct cocoa_qr_drop *slot = &slots[i];
      if (retro_atomic_cas_int(&slot->busy, 0, 1))
      {
         /* Immutable NSData can share its storage. Snapshot mutable
          * representations before the drag callback returns. */
         NSData *snapshot = [bytes copy];
         if (!snapshot)
         {
            retro_atomic_store_release_int(&slot->busy, 0);
            return false;
         }
         slot->image = (CFDataRef)RARCH_BRIDGE_RETAINED(snapshot);
         RARCH_RELEASE(snapshot);
         slot->drop.data = (char*)CFDataGetBytePtr(slot->image);
         slot->drop.image_size = size;
         slot->drop.x = x;
         slot->drop.y = y;
         slot->drop.count = 1;
         slot->drop.qr = true;
         slot->drop.release = cocoa_qr_drop_release;
         return menu_driver_drop_files(&slot->drop);
      }
   }
   return false;
}
#endif

static NSArray *cocoa_drop_image_types(void)
{
   return [NSArray arrayWithObjects:@"public.png", @"public.jpeg",
         @"com.compuserve.gif", @"org.webmproject.webp", NSTIFFPboardType, nil];
}
#endif

@implementation CocoaView

+ (void)initialize
{
   if (self != [CocoaView class])
      return;
#if TARGET_OS_OSX
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 7, 0), 0, 0))
   {
      static char types[32];
      snprintf(types, sizeof(types), "%s@:@%s@", @encode(BOOL), @encode(CGFloat));
      apple_rt_add_method(self, "layer:shouldInheritContentsScale:fromWindow:",
            cocoa_view_inherit_contents_scale, types);
   }
#elif TARGET_OS_IOS
   if (!apple_runtime_available(0, APPLE_RUNTIME_VER(6, 0, 0), 0))
   {
      static char types[32];
      snprintf(types, sizeof(types), "%s@:%s", @encode(BOOL), @encode(NSInteger));
      apple_rt_add_method(self, "shouldAutorotateToInterfaceOrientation:",
            cocoa_view_autorotate_to, types);
   }
   if (!apple_runtime_available(0, APPLE_RUNTIME_VER(11, 0, 0), 0))
      apple_rt_add_method(self, "documentPicker:didPickDocumentAtURL:",
            cocoa_view_picked_document, "v@:@@");
#endif
}

#if TARGET_OS_OSX
- (void)scrollWheel:(NSEvent *)theEvent { }
#endif

#if TARGET_OS_OSX
/* The display's last vertical blank, on the clock
 * cpu_features_get_time_usec() keeps; 0 while none is known.
 *
 * The threaded presenter lays its vblanks from the time a driver gives
 * it for its last present, and paces the core to them. On macOS no
 * driver had one to give: the OpenGL and Vulkan contexts had no such
 * report, and Metal's comes from a drawable's presented time, which is
 * not always there. Without it the presenter guesses - a period after
 * the frame call returned - so the latency it shows is a period and
 * more whatever the pacing does, and "Display" pacing has no display
 * to go by.
 *
 * The view's display link (macOS 14 and later) is called for each
 * vblank and carries its time. The time is the link's own, not when
 * the call arrived: the main thread may be in a core, or asleep in the
 * presenter's hold, when the vblank passes. */
#ifdef RETRO_ATOMIC_HAS_64
static retro_atomic_64_t cocoa_vblank_at;
#endif

retro_time_t cocoa_last_vblank_time(void)
{
#ifdef RETRO_ATOMIC_HAS_64
   retro_time_t at = (retro_time_t)retro_atomic_load_acquire_64(&cocoa_vblank_at);
   /* a link that has stopped - the window hidden, the display asleep -
    * has nothing to say about the display now */
   if (at > 0 && cpu_features_get_time_usec() - at < 250000)
      return at;
#endif
   return 0;
}
#endif

#if !TARGET_OS_OSX || __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
-(void)step:(CADisplayLink*)target API_AVAILABLE(macos(14.0), ios(3.1), tvos(3.1))
{
#if TARGET_OS_OSX && defined(RETRO_ATOMIC_HAS_64)
   /* host time to the frontend's clock by one paired read, as the Metal
    * driver does for a drawable's presented time */
   {
      CFTimeInterval at = [target timestamp];
      if (at > 0.0)
      {
         retro_time_t   now = cpu_features_get_time_usec();
         CFTimeInterval age = CACurrentMediaTime() - at;
         if (age >= 0.0 && age < 1.0)
            retro_atomic_store_release_64(&cocoa_vblank_at,
                  (int64_t)(now - (retro_time_t)(age * 1000000.0)));
      }
   }
#endif
#if TARGET_OS_IPHONE
   if ([[UIApplication sharedApplication] applicationState] != UIApplicationStateActive)
      return;

   int ret = runloop_iterate();

   task_queue_check();

   if (ret == -1)
   {
      main_exit(NULL);
      exit(0);
      return;
   }

#if !TARGET_OS_TV
   if (runloop_get_flags() & RUNLOOP_FLAG_FASTMOTION)
   {
      /* Fast-forward: observer handles all iterations */
      rarch_start_draw_observer();
      CFRunLoopWakeUp(CFRunLoopGetMain());
   }
#endif
#endif
}
#endif

+ (CocoaView*)get
{
   CocoaView *view = (BRIDGE CocoaView*)nsview_get_ptr();
   if (!view)
   {
      /* +new returns +1 owned by the caller.  Autorelease before
       * handing to nsview_set_ptr, which takes its own retain for
       * the process-lifetime g_instance slot.  Net result: the
       * returned pointer obeys the Cocoa +0 "get" convention on
       * both the first call (where we allocate) and every
       * subsequent call (where we just read g_instance) - so
       * callers do not have to guess the retain count.
       *
       * RARCH_AUTORELEASE is a statement-only macro (expands to
       * ((void)0) under ARC and [x autorelease] under MRR), so it
       * must be called on its own line after the assignment rather
       * than wrapping the rvalue.  Under ARC the ((void)0) is a
       * no-op and the strong local's end-of-scope release balances
       * +new's +1 after g_instance's storeStrong has taken its
       * own retain; under MRR the explicit autorelease does the
       * same balancing once the pool drains. */
      view = [CocoaView new];
      RARCH_AUTORELEASE(view);
      nsview_set_ptr(view);
#if TARGET_OS_IPHONE
      view.displayLink = [CADisplayLink displayLinkWithTarget:view selector:@selector(step:)];
      {
         /* -[UIScreen maximumFramesPerSecond] is iOS 10.3 / tvOS 10.2;
          * before it every screen is 60 Hz */
         float hz = 60.0f;
         if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0)))
            hz = (float)apple_rt_get_long([UIScreen mainScreen],
                  sel_registerName("maximumFramesPerSecond"));
         cocoa_display_link_set_rate(view.displayLink, hz);
      }
      [view.displayLink addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSRunLoopCommonModes];
#elif TARGET_OS_OSX && __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
      if (apple_runtime_available(APPLE_RUNTIME_VER(14, 0, 0), 0, 0))
      {
         id link;
         CGDirectDisplayID did = CGMainDisplayID();
         CGDisplayModeRef mode = CGDisplayCopyDisplayMode(did);
         float hz = (float)CGDisplayModeGetRefreshRate(mode);
         CGDisplayModeRelease(mode);
         if (hz <= 0.0f)
            hz = 60.0f;
         link = [view displayLinkWithTarget:view selector:@selector(step:)];
         COCOA_VIEW_SET_DISPLAY_LINK(view, link);
         COCOA_DISPLAY_LINK_SET_RATE(link, hz);
         [link addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSRunLoopCommonModes];
      }
#endif
   }
   return view;
}

#if TARGET_OS_OSX
/* The main-thread half of ui_window_cocoa_set_title(). */
- (void)setWindowTitle:(NSString *)title
{
   [[self window] setTitle:title];
}
#endif

- (id)init
{
   self = [super init];

#if TARGET_OS_OSX
   [self setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
   NSArray *array = [cocoa_drop_image_types() arrayByAddingObjectsFromArray:
         [NSArray arrayWithObjects:RARCH_PBOARD_TYPE_FILENAMES, @"public.url", NSStringPboardType, nil]];
   [self registerForDraggedTypes:array];

   video_driver_display_type_set(RARCH_DISPLAY_OSX);
   video_driver_display_set(0);
   video_driver_display_userdata_set((uintptr_t)self);
#endif

#if TARGET_OS_TV
   /* This causes all inputs to be handled by both mfi and uikit.
    *
    * For "extended gamepads" the only button we want to handle is 'cancel'
    * (buttonB), and only when the cancel button wouldn't do anything.
    */
   self.controllerUserInteractionEnabled = YES;
#endif

#if TARGET_OS_IOS
  self.shouldLockCurrentInterfaceOrientation = NO;
#endif

   return self;
}

#if TARGET_OS_TV
- (bool)menuIsAtTop
{
    struct menu_state *menu_st = menu_state_get_ptr();
    if (!(menu_st->flags & MENU_ST_FLAG_ALIVE)) /* content */
        return false;
    if (menu_st->flags & MENU_ST_FLAG_INP_DLG_KB_DISPLAY) /* search */
        return false;
    if (menu_st->selection_ptr != 0) /* not the first item */
        return false;
    if (menu_st->entries.list->menu_stack[0]->size != 1) /* submenu */
        return false;
    if (!string_is_equal(menu_st->entries.list->menu_stack[0]->list->label, /* not on the main menu */
                         msg_hash_to_str(MENU_ENUM_LABEL_MAIN_MENU)))
        return false;
    return true;
}

- (bool)isSiri:(GCController *)controller
{
    return (controller.microGamepad && !controller.extendedGamepad && [@"Remote" isEqualToString:controller.vendorName]);
}

- (bool)didMicroGamepadPress:(UIPressType)type
{
    /* Are these presses that controllers send? */
    if (apple_runtime_available(0, 0, APPLE_RUNTIME_VER(14, 3, 0)))
        /* UIPressTypePageUp / UIPressTypePageDown (tvOS 14.3), by value */
        if (type == (UIPressType)30 || type == (UIPressType)31)
            return true;

    NSArray<GCController*>* controllers = [GCController controllers];

    bool foundSiri = false;
    bool nonSiriPress = false;
    for (GCController *controller in controllers)
    {
       if ([self isSiri:controller])
       {
          foundSiri = true;
          if (type == UIPressTypeSelect)
             return controller.microGamepad.buttonA.pressed;
          else if (type == UIPressTypePlayPause)
             return controller.microGamepad.buttonX.pressed;
       }
       else if (controller.extendedGamepad)
       {
          if (type == UIPressTypeUpArrow)
             nonSiriPress |= controller.extendedGamepad.dpad.up.pressed
                || controller.extendedGamepad.leftThumbstick.up.pressed
                || controller.extendedGamepad.rightThumbstick.up.pressed;
          else if (type == UIPressTypeDownArrow)
             nonSiriPress |= controller.extendedGamepad.dpad.down.pressed
                || controller.extendedGamepad.leftThumbstick.down.pressed
                || controller.extendedGamepad.rightThumbstick.down.pressed;
          else if (type == UIPressTypeLeftArrow)
             nonSiriPress |= controller.extendedGamepad.dpad.left.pressed
                || controller.extendedGamepad.leftShoulder.pressed
                || controller.extendedGamepad.leftTrigger.pressed
                || controller.extendedGamepad.leftThumbstick.left.pressed
                || controller.extendedGamepad.rightThumbstick.left.pressed;
          else if (type == UIPressTypeRightArrow)
             nonSiriPress |= controller.extendedGamepad.dpad.right.pressed
                || controller.extendedGamepad.rightShoulder.pressed
                || controller.extendedGamepad.rightTrigger.pressed
                || controller.extendedGamepad.leftThumbstick.right.pressed
                || controller.extendedGamepad.rightThumbstick.right.pressed;
          else if (type == UIPressTypeSelect)
             nonSiriPress |= controller.extendedGamepad.buttonA.pressed;
          else if (type == UIPressTypeMenu)
             nonSiriPress |= controller.extendedGamepad.buttonB.pressed;
          else if (type == UIPressTypePlayPause)
             nonSiriPress |= controller.extendedGamepad.buttonX.pressed;
       }
       else
       {
          /* we have a remote that is not extended. some of these remotes send
           * spurious presses. the only way to get them to work properly is to
           * make the siri remote work improperly. */
          nonSiriPress = true;
       }
    }

    if (!foundSiri || [controllers count] == 1)
        return foundSiri;

    return !nonSiriPress;
}

/* The remote's buttons, as a keyboard event.
 *
 * This built an NSDictionary of NSNumber keys to NSArrays of NSNumbers
 * inside dispatch_once, and then hashed a boxed press type against it
 * on every press. The mapping is seven compile-time constant pairs; a
 * switch is the whole of it, with no dictionary to build, nothing to
 * box per press, no once and no block.
 *
 * The two page keys were added under if (@available(tvOS 14.3, *)),
 * which was guarding the wrong thing: the constants have to exist at
 * compile time either way - they did, unconditionally, in the block -
 * and a press type the running system never sends simply never
 * arrives, so a case for it costs nothing. */
- (void)sendKeyForPress:(UIPressType)type down:(bool)down
{
    unsigned keycode  = 0;
    unsigned character = 0;

    switch (type)
    {
        case UIPressTypeUpArrow:    keycode = RETROK_UP;    break;
        case UIPressTypeDownArrow:  keycode = RETROK_DOWN;  break;
        case UIPressTypeLeftArrow:  keycode = RETROK_LEFT;  break;
        case UIPressTypeRightArrow: keycode = RETROK_RIGHT; break;

        case UIPressTypeSelect:     keycode = RETROK_z; character = 'z'; break;
        case UIPressTypeMenu:       keycode = RETROK_x; character = 'x'; break;
        case UIPressTypePlayPause:  keycode = RETROK_s; character = 's'; break;

        case UIPressTypePageUp:     keycode = RETROK_PAGEUP;   break;
        case UIPressTypePageDown:   keycode = RETROK_PAGEDOWN; break;

        default:
            return;
    }

    apple_direct_input_keyboard_event(down, keycode, character, 0,
                                      RETRO_DEVICE_KEYBOARD);
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses
           withEvent:(UIPressesEvent *)event
{
    for (UIPress *press in presses)
    {
        bool has_key = false;
        if (apple_runtime_available(0, 0, APPLE_RUNTIME_VER(14, 0, 0)))
            has_key = !![press key];
        /* If we're at the top it doesn't matter who pressed it, we want to leave */
        if (press.type == UIPressTypeMenu && [self menuIsAtTop])
            [super pressesBegan:presses withEvent:event];
        else if (!has_key && [self didMicroGamepadPress:press.type])
            [self sendKeyForPress:press.type down:true];
        else if (has_key)
            [super pressesBegan:[NSSet setWithObject:press] withEvent:event];
    }
}

-(void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
    for (UIPress *press in presses)
    {
       if (press.type == UIPressTypeSelect || press.type == UIPressTypePlayPause)
          [self sendKeyForPress:press.type down:false];
       else
          dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
                [[CocoaView get] sendKeyForPress:press.type down:false];
                });
    }
}

/* A cancelled press is the last thing UIKit delivers for that button -
 * no pressesEnded: follows it - so it releases the key it mapped to
 * exactly as an ended press does. */
-(void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
    [self pressesEnded:presses withEvent:event];
}

-(void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
}

-(void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
}

-(void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
}

-(void)touchesEstimatedPropertiesUpdated:(NSSet<UITouch *> *)touches
{
}

-(void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
}

-(void)handleSiriSwipe:(id)sender
{
   UISwipeGestureRecognizer *gestureRecognizer = (UISwipeGestureRecognizer*)sender;
   unsigned code;
   switch (gestureRecognizer.direction)
   {
      case UISwipeGestureRecognizerDirectionUp:    code = RETROK_UP;    break;
      case UISwipeGestureRecognizerDirectionDown:  code = RETROK_DOWN;  break;
      case UISwipeGestureRecognizerDirectionLeft:  code = RETROK_LEFT;  break;
      case UISwipeGestureRecognizerDirectionRight: code = RETROK_RIGHT; break;
   }
   apple_direct_input_keyboard_event(true,  code, 0, 0, RETRO_DEVICE_KEYBOARD);
   dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      apple_direct_input_keyboard_event(false, code, 0, 0, RETRO_DEVICE_KEYBOARD);
   });
}
#endif

#if TARGET_OS_IOS

#pragma mark UIDocumentPickerViewController

/* The document picker is iOS 8: UIKit calls these only there, and
 * ios_show_file_sheet() checks the OS before it asks for one. iOS 11
 * answers with an array; 8 - 10 with the one URL, through the method
 * +initialize installs there. */
-(void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray *)urls API_AVAILABLE(ios(11.0))
{
   if ([urls count])
      [self importDocumentAtURL:[urls objectAtIndex:0]];
}

-(void)importDocumentAtURL:(NSURL *)url
{
   NSFileManager *manager = [NSFileManager defaultManager];
   NSString     *filename = (NSString*)url.path.lastPathComponent;
   NSError         *error = nil;
   settings_t *settings   = config_get_ptr();
   char fullpath[PATH_MAX_LENGTH] = {0};
   fill_pathname_join_special(fullpath, settings->paths.directory_core_assets, [filename UTF8String], sizeof(fullpath));
   NSString  *destination = [NSString stringWithUTF8String:fullpath];
   NSString *documentsDir = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
   /* Copy file to documents directory if it's not already
    * inside Documents directory */
   if ([[url path] rangeOfString:documentsDir].location == NSNotFound)
      if (![manager fileExistsAtPath:destination])
         [manager copyItemAtPath:[url path] toPath:destination error:&error];
#ifdef HAVE_MENU
   if (action_ok_manual_content_scan_dir_browsing())
      action_ok_manual_content_scan_set_dir(fullpath);
   else
#endif
   {
      cocoa_file_load_with_detect_core(fullpath);
   }
}

-(void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller API_AVAILABLE(ios(8.0))
{
}

-(void)showDocumentPicker API_AVAILABLE(ios(8.0))
{
   /* -initWithDocumentTypes:inMode: and the kUTType names are
    * deprecated (iOS 14 / 15) and still what reaches back to iOS 8;
    * the call goes by selector and the type names by symbol. Mode 0 is
    * UIDocumentPickerModeImport. */
   void   **dir   = apple_rt_constant_addr("kUTTypeDirectory");
   void   **item  = apple_rt_constant_addr("kUTTypeItem");
   NSArray *types = [NSArray arrayWithObjects:
         dir  ? apple_rt_obj_at(dir)  : @"public.directory",
         item ? apple_rt_obj_at(item) : @"public.item", nil];
   UIDocumentPickerViewController *documentPicker = apple_rt_init_id_long(
         [UIDocumentPickerViewController alloc],
         sel_registerName("initWithDocumentTypes:inMode:"), types, 0);
   documentPicker.delegate = (id<UIDocumentPickerDelegate>)self;
   documentPicker.modalPresentationStyle = UIModalPresentationFormSheet;
   [self presentViewController:documentPicker animated:YES completion:nil];
}

#endif

#if TARGET_OS_OSX
- (void)setFrame:(NSRect)frameRect
{
   [super setFrame:frameRect];
/* forward declarations */
#if defined(HAVE_OPENGL)
   void cocoa_gl_gfx_ctx_update(void);
   cocoa_gl_gfx_ctx_update();
#endif
#if defined(HAVE_VULKAN)
   /* Main thread: refresh the Vulkan ctx published backing size so a
    * threaded-video worker observes the resize. No-op when Vulkan is not
    * the active driver (value goes unread). */
   {
      void cocoa_vk_gfx_ctx_publish_size(void);
      cocoa_vk_gfx_ctx_publish_size();
   }
#endif
}

/* Stop the annoying sound when pressing a key. */
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
- (void)keyDown:(NSEvent*)theEvent { }

- (NSDragOperation)draggingEntered:(id <NSDraggingInfo>)sender
{
    NSDragOperation sourceDragMask = [sender draggingSourceOperationMask];
    NSPasteboard           *pboard = [sender draggingPasteboard];

    if ([pboard availableTypeFromArray:[self registeredDraggedTypes]])
    {
        if (sourceDragMask & NSDragOperationCopy)
            return NSDragOperationCopy;
    }

    return NSDragOperationNone;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender
{
#ifdef HAVE_MENU
    NSPasteboard *board = [sender draggingPasteboard];
    NSPoint p = [self convertPoint:[sender draggingLocation] fromView:nil];
    id files = [board propertyListForType:RARCH_PBOARD_TYPE_FILENAMES];

    /* On 10.4 through 10.6 the view coordinates already match the drawable. */
    if ([self respondsToSelector:@selector(convertPointToBacking:)])
        p = [self convertPointToBacking:p];
    if ([files isKindOfClass:[NSArray class]])
    {
        NSUInteger i;
        struct menu_file_drop *list = menu_driver_drop_files_new((int)p.x, (int)p.y);

        for (i = 0; list && i < [files count]; i++)
        {
            id file = [files objectAtIndex:i];
            if (     [file isKindOfClass:[NSString class]]
                  && !menu_driver_drop_add_path(list, [file UTF8String]))
            {
                menu_driver_drop_discard(list);
                list = NULL;
            }
        }
        if (list && menu_driver_drop_files(list))
            return YES;
    }
    else
    {
        NSString *type = [board availableTypeFromArray:cocoa_drop_image_types()];
        NSData *bytes = type ? [board dataForType:type] : nil;
        if ([type isEqual:NSTIFFPboardType] && [bytes length] <= 64u * 1024u * 1024u)
        {
            NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:bytes];
            bytes = [rep representationUsingType:NSPNGFileType properties:[NSDictionary dictionary]];
        }
#ifdef HAVE_RQR
        if (bytes && menu_qr_active())
            return cocoa_qr_drop_image(bytes, (int)p.x, (int)p.y);
#endif
        if (bytes)
            return menu_driver_drop_image([bytes bytes], [bytes length], (int)p.x, (int)p.y);
        NSString *text = [board stringForType:@"public.url"];
        if (!text)
            text = [board stringForType:NSStringPboardType];
        if (text)
            return menu_driver_drop_text([text UTF8String],
                  [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding], (int)p.x, (int)p.y);
    }
#endif
    return NO;
}

- (void)draggingExited:(id <NSDraggingInfo>)sender { [self setNeedsDisplay: YES]; }

#elif TARGET_OS_IOS
-(void) showNativeMenu
{
    dispatch_async(dispatch_get_main_queue(), ^{
        command_event(CMD_EVENT_MENU_TOGGLE, NULL);
    });
}

-(void)toggleCustomKeyboardUsingSwipe:(id)sender {
    enum input_game_focus_cmd_type cmdData = GAME_FOCUS_CMD_TOGGLE;
    command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &cmdData);
}

-(BOOL)prefersHomeIndicatorAutoHidden { return YES; }
/* UIKit calls this from iOS 8 on, so the call up to super is as old */
-(void)viewWillTransitionToSize:(CGSize)size withTransitionCoordinator:(id<UIViewControllerTransitionCoordinator>)coordinator API_AVAILABLE(ios(8.0))
{
    [super viewWillTransitionToSize:size withTransitionCoordinator:coordinator];
    if (apple_runtime_available(0, APPLE_RUNTIME_VER(11, 0, 0), 0))
    {
        [coordinator animateAlongsideTransition:^(id<UIViewControllerTransitionCoordinatorContext>  _Nonnull context) {
            /* Moves the render view inside the animation */
            [self.view setNeedsLayout];
            [self.view layoutIfNeeded];
        } completion:^(id<UIViewControllerTransitionCoordinatorContext>  _Nonnull context) {
        }];
    }
}

/* The part of this view the render view keeps clear of: the notch or
 * Dynamic Island and the corners, in points. UIKit owns this view's
 * frame (it is the window's root view and always fills the window), so
 * it is never resized; -[RetroArch_iOS layoutRenderView] insets the
 * render view inside it instead. Main thread, from the layout pass. */
-(UIEdgeInsets)renderViewSafeAreaInsets
{
   UIEdgeInsets clear = { 0, 0, 0, 0 };
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(11, 0, 0), 0))
   {
      settings_t *settings = config_get_ptr();
      UIWindow *window;
      if (!settings || settings->bools.video_notch_write_over_enable)
         return clear;

      window               = self.view.window;
      if (!window)
         window = [[UIApplication sharedApplication] delegate].window;
      if (!window)
         return clear;

      if (ios_running_on_ipad())
      {
         /* Split View, Slide Over and Stage Manager make the window
          * smaller than the screen; the view always fills its window,
          * so it is the window that has to be compared. iOS places
          * those windows itself, so nothing is kept clear there. */
         /* The window's own screen, borrowed: it is the one the
          * window sits on, and no screen list is built per layout */
         UIScreen *screen     = [window screen];
         CGRect screenBounds  = screen ? [screen bounds] : window.bounds;
         CGRect windowBounds  = window.bounds;
         if (     windowBounds.size.width  < screenBounds.size.width
               || windowBounds.size.height < screenBounds.size.height)
            return clear;
      }

      /* -[UIView safeAreaInsets] (iOS 11); the struct is returned in
       * memory everywhere but arm64 */
      static SEL sel_safe_area_insets = NULL;
      UIEdgeInsets inset;
      if (!sel_safe_area_insets)
         sel_safe_area_insets = sel_registerName("safeAreaInsets");
      inset                = apple_rt_get_large_struct(UIEdgeInsets, window,
            sel_safe_area_insets);
      /* The insets already follow the interface orientation, and on
       * screens whose cutout is not at the top in portrait (the outer
       * screen of the iPhone Duo) only they say which side to keep
       * clear. The bottom is the home indicator, which is auto-hidden.
       * The larger side goes on both sides, so the picture stays
       * centred on the screen. */
      clear.top   = inset.top;
      clear.left  = (inset.left > inset.right) ? inset.left : inset.right;
      clear.right = clear.left;
   }
   return clear;
}

#if defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 110000
/* The window's safe area can arrive after the first layout (the scene
 * attaches to a window made before it); lay the render view out again */
- (void)viewSafeAreaInsetsDidChange API_AVAILABLE(ios(11.0))
{
   [super viewSafeAreaInsetsDidChange];
   [self.view setNeedsLayout];
}
#endif

- (void)publishWindowScreen
{
   CGRect points, native;
   int native_dims;
   UIScreen *screen = self.view.window.screen;
   /* nativeBounds is iOS 8 / tvOS 9; a CGRect is returned in memory
    * everywhere but arm64 */
   if (!screen || !apple_runtime_available(0, APPLE_RUNTIME_VER(8, 0, 0),
            APPLE_RUNTIME_VER(9, 0, 0)))
      return;
   points      = [screen bounds];
   native      = apple_rt_get_large_struct(CGRect, screen,
         sel_registerName("nativeBounds"));
   native_dims = (int)VIDEO_SCALE_PACK((unsigned)native.size.width,
         (unsigned)native.size.height);
   retro_atomic_store_release_int(&cocoa_window_screen_points,
         (int)VIDEO_SCALE_PACK((unsigned)points.size.width,
            (unsigned)points.size.height));
   if (native_dims != retro_atomic_load_acquire_int(&cocoa_window_screen_native))
   {
      retro_atomic_store_release_int(&cocoa_window_screen_native, native_dims);
      video_driver_window_output_changed();
   }
}

/* Where the display folds across its width (iPhone Duo half open and
 * held like a laptop); nothing when it folds like a book or lies flat */
- (void)updateDisplayFold
{
#if defined(RARCH_MOBILE)
   unsigned top = 0, bottom = 0;
   UIView *render = [apple_platform renderView];
   /* Reserved regions are iOS / tvOS 27.1; only active ones are listed,
    * and a division is active only while half open */
   if (render && apple_runtime_available(0, APPLE_RUNTIME_VER(27, 1, 0),
            APPLE_RUNTIME_VER(27, 1, 0)))
   {
      id region;
      float scale = [render contentScaleFactor];
      id kind     = apple_rt_get_id(apple_rt_class("UIViewReservedRegionKind"),
            sel_registerName("divisionRegionKind"));
      NSArray *all = ((id (*)(id, SEL, id, NSUInteger))objc_msgSend)(
            self.view, sel_registerName("reservedRegionsOfKind:options:"),
            kind, (NSUInteger)0);
      for (region in all)
      {
         /* A CGRect is returned in memory everywhere but arm64 */
         CGRect frame = [self.view convertRect:apple_rt_get_large_struct(
               CGRect, region, sel_registerName("frame")) toView:render];
         if (frame.size.width > frame.size.height && frame.origin.y > 0)
         {
            top    = (unsigned)(frame.origin.y * scale);
            bottom = (unsigned)((frame.origin.y + frame.size.height) * scale);
         }
      }
   }
   video_driver_set_display_fold(top, bottom);
#endif
}

/* UIKit runs this again when a region read here changes */
- (void)updateViewConstraints
{
   [self updateDisplayFold];
   [super updateViewConstraints];
}

- (void)viewDidLayoutSubviews
{
   [super viewDidLayoutSubviews];
   [self publishWindowScreen];
   [self updateDisplayFold];
   [[RetroArch_iOS get] layoutRenderView];
#if defined(HAVE_OPENGL)
   /* Runs on the main thread; refresh the published backing size so a
    * threaded-video worker observes orientation/safe-area changes. Safe
    * to call when GL is not the active driver (value goes unread). */
   {
      void cocoa_gl_gfx_ctx_publish_size(void);
      cocoa_gl_gfx_ctx_publish_size();
   }
#endif
#if defined(HAVE_VULKAN)
   {
      void cocoa_vk_gfx_ctx_publish_size(void);
      cocoa_vk_gfx_ctx_publish_size();
   }
#endif
}

/* NOTE: This version runs on iOS6+. */
- (UIInterfaceOrientationMask)supportedInterfaceOrientations
{
  if (apple_runtime_available(0, APPLE_RUNTIME_VER(16, 0, 0), 0))
  {
    if (self.shouldLockCurrentInterfaceOrientation)
      return 1 << self.lockInterfaceOrientation;
    return UIInterfaceOrientationMaskAll;
  }
  return UIInterfaceOrientationMaskAll;
}

/* NOTE: This does not run on iOS 16+ */
-(BOOL)shouldAutorotate
{
  if (self.shouldLockCurrentInterfaceOrientation)
    return NO;
  return YES;
}
#endif

#ifdef HAVE_COCOATOUCH

#if !TARGET_OS_TV
-(BOOL) prefersPointerLocked API_AVAILABLE(ios(14.0))
{
   return cocoa_input_mouse_grabbed() ? YES : NO;
}
#endif

#pragma mark - UIViewController Lifecycle

-(void)loadView {
   /* A plain container; -[RetroArch_iOS setViewType:] installs the
    * render view the current video driver needs beneath it. */
   self.view       = [UIView new];
}

-(void)viewDidLoad {
    [super viewDidLoad];
#if TARGET_OS_IOS
    UISwipeGestureRecognizer *swipe = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(showNativeMenu)];
    swipe.numberOfTouchesRequired   = 4;
    swipe.delegate                  = self;
    swipe.direction                 = UISwipeGestureRecognizerDirectionDown;
    [self.view addGestureRecognizer:swipe];
    UISwipeGestureRecognizer *showKeyboardSwipe = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(toggleCustomKeyboardUsingSwipe:)];
    showKeyboardSwipe.numberOfTouchesRequired   = 3;
    showKeyboardSwipe.direction                 = UISwipeGestureRecognizerDirectionUp;
    showKeyboardSwipe.delegate                  = self;
    [self.view addGestureRecognizer:showKeyboardSwipe];
    UISwipeGestureRecognizer *hideKeyboardSwipe = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(toggleCustomKeyboardUsingSwipe:)];
    hideKeyboardSwipe.numberOfTouchesRequired   = 3;
    hideKeyboardSwipe.direction                 = UISwipeGestureRecognizerDirectionDown;
    hideKeyboardSwipe.delegate                  = self;
    [self.view addGestureRecognizer:hideKeyboardSwipe];
#elif TARGET_OS_TV
    UISwipeGestureRecognizer *siriSwipeUp    = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(handleSiriSwipe:)];
    siriSwipeUp.direction                    = UISwipeGestureRecognizerDirectionUp;
    siriSwipeUp.delegate                     = self;
    [self.view addGestureRecognizer:siriSwipeUp];
    UISwipeGestureRecognizer *siriSwipeDown  = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(handleSiriSwipe:)];
    siriSwipeDown.direction                  = UISwipeGestureRecognizerDirectionDown;
    siriSwipeDown.delegate                   = self;
    [self.view addGestureRecognizer:siriSwipeDown];
    UISwipeGestureRecognizer *siriSwipeLeft  = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(handleSiriSwipe:)];
    siriSwipeLeft.direction                  = UISwipeGestureRecognizerDirectionLeft;
    siriSwipeLeft.delegate                   = self;
    [self.view addGestureRecognizer:siriSwipeLeft];
    UISwipeGestureRecognizer *siriSwipeRight = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(handleSiriSwipe:)];
    siriSwipeRight.direction                 = UISwipeGestureRecognizerDirectionRight;
    siriSwipeRight.delegate                  = self;
    [self.view addGestureRecognizer:siriSwipeRight];
#endif
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer *)gestureRecognizer shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer *)otherGestureRecognizer {
    return YES;
}


- (void)viewDidAppear:(BOOL)animated
{
#if TARGET_OS_IOS
    if (apple_runtime_available(0, APPLE_RUNTIME_VER(11, 0, 0), 0))
        apple_rt_send_void(self,
              sel_registerName("setNeedsUpdateOfHomeIndicatorAutoHidden"));
#endif
}

-(void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
#if !TARGET_OS_SIMULATOR
    [[WebServer sharedInstance] startServers];
    [WebServer sharedInstance].webUploader.delegate = self;
    [WebServer sharedInstance].webDAVServer.delegate = self;
#endif
}

#pragma mark GCDWebServerDelegate
- (void)webServerDidCompleteBonjourRegistration:(GCDWebServer*)server
{
    NSMutableString *servers = [[NSMutableString alloc] init];
    if (server.serverURL != nil)
        [servers appendString:[NSString stringWithFormat:@"%@",server.serverURL]];
    if (servers.length > 0)
        [servers appendString:@"\n\n"];
    if (server.bonjourServerURL != nil)
        [servers appendString:[NSString stringWithFormat:@"%@",server.bonjourServerURL]];

#if TARGET_OS_TV && !TARGET_OS_IOS
    settings_t *settings = config_get_ptr();
    if (!settings->bools.gcdwebserver_alert)
        return;

    /* Once per run. dispatch_once is the wrong shape for that even
     * where it works: it is a barrier for publishing an initialisation
     * to other threads, and this is UIKit on the main thread showing an
     * alert. A flag says what is meant. The blocks below stay - they
     * are UIAlertAction handlers, which the API requires, not GCD. */
    static bool shown;
    if (!shown)
    {
        UIAlertController *alert = [UIAlertController alertControllerWithTitle:@"Welcome to RetroArch" message:[NSString stringWithFormat:@"To transfer files from your computer, go to one of these addresses on your web browser:\n\n%@",servers] preferredStyle:UIAlertControllerStyleAlert];
        [alert addAction:[UIAlertAction actionWithTitle:@"OK"
            style:UIAlertActionStyleDefault handler:^(UIAlertAction * _Nonnull action) {
                struct menu_state *menu_st = menu_state_get_ptr();
                menu_st->flags &= ~MENU_ST_FLAG_BLOCK_ALL_INPUT;;
        }]];
        [alert addAction:[UIAlertAction actionWithTitle:@"Don't Show Again"
            style:UIAlertActionStyleDefault handler:^(UIAlertAction * _Nonnull action) {
                struct menu_state *menu_st = menu_state_get_ptr();
                menu_st->flags &= ~MENU_ST_FLAG_BLOCK_ALL_INPUT;
                configuration_set_bool(settings, settings->bools.gcdwebserver_alert, false);
        }]];
#if TARGET_OS_IOS
        [alert addAction:[UIAlertAction actionWithTitle:@"Stop Server" style:UIAlertActionStyleDefault handler:^(UIAlertAction * _Nonnull action) {
            [[WebServer sharedInstance] webUploader].delegate = nil;
            [[WebServer sharedInstance] webDAVServer].delegate = nil;
            [[WebServer sharedInstance] stopServers];
           struct menu_state *menu_st = menu_state_get_ptr();
           menu_st->flags &= ~MENU_ST_FLAG_BLOCK_ALL_INPUT;;
        }]];
#endif
        [self presentViewController:alert animated:YES completion:^{
            struct menu_state *menu_st = menu_state_get_ptr();
            menu_st->flags |= MENU_ST_FLAG_BLOCK_ALL_INPUT;
        }];
        shown = true;
    }
#endif
}

#pragma mark GCDWebDAVServerDelegate
- (void)davServer:(GCDWebDAVServer*)server didUploadFileAtPath:(NSString*)path
{
    /* Delete AppleDouble and .DS_Store files created by macOS */
    NSString *filename = [path lastPathComponent];
    if ([filename hasPrefix:@"._"] || [filename isEqualToString:@".DS_Store"])
        [[NSFileManager defaultManager] removeItemAtPath:path error:nil];
}

#endif

@end

#if TARGET_OS_IOS
void ios_show_file_sheet(void)
{
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(8, 0, 0), 0))
      apple_rt_send_void([CocoaView get], @selector(showDocumentPicker));
}
#endif

#if TARGET_OS_OSX && defined(HAVE_APPLE_STORE)
void osx_show_file_sheet(void)
{
   [apple_platform openDocument:nil];
}
#endif

void *cocoa_screen_get_chosen(void)
{
    unsigned monitor_index;
    NSArray *screens;
    settings_t *settings = config_get_ptr();
    if (!settings)
        return NULL;

    monitor_index        = settings->uints.video_monitor_index;
#if TARGET_OS_IPHONE
    /* +[UIScreen screens] always starts with the main screen; index 0
     * is borrowed straight from UIKit, with no array built for it.
     * (On macOS +[NSScreen mainScreen] is the key window's screen, not
     * the first in the list, so the list is always read there.) */
    if (monitor_index == 0)
        return (BRIDGE void*)[RAScreen mainScreen];
#endif
    screens              = [RAScreen screens];
    if (!screens || ![screens count])
        return NULL;
    /* An index past the end (a config saved with another display
     * attached) falls back to the first screen. Returning the array
     * itself, as before, sent screen messages to an NSArray. */
    if (monitor_index >= [screens count])
        monitor_index = 0;
    return ((BRIDGE void*)[screens objectAtIndex:monitor_index]);
}

/* Main-thread trampoline for threaded video.
 *
 * AppKit/UIKit calls (context/view attachment, window surgery, NSCursor,
 * ...) are main-thread-only, but with threaded video the underlying
 * driver's init/set_video_mode/destroy run on the video worker thread.
 * cocoa_main_thread_sync() runs func(userdata) on the main thread and
 * blocks the caller until it completes; when already on the main thread
 * it simply calls straight through, so the non-threaded path is
 * unchanged.
 *
 * The job is scheduled in BOTH kCFRunLoopCommonModes and a private
 * runloop mode:
 *  - common modes drain it whenever the main loop is running normally
 *    (e.g. show_mouse from the worker mid-session);
 *  - the private mode is pumped by video_thread_wait_reply() in
 *    gfx/video_thread_wrapper.c while the main thread is blocked
 *    waiting on the worker's command reply (CMD_INIT etc.).  Pumping
 *    only the private mode there guarantees no observers/timers/sources
 *    from other modes (in particular the RetroArch draw observer) run
 *    reentrantly under the wait.
 * The mode string literal below must stay in sync with the one in
 * video_thread_wrapper.c.
 *
 * Written without blocks or GCD: -performSelectorOnMainThread:
 * withObject:waitUntilDone:modes: (Foundation, 10.0) carries the job
 * over in exactly those modes, and the caller waits on the job's
 * eventcount for its done flag, in bounded waits so the stall
 * diagnostic keeps its cadence.  That makes the trampoline buildable
 * by any Objective-C compiler and runnable on any release.
 *
 * The eventcount lives in the job, and Foundation holds the job until
 * -run has returned: the notify after the done flag cannot outlive it,
 * however soon the caller sees the flag and lets go of its reference. */
@interface CocoaMainThreadJob : NSObject
{
   retro_eventcount_t _ec;
   void (*_func)(void *userdata);
   void  *_userdata;
   retro_atomic_int_t _done;
   bool _ec_ready;
}
- (id)initWithFunc:(void (*)(void *))func userdata:(void *)userdata;
- (void)run;
- (void)wait;
@end

@implementation CocoaMainThreadJob

- (id)initWithFunc:(void (*)(void *))func userdata:(void *)userdata
{
   self = [super init];
   if (!self)
      return self;
   if (!(_ec_ready = retro_eventcount_init(&_ec)))
   {
      RARCH_RELEASE(self);
      return nil;
   }
   _func     = func;
   _userdata = userdata;
   retro_atomic_int_init(&_done, 0);
   return self;
}

- (void)dealloc
{
   if (_ec_ready)
      retro_eventcount_free(&_ec);
   RARCH_SUPER_DEALLOC();
}

- (void)run
{
   _func(_userdata);
   retro_atomic_store_release_int(&_done, 1);
   retro_eventcount_notify(&_ec);
}

/* Waiting forever (with periodic diagnostics) is deliberate: running
 * the function on this thread after a timeout would run it twice once
 * the main thread drains the job, which is far worse than a loggable
 * stall. */
- (void)wait
{
   for (;;)
   {
      int key;
      if (retro_atomic_load_acquire_int(&_done))
         return;
      key = retro_eventcount_prepare_wait(&_ec);
      if (retro_atomic_load_acquire_int(&_done))
      {
         retro_eventcount_cancel_wait(&_ec);
         return;
      }
      if (!retro_eventcount_commit_wait_timeout(&_ec, key, 5000000))
         RARCH_ERR("[Cocoa]: Main-thread trampoline stalled; main runloop is not draining scheduled jobs.\n");
   }
}

@end

void cocoa_main_thread_sync(void (*func)(void *userdata), void *userdata);
void cocoa_main_thread_sync(void (*func)(void *userdata), void *userdata)
{
   CocoaMainThreadJob *job;
   NSArray *modes;

   if (sthread_is_main_thread())
   {
      func(userdata);
      return;
   }

   if (!(job = [[CocoaMainThreadJob alloc] initWithFunc:func
               userdata:userdata]))
   {
      RARCH_ERR("[Cocoa]: Main-thread trampoline could not be set up.\n");
      return;
   }
   /* kCFRunLoopCommonModes is toll-free bridged to the NSString the
    * Foundation call wants, and is the 10.0 spelling of the 10.5
    * NSRunLoopCommonModes. */
   modes = [[NSArray alloc] initWithObjects:
         (BRIDGE NSString *)kCFRunLoopCommonModes,
         @"com.libretro.RetroArch.MainThreadTrampoline", nil];

   [job performSelectorOnMainThread:@selector(run) withObject:nil
         waitUntilDone:NO modes:modes];
   CFRunLoopWakeUp(CFRunLoopGetMain());

   [job wait];

   RARCH_RELEASE(modes);
   RARCH_RELEASE(job);
}

/* For a caller on the main thread that waits for the video thread and
 * must let the worker's cocoa_main_thread_sync() blocks drain between
 * tries (otherwise the worker blocks waiting for the main thread while
 * the main thread blocks on it). Pumping ONLY the private trampoline
 * mode keeps draw observers, timers and input sources from running
 * reentrantly under the wait; the mode string is cocoa_main_thread_sync()'s.
 * Off the main thread, nothing. */
void cocoa_main_thread_pump(void);
void cocoa_main_thread_pump(void)
{
   if (!sthread_is_main_thread())
      return;
   CFRunLoopRunInMode(
         CFSTR("com.libretro.RetroArch.MainThreadTrampoline"),
         0.001, false);
}

#if TARGET_OS_OSX
static void cocoa_show_mouse_mainthread_show(void *userdata)
{
   [NSCursor unhide];
}

static void cocoa_show_mouse_mainthread_hide(void *userdata)
{
   [NSCursor hide];
}
#endif

#if !defined(HAVE_COCOATOUCH)
/* 0 = never published (read as focused), 1 = not focused, 2 = focused.
 * Written on the main thread - by cocoa_has_focus() when it is asked
 * there, and by the application delegate's activation notifications,
 * which is what keeps it current under threaded video, where nothing
 * on the main thread asks and the worker reads this every frame. */
static retro_atomic_size_t cocoa_focus_state;

void cocoa_publish_focus(bool focused)
{
   retro_atomic_store_release_size(&cocoa_focus_state, focused ? 2 : 1);
}
#endif

bool cocoa_has_focus(void *data)
{
#if defined(HAVE_COCOATOUCH)
    /* if we are running, we are foregrounded */
    return true;
#else
    /* -[NSApplication isActive] is AppKit and main-thread-only, but with
     * threaded video this is queried from the video worker thread every
     * frame.  Main thread: query live and publish; worker thread: read
     * the last published value lock-free.  Encoding: 0 = never published
     * (treated as focused, matching the safe iOS behaviour), 1 = not
     * focused, 2 = focused.
     * KNOWN LIMITATION (threaded video): if nothing on the main thread
     * calls this, the cache stays at 0 and focus reads as always-true,
     * i.e. pause-on-focus-loss may not trigger.  Proper fix is
     * publishing from NSApplication did-become/resign-active
     * notifications; kept out of this validation patch. */
    if (sthread_is_main_thread())
    {
       size_t v = [NSApp isActive] ? 2 : 1;
       retro_atomic_store_release_size(&cocoa_focus_state, v);
       return (v == 2);
    }
    return (retro_atomic_load_acquire_size(&cocoa_focus_state) != 1);
#endif
}

void cocoa_show_mouse(void *data, bool state)
{
#if TARGET_OS_OSX
    /* NSCursor is AppKit and must be driven from the main thread; with
     * threaded video this can be reached from the video worker thread,
     * so route it through the trampoline (direct call when already on
     * the main thread). */
    if (state)
        cocoa_main_thread_sync(cocoa_show_mouse_mainthread_show, NULL);
    else
        cocoa_main_thread_sync(cocoa_show_mouse_mainthread_hide, NULL);
#endif
}

#if TARGET_OS_OSX
#if MAC_OS_X_VERSION_MAX_ALLOWED >= 1070
/* NOTE: backingScaleFactor only available on MacOS X 10.7 and up. */
float cocoa_screen_get_backing_scale_factor(void)
{
    static float
    backing_scale_def        = 0.0f;
    if (backing_scale_def == 0.0f)
    {
        RAScreen *screen      = (BRIDGE RAScreen*)cocoa_screen_get_chosen();
        if (![screen respondsToSelector:@selector(backingScaleFactor)])
            return 1.0f;
        backing_scale_def     = [screen backingScaleFactor];
    }
    return backing_scale_def;
}
#else
float cocoa_screen_get_backing_scale_factor(void) { return 1.0f; }
#endif
#else
static float get_from_selector(
      Class obj_class, id obj_id, SEL selector, CGFloat *ret)
{
    NSInvocation *invocation = [NSInvocation invocationWithMethodSignature:
                                [obj_class instanceMethodSignatureForSelector:selector]];
    [invocation setSelector:selector];
    [invocation setTarget:obj_id];
    [invocation invoke];
    [invocation getReturnValue:ret];
    RELEASE(invocation);
    return *ret;
}

/* NOTE: nativeScale only available on iOS 8.0 and up. */
float cocoa_screen_get_native_scale(void)
{
    SEL selector;
    static CGFloat ret   = 0.0f;
    RAScreen *screen     = NULL;

    if (ret != 0.0f)
        return ret;
    if (!(screen = (BRIDGE RAScreen*)cocoa_screen_get_chosen()))
        return 0.0f;

    selector            = NSSelectorFromString(BOXSTRING("nativeScale"));

    if ([screen respondsToSelector:selector])
        ret                 = (float)get_from_selector(
              [screen class], screen, selector, &ret);
    else
    {
        ret                 = 1.0f;
        selector            = NSSelectorFromString(BOXSTRING("scale"));
        if ([screen respondsToSelector:selector])
            ret              = screen.scale;
    }

#if TARGET_OS_TV
    if (ret < 1.0f)
       ret = 1.0f;
#endif
    return ret;
}
#endif

/* ---------------------------------------------------------------------
 * Shared display-info helpers - consolidated from:
 *   gfx/drivers_context/cocoa_gl_ctx.m : *_get_refresh_rate,
 *                                         *_get_video_output_size
 *   gfx/drivers_context/cocoa_vk_ctx.m : *_get_refresh_rate,
 *                                         *_get_video_output_size
 *   gfx/drivers/metal.m                : metal_get_refresh_rate,
 *                                         metal_get_video_output_size
 * Those vtable hooks now each contain a one-line thunk that calls
 * into these two helpers so there is a single implementation per
 * Apple platform.  See cocoa_common.h for why all three vtables
 * still need a registered function.
 * --------------------------------------------------------------------- */

#if TARGET_OS_OSX
/* The refresh rate of one display's current mode, or 0 when it does not
 * say - which most built-in LCDs do not. */
static float cocoa_display_mode_refresh_rate(CGDirectDisplayID id)
{
#ifdef RARCH_HAS_CGDISPLAYMODE_API
   /* macOS 10.6+: CGDisplayMode API. */
   CGDisplayModeRef  mode    = CGDisplayCopyDisplayMode(id);
   float             rate    = 0.0f;
   if (mode)
   {
      rate = (float)CGDisplayModeGetRefreshRate(mode);
      CFRelease(mode);
   }
   return rate;
#else
   /* macOS 10.5 Leopard: CGDisplayCopyDisplayMode doesn't exist.
    * CGDisplayCurrentMode returns a borrowed CFDictionaryRef
    * (do NOT CFRelease) carrying kCGDisplayRefreshRate.  Deprecated
    * in 10.6 but the only option on the 10.5 SDK. */
   CFDictionaryRef   mode    = CGDisplayCurrentMode(id);
   double            rate    = 0.0;
   if (mode)
   {
      CFNumberRef n = (CFNumberRef)CFDictionaryGetValue(
            mode, kCGDisplayRefreshRate);
      if (n)
         CFNumberGetValue(n, kCFNumberDoubleType, &rate);
   }
   return (rate > 0.0) ? (float)rate : 0.0f;
#endif
}
#endif

#if TARGET_OS_IPHONE
void cocoa_display_link_set_rate(id link, float hz)
{
   if (!link || hz <= 0.0f)
      return;
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(15, 0, 0), APPLE_RUNTIME_VER(15, 0, 0)))
      COCOA_DISPLAY_LINK_SET_RATE(link, hz);
   else if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 0, 0), APPLE_RUNTIME_VER(10, 0, 0)))
      apple_rt_send_long(link, sel_registerName("setPreferredFramesPerSecond:"),
            (long)(hz + 0.5f));
   else
   {
      /* Deprecated in iOS 10 and the only control before it */
      long interval = (long)(60.0f / hz + 0.5f);
      apple_rt_send_long(link, sel_registerName("setFrameInterval:"),
            interval > 0 ? interval : 1);
   }
}

float cocoa_display_link_get_rate(id link)
{
   long interval;
   if (!link)
      return 0.0f;
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(15, 0, 0), APPLE_RUNTIME_VER(15, 0, 0)))
      return COCOA_DISPLAY_LINK_PREFERRED_RATE(link);
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 0, 0), APPLE_RUNTIME_VER(10, 0, 0)))
      return (float)apple_rt_get_long(link,
            sel_registerName("preferredFramesPerSecond"));
   interval = apple_rt_get_long(link, sel_registerName("frameInterval"));
   return 60.0f / (float)(interval > 0 ? interval : 1);
}
#endif

float cocoa_get_refresh_rate(void)
{
#if TARGET_OS_OSX
   float rate = cocoa_display_mode_refresh_rate(CGMainDisplayID());
   /* CGDisplayModeGetRefreshRate returns 0 on most built-in LCDs;
    * hand the caller a sane fallback instead of 0 Hz. */
   return (rate > 0.0f) ? rate : 60.0f;
#else /* iOS / tvOS */
   /* Prefer the panel's own capability over the CADisplayLink's
    * preferred rate.
    *
    * apple_display_server_init() stamps
    * settings->floats.video_refresh_rate onto the display link at
    * startup, so reading that link back here closes a feedback
    * loop: "Set Display-Reported Refresh Rate" only ever echoes the
    * value the user already has configured, and a ProMotion panel
    * reports 60 Hz forever because 60 is DEFAULT_REFRESH_RATE.
    *
    * maximumFramesPerSecond is the iOS/tvOS analogue of the
    * CGDisplayModeGetRefreshRate() query the macOS branch above
    * makes - a property of the display, not of our own timer.
    *
    * It only exists on iOS 10.3 / tvOS 10.2, and it is known to
    * answer 0 on some simulators, so this is an extra rung on top
    * of the ladder rather than a replacement for it.  Every path
    * below stays reachable and unchanged: 10.0 - 10.2 still gets
    * preferredFramesPerSecond, pre-10.0 still gets frameInterval,
    * and a 0 answer here still falls through to them. */
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0)))
   {
      long max_fps = apple_rt_get_long([UIScreen mainScreen],
            sel_registerName("maximumFramesPerSecond"));
      if (max_fps > 0)
         return (float)max_fps;
   }
   {
      CADisplayLink *dl = [CocoaView get].displayLink;
      if (dl)
      {
         /* Before iOS 10 this is frameInterval on a 60 Hz panel, which
          * is every pre-iOS-10 device - ProMotion is iPad Pro 2017+. */
         return cocoa_display_link_get_rate(dl);
      }
   }
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0)))
      return (float)apple_rt_get_long([UIScreen mainScreen],
            sel_registerName("maximumFramesPerSecond"));
   return 60.0f;
#endif
}

/* The refresh rate of the screen the RetroArch window is on, which on a
 * Mac with several displays, or an iPad driving an external one, is not
 * necessarily the main screen; 0 when there is no window yet or the
 * screen does not say. The view is read without +get, which would make
 * one. */
float cocoa_get_window_refresh_rate(void)
{
   CocoaView *view = (BRIDGE CocoaView*)nsview_get_ptr();
#if TARGET_OS_OSX
   NSWindow *window = view ? [view window] : nil;
   NSScreen *screen = window ? [window screen] : nil;
   NSNumber *number;
   float     rate   = 0.0f;

   if (!screen)
      return 0.0f;
   number = [[screen deviceDescription] objectForKey:@"NSScreenNumber"];
   if (number)
      rate = cocoa_display_mode_refresh_rate(
            (CGDirectDisplayID)[number unsignedIntValue]);
   if (rate > 0.0f)
      return rate;
   /* A built-in panel, whose mode carries no rate: the screen's own
    * figure, which is its current rate on a fixed panel and its top
    * rate on a ProMotion one */
   if (apple_runtime_available(APPLE_RUNTIME_VER(12, 0, 0), 0, 0))
   {
      /* -[NSScreen maximumFramesPerSecond], macOS 12 */
      long max_fps = apple_rt_get_long(screen,
            sel_registerName("maximumFramesPerSecond"));
      if (max_fps > 0)
         return (float)max_fps;
   }
   return 0.0f;
#else /* iOS / tvOS */
   UIScreen *screen = (view && view.view.window) ? view.view.window.screen : nil;

   if (!screen)
      return 0.0f;
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 2, 0)))
   {
      long max_fps = apple_rt_get_long(screen,
            sel_registerName("maximumFramesPerSecond"));
      if (max_fps > 0)
         return (float)max_fps;
   }
   return 0.0f;
#endif
}

/* Tells the frontend when the window may be on another screen, or its
 * screen has changed mode, so the next reading of its refresh rate is
 * taken afresh (see video_driver_window_output_changed()). Posted on
 * the main thread, which is the one that reads it. */
@interface RAWindowOutputObserver : NSObject
- (void)outputChanged:(NSNotification *)notification;
@end

@implementation RAWindowOutputObserver
- (void)outputChanged:(NSNotification *)notification
{
   video_driver_window_output_changed();
}
@end

void cocoa_watch_window_output(void)
{
   /* Process lifetime: never removed, so never released */
   static RAWindowOutputObserver *observer = nil;
   NSNotificationCenter *center;

   if (observer)
      return;
   observer = [[RAWindowOutputObserver alloc] init];
   center   = [NSNotificationCenter defaultCenter];
#if TARGET_OS_OSX
   [center addObserver:observer selector:@selector(outputChanged:)
                  name:NSWindowDidChangeScreenNotification object:nil];
   [center addObserver:observer selector:@selector(outputChanged:)
                  name:NSApplicationDidChangeScreenParametersNotification object:nil];
#else
   [center addObserver:observer selector:@selector(outputChanged:)
                  name:UIScreenModeDidChangeNotification object:nil];
   [center addObserver:observer selector:@selector(outputChanged:)
                  name:UIScreenDidConnectNotification object:nil];
   [center addObserver:observer selector:@selector(outputChanged:)
                  name:UIScreenDidDisconnectNotification object:nil];
#endif
}

void cocoa_get_video_output_size(unsigned *dims,
      char *desc, size_t desc_len)
{
#if TARGET_OS_IPHONE
   UIScreen *screen = [UIScreen mainScreen];
   unsigned native  = (unsigned)retro_atomic_load_acquire_int(
         &cocoa_window_screen_native);
   if (native)
      *dims = native;
   else if (apple_runtime_available(0, APPLE_RUNTIME_VER(8, 0, 0), APPLE_RUNTIME_VER(9, 0, 0)))
   {
      /* nativeBounds (iOS 8) is physical pixels, orientation-independent;
       * a CGRect is returned in memory everywhere but arm64. */
      CGRect b = apple_rt_get_large_struct(CGRect, screen,
            sel_registerName("nativeBounds"));
      *dims    = VIDEO_SCALE_PACK((unsigned)b.size.width,
            (unsigned)b.size.height);
   }
   else
   {
      /* iOS 6/7: no nativeBounds.  UIScreen.bounds is in points and
       * fixed to portrait orientation pre-iOS-8.  Every iOS 6/7-era
       * device has an integer scale (1x or 2x), so bounds * scale
       * gives exact physical pixels. */
      CGRect  b = screen.bounds;
      CGFloat s = screen.scale; /* UIScreen.scale is iOS 4+ */
      *dims     = VIDEO_SCALE_PACK((unsigned)(b.size.width  * s),
            (unsigned)(b.size.height * s));
   }

   if (desc && desc_len > 0)
   {
      /* cocoa_screen_get_native_scale is already iOS-6 safe: it
       * uses respondsToSelector:@selector(nativeScale) and falls
       * back to UIScreen.scale when nativeScale is unavailable. */
      float s = cocoa_screen_get_native_scale();
      if (s >= 3.0f)
         strlcpy_lit(desc, "Super Retina", desc_len);
      else if (s >= 2.0f)
         strlcpy_lit(desc, "Retina", desc_len);
      else
         strlcpy_lit(desc, "Standard", desc_len);
   }
#else
   /* macOS: CGDisplayPixelsWide/High is 10.0+, safe back to 10.5. */
   CGDirectDisplayID d = CGMainDisplayID();
   *dims = VIDEO_SCALE_PACK((unsigned)CGDisplayPixelsWide(d),
         (unsigned)CGDisplayPixelsHigh(d));

   if (desc && desc_len > 0)
   {
      /* cocoa_screen_get_backing_scale_factor is 10.5-safe: its
       * pre-10.7 branch returns 1.0f unconditionally. */
      float s = cocoa_screen_get_backing_scale_factor();
      if (s >= 2.0f)
         strlcpy_lit(desc, "Retina", desc_len);
      else
         strlcpy_lit(desc, "Standard", desc_len);
   }
#endif
}

void *nsview_get_ptr(void)
{
#if TARGET_OS_OSX
    video_driver_display_type_set(RARCH_DISPLAY_OSX);
    video_driver_display_set(0);
    video_driver_display_userdata_set((uintptr_t)g_instance);
#endif
    return (BRIDGE void *)g_instance;
}

void nsview_set_ptr(CocoaView *p)
{
   /* g_instance is the process-lifetime strong reference to the
    * CocoaView singleton.  Under MRR we must explicitly retain the
    * new value and release the old one so g_instance owns a
    * balanced +1 across reassignments.  In practice there is only
    * one caller (+[CocoaView get] on its first-time path), but the
    * invariant matters: callers treat [CocoaView get] as a +0 "get"
    * accessor, and that only holds if g_instance is the one keeping
    * the view alive.  Under ARC RARCH_RETAIN and RARCH_RELEASE are
    * no-ops; the static __strong pointer does retain/release via
    * objc_storeStrong when assigned.
    *
    * The (void) cast on RARCH_RETAIN silences -Wunused-value under
    * ARC, where the macro expands to the bare expression (p); under
    * MRR it expands to [p retain], where the discarded return value
    * is conventional and warning-free. */
   if (g_instance != p)
   {
      (void)RARCH_RETAIN(p);
      RARCH_RELEASE(g_instance);
      g_instance = p;
   }
}

CocoaView *cocoaview_get(void)
{
    return (CocoaView*)[apple_platform renderView];
}

#if TARGET_OS_OSX
bool cocoa_get_metrics(
      void *data, enum display_metric_types type,
      float *value)
{
   RAScreen *screen              = (BRIDGE RAScreen*)cocoa_screen_get_chosen();
   NSDictionary *desc            = [screen deviceDescription];
   CGSize  display_physical_size = CGDisplayScreenSize(
         [[desc objectForKey:@"NSScreenNumber"] unsignedIntValue]);

   float   physical_width        = display_physical_size.width;
   float   physical_height       = display_physical_size.height;

   switch (type)
   {
      case DISPLAY_METRIC_MM_WIDTH:
         *value = physical_width;
         break;
      case DISPLAY_METRIC_MM_HEIGHT:
         *value = physical_height;
         break;
      case DISPLAY_METRIC_DPI:
         {
            NSSize disp_pixel_size = [[desc objectForKey:NSDeviceSize] sizeValue];
            float dispwidth = disp_pixel_size.width;
            float   scale   = cocoa_screen_get_backing_scale_factor();
            float   dpi     = (dispwidth / physical_width) * 25.4f * scale;
            *value          = dpi;
         }
         break;
      case DISPLAY_METRIC_NONE:
      default:
         *value = 0;
         return false;
   }

   return true;
}
#else
bool cocoa_get_metrics(
      void *data, enum display_metric_types type,
      float *value)
{
   RAScreen *screen              = (BRIDGE RAScreen*)cocoa_screen_get_chosen();
   float   scale                 = cocoa_screen_get_native_scale();
   unsigned points               = (unsigned)retro_atomic_load_acquire_int(
         &cocoa_window_screen_points);
   CGRect  screen_rect           = [screen bounds];
   float   physical_width        = (points ? VIDEO_SCALE_W(points)
         : screen_rect.size.width)  * scale;
   float   physical_height       = (points ? VIDEO_SCALE_H(points)
         : screen_rect.size.height) * scale;
   float   dpi                   = 160                     * scale;
   NSInteger idiom_type          = [[UIDevice currentDevice] userInterfaceIdiom];

   switch (idiom_type)
   {
      case -1: /* UIUserInterfaceIdiomUnspecified */
         /* TODO */
         break;
      case UIUserInterfaceIdiomPad:
         dpi = 132 * scale;
         break;
      case UIUserInterfaceIdiomPhone:
         {
            CGFloat maxSize = fmaxf(physical_width, physical_height);
            CGFloat minSize = fminf(physical_width, physical_height);
            /* Larger iPhones: iPhone Plus, X, XR, XS, XS Max, 11, 11 Pro Max;
             * iPhone Duo's outer display is wide rather than tall */
            if (maxSize >= 2208.0 || minSize >= 1242.0)
               dpi = 81 * scale;
            else
               dpi = 163 * scale;
         }
         break;
      case UIUserInterfaceIdiomTV:
      case UIUserInterfaceIdiomCarPlay:
         /* TODO */
         break;
   }

   switch (type)
   {
      case DISPLAY_METRIC_MM_WIDTH:
         *value = physical_width;
         break;
      case DISPLAY_METRIC_MM_HEIGHT:
         *value = physical_height;
         break;
      case DISPLAY_METRIC_DPI:
         *value = dpi;
         break;
      case DISPLAY_METRIC_NONE:
      default:
         *value = 0;
         return false;
   }

   return true;
}
#endif

config_file_t *open_userdefaults_config_file(void)
{
   config_file_t *conf = NULL;
   NSString *backup = [[NSUserDefaults standardUserDefaults] stringForKey:@FILE_PATH_MAIN_CONFIG];
   if ([backup length] > 0)
   {
      /* config_file_new_from_string() takes (char*) and mutates it in
       * place.  -[NSString UTF8String] returns an Apple-owned buffer
       * that is not writable, so we must strdup() first and free
       * after. */
      char *backup_copy = strdup([backup UTF8String]);
      if (backup_copy)
      {
         conf = config_file_new_from_string(backup_copy, path_get(RARCH_PATH_CONFIG));
         config_set_int(conf, "bundle_assets_extract_last_version", 0);
         free(backup_copy);
      }
   }
   return conf;
}

void write_userdefaults_config_file(void)
{
   NSString *conf = [NSString stringWithContentsOfFile:[NSString stringWithUTF8String:path_get(RARCH_PATH_CONFIG)]
                                              encoding:NSUTF8StringEncoding
                                                 error:nil];
   if (conf)
      [[NSUserDefaults standardUserDefaults] setObject:conf forKey:@FILE_PATH_MAIN_CONFIG];
}

#if TARGET_OS_TV
#define TOPSHELF_BLUR_SIZE 24.0
#define TOPSHELF_MISS_TTL  (7 * 24 * 60 * 60)

static const struct { const char *name; CGFloat w, h; } topshelf_shapes[] = {
   { "square", 500, 500 },
   { "poster", 334, 500 },
   { "hdtv",   890, 500 },
};

static unsigned topshelfShapeForSize(CGSize size)
{
   CGFloat ratio = size.width / size.height;
   if (ratio < 0.85)
      return 1;
   if (ratio > 1.6)
      return 2;
   return 0;
}

static NSURL *topshelfGroupCacheDir(void)
{
   NSFileManager *fm = [NSFileManager defaultManager];
   NSURL *group = [fm containerURLForSecurityApplicationGroupIdentifier:kRetroArchAppGroup];
   NSURL *dir;
   if (!group)
      return nil;
   /* On device, only Library/Caches inside the group container is writable */
   dir = [group URLByAppendingPathComponent:@"Library/Caches/TopShelf" isDirectory:YES];
   if (![fm createDirectoryAtURL:dir withIntermediateDirectories:YES attributes:nil error:nil])
      return nil;
   return dir;
}

static NSString *topshelfCacheHash(NSString *remote)
{
   int i;
   unsigned char digest[CC_SHA256_DIGEST_LENGTH];
   const char *cstr = [remote UTF8String];
   NSMutableString *name = [NSMutableString stringWithCapacity:2 * CC_SHA256_DIGEST_LENGTH];
   CC_SHA256(cstr, (CC_LONG)strlen(cstr), digest);
   for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
      [name appendFormat:@"%02x", digest[i]];
   return name;
}

static NSString *topshelfCacheFileName(NSString *hash, unsigned shape)
{
   return [NSString stringWithFormat:@"%@_%s.png", hash, topshelf_shapes[shape].name];
}

/* Percent-encode: pre-tvOS-17 NSURL rejects raw spaces in URL strings */
static NSString *topshelfRemoteURL(const char *db_name, const char *img_name, const char *type)
{
   NSCharacterSet *cs = [NSCharacterSet URLPathAllowedCharacterSet];
   NSString *db = [[NSString stringWithUTF8String:db_name] stringByAddingPercentEncodingWithAllowedCharacters:cs];
   NSString *img = [[NSString stringWithUTF8String:img_name] stringByAddingPercentEncodingWithAllowedCharacters:cs];
   return [NSString stringWithFormat:@"https://thumbnails.libretro.com/%@/%s/%@", db, type, img];
}

static NSURL *topshelfMissFile(NSURL *cacheDir, NSString *hash, NSString *tag)
{
   return [cacheDir URLByAppendingPathComponent:[NSString stringWithFormat:@"%@_%@.miss", hash, tag]];
}

static BOOL topshelfMissFresh(NSURL *cacheDir, NSString *hash, NSString *tag)
{
   NSURL *file = topshelfMissFile(cacheDir, hash, tag);
   NSDate *mtime = [[NSFileManager defaultManager] attributesOfItemAtPath:[file path] error:nil][NSFileModificationDate];
   return mtime && -[mtime timeIntervalSinceNow] < TOPSHELF_MISS_TTL;
}

static NSData *topshelfFetch(NSString *urlString, BOOL *notFound)
{
   NSURL *url = [NSURL URLWithString:urlString];
   dispatch_semaphore_t sem;
   __block NSData *result = nil;
   __block BOOL nf = NO;
   if (!url)
      return nil;
   sem = dispatch_semaphore_create(0);
   [[[NSURLSession sharedSession] dataTaskWithURL:url
                                completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
      NSHTTPURLResponse *http = ([response isKindOfClass:[NSHTTPURLResponse class]]) ? (NSHTTPURLResponse *)response : nil;
      if (!error && (!http || [http statusCode] == 200))
         result = data;
      else if (http && [http statusCode] == 404)
         nf = YES;
      dispatch_semaphore_signal(sem);
   }] resume];
   dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
   *notFound = nf;
   return result;
}

static UIImage *topshelfPlaceholderImage(NSString *title)
{
   CGSize canvas = CGSizeMake(topshelf_shapes[0].w, topshelf_shapes[0].h);
   UIGraphicsImageRendererFormat *fmt = [UIGraphicsImageRendererFormat preferredFormat];
   UIGraphicsImageRenderer *renderer;
   fmt.opaque = YES;
   fmt.scale = 1.0;
   renderer = [[UIGraphicsImageRenderer alloc] initWithSize:canvas format:fmt];
   return [renderer imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
      [[UIColor colorWithWhite:0.15 alpha:1.0] setFill];
      [ctx fillRect:CGRectMake(0, 0, canvas.width, canvas.height)];
      if ([title length])
      {
         NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
         ps.alignment = NSTextAlignmentCenter;
         NSDictionary *attrs = @{ NSFontAttributeName: [UIFont boldSystemFontOfSize:44],
                                  NSForegroundColorAttributeName: [UIColor colorWithWhite:0.85 alpha:1.0],
                                  NSParagraphStyleAttributeName: ps };
         CGRect box = CGRectInset(CGRectMake(0, 0, canvas.width, canvas.height), 40, 40);
         CGRect needed = [title boundingRectWithSize:box.size
                                             options:NSStringDrawingUsesLineFragmentOrigin
                                          attributes:attrs
                                             context:nil];
         [title drawInRect:CGRectMake(box.origin.x, (canvas.height - needed.size.height) / 2,
                                      box.size.width, needed.size.height)
            withAttributes:attrs];
      }
   }];
}

static UIImage *topshelfCompositeImage(UIImage *src, CGSize canvas)
{
   CGSize tiny = CGSizeMake(TOPSHELF_BLUR_SIZE, TOPSHELF_BLUR_SIZE);
   UIGraphicsImageRendererFormat *fmt;
   UIGraphicsImageRenderer *renderer;
   UIImage *blurred;
   CGFloat scale;
   CGRect rect;

   fmt = [UIGraphicsImageRendererFormat preferredFormat];
   fmt.opaque = YES;
   fmt.scale = 1.0;

   /* Cheap blur: aspect-fill a tiny buffer, let the upscale smear it */
   scale = fmax(tiny.width / src.size.width, tiny.height / src.size.height);
   rect = CGRectMake((tiny.width - src.size.width * scale) / 2,
                     (tiny.height - src.size.height * scale) / 2,
                     src.size.width * scale, src.size.height * scale);
   renderer = [[UIGraphicsImageRenderer alloc] initWithSize:tiny format:fmt];
   blurred = [renderer imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
      [src drawInRect:rect];
   }];

   scale = fmin(canvas.width / src.size.width, canvas.height / src.size.height);
   rect = CGRectMake((canvas.width - src.size.width * scale) / 2,
                     (canvas.height - src.size.height * scale) / 2,
                     src.size.width * scale, src.size.height * scale);
   renderer = [[UIGraphicsImageRenderer alloc] initWithSize:canvas format:fmt];
   return [renderer imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
      [blurred drawInRect:CGRectMake(0, 0, canvas.width, canvas.height)];
      [[UIColor colorWithWhite:0.0 alpha:0.2] setFill];
      [ctx fillRect:CGRectMake(0, 0, canvas.width, canvas.height)];
      [src drawInRect:rect];
   }];
}

static NSString *topshelfWriteComposite(NSData *data, NSURL *cacheDir, NSString *hash, NSString **shapeName)
{
   @autoreleasepool {
      UIImage *src = data ? [UIImage imageWithData:data] : nil;
      if (!src || src.size.width < 1 || src.size.height < 1)
         return nil;
      unsigned shape = topshelfShapeForSize(src.size);
      UIImage *composited = topshelfCompositeImage(src,
            CGSizeMake(topshelf_shapes[shape].w, topshelf_shapes[shape].h));
      NSData *png = composited ? UIImagePNGRepresentation(composited) : nil;
      NSString *name = topshelfCacheFileName(hash, shape);
      if (!png || ![png writeToURL:[cacheDir URLByAppendingPathComponent:name] atomically:YES])
         return nil;
      *shapeName = [NSString stringWithUTF8String:topshelf_shapes[shape].name];
      return name;
   }
}

static void topshelfPruneCache(NSURL *cacheDir, NSSet *hashes)
{
   NSFileManager *fm = [NSFileManager defaultManager];
   for (NSURL *file in [fm contentsOfDirectoryAtURL:cacheDir includingPropertiesForKeys:nil options:0 error:nil])
   {
      BOOL live = NO;
      NSString *name = [file lastPathComponent];
      for (NSString *hash in hashes)
         if ([name hasPrefix:hash])
         {
            live = YES;
            break;
         }
      if (!live)
         [fm removeItemAtURL:file error:nil];
   }
}

static void topshelfSetPlayAction(NSMutableDictionary *dict, const struct playlist_entry *entry)
{
   NSURLComponents *play = [[NSURLComponents alloc] initWithString:@"retroarch://topshelf"];
   [play setQueryItems:@[
      [[NSURLQueryItem alloc] initWithName:@"path" value:[NSString stringWithUTF8String:entry->path]],
      [[NSURLQueryItem alloc] initWithName:@"core_path" value:[NSString stringWithUTF8String:entry->core_path]],
   ]];
   dict[@"play"] = [play string];
}

static NSDictionary *topshelfDictForEntry(const struct playlist_entry *entry, gfx_thumbnail_path_data_t *path_data,
                                          const char *dir_thumbnails, NSURL *cacheDir,
                                          NSMutableArray *pending, NSMutableSet *hashes)
{
   NSFileManager *fm = [NSFileManager defaultManager];
   const char *db_name = NULL, *img_name = NULL;
   NSString *remote = nil;
   NSMutableDictionary *dict = [NSMutableDictionary dictionaryWithDictionary:@{
      @"id": [NSString stringWithUTF8String:entry->path],
      @"title": [NSString stringWithUTF8String:
                             ((!entry->label || !*entry->label) ? path_basename(entry->path) : entry->label)],
   }];
   topshelfSetPlayAction(dict, entry);
   if (path_data->content_db_name[0] && path_data->content_img[0])
   {
      db_name = path_data->content_db_name;
      img_name = path_data->content_img;
      remote = topshelfRemoteURL(db_name, img_name, "Named_Boxarts");
      dict[@"img"] = remote;
   }
   if (cacheDir)
   {
      unsigned shape;
      NSString *hash = topshelfCacheHash(remote ? remote : @(entry->path));
      NSString *phName = [hash stringByAppendingString:@"_placeholder.png"];
      NSMutableArray *candidates = [NSMutableArray array];
      [hashes addObject:hash];
      for (shape = 0; shape < sizeof(topshelf_shapes) / sizeof(topshelf_shapes[0]); shape++)
      {
         NSString *name = topshelfCacheFileName(hash, shape);
         if ([fm fileExistsAtPath:[[cacheDir URLByAppendingPathComponent:name] path]])
         {
            dict[@"imgfile"] = name;
            dict[@"shape"] = @(topshelf_shapes[shape].name);
            return dict;
         }
      }
      if (db_name)
      {
         if (dir_thumbnails && *dir_thumbnails)
         {
            NSString *local = [NSString stringWithFormat:@"%s/%s/Named_Boxarts/%s",
                               dir_thumbnails, db_name, img_name];
            if ([fm fileExistsAtPath:local])
               [candidates addObject:@{ @"local": local }];
         }
         if (!topshelfMissFresh(cacheDir, hash, @"boxart"))
            [candidates addObject:@{ @"remote": remote, @"miss": @"boxart" }];
         if (dir_thumbnails && *dir_thumbnails)
         {
            NSString *local = [NSString stringWithFormat:@"%s/%s/Named_Titles/%s",
                               dir_thumbnails, db_name, img_name];
            if ([fm fileExistsAtPath:local])
               [candidates addObject:@{ @"local": local }];
         }
         if (!topshelfMissFresh(cacheDir, hash, @"title"))
            [candidates addObject:@{ @"remote": topshelfRemoteURL(db_name, img_name, "Named_Titles"),
                                     @"miss": @"title" }];
      }
      if ([fm fileExistsAtPath:[[cacheDir URLByAppendingPathComponent:phName] path]])
      {
         dict[@"imgfile"] = phName;
         dict[@"shape"] = @"square";
         if (![candidates count])
            return dict;
      }
      [pending addObject:@{ @"item": dict, @"hash": hash, @"title": dict[@"title"],
                            @"candidates": candidates }];
   }
   return dict;
}


static void topshelfProcessPending(NSArray *pending, NSDictionary *contentDict, NSSet *hashes,
                                   NSUserDefaults *ud, NSURL *cacheDir, void (^completion)(void))
{
   dispatch_group_t group = dispatch_group_create();
   dispatch_queue_t patchq = dispatch_queue_create("com.libretro.RetroArch.topshelf", DISPATCH_QUEUE_SERIAL);
   __block BOOL updated = NO;

   for (NSDictionary *work in pending)
   {
      dispatch_group_enter(group);
      dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
         NSData *data = nil;
         NSString *hash = work[@"hash"];
         NSString *name = nil, *shape = nil;
         for (NSDictionary *cand in work[@"candidates"])
         {
            NSString *local = cand[@"local"];
            if (local)
               data = [NSData dataWithContentsOfFile:local];
            else
            {
               BOOL notFound = NO;
               data = topshelfFetch(cand[@"remote"], &notFound);
               if (notFound)
                  [[NSData data] writeToURL:topshelfMissFile(cacheDir, hash, cand[@"miss"]) atomically:YES];
            }
            if (data)
               break;
         }
         if (data)
            name = topshelfWriteComposite(data, cacheDir, hash, &shape);
         if (!name)
         {
            NSURL *file;
            name = [hash stringByAppendingString:@"_placeholder.png"];
            shape = @"square";
            file = [cacheDir URLByAppendingPathComponent:name];
            if (![[NSFileManager defaultManager] fileExistsAtPath:[file path]])
            {
               @autoreleasepool {
                  UIImage *ph = topshelfPlaceholderImage(work[@"title"]);
                  NSData *png = ph ? UIImagePNGRepresentation(ph) : nil;
                  if (!png || ![png writeToURL:file atomically:YES])
                     name = nil;
               }
            }
         }
         if (name)
            dispatch_sync(patchq, ^{
               NSMutableDictionary *item = work[@"item"];
               if (![name isEqualToString:item[@"imgfile"]])
               {
                  item[@"imgfile"] = name;
                  item[@"shape"] = shape;
                  updated = YES;
               }
            });
         dispatch_group_leave(group);
      });
   }

   dispatch_group_notify(group, dispatch_get_main_queue(), ^{
      if (updated)
      {
         [ud setObject:contentDict forKey:@"topshelf"];
         apple_rt_send_void(apple_rt_class("TVTopShelfContentProvider"),
               sel_registerName("topShelfContentDidChange"));
      }
      topshelfPruneCache(cacheDir, hashes);
      if (completion)
         completion();
   });
}

void update_topshelf(void)
{
   if (apple_runtime_available(0, 0, APPLE_RUNTIME_VER(13, 0, 0)))
   {
      NSUserDefaults *ud = [[NSUserDefaults alloc] initWithSuiteName:kRetroArchAppGroup];
      if (!ud)
         return;

      NSMutableDictionary *contentDict = [NSMutableDictionary dictionaryWithCapacity:2];
      const struct playlist_entry *entry;
      gfx_thumbnail_path_data_t *thumbnail_path_data = gfx_thumbnail_path_init();
      NSURL *cacheDir = topshelfGroupCacheDir();
      NSMutableArray *pending = [NSMutableArray array];
      NSMutableSet *hashes = [NSMutableSet set];

      settings_t *settings       = config_get_ptr();
      bool history_list_enable   = settings->bools.history_list_enable;
      const char *dir_thumbnails = settings->paths.directory_thumbnails;
      if (history_list_enable && playlist_size(g_defaults.content_history) > 0)
      {
         NSMutableArray *array = [NSMutableArray arrayWithCapacity:playlist_size(g_defaults.content_history)];
         NSString *key = [NSString stringWithUTF8String:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB)];
         for (size_t i = 0; i < 5 && i < playlist_size(g_defaults.content_history); i++)
         {
            gfx_thumbnail_path_reset(thumbnail_path_data);
            gfx_thumbnail_set_content_playlist(thumbnail_path_data, g_defaults.content_history, i);
            playlist_get_index(g_defaults.content_history, i, &entry);
            [array addObject:topshelfDictForEntry(entry, thumbnail_path_data, dir_thumbnails, cacheDir, pending, hashes)];
         }
         contentDict[key] = array;
      }

      if (playlist_size(g_defaults.content_favorites) > 0)
      {
         NSMutableArray *array = [NSMutableArray arrayWithCapacity:playlist_size(g_defaults.content_favorites)];
         NSString *key = [NSString stringWithUTF8String:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB)];
         for (size_t i = 0; i < 5 && i < playlist_size(g_defaults.content_favorites); i++)
         {
            gfx_thumbnail_path_reset(thumbnail_path_data);
            gfx_thumbnail_set_content_playlist(thumbnail_path_data, g_defaults.content_favorites, i);
            playlist_get_index(g_defaults.content_favorites, i, &entry);
            [array addObject:topshelfDictForEntry(entry, thumbnail_path_data, dir_thumbnails, cacheDir, pending, hashes)];
         }
         contentDict[key] = array;
      }
      free(thumbnail_path_data);

      [ud setObject:contentDict forKey:@"topshelf"];
      apple_rt_send_void(apple_rt_class("TVTopShelfContentProvider"),
               sel_registerName("topShelfContentDidChange"));

      if ([pending count] && cacheDir)
      {
         __block UIBackgroundTaskIdentifier bgtask =
            [[UIApplication sharedApplication] beginBackgroundTaskWithExpirationHandler:^{
               [[UIApplication sharedApplication] endBackgroundTask:bgtask];
               bgtask = UIBackgroundTaskInvalid;
            }];
         topshelfProcessPending(pending, contentDict, hashes, ud, cacheDir, ^{
            if (bgtask != UIBackgroundTaskInvalid)
            {
               [[UIApplication sharedApplication] endBackgroundTask:bgtask];
               bgtask = UIBackgroundTaskInvalid;
            }
         });
      }
      else if (cacheDir)
         topshelfPruneCache(cacheDir, hashes);
   }
}
#endif

void cocoa_file_load_with_detect_core(const char *filename)
{
   /* largely copied from file_load_with_detect_core() in menu_cbs_ok.c */
   core_info_list_t *list = NULL;
   const core_info_t *info = NULL;
   size_t supported = 0;

   if (path_is_compressed_file(filename))
   {
      generic_action_ok_displaylist_push(filename, NULL,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DOWNLOADED_FILE_DETECT_CORE_LIST),
            FILE_TYPE_CARCHIVE, 0, 0, ACTION_OK_DL_COMPRESSED_ARCHIVE_PUSH_DETECT_CORE);
      return;
   }

   core_info_get_list(&list);
   core_info_list_get_supported_cores(list, filename, &info, &supported);
   if (supported > 1)
   {
      struct menu_state *menu_st          = menu_state_get_ptr();
      menu_handle_t *menu                 = menu_st->driver_data;
      strlcpy(menu->deferred_path, filename, sizeof(menu->deferred_path));
      strlcpy(menu->detect_content_path, filename, sizeof(menu->detect_content_path));
      generic_action_ok_displaylist_push(filename, NULL, NULL, FILE_TYPE_NONE, 0, 0, ACTION_OK_DL_DEFERRED_CORE_LIST);
   }
   else if (supported == 1)
   {
      content_ctx_info_t content_info;

      content_info.argc        = 0;
      content_info.argv        = NULL;
      content_info.args        = NULL;
      content_info.environ_get = NULL;

      task_push_load_content_with_new_core_from_menu(
               info->path, filename,
               &content_info,
               CORE_TYPE_PLAIN,
               NULL, NULL);
   }
}

#ifdef HAVE_RETROARCH_PLAYLIST_MANAGER
bool cocoa_launch_game_by_filename(NSString *filename)
{
   core_info_list_t *core_info_list = NULL;
   const core_info_t *core_info = NULL;
   size_t list_size = 0;
   char full_path[PATH_MAX_LENGTH] = {0};
   content_ctx_info_t content_info = { 0 };

   RARCH_LOG("Launching game by filename: %s\n", [filename UTF8String]);

   /* Strategy 1: Try to find game in playlists first (existing behavior) */
   RetroArchPlaylistGame *game = [RetroArchPlaylistManager findGameByFilename:filename];

   if (game && game.corePath && game.fullPath) {
      char core_path[PATH_MAX_LENGTH] = {0};
      core_info_t *playlist_core = NULL;

      RARCH_LOG("Found game '%s' in playlist with core '%s'\n",
                [game.fullPath UTF8String], [game.corePath UTF8String]);

      fill_pathname_expand_special(core_path, [game.corePath UTF8String], sizeof(core_path));
      if (     config_get_ptr()->bools.playlist_portable_paths
            && core_info_find(core_path, &playlist_core))
         strlcpy(core_path, playlist_core->path, sizeof(core_path));
      fill_pathname_expand_special(full_path, [game.fullPath UTF8String], sizeof(full_path));

      bool success = task_push_load_content_with_new_core_from_companion_ui(core_path, full_path,
                                                                            NULL, NULL, NULL,
                                                                            &content_info, NULL, NULL);
      if (success) {
         RARCH_LOG("Successfully launched playlist game '%s'\n", [filename UTF8String]);
         return YES;
      } else {
         RARCH_WARN("Failed to launch playlist game '%s'\n", [filename UTF8String]);
         return NO;
      }
   }

   /* Strategy 2: Fallback to automatic core detection for non-playlist content */
   RARCH_LOG("Game '%s' not found in playlists, trying automatic core detection\n", [filename UTF8String]);

   fill_pathname_expand_special(full_path, [filename UTF8String], sizeof(full_path));
   if (!path_is_valid(full_path)) {
      RARCH_WARN("Could not find file '%s'\n", full_path);
      return NO;
   }

   RARCH_LOG("Found file at path: %s\n", full_path);

   /* Get list of compatible cores for this content file */
   core_info_get_list(&core_info_list);
   if (!core_info_list) {
      RARCH_WARN("No core info list available\n");
      return NO;
   }

   core_info_list_get_supported_cores(core_info_list, full_path, &core_info, &list_size);

   if (list_size == 0) {
      RARCH_WARN("No compatible cores found for '%s'\n", full_path);
      return NO;
   }

   RARCH_LOG("Found %zu compatible core(s) for '%s'\n", list_size, full_path);

#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(full_path))
      return NO;
#endif
   if (task_content_session_load_pending())
      return NO;

   path_set(RARCH_PATH_CONTENT, full_path);

   /* Strategy 2a: Check if current core supports this content */
   if (!path_is_empty(RARCH_PATH_CORE))
   {
      size_t i;
      const char *current_core = path_get(RARCH_PATH_CORE);
      for (i = 0; i < list_size; i++)
      {
         const core_info_t *info = &core_info[i];
         if (string_is_equal(current_core, info->path))
         {
            RARCH_LOG("Current core '%s' supports this content, using it\n", info->display_name);
            return task_push_load_content_with_current_core_from_companion_ui(
                  NULL, &content_info, CORE_TYPE_PLAIN, NULL, NULL);
         }
      }
   }

   /* Strategy 2b: If only one compatible core, use it automatically */
   if (list_size == 1)
   {
      const core_info_t *info = &core_info[0];
      RARCH_LOG("Only one compatible core found: '%s', using it automatically\n", info->display_name);
      return task_push_load_content_with_new_core_from_companion_ui(
         info->path, full_path, NULL, NULL, NULL, &content_info, NULL, NULL);
   }

   /* Strategy 2c: Multiple cores available - use the first one
    * In a future implementation, this could present a user choice dialog */
   const core_info_t *info = &core_info[0];
   RARCH_LOG("Multiple cores available, automatically selecting first: '%s'\n", info->display_name);
   return task_push_load_content_with_new_core_from_companion_ui(
      info->path, full_path, NULL, NULL, NULL, &content_info, NULL, NULL);
}
#endif /* HAVE_RETROARCH_PLAYLIST_MANAGER */
