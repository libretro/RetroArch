/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2026 - libretro team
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

/* Native Cocoa desktop companion ("cocoa" companion UI driver).
 *
 * OS X 10.4 baseline: NSWindow, NSSplitView, NSTableView with classic
 * dataSource / delegate protocols, no blocks, no view-based cells, no
 * properties. Objective-C is limited to the AppKit shell; all model
 * logic lives in ui/companion/companion_core.
 *
 * Built both MRC (Makefile, per-file) and ARC (Xcode griffin_objc.m):
 * every object stored past the current autorelease pool is created with
 * alloc/init and released with RELEASE(). */

#import <objc/objc-runtime.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <lists/string_list.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <defines/cocoa_defines.h>
#include "cocoa/cocoa_common.h"
#include "../companion/companion_cheats.h"
#include "cocoa/apple_platform.h"
#ifndef GNUSTEP
#include "../../apple_runtime.h"
#endif

/* AppKit names this file uses that GNUstep's AppKit has only under
 * their older spelling; on Apple, cocoa_defines.h maps the current
 * spelling back for SDKs that predate it. */
#ifdef GNUSTEP
#define COMPANION_EVT_LEFT_DOWN     NSLeftMouseDown
#define COMPANION_EVT_LEFT_UP       NSLeftMouseUp
#define COMPANION_EVT_KEY_DOWN      NSKeyDown
#define COMPANION_EVT_KEY_UP        NSKeyUp
#define COMPANION_MASK_LEFT_DRAGGED NSLeftMouseDraggedMask
#define COMPANION_MASK_LEFT_UP      NSLeftMouseUpMask
#define COMPANION_BEZEL_ROUNDED     NSRoundedBezelStyle
#else
#define COMPANION_EVT_LEFT_DOWN     NSEventTypeLeftMouseDown
#define COMPANION_EVT_LEFT_UP       NSEventTypeLeftMouseUp
#define COMPANION_EVT_KEY_DOWN      NSEventTypeKeyDown
#define COMPANION_EVT_KEY_UP        NSEventTypeKeyUp
#define COMPANION_MASK_LEFT_DRAGGED NSEventMaskLeftMouseDragged
#define COMPANION_MASK_LEFT_UP      NSEventMaskLeftMouseUp
#define COMPANION_BEZEL_ROUNDED     NSBezelStyleRounded
#endif
#if defined(GNUSTEP) || !defined(MAC_OS_X_VERSION_MAX_ALLOWED) || MAC_OS_X_VERSION_MAX_ALLOWED < 101200
#define COMPANION_COMPOSITE_ATOP    NSCompositeSourceAtop
#define COMPANION_BUTTON_SWITCH     NSSwitchButton
#define COMPANION_BUTTON_ONOFF      NSPushOnPushOffButton
#else
#define COMPANION_COMPOSITE_ATOP    NSCompositingOperationSourceAtop
#define COMPANION_BUTTON_SWITCH     NSButtonTypeSwitch
#define COMPANION_BUTTON_ONOFF      NSButtonTypePushOnPushOff
#endif
/* NSImageScaling by value: 0 is 10.4's NSScaleProportionally, renamed
 * NSImageScaleProportionallyDown in 10.5; 3, up or down, came in 10.5
 * and 10.4 (AppKit 824) does not know it. */
#define COMPANION_SCALE_DOWN        ((NSImageScaling)0)
#define COMPANION_SCALE_UP_DOWN     ((NSImageScaling)3)
#define COMPANION_APPKIT_10_5       949.0
/* Views one pane can hold: the Shortcuts buttons are the most. */
/* A switch and a radio button: their older names before the 10.12 SDK */
#if defined(GNUSTEP) || !defined(MAC_OS_X_VERSION_MAX_ALLOWED) || MAC_OS_X_VERSION_MAX_ALLOWED < 101200
#define COMPANION_BTN_SWITCH        NSSwitchButton
#define COMPANION_BTN_RADIO         NSRadioButton
#else
#define COMPANION_BTN_SWITCH        NSButtonTypeSwitch
#define COMPANION_BTN_RADIO         NSButtonTypeRadio
#endif

#define CC_PANE_MAX (COMPANION_SHORTCUT_COUNT + 4)

/* Window base coordinates to screen coordinates and back: the offset is
 * the window frame's origin, which is all -convertBaseToScreen: (10.0,
 * deprecated in 10.7) and -convertPointToScreen: (10.12) compute, so
 * the arithmetic serves every release. */
/* +[NSSortDescriptor sortDescriptorWithKey:ascending:] is 10.6; the
 * initialiser it wraps is 10.3, autoreleased the same way. */
#define COMPANION_SORT(key, asc) \
   [[[NSSortDescriptor alloc] initWithKey:(key) ascending:(asc)] autorelease_compat]

static NSPoint companion_window_to_screen(NSWindow *w, NSPoint p)
{
   NSRect f = [w frame];
   p.x     += f.origin.x;
   p.y     += f.origin.y;
   return p;
}

static NSPoint companion_screen_to_window(NSWindow *w, NSPoint p)
{
   NSRect f = [w frame];
   p.x     -= f.origin.x;
   p.y     -= f.origin.y;
   return p;
}

/* The list-of-paths pasteboard type every drag source here writes and
 * every drop handler reads. Its name is deprecated (10.14) for per-item
 * file URLs but the type itself still serves, so it is looked up by
 * name, once; the string is the fallback where the symbol is gone. */
static NSString *companion_filenames_type(void)
{
#ifdef GNUSTEP
   return NSFilenamesPboardType;
#else
   static NSString *type;
   if (!type)
   {
      void **p = apple_rt_constant_addr("NSFilenamesPboardType");
      type     = p ? apple_rt_obj_at(p) : @"NSFilenamesPboardType";
   }
   return type;
#endif
}

/* The generic folder icon. -iconForFileType: (10.0) is deprecated in
 * 12.0 for -iconForContentType: and a UTType (11.0), so 11 on asks by
 * content type and earlier releases by the 'fldr' HFS type (the named
 * constant is in Carbon's Icons.h, not pulled in here; spelled as its
 * value, as GCC warns on a multi-character constant); both by
 * selector. Autoreleased, as both methods return it. */
#define COMPANION_HFS_FOLDER 0x666C6472u /* 'fldr' */
static NSImage *companion_folder_icon(void)
{
   NSWorkspace *ws = [NSWorkspace sharedWorkspace];
#ifdef GNUSTEP
   return [ws iconForFileType:NSFileTypeForHFSTypeCode(COMPANION_HFS_FOLDER)];
#else
   id utt;
   if (     apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), 0, 0)
         && (utt = apple_rt_class("UTType")))
   {
      id folder = apple_rt_get_id_arg(utt,
            sel_registerName("typeWithIdentifier:"), @"public.folder");
      if (folder)
         return apple_rt_get_id_arg(ws,
               sel_registerName("iconForContentType:"), folder);
   }
   return apple_rt_get_id_arg(ws, sel_registerName("iconForFileType:"),
         NSFileTypeForHFSTypeCode(COMPANION_HFS_FOLDER));
#endif
}

#include "../../command.h"
#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../msg_hash.h"
#include "../../version.h"
#include "../../verbosity.h"
#include "../../input/drivers_keyboard/keyboard_event_apple.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "../../core_load_check.h"
#include "../../paths.h"
#endif

#include "../ui_companion_driver.h"
#include "../companion/companion_core.h"
#include "../companion/companion_controls.h"
#include "../companion/companion_dock.h"
#include "../companion/companion_thumbs.h"
#include <formats/image.h>

#define COMPANION_COCOA_ITER_US 2000

/* The 10.4 SDK predates NSInteger (introduced with the 10.5 SDK). */
#ifndef NSINTEGER_DEFINED
typedef int NSInteger;
typedef unsigned int NSUInteger;
#define NSINTEGER_DEFINED 1
#endif

/* Under ARC these are no-ops (the compiler manages ownership); under
 * MRC they are the literal messages. Written as macros so the same
 * source builds both ways. */
#if defined(__clang__) && __has_feature(objc_arc)
#define autorelease_compat self
#define RETAIN_COMPAT(x) (x)
/* Keep an autoreleased object already stored in a strong ivar: ARC has
 * retained it on assignment, MRC needs the retain spelled out. */
#define KEEP_IVAR(x) ((void)0)
#else
#define autorelease_compat autorelease
#define RETAIN_COMPAT(x) [(x) retain]
#define KEEP_IVAR(x) [(x) retain]
#endif

/* 10.12 renamed the text-alignment constants; older SDKs (the 10.5 SDK
 * the PowerPC cross build uses) only have the original names. */
#if !defined(MAC_OS_X_VERSION_MAX_ALLOWED) || MAC_OS_X_VERSION_MAX_ALLOWED < 101200
#define NSTextAlignmentCenter NSCenterTextAlignment
#define NSTextAlignmentRight  NSRightTextAlignment
#endif

typedef struct ui_companion_cocoa_wimp ui_companion_cocoa_wimp_t;

#define CC_GRID_PAD   16.0
#define CC_GRID_LABEL 18.0
/* Layout metrics (points; macOS scales them for the display). Match the
 * Qt companion's docks. */
#define CC_PANE_W     280.0   /* left and right columns */
#define CC_LABEL_H    18.0
#define CC_CTRL_H     24.0
#define CC_PAD         6.0
#define CC_STATUS_H   20.0
#define CC_FOOTER_H   30.0
#define CC_PL_ROW_H   34.0    /* playlist rows, as Qt's icon rows */
#define CC_PL_ICON    32.0

@class RACompanionController;

/* Hand-laid thumbnail grid: NSCollectionView is 10.5+ and the baseline
 * is 10.4, so this is a flipped NSView that flow-lays fixed cells and
 * draws each (thumbnail letterboxed above a one-line label). One
 * NSImage per row is cached; the controller decodes them one per frame
 * and calls -setImage:forRow: as they arrive. */
/* The boxart pane: an image dropped on it becomes the selected entry's
 * thumbnail of the pane's type (Qt's ThumbnailWidget). */
/* Whether the strip has a button for a shortcut: no Controls window
 * here, and no Cheats window in a build without cheats */
static bool cc_scut_offered(const companion_shortcut_t *sc)
{
   return sc && !(sc->kind == COMPANION_SHORTCUT_WINDOW
         && sc->target == COMPANION_WINDOW_CHEATS
         && !companion_cheats_available());
}

@interface RACompanionBoxart : NSImageView
{
@public
   RARCH_UNSAFE_UNRETAINED id owner;
   int pane;   /* thumbnail pane index 0..3 (Boxart, Title, Screenshot, Logo) */
}
@end

/* The docks' surface: a flipped view filling the content area above
 * the status bar, holding every pane's views and the content view as
 * subviews so the shared model's top-down coordinates are its own. It
 * draws the panes' title strips, the tab bars of tab groups and the
 * drop marker of a drag, and takes the mouse on them: a strip drags
 * its pane (and floats or closes it from its two glyphs, floats it on
 * a double-click), a tab raises, a gap resizes. */
@class RACompanionController;
@interface RACompanionDockView : NSView
{
@public
   RARCH_UNSAFE_UNRETAINED RACompanionController *owner;
}
@end

/* A floating pane's window: a double-click on its title bar docks the
 * pane back, as Qt's floating docks do. */
@interface RACompanionFloatWindow : NSWindow
{
@public
   RARCH_UNSAFE_UNRETAINED RACompanionController *owner;
   int pane;
}
@end

/* The main window and the table windows: their keys go past the window
 * cycle first (the toggle hotkey), as Qt's application event filter. */
@interface RACompanionCycleWindow : NSWindow
{
@public
   RARCH_UNSAFE_UNRETAINED RACompanionController *owner;
}
@end

/* A form's body in its scroll view: laid out top down, as Qt's and the
 * Win32 companion's forms are (10.4-safe: frames, no autolayout). */
@interface RACompanionFormView : NSView
@end

@interface RACompanionGrid : NSView
{
   RARCH_UNSAFE_UNRETAINED RACompanionController *owner; /* owner holds us; no ARC cycle */
   NSMutableArray *images;
   NSInteger count;
   NSInteger selected;
   CGFloat thumb;   /* thumbnail edge, from the zoom slider */
}
- (void)setThumbEdge:(CGFloat)edge;
- (id)initWithOwner:(RACompanionController*)o;
- (void)setCount:(NSInteger)n;
- (void)setImage:(NSImage*)img forRow:(NSInteger)row;
- (NSInteger)selectedRow;
- (void)setSelectedRow:(NSInteger)row;
- (void)relayout;
- (NSRect)rectForRow:(NSInteger)row;
- (BOOL)hasImageForRow:(NSInteger)row;
/* Rows whose cells intersect the visible rect. */
- (BOOL)visibleRowsFirst:(NSInteger*)first last:(NSInteger*)last;
@end

/* Owns the AppKit objects (as ivars, so both MRC and ARC manage them
 * correctly); is the tables' data source / delegate, the window
 * delegate and the menu target. */
#if defined(MAC_OS_X_VERSION_MAX_ALLOWED) && MAC_OS_X_VERSION_MAX_ALLOWED >= 1060
@interface RACompanionController : NSObject <NSTableViewDataSource,
   NSTableViewDelegate, NSWindowDelegate, NSMenuDelegate>
#else
@interface RACompanionController : NSObject
#endif
{
   ui_companion_cocoa_wimp_t *wimp;
   NSWindow *window;
   NSTableView *playlists;
   NSTableView *entries;
   NSScrollView *entriesScroll;   /* holds the table or the grid */
   RACompanionGrid *grid;
   BOOL iconView;
   BOOL browseMode;   /* entries table shows the filesystem */
   NSTextField *status;
   NSMenuItem *menuItem;
   NSMenu *entriesMenu;    /* right-click on an entry   */
   NSMenu *playlistsMenu;  /* right-click on a playlist */
   NSMenu *hiddenMenu;     /* its "Hidden Playlists" submenu, filled on open */
   NSMenu *assocMenu;      /* "Associate Core" submenu, rebuilt on open */
   NSScrollView *logScroll; /* the Log pane */
   NSTextView *logView;
   /* Load Core window: installed cores by name / version. */
   NSWindow *coresWindow;
   NSTextField *coresStatus;   /* its "<version> - <core>" */
   /* The Core popup's last real pick, put back when the Load Core
    * window the "Load Core..." item opened goes away (Qt's
    * last_launch_with_index); -1 = none. */
   NSInteger coreLastIndex;
   NSTableView *coresTable;
   char coresContent[PATH_MAX_LENGTH]; /* content to run with the pick, or "" */
   NSInteger coresRows;                /* rows to show (filtered when running) */
   const char *thumbSubdir;            /* icon_view_thumbnail_type -> repository subdir */
   BOOL started;                       /* initial_playlist applied once */
   /* Core information pane (right of the entries), shown on demand;
    * rows cached from companion_core_core_info_rows(). */
   NSScrollView *infoScroll;
   NSTableView *infoTable;
   /* The four thumbnail panes (Boxart, Title Screen, Screenshot, Logo:
    * companion_dock_id order), each an image view showing the selected
    * entry's image of its type; each with its own bitmap, animation
    * frames written into its pixels in place. */
   NSImageView *boxart[4];
   NSBitmapImageRep *boxartRep[4];
   NSImage *boxartImage[4];
   unsigned boxartDims[4];
   NSInteger boxartEntry[4];          /* entry the pane shows / awaits, -1 none */
   char boxartPath[4][PATH_MAX_LENGTH]; /* its file */
   /* The docks: the shared model, its geometry, the metrics it was
    * laid out with, the surface that draws and drags it, a floating
    * pane's window, the side a floating pane came from, the drag in
    * progress. Points throughout, as the dock rows are. */
   companion_dock_layout_t dock;
   companion_dock_geometry_t geom;
   companion_dock_metrics_t dm;
   companion_dock_drop_t drop;
   RACompanionDockView *dockView;
   NSWindow *floats[COMPANION_DOCK_COUNT];
   NSMenu *closedDocksMenu;           /* Companion > Closed Docks, filled on open */
   BOOL updatingClosedDocks;
   int lastSide[COMPANION_DOCK_COUNT];
   int dragGap;
   int dragPane;
   NSPoint dragStart;
   BOOL dragMoved;
   BOOL dropValid;
   struct string_list *infoKeys;
   struct string_list *infoValues;
   char infoCore[PATH_MAX_LENGTH];

   /* Qt-layout chrome (all owned by the view hierarchy; +1 in ivars). */
   NSTextField *itemsLabel, *zoomLabel;
   NSTextField *searchField;
   NSButton *clearButton, *infoButton, *runButton, *stopButton;
   NSWindow *optsWindow;  RACompanionFormView *optsBody; /* View > Core Options */
   unsigned optsSerial;   /* the rows and extras the form was laid out for */
   uint32_t optsExtras;
   BOOL optsBuilt;
   int actionList;        /* the menu action list a popup shows */
   NSWindow *shpWindow;   RACompanionFormView *shpBody;  /* View > Shader Parameters */
   uint32_t shpStructure; /* the shader the form was laid out for */
   BOOL shpBuilt, shpSyncing;
   rarch_setting_t *shpTop[5];
   float quickMenuOpacity; /* as last applied to the two above, 0 none yet */
   /* View > Cheats: the list page, the search page, the window of a
    * cheat's fields. The list is over the cheats the filter lets
    * through (chtShown); the matches are the first of the search's. */
   NSWindow *chtWindow;   NSTableView *chtTable, *chtMatches;
   NSScrollView *chtListScroll, *chtMatchScroll;
   NSTextField *chtFile, *chtFilter, *chtFilterLabel, *chtCount, *chtValue;
   NSTextField *chtValueLabel, *chtCmpTitle, *chtSizeTitle;
   NSButton *chtManage, *chtApply, *chtSearchButton, *chtAutoLoad, *chtAutoToggle;
   NSButton *chtClear, *chtEdit, *chtReset, *chtUp, *chtDown, *chtRun, *chtAdd;
   NSButton *chtSearchReset, *chtBigEndian, *chtHex;
   NSButton *chtCmp[COMPANION_CHEATS_SEARCH_COUNT];
   NSButton *chtSize[6];
   NSMenuItem *chtAddAll;
   BOOL chtSearchPage;
   unsigned *chtShown;
   size_t chtShownN;
   companion_cheats_match_t *chtMatch;
   size_t chtMatchN;
   NSInteger chtDragRow;
   NSWindow *chtEditor;
   size_t chtEditIdx;
   NSWindow *setWindow;   NSTableView *setTable;    /* View > Options */
   NSWindow *scWindow;    NSTableView *scTable;     /* View > Controller Shortcuts */
   NSWindow *ctlWindow;   NSTableView *ctlTable;    /* View > Controls */
   NSPopUpButton *ctlPort, *ctlMapped, *ctlDevice, *ctlAdc;
   NSTextField *ctlMappedLbl, *ctlDeviceLbl, *ctlAdcLbl, *ctlTitle;
   NSButton *ctlDetect, *ctlClear, *ctlDefault, *ctlPage, *ctlManage;
   companion_controls_t ctl;
   /* the settings page: a setting, or NULL and its group's title */
   rarch_setting_t *ctlSetting[3 * (COMPANION_CONTROLS_SETTINGS_MAX + 1)];
   enum msg_hash_enums ctlHeading[3 * (COMPANION_CONTROLS_SETTINGS_MAX + 1)];
   size_t ctlRows;
   /* where the input row last asked for starts: the table asks in order */
   NSInteger ctlHintRow;
   size_t ctlHintCursor;
   NSTabView *browserTabs;            /* Playlists | File Browser */
   NSButton *brUp, *brStart, *brDownloads; /* Qt's browser toolbar */
   NSScrollView *playlistsScroll;
   NSPopUpButton *corePopup;          /* launch-with core, like Qt's */
   NSMutableArray *corePaths;         /* per popup row: core path or "" */
   NSPopUpButton *viewPopup;          /* List / Icons */
   NSPopUpButton *thumbPopup;         /* boxart / screenshot / title / logo */
   NSSlider *zoomSlider;
   NSMutableArray *playlistIcons;     /* NSImage per playlist row */
   NSImage *folderIcon;               /* the XMB folder asset, for the browser */
   char filter[128];                  /* lower-cased search text */
   NSInteger *rowMap;                 /* table row -> entry index under a filter */
   NSInteger rowCount;
   /* Shared thumbnail engine (ui/companion/companion_thumbs): the grid
    * requests what is on screen each tick and installs what finished. */
   companion_thumbs_t *thumbs;
   unsigned thumbGen;                 /* bumped per grid reload; in tags */
   NSInteger visFirst, visLast;
   char *thumbNone;                   /* per row: 1 = no thumbnail file */
   NSInteger thumbNoneCount;          /* its length: rows beyond it do not exist */
   BOOL syncingSort;                  /* setSortDescriptors: from the core, not a click */
   /* The Shortcuts pane: a button per built-in shortcut (nil when
    * removed or not offered here), in the strip's order. */
   NSButton *scutButton[COMPANION_SHORTCUT_COUNT];
   unsigned char scutOrder[COMPANION_SHORTCUT_COUNT];
}
- (id)initWithWimp:(ui_companion_cocoa_wimp_t*)w;
- (ui_companion_cocoa_wimp_t*)wimp;
- (BOOL)buildWindow;
- (void)teardown;
- (NSWindow*)window;
- (void)setStatus:(const char*)msg;
- (void)reloadPlaylists;
- (void)reloadEntries;
- (void)refreshPlaylists:(id)sender;
- (void)runSelected:(id)sender;
- (void)browseFiles:(id)sender;
- (void)browseUp:(id)sender;
- (void)browseStart:(id)sender;
- (void)browseDownloads:(id)sender;
- (void)browseReload;
- (void)browseLanded;
- (void)thumbnailsChanged;
- (void)hideAndFocusRetroArch;
- (void)focusRetroArchDeferred:(id)unused;
- (void)windowWillClose:(NSNotification*)note;
- (void)windowDidResignKey:(NSNotification*)note;
- (void)scheduleFocusHandback;
- (void)tableView:(NSTableView*)tv sortDescriptorsDidChange:(NSArray*)old;
- (void)syncSortIndicator;
- (void)playlistsDoubleClick:(id)sender;
- (void)startCore:(id)sender;
- (void)loadCore:(id)sender;
- (void)loadContent:(id)sender;
- (void)deleteEntry:(id)sender;
- (void)associateCore:(id)sender;
- (void)scanDirectory:(id)sender;
- (void)applySharedSettings;
- (void)dockLoad;
- (void)dockStore;
- (void)geometryStore;
- (const char*)paneTitle:(int)pane;
- (int)paneViews:(int)pane into:(NSView* RARCH_UNSAFE_UNRETAINED *)views max:(int)max;
- (void)layoutPane:(int)pane in:(NSRect)r;
- (void)showPane:(int)pane shown:(BOOL)show;
- (BOOL)shortcutVisible:(size_t)i;
- (void)makeShortcut:(size_t)i;
- (void)shortcutMenus;
- (void)shortcutClicked:(id)sender;
- (void)shortcutRemove:(id)sender;
- (void)shortcutAdd:(id)sender;
- (void)shortcutStoreOrder;
- (void)windowRowRestore:(NSWindow*)win row:(enum companion_window)row;
- (void)windowRowStore:(NSWindow*)win row:(enum companion_window)row;
- (void)floatPane:(int)pane;
- (void)redockPane:(int)pane;
- (void)trackFloat:(int)pane from:(NSEvent*)e;
- (companion_rect_t)dockClient;
- (void)floatDragUpdate:(int)pane screenPoint:(NSPoint)sp;
- (void)floatDragEnd:(int)pane;
- (void)dockMouseDown:(NSPoint)pt clicks:(NSInteger)clicks;
- (void)dockMouseDragged:(NSPoint)pt;
- (void)dockMouseUp:(NSPoint)pt;
- (void)drawDocks:(NSRect)dirty;
- (void)addGapCursorsTo:(NSView*)v;
- (void)layoutViews;
- (void)fillCorePopup:(NSInteger)entryRow;
- (const char*)popupCorePath;
- (void)runWithPopup:(id)sender;
- (void)zoomChanged:(id)sender;
- (void)thumbTypeChanged:(id)sender;
- (void)viewChanged:(id)sender;
- (void)clearSearch:(id)sender;
- (void)statusDefault;
- (void)tabChanged:(id)sender;
- (void)corePopupChanged:(id)sender;
- (void)coresDismiss;
- (void)placeCoresWindow;
- (void)focusSearch:(id)sender;
- (void)searchChanged:(id)sender;
- (void)openDocs:(id)sender;
- (void)showCoreOptions:(id)sender;
- (void)updateQuickMenuOpacity;
- (BOOL)cycleStep:(BOOL)fromRetroArch;
- (BOOL)cycleKeyEvent:(NSEvent*)event;
- (void)cycleWindowHidden:(NSWindow*)win;
- (void)cycleCheckKey:(id)unused;
- (void)cycleFocusVideo:(id)closed;
- (void)focusHostWindow;
- (void)showOptions:(id)sender;
- (void)showShortcuts:(id)sender;
- (void)settingActivate:(id)sender;
- (void)settingResetToDefault:(id)sender;
- (void)applyTheme;
- (void)optionManage:(id)sender;
- (void)optionOverrides:(id)sender;
- (void)optsRefresh;
- (void)optsRefreshSoon;
- (void)optionChosen:(id)sender;
- (void)optionResetRow:(id)sender;
- (void)optionCategory:(id)sender;
- (void)optionOpenLayer:(id)sender;
- (void)shpLoad:(id)sender;
- (void)shpSave:(id)sender;
- (void)shpRemove:(id)sender;
- (void)shpParamSlid:(id)sender;
- (void)shpParamTyped:(id)sender;
- (void)shpParamCheck:(id)sender;
- (void)shpParamReset:(id)sender;
- (void)shpPassChosen:(id)sender;
- (void)shpPassMove:(id)sender;
- (void)shpTopChosen:(id)sender;
- (void)shpSimReset:(id)sender;
- (void)shpSimSet:(id)sender;
- (void)shpRefresh;
- (void)shpRefreshSoon;
- (void)shpSyncParam:(size_t)j;
- (void)shpSyncTop;
- (NSMenuItem*)addPassItem:(NSMenu*)menu title:(NSString*)title tag:(NSInteger)tag;
- (NSString*)pickFile:(const char*)title dir:(const char*)dir save:(BOOL)save;
- (void)actionsPopup:(enum companion_action_list)which sender:(id)sender
      extra:(NSMenu*)extra;
- (void)actionChosen:(id)sender;
- (void)presetLoadChosen:(id)sender;
- (void)coreOptionsChanged:(id)unused;
- (void)shaderChanged:(id)unused;
- (void)showShaderParams:(id)sender;
- (void)browserColumns:(BOOL)shown;
- (void)showControls:(id)sender;
- (void)ctlRefresh;
- (void)controlsIterate;
- (NSInteger)ctlRowCount;
- (id)ctlValueAt:(NSInteger)row column:(NSString*)cid;
- (void)ctlSetValue:(id)obj row:(NSInteger)row;
- (BOOL)ctlEditable:(NSInteger)row;
- (void)showCheats:(id)sender;
- (void)chtLayout;
- (void)chtFill;
- (id)chtValueForTable:(NSTableView*)tv column:(NSString*)cid row:(NSInteger)row;
- (void)chtEditorBuild;
- (void)chtSearchLabels;
- (void)chtMatchFill;
- (BOOL)chtMoveFrom:(NSInteger)from to:(NSInteger)to;
- (void)shaderApply:(id)sender;
- (void)shaderResetPass:(id)sender;
- (void)passChosen:(id)sender;
- (void)renamePlaylist:(id)sender;
- (void)rebuildHiddenMenu;
- (void)hidePlaylist:(id)sender;
- (void)unhidePlaylist:(id)sender;
- (void)newPlaylist:(id)sender;
- (BOOL)createPlaylistNamed:(const char*)name;
- (void)deletePlaylist:(id)sender;
- (BOOL)deletePlaylistAtPath:(const char*)path;
- (BOOL)renamePlaylistAtRow:(NSInteger)row to:(const char*)newName;
- (size_t)addPaths:(NSArray*)paths;
- (void)addFiles:(id)sender;
- (NSDragOperation)tableView:(NSTableView*)tv validateDrop:(id)info
      proposedRow:(NSInteger)row proposedDropOperation:(NSTableViewDropOperation)op;
- (BOOL)tableView:(NSTableView*)tv acceptDrop:(id)info row:(NSInteger)row
      dropOperation:(NSTableViewDropOperation)op;
- (void)stopContent:(id)sender;
- (void)unloadCore:(id)sender;
- (void)quitRetroArch:(id)sender;
- (void)aboutRetroArch:(id)sender;
- (NSInteger)entryForRow:(NSInteger)row;
- (void)rebuildRowMap;
- (void)buildCoresWindow;
- (void)setIconView:(BOOL)icons;
- (void)gridRun:(NSInteger)row;
- (void)gridSelectionChanged:(NSInteger)row;
- (void)iconTick;
- (void)thumbDone:(uintptr_t)tag bits:(const uint32_t*)bits dims:(unsigned)dims;
- (CGFloat)thumbEdge;
- (void)thumbWant:(NSInteger)row urgent:(BOOL)urgent;
- (BOOL)thumbPathForRow:(NSInteger)row into:(char*)path len:(size_t)len;
- (void)toggleLog:(id)sender;
- (void)loadSelectedCore:(id)sender;
- (void)showCoresForContent:(const char*)content;
- (void)toggleInfo:(id)sender;
- (void)toggleBoxart:(id)sender;
- (void)showClosedDock:(id)sender;
- (void)refreshBoxart;
- (void)refreshBoxartKeeping:(BOOL)keep;
- (BOOL)installThumbnailFromPath:(const char*)imagePath pane:(int)pane;
- (void)refreshInfo;
- (void)infoFollowCore;
- (void)cancelLoadCore:(id)sender;
- (void)loadCustomCore:(id)sender;
- (void)appendLog:(const char*)msg;
@end

struct ui_companion_cocoa_wimp
{
   companion_core_t *core;
   /* RACompanionController, held at +1 through a C pointer. Under ARC
    * the retain is explicit (CFBridgingRetain) since a void* cannot be
    * a strong reference; under MRC alloc/init already gave us +1. */
   void *controller;
};

#if defined(__clang__) && __has_feature(objc_arc)
#define CC_OWN(obj)      ((void*)CFBridgingRetain(obj))
#define CC_DISOWN(ptr)   CFBridgingRelease(ptr)
#else
#define CC_OWN(obj)      ((void*)(obj))
#define CC_DISOWN(ptr)   [(id)(ptr) release]
#endif

#define CC_CTRL(w) ((BRIDGE RACompanionController*)(w)->controller)

/* --- companion_core -> Cocoa callbacks -------------------------------- */

static void cc_on_playlists_changed(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w && w->controller)
      [CC_CTRL(w) reloadPlaylists];
}

static void cc_on_playlist_changed(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w && w->controller)
      [CC_CTRL(w) reloadEntries];
}

static void cc_on_status_message(void *ud, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w && w->controller)
      [CC_CTRL(w) setStatus:msg];
}

static void cc_on_notify_refresh(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w)
      companion_core_refresh_playlists(w->core);
}

static void cc_on_scan_finished(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (!w)
      return;
   companion_core_refresh_playlists(w->core);
   if (w->controller)
      [CC_CTRL(w) setStatus:"Scan finished."];
}

/* The listing landed (enumerated off the UI thread): rebuild the panes. */
static void cc_on_browse_changed(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w && w->controller)
      [CC_CTRL(w) browseLanded];
}

static void cc_on_thumbnails_changed(void *ud)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)ud;
   if (w && w->controller)
      [CC_CTRL(w) thumbnailsChanged];
}

static const companion_callbacks_t cc_callbacks = {
   cc_on_playlists_changed,
   cc_on_playlist_changed,
   cc_on_status_message,
   NULL, /* on_log_message */
   cc_on_notify_refresh,
   cc_on_scan_finished,
   NULL, /* on_thumbnail_downloaded */
   cc_on_browse_changed,
   cc_on_thumbnails_changed
};

/* --- Controller ------------------------------------------------------- */

@implementation RACompanionBoxart
- (NSDragOperation)draggingEntered:(id)sender
{
   NSPasteboard *pb = [sender draggingPasteboard];
   if ([[pb types] containsObject:companion_filenames_type()])
      return NSDragOperationCopy;
   return NSDragOperationNone;
}
- (BOOL)performDragOperation:(id)sender
{
   NSArray *files = [[sender draggingPasteboard] propertyListForType:companion_filenames_type()];
   if (![files count] || !owner)
      return NO;
   return [owner installThumbnailFromPath:[[files objectAtIndex:0] UTF8String] pane:pane];
}
@end

@implementation RACompanionDockView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty { if (owner) [owner drawDocks:dirty]; }
- (void)resetCursorRects { if (owner) [owner addGapCursorsTo:self]; }
- (void)mouseDown:(NSEvent*)e
{
   if (owner)
      [owner dockMouseDown:[self convertPoint:[e locationInWindow] fromView:nil]
         clicks:[e clickCount]];
}
- (void)mouseDragged:(NSEvent*)e
{
   if (owner)
      [owner dockMouseDragged:[self convertPoint:[e locationInWindow] fromView:nil]];
}
- (void)mouseUp:(NSEvent*)e
{
   if (owner)
      [owner dockMouseUp:[self convertPoint:[e locationInWindow] fromView:nil]];
}
@end

@implementation RACompanionCycleWindow
- (void)sendEvent:(NSEvent*)e
{
   if (     owner
         && ([e type] == COMPANION_EVT_KEY_DOWN || [e type] == COMPANION_EVT_KEY_UP)
         && [owner cycleKeyEvent:e])
      return;
   [super sendEvent:e];
}
@end

@implementation RACompanionFormView
- (BOOL)isFlipped { return YES; }
@end

@implementation RACompanionFloatWindow
- (void)sendEvent:(NSEvent*)e
{
   /* A press above the content area is on the title bar: a double-
    * click docks the pane back, a drag moves the window and docks it
    * where a strip drag would if it is let go over the companion. */
   if ([e type] == COMPANION_EVT_LEFT_DOWN && owner)
   {
      NSPoint p = [e locationInWindow];
      if (p.y >= [[self contentView] frame].size.height)
      {
         if ([e clickCount] == 2)
            [owner redockPane:pane];
         else
            [owner trackFloat:pane from:e];
         return;
      }
   }
   [super sendEvent:e];
}
@end

@implementation RACompanionGrid

- (id)initWithOwner:(RACompanionController*)o
{
   if ((self = [super initWithFrame:NSMakeRect(0, 0, 10, 10)]))
   {
      owner    = o;
      images   = [[NSMutableArray alloc] init];
      count    = 0;
      selected = -1;
      thumb    = 192.0;
   }
   return self;
}

- (void)dealloc
{
   RELEASE(images);
#if !(defined(__clang__) && __has_feature(objc_arc))
   [super dealloc];
#endif
}

- (BOOL)isFlipped { return YES; }

- (void)setThumbEdge:(CGFloat)edge
{
   thumb = edge < 32.0 ? 32.0 : edge;
   [self relayout];
}

- (NSInteger)columns
{
   /* From the clip view's width when we have one: our own bounds are
    * zero until the first relayout inside a scroll view. */
   CGFloat w = [self superview] ? [[self superview] bounds].size.width
                                : [self bounds].size.width;
   NSInteger c = (NSInteger)(w / (thumb + CC_GRID_PAD));
   return c < 1 ? 1 : c;
}

- (void)viewDidMoveToSuperview
{
   [super viewDidMoveToSuperview];
   if ([self superview])
      [self relayout];
}

- (CGFloat)cellHeight { return thumb + CC_GRID_PAD + CC_GRID_LABEL; }

- (void)relayout
{
   NSInteger cols = [self columns];
   NSInteger rows = (count + cols - 1) / (cols > 0 ? cols : 1);
   NSSize sz      = [[self superview] bounds].size;
   CGFloat h      = rows * [self cellHeight];
   if (h < sz.height)
      h = sz.height;
   [self setFrameSize:NSMakeSize(sz.width, h)];
   [self setNeedsDisplay:YES];
}

- (void)setCount:(NSInteger)n
{
   NSInteger i;
   [images removeAllObjects];
   for (i = 0; i < n; i++)
      [images addObject:[NSNull null]];
   count    = n;
   selected = (n > 0) ? 0 : -1;
   [self relayout];
}

- (void)setImage:(NSImage*)img forRow:(NSInteger)row
{
   if (row < 0 || row >= count)
      return;
   [images replaceObjectAtIndex:row withObject:(img ? (id)img : (id)[NSNull null])];
   [self setNeedsDisplay:YES];
}

- (BOOL)hasImageForRow:(NSInteger)row
{
   return row >= 0 && row < count && [images objectAtIndex:row] != [NSNull null];
}

- (BOOL)visibleRowsFirst:(NSInteger*)first last:(NSInteger*)last
{
   NSRect vis     = [self visibleRect];
   NSInteger cols = [self columns];
   CGFloat ch     = [self cellHeight];
   NSInteger l0, l1;
   if (count <= 0 || ch <= 0)
      return NO;
   l0 = (NSInteger)(NSMinY(vis) / ch);
   l1 = (NSInteger)(NSMaxY(vis) / ch);
   *first = l0 * cols;
   *last  = (l1 + 1) * cols - 1;
   if (*first < 0)      *first = 0;
   if (*last >= count)  *last  = count - 1;
   return *first <= *last;
}

- (NSInteger)selectedRow { return selected; }

- (void)setSelectedRow:(NSInteger)row
{
   if (row >= -1 && row < count)
   {
      selected = row;
      [self setNeedsDisplay:YES];
      if (owner)
         [owner gridSelectionChanged:row];
   }
}

- (NSRect)rectForRow:(NSInteger)row
{
   NSInteger cols = [self columns];
   NSInteger col  = row % cols;
   NSInteger line = row / cols;
   CGFloat cw     = thumb + CC_GRID_PAD;
   return NSMakeRect(col * cw + CC_GRID_PAD / 2,
         line * [self cellHeight] + CC_GRID_PAD / 2,
         thumb, thumb + CC_GRID_LABEL);
}

- (NSInteger)rowAtPoint:(NSPoint)p
{
   NSInteger cols = [self columns];
   NSInteger col  = (NSInteger)(p.x / (thumb + CC_GRID_PAD));
   NSInteger line = (NSInteger)(p.y / [self cellHeight]);
   NSInteger row;
   if (col < 0 || col >= cols)
      return -1;
   row = line * cols + col;
   return (row >= 0 && row < count) ? row : -1;
}

- (void)drawRect:(NSRect)dirty
{
   NSInteger i, first, last, cols;
   CGFloat ch;
   static int logged = 0;
   ui_companion_cocoa_wimp_t *w = owner ? [owner wimp] : NULL;
   if (!logged++)
      RARCH_LOG("[Companion] grid first paint: count=%ld frame=%.0fx%.0f dirty=%.0f,%.0f %.0fx%.0f thumb=%.0f cols=%ld owner=%p wimp=%p\n",
            (long)count, [self frame].size.width, [self frame].size.height,
            dirty.origin.x, dirty.origin.y, dirty.size.width, dirty.size.height,
            thumb, (long)[self columns], (BRIDGE void*)owner, (void*)w);
   if (!w || count <= 0)
      return;

   /* Only the rows the dirty rect covers: the list may be 40k entries. */
   cols  = [self columns];
   ch    = [self cellHeight];
   first = (NSInteger)(NSMinY(dirty) / ch) * cols;
   last  = ((NSInteger)(NSMaxY(dirty) / ch) + 1) * cols - 1;
   if (first < 0)      first = 0;
   if (last >= count)  last  = count - 1;
   for (i = first; i <= last; i++)
   {
      NSRect cell = [self rectForRow:i];
      NSRect trect, label; /* thumbnail box; `thumb` is its edge */
      const struct playlist_entry *e;
      id im;

      if (!NSIntersectsRect(cell, dirty))
         continue;

      trect = NSMakeRect(cell.origin.x, cell.origin.y, thumb, thumb);
      label = NSMakeRect(cell.origin.x, cell.origin.y + thumb,
            thumb, CC_GRID_LABEL);

      if (i == selected)
      {
         [[NSColor selectedControlColor] set];
         NSRectFill(NSInsetRect(cell, -2, -2));
      }

      im = [images objectAtIndex:i];
      if (im != [NSNull null])
      {
         NSSize is = [(NSImage*)im size];
         CGFloat s = 1.0;
         NSRect dst;
         if (is.width > 0 && is.height > 0)
            s = (is.width >= is.height)
               ? thumb / is.width : thumb / is.height;
         dst = NSMakeRect(trect.origin.x + (thumb - is.width * s) / 2,
               trect.origin.y + (thumb - is.height * s) / 2,
               is.width * s, is.height * s);
         /* This view is flipped. From 10.6 the drawing call can honour
          * that itself; before, the image had to be flipped. */
#if defined(MAC_OS_X_VERSION_MAX_ALLOWED) && MAC_OS_X_VERSION_MAX_ALLOWED >= 1060
         [(NSImage*)im drawInRect:dst fromRect:NSZeroRect
            operation:NSCompositingOperationSourceOver fraction:1.0
            respectFlipped:YES hints:nil];
#else
         [(NSImage*)im setFlipped:YES];
         [(NSImage*)im drawInRect:dst fromRect:NSZeroRect
            operation:NSCompositingOperationSourceOver fraction:1.0];
#endif
      }
      else
      {
         [[NSColor gridColor] set];
         NSFrameRect(trect);
      }

      e = companion_core_entry(w->core, (size_t)i);
      if (e)
      {
         const char *lbl = !string_is_empty(e->label)
            ? e->label : path_basename(e->path);
         NSMutableParagraphStyle *ps =
            [[[NSMutableParagraphStyle alloc] init] autorelease_compat];
         NSDictionary *attr;
         [ps setAlignment:NSTextAlignmentCenter];
         [ps setLineBreakMode:NSLineBreakByTruncatingTail];
         attr = [NSDictionary dictionaryWithObjectsAndKeys:
               [NSFont systemFontOfSize:11.0], NSFontAttributeName,
               ps, NSParagraphStyleAttributeName, nil];
         [BOXSTRING(lbl ? lbl : "") drawInRect:label withAttributes:attr];
      }
   }
}

- (void)mouseDown:(NSEvent*)event
{
   NSPoint p     = [self convertPoint:[event locationInWindow] fromView:nil];
   NSInteger row = [self rowAtPoint:p];
   if (row < 0)
      return;
   [self setSelectedRow:row];
   if ([event clickCount] >= 2)
      [owner gridRun:row];
}

- (void)keyDown:(NSEvent*)event
{
   NSInteger cols = [self columns];
   NSInteger row  = selected;
   unichar c;
   if (count == 0)
      return;
   c = [[event characters] length] ? [[event characters] characterAtIndex:0] : 0;
   switch (c)
   {
      case NSLeftArrowFunctionKey:  row = (row > 0) ? row - 1 : 0; break;
      case NSRightArrowFunctionKey: row = (row < count - 1) ? row + 1 : row; break;
      case NSUpArrowFunctionKey:    row = (row - cols >= 0) ? row - cols : row; break;
      case NSDownArrowFunctionKey:  row = (row + cols < count) ? row + cols : row; break;
      case '\r': case 3:            [owner gridRun:selected]; return;
      default: [super keyDown:event]; return;
   }
   [self setSelectedRow:row];
   [self scrollRectToVisible:[self rectForRow:row]];
}

- (BOOL)acceptsFirstResponder { return YES; }

@end

@implementation RACompanionController

- (id)initWithWimp:(ui_companion_cocoa_wimp_t*)w
{
   if ((self = [super init]))
      wimp = w;
   return self;
}

- (void)dealloc
{
   [self teardown];
#if !(defined(__clang__) && __has_feature(objc_arc))
   [super dealloc];
#endif
}

- (NSWindow*)window { return window; }
- (ui_companion_cocoa_wimp_t*)wimp { return wimp; }

- (void)setStatus:(const char*)msg
{
   if (status)
      [status setStringValue:BOXSTRING(msg ? msg : "")];
}

- (void)reloadPlaylists
{
   [self rebuildHiddenMenu];   /* the hidden set changed with the listing */
   if (wimp && playlistIcons)
   {
      size_t i, n = companion_core_playlist_count(wimp->core);
      NSImage *folder = companion_folder_icon();
      [playlistIcons removeAllObjects];
      for (i = 0; i < n; i++)
      {
         char icon[PATH_MAX_LENGTH];
         NSImage *im = nil;
         /* Qt's per-system XMB dot-art icon when the asset exists. */
         if (companion_core_playlist_icon_path(wimp->core, i, icon, sizeof(icon)))
            im = [[[NSImage alloc] initWithContentsOfFile:BOXSTRING(icon)] autorelease_compat];
         [playlistIcons addObject:(im ? (id)im : (folder ? (id)folder : (id)[NSNull null]))];
      }
   }
   if (playlists)
      [playlists reloadData];

   /* Startup: select desktop_menu_initial_playlist (History as the
    * fallback), once, as the Qt companion does. */
   if (wimp && !started)
   {
      char initial[PATH_MAX_LENGTH];
      size_t i, n  = companion_core_playlist_count(wimp->core);
      long pick    = -1;
      started = YES;
      strlcpy(initial, companion_core_pref_initial_playlist(wimp->core),
            sizeof(initial));
      if (initial[0])
         for (i = 0; i < n && pick < 0; i++)
         {
            const char *p_i = companion_core_playlist_path(wimp->core, i);
            if (p_i && string_is_equal(p_i, initial))
               pick = (long)i;
         }
      /* No (or unknown) start playlist: All Playlists, index 0, as Qt. */
      if (pick < 0 && n > 0)
         pick = 0;
      if (pick >= 0 && playlists)
         [playlists selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)pick]
            byExtendingSelection:NO]; /* delegate loads it */
   }
}

/* Rows marked "no file" may have a stored match now: the grid re-asks
 * for its screen, and the selection's panes for a changed file. */
- (void)thumbnailsChanged
{
   if (thumbNone && thumbNoneCount > 0)
      memset(thumbNone, 0, (size_t)thumbNoneCount);
   visFirst = visLast = -1;
   if (!browseMode)
      [self refreshBoxartKeeping:YES];
}

- (void)reloadEntries
{
   char buf[64];
   size_t n;
   if (!entries)
      return;
   n = companion_core_entry_count(wimp->core);
   [self rebuildRowMap];
   [entries reloadData];
   if (grid)
   {
      [grid setCount:(NSInteger)n];
   }
   /* New list: drop queued decodes (the engine's cache stays), forget
    * the "no file" marks, and make the grid re-ask for its screen. */
   thumbGen++;
   if (thumbs)
      companion_thumbs_cancel(thumbs);
   free(thumbNone);
   thumbNone      = (char*)calloc(n ? n : 1, 1);
   thumbNoneCount = (NSInteger)n;
   visFirst = visLast = -1;
   /* Qt selects the first entry of a freshly loaded playlist. */
   if (n > 0)
   {
      [entries selectRowIndexes:[NSIndexSet indexSetWithIndex:0]
         byExtendingSelection:NO]; /* delegate updates the boxart */
      if (grid)
         [grid setSelectedRow:0];
   }
   {
      /* Qt's footer: "%1 items". */
      const char *fmt = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ITEMS_COUNT);
      const char *p1  = strstr(fmt, "%1");
      if (p1)
         snprintf(buf, sizeof(buf), "%.*s%u%s", (int)(p1 - fmt), fmt, (unsigned)n, p1 + 2);
      else
         snprintf(buf, sizeof(buf), "%u", (unsigned)n);
   }
   if (itemsLabel)
      [itemsLabel setStringValue:BOXSTRING(buf)];
   [self statusDefault];
}

- (void)setIconView:(BOOL)icons
{
   if (!entriesScroll || iconView == icons)
      return;
   if (started)
      companion_core_pref_set_icon_view(wimp->core, icons);
   iconView = icons;
   if (icons)
   {
      [entriesScroll setDocumentView:grid];
      [grid relayout];
      [window makeFirstResponder:grid];
   }
   else
      [entriesScroll setDocumentView:entries];
   if (viewPopup)
      [viewPopup selectItemAtIndex:icons ? 1 : 0];
}

- (void)gridSelectionChanged:(NSInteger)row
{
   [self refreshBoxart];
   [self fillCorePopup:row];
   [self refreshInfo];
}

- (void)gridRun:(NSInteger)row
{
   char content[PATH_MAX_LENGTH];
   if (row < 0 || !wimp)
      return;
   if (companion_core_entry_needs_core(wimp->core, (size_t)row,
            content, sizeof(content)))
   {
      [self showCoresForContent:content];
      return;
   }
   if (companion_core_request_load_entry(wimp->core, (size_t)row))
      [self hideAndFocusRetroArch];
}

/* Called from the iterate hook: decode one pending grid thumbnail per
 * frame while the icon view is showing (one file decode per frame, any
 * playlist size), and keep the info pane following the core. */
/* Thumbnail file for entry @row, or NO. */
- (BOOL)thumbPathForRow:(NSInteger)row into:(char*)path len:(size_t)len
{
   char db_name[NAME_MAX_LENGTH];
   const struct playlist_entry *e = companion_core_entry(wimp->core, (size_t)row);
   if (!e)
      return NO;
   companion_core_entry_thumbnail_system(wimp->core, (size_t)row,
         db_name, sizeof(db_name));
   return companion_core_thumbnail_path(wimp->core, db_name,
         thumbSubdir ? thumbSubdir : COMPANION_THUMB_BOXART,
         !string_is_empty(e->label) ? e->label : path_basename(e->path),
         e->path, path, len) ? YES : NO;
}

/* ARGB pixels from the engine -> NSImage (a byte swap into an RGBA rep). */
static NSImage *cc_image_from_argb(const uint32_t *bits, unsigned dims)
{
   int w = (int)VIDEO_SCALE_W(dims);
   int h = (int)VIDEO_SCALE_H(dims);
   NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc]
      initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h
      bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
      colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:w * 4
      bitsPerPixel:32] autorelease_compat];
   NSImage *img;
   unsigned char *dst;
   int i;
   if (!rep)
      return nil;
   dst = [rep bitmapData];
   for (i = 0; i < w * h; i++)
   {
      uint32_t p = bits[i];
      dst[i * 4 + 0] = (unsigned char)((p >> 16) & 0xff);
      dst[i * 4 + 1] = (unsigned char)((p >>  8) & 0xff);
      dst[i * 4 + 2] = (unsigned char)( p        & 0xff);
      dst[i * 4 + 3] = 0xff;
   }
   img = [[[NSImage alloc] initWithSize:NSMakeSize(w, h)] autorelease_compat];
   [img addRepresentation:rep];
   return img;
}

/* Boxart-pane requests carry the entry index and this bit. */
/* The generation rides in the top 32 bits where there are any. A
 * sizeof() ternary does not help - both arms are compiled, so a 32-bit
 * build (the 10.4 PPC / i386 cross) gets an undefined shift by 32. */
#if defined(UINTPTR_MAX) && UINTPTR_MAX > 0xffffffffu
#define CC_TAG(row, gen) ((uintptr_t)(row) | ((uintptr_t)(gen) << 32))
#define CC_TAG_GEN(t)    ((unsigned)((t) >> 32))
#define CC_TAG_HAS_GEN   1
#else
#define CC_TAG(row, gen) ((uintptr_t)(row))
#define CC_TAG_GEN(t)    (0u)
#define CC_TAG_HAS_GEN   0
#endif

#define CC_TAG_BOXART       ((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1))
/* Thumbnail-pane requests: the entry id, the pane index (bits 29-30)
 * and CC_TAG_BOXART; a file-browser preview's id carries bit 28 so it
 * cannot collide with a playlist entry's. */
#define CC_TAG_PANE(t)      ((int)(((t) >> 29) & 3))
#define CC_TAG_ID(t)        ((NSInteger)((t) & 0x1fffffffu))
#define CC_TAG_MAKE(id, pn) ((uintptr_t)((id) & 0x1fffffffL) | ((uintptr_t)(pn) << 29) | CC_TAG_BOXART)
#define CC_BROWSE_ID        0x10000000L

/* Engine delivery: tag = row | gen << 32. */
static void cc_thumb_done(void *ud, const char *path, unsigned dims,
      uintptr_t tag, const uint32_t *bits)
{
   RACompanionController *self = (BRIDGE RACompanionController*)ud;
   (void)path;
   [self thumbDone:tag bits:bits dims:dims];
}

/* Frames arrive at up to the container's rate: keep one rep per pane
 * and copy each frame into its pixels (a byte swap into RGBA), rather
 * than allocating a rep and an image per frame. */
- (void)boxartBlit:(int)t bits:(const uint32_t*)bits dims:(unsigned)dims
{
   unsigned char *dst;
   int i;
   int w = (int)VIDEO_SCALE_W(dims);
   int h = (int)VIDEO_SCALE_H(dims);
   if (!boxartRep[t] || boxartDims[t] != dims)
   {
      RELEASE(boxartRep[t]);
      RELEASE(boxartImage[t]);
      boxartRep[t] = [[NSBitmapImageRep alloc]
         initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h
         bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
         colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:w * 4
         bitsPerPixel:32];
      if (!boxartRep[t])
         return;
      boxartImage[t] = [[NSImage alloc] initWithSize:NSMakeSize(w, h)];
      [boxartImage[t] addRepresentation:boxartRep[t]];
      boxartDims[t] = dims;
      [boxart[t] setImage:boxartImage[t]];
   }
   dst = [boxartRep[t] bitmapData];
   for (i = 0; i < w * h; i++)
   {
      uint32_t p = bits[i];
      dst[i * 4 + 0] = (unsigned char)((p >> 16) & 0xff);
      dst[i * 4 + 1] = (unsigned char)((p >>  8) & 0xff);
      dst[i * 4 + 2] = (unsigned char)( p        & 0xff);
      dst[i * 4 + 3] = 0xff;
   }
   [boxart[t] setNeedsDisplay:YES];
}

- (void)thumbDone:(uintptr_t)tag bits:(const uint32_t*)bits dims:(unsigned)dims
{
   NSInteger row;
   if (tag & CC_TAG_BOXART)
   {
      /* The pane: show it if it is still the selected entry's. */
      int t = CC_TAG_PANE(tag);
      if (CC_TAG_ID(tag) == boxartEntry[t] && bits && boxart[t])
         [self boxartBlit:t bits:bits dims:dims];
      return;
   }
   row = (NSInteger)(tag & 0xffffffffu);
   if (CC_TAG_HAS_GEN && CC_TAG_GEN(tag) != thumbGen)
      return;
   /* Against the array's own length: the entry count can have moved on
    * since it was allocated (a delivery for the previous list). */
   if (!grid || row < 0 || row >= thumbNoneCount
         || row >= (NSInteger)companion_core_entry_count(wimp->core))
      return;
   if (!bits)
   {
      if (thumbNone) thumbNone[row] = 1;
      return;
   }
   if ((int)VIDEO_SCALE_W(dims) != (int)[self thumbEdge])
      return; /* zoomed since */
   [grid setImage:cc_image_from_argb(bits, dims) forRow:row];
}

- (CGFloat)thumbEdge
{
   unsigned z = companion_core_pref_icon_view_zoom(wimp->core);
   return 64.0 + (CGFloat)z * 256.0 / 100.0;
}

/* Make sure @row's thumbnail is installed (from the engine cache) or on
 * its way; @urgent for rows on screen, prefetch otherwise. */
- (void)thumbWant:(NSInteger)row urgent:(BOOL)urgent
{
   char path[PATH_MAX_LENGTH];
   int edge = (int)[self thumbEdge];
   unsigned dims = VIDEO_SCALE_PACK(edge, edge);
   const uint32_t *bits;
   /* iconTick prefetches a screen either side of the visible range, so
    * @row can be outside the list. hasImageForRow: answers NO for those
    * (it is not "no image", it is "no row"), and thumbNone is only as
    * long as the list: reading thumbNone[row] past the end is what
    * crashed on macOS under Guard Malloc. */
   if (row < 0 || row >= thumbNoneCount)
      return;
   if (!thumbs || !grid || [grid hasImageForRow:row])
      return;
   if (thumbNone && thumbNone[row])
      return;
   if (![self thumbPathForRow:row into:path len:sizeof(path)])
   {
      if (thumbNone) thumbNone[row] = 1;
      return;
   }
   bits = companion_thumbs_get(thumbs, path, dims);
   if (bits)
   {
      [grid setImage:cc_image_from_argb(bits, dims) forRow:row];
      return;
   }
   companion_thumbs_request(thumbs, path, dims,
         CC_TAG(row, thumbGen),
         urgent ? true : false, 0x00000000u);
}

/* Per frame: request what the grid shows (topmost served first), prefetch
 * the next screen, install what finished. The Qt companion's model. */
- (void)iconTick
{
   NSInteger first, last, i, span;
   if (!thumbs)
      return;
   if (!iconView || !grid || browseMode)
   {
      companion_thumbs_poll(thumbs, cc_thumb_done, (BRIDGE void*)self, 0, 4000);
      return;
   }
   if ([grid visibleRowsFirst:&first last:&last]
         && (first != visFirst || last != visLast))
   {
      visFirst = first;
      visLast  = last;
      for (i = last; i >= first; i--)
         [self thumbWant:i urgent:YES];
      span = last - first + 1;
      for (i = last + 1; i <= last + span; i++)
         [self thumbWant:i urgent:NO];
      for (i = first - 1; i >= 0 && i > first - span; i--)
         [self thumbWant:i urgent:NO];
   }
   companion_thumbs_poll(thumbs, cc_thumb_done, (BRIDGE void*)self, 0, 4000);
   /* Idle with empty cells on screen (a decode was abandoned or the
    * queue was full): ask for them again. */
   if (!companion_thumbs_pending(thumbs) && visFirst >= 0)
   {
      for (i = visFirst; i <= visLast && i < thumbNoneCount; i++)
         if (i >= 0 && ![grid hasImageForRow:i] && !(thumbNone && thumbNone[i]))
         {
            visFirst = visLast = -1;
            break;
         }
   }
}

/* Returns an autoreleased table wrapped in an autoreleased scroll view;
 * both are retained by the view hierarchy once added, and the table is
 * additionally retained into an ivar by the caller. */
- (NSTableView*)makeTable:(NSRect)frame scroll:(NSScrollView**)outScroll
   twoColumns:(BOOL)two
{
   NSScrollView *scroll = [[[NSScrollView alloc] initWithFrame:frame] autorelease_compat];
   NSTableView *table   = [[[NSTableView alloc] initWithFrame:
      [[scroll contentView] bounds]] autorelease_compat];
   NSTableColumn *c0    = [[[NSTableColumn alloc] initWithIdentifier:@"name"] autorelease_compat];

   [[c0 headerCell] setStringValue:two ? @"Name" : @"Playlists"];
   [c0 setWidth:two ? 360.0 : 180.0];
   [table addTableColumn:c0];

   if (two)
   {
      NSTableColumn *c1 = [[[NSTableColumn alloc] initWithIdentifier:@"core"] autorelease_compat];
      [[c1 headerCell] setStringValue:@"Core"];
      [c1 setWidth:160.0];
      [table addTableColumn:c1];
   }

   [table setDataSource:self];
   [table setDelegate:self];
   [table setAllowsMultipleSelection:NO];
   [table setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];

   [scroll setDocumentView:table];
   [scroll setHasVerticalScroller:YES];
   [scroll setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];

   *outScroll = scroll;
   return table;
}

/* A plain label in the small system font. */
- (NSTextField*)makeLabel:(const char*)text
{
   NSTextField *l = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, CC_LABEL_H)] autorelease_compat];
   [l setStringValue:BOXSTRING(text ? text : "")];
   [l setEditable:NO];
   [l setBordered:NO];
   [l setDrawsBackground:NO];
   [l setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   return l;
}

- (NSButton*)makeButton:(const char*)title action:(SEL)sel
{
   NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 60, CC_CTRL_H)] autorelease_compat];
   [b setTitle:BOXSTRING(title ? title : "")];
   [b setBezelStyle:COMPANION_BEZEL_ROUNDED];
   [b setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [b setTarget:self];
   [b setAction:sel];
   return b;
}

- (NSPopUpButton*)makePopup:(SEL)sel
{
   NSPopUpButton *pb = [[[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 100, CC_CTRL_H)
      pullsDown:NO] autorelease_compat];
   [pb setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [pb setTarget:self];
   [pb setAction:sel];
   return pb;
}

- (BOOL)buildWindow
{
   NSRect screen      = [[NSScreen mainScreen] visibleFrame];
   /* Qt opens at 1280x720 logical, centred, clamped to the screen. */
   CGFloat ww         = screen.size.width  < 1280.0 ? screen.size.width  : 1280.0;
   CGFloat wh         = screen.size.height <  720.0 ? screen.size.height :  720.0;
   NSRect frame       = NSMakeRect(0, 0, ww, wh);
   NSScrollView *sl   = nil;
   NSScrollView *sr   = nil;
   NSScrollView *si   = nil;
   NSView *content    = nil;
   NSMenu *menu       = nil;
   NSMenuItem *item   = nil;
   NSTabViewItem *tab = nil;

   window = [[RACompanionCycleWindow alloc] initWithContentRect:frame
      styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
            | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
      backing:NSBackingStoreBuffered defer:NO];
   if (!window)
      return NO;
   ((RACompanionCycleWindow*)window)->owner = self;

   [window setTitle:@"RetroArch"];
   [window setDelegate:self];
   [window setMinSize:NSMakeSize(640, 400)];
   [window setReleasedWhenClosed:NO];
   [window center];
   {
      /* "Remember Window Geometry": the frame the Qt companion or this
       * one last had (logical pixels, top-left origin as Qt's), kept
       * inside the screen so a frame saved on a monitor that is gone is
       * still reachable. */
      settings_t *settings = config_get_ptr();
      if (     settings->bools.desktop_menu_save_geometry
            && VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims) > 0
            && VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims) > 0)
      {
         NSRect vis = [[NSScreen mainScreen] visibleFrame];
         NSRect r;
         r.size.width  = (CGFloat)
               VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims);
         r.size.height = (CGFloat)
               VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims);
         if (r.size.width  > vis.size.width)  r.size.width  = vis.size.width;
         if (r.size.height > vis.size.height) r.size.height = vis.size.height;
         r.origin.x    = (CGFloat)
               VIDEO_POS_X(settings->uints.desktop_menu_window_pos);
         r.origin.y    = screen.size.height
            - (CGFloat)VIDEO_POS_Y(settings->uints.desktop_menu_window_pos)
            - r.size.height;
         if (r.origin.x + r.size.width  > vis.origin.x + vis.size.width)
            r.origin.x = vis.origin.x + vis.size.width  - r.size.width;
         if (r.origin.y + r.size.height > vis.origin.y + vis.size.height)
            r.origin.y = vis.origin.y + vis.size.height - r.size.height;
         if (r.origin.x < vis.origin.x) r.origin.x = vis.origin.x;
         if (r.origin.y < vis.origin.y) r.origin.y = vis.origin.y;
         [window setFrame:[window frameRectForContentRect:r] display:NO];
      }
   }
   content = [window contentView];

   /* The docks' surface: everything but the status bar lives in it, in
    * the model's (flipped) coordinates. */
   dockView = [[RACompanionDockView alloc] initWithFrame:NSMakeRect(0, CC_STATUS_H,
         frame.size.width, frame.size.height - CC_STATUS_H)];
   dockView->owner = self;
   [content addSubview:dockView];
   content  = dockView;
   dragGap  = -1;
   dragPane = -1;

   /* --- Left column: Search / Content Browser (tabs) / Core ----------- */
   searchField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, CC_CTRL_H)];
   [searchField setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [searchField setTarget:self];
   [searchField setAction:@selector(searchChanged:)];
   [searchField setDelegate:(id)self];
   [content addSubview:searchField];
   clearButton = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR)
      action:@selector(clearSearch:)];
   KEEP_IVAR(clearButton);
   [content addSubview:clearButton];

   /* Shortcuts: the shared table in the saved order. */
   {
      settings_t *settings = config_get_ptr();
      size_t k;
      companion_shortcuts_order(settings, scutOrder);
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         if (!companion_shortcut_removed(settings, scutOrder[k]))
            [self makeShortcut:scutOrder[k]];
      [self shortcutMenus];
   }


   /* Playlists: icon + name, tall rows like Qt's. */
   playlists = RETAIN_COMPAT([self makeTable:NSMakeRect(0, 0, 200, 500)
         scroll:&sl twoColumns:NO]);
   playlistsScroll = sl;
   KEEP_IVAR(playlistsScroll);
   {
      NSTableColumn *ic = [[[NSTableColumn alloc] initWithIdentifier:@"icon"] autorelease_compat];
      NSImageCell *cell = [[[NSImageCell alloc] init] autorelease_compat];
      [cell setImageScaling:COMPANION_SCALE_DOWN];
      [ic setDataCell:cell];
      [ic setWidth:CC_PL_ICON + 4.0];
      [playlists addTableColumn:ic];
      /* icon first, then the name */
      [playlists moveColumn:1 toColumn:0];
      [playlists setRowHeight:CC_PL_ROW_H];
      [playlists setHeaderView:nil];
      [[[playlists tableColumns] objectAtIndex:1] setWidth:CC_PANE_W - CC_PL_ICON - 30.0];
   }
   playlistIcons = [[NSMutableArray alloc] init];
   [playlists setDoubleAction:@selector(playlistsDoubleClick:)];
   [playlists setTarget:self];
   {
      char icon[PATH_MAX_LENGTH];
      if (companion_core_folder_icon_path(wimp->core, icon, sizeof(icon)))
         folderIcon = [[NSImage alloc] initWithContentsOfFile:BOXSTRING(icon)];
      if (!folderIcon)
         folderIcon = RETAIN_COMPAT(companion_folder_icon());
   }

   browserTabs = [[NSTabView alloc] initWithFrame:NSMakeRect(0, 0, CC_PANE_W, 300)];
   [browserTabs setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [browserTabs setDelegate:(id)self];
   tab = [[[NSTabViewItem alloc] initWithIdentifier:@"playlists"] autorelease_compat];
   [tab setLabel:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_PLAYLISTS))];
   [browserTabs addTabViewItem:tab];
   /* The table is not a tab item's view: it shows playlists under one
    * tab and folders under the other, so it lives beside the strip and
    * layoutViews places it. (Making it item 0's view hid it, and showed
    * an empty pane, whenever the File Browser tab was selected.) */
   [content addSubview:sl];
   tab = [[[NSTabViewItem alloc] initWithIdentifier:@"files"] autorelease_compat];
   [tab setLabel:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER))];
   [browserTabs addTabViewItem:tab];
   [content addSubview:browserTabs];
   brUp        = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER_UP)
      action:@selector(browseUp:)];
   brStart     = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES)
      action:@selector(browseStart:)];
   brDownloads = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DOWNLOADED_FILE_DETECT_CORE_LIST)
      action:@selector(browseDownloads:)];
   KEEP_IVAR(brUp); KEEP_IVAR(brStart); KEEP_IVAR(brDownloads);
   [brUp setHidden:YES]; [brStart setHidden:YES]; [brDownloads setHidden:YES];
   [content addSubview:brUp];
   [content addSubview:brStart];
   [content addSubview:brDownloads];

   corePopup = [self makePopup:@selector(corePopupChanged:)];
   KEEP_IVAR(corePopup);
   [content addSubview:corePopup];
   corePaths  = [[NSMutableArray alloc] init];
   infoButton = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_INFO)
      action:@selector(toggleInfo:)];
   KEEP_IVAR(infoButton);
   [content addSubview:infoButton];
   runButton  = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RUN)
      action:@selector(runWithPopup:)];
   KEEP_IVAR(runButton);
   [content addSubview:runButton];
   /* Qt's Stop button beside Run: unloads the running core. */
   stopButton = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_STOP)
      action:@selector(stopContent:)];
   KEEP_IVAR(stopButton);
   [content addSubview:stopButton];

   /* --- Centre: entries (table or grid) over Qt's footer -------------- */
   entries = RETAIN_COMPAT([self makeTable:NSMakeRect(0, 0, 600, 500)
         scroll:&sr twoColumns:YES]);
   [entries setDoubleAction:@selector(runSelected:)];
   [entries setTarget:self];
   [[[[entries tableColumns] objectAtIndex:0] headerCell]
      setStringValue:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME))];
   [[[[entries tableColumns] objectAtIndex:1] headerCell]
      setStringValue:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE))];
   /* Header clicks sort through the core (under the browser). Column 0
    * is Name, column 1 doubles as Type there; Size and Date columns
    * appear only in browse mode. */
   {
      NSTableColumn *sz = [[[NSTableColumn alloc] initWithIdentifier:@"size"] autorelease_compat];
      NSTableColumn *dt = [[[NSTableColumn alloc] initWithIdentifier:@"date"] autorelease_compat];
      [[sz headerCell] setStringValue:@"Size"];
      [[dt headerCell] setStringValue:@"Date Modified"];
      [sz setWidth:90.0];
      [dt setWidth:140.0];
      [entries addTableColumn:sz];
      [entries addTableColumn:dt];
      [self browserColumns:NO];
      [[[entries tableColumns] objectAtIndex:0] setSortDescriptorPrototype:
         COMPANION_SORT(@"name", YES)];
      [[[entries tableColumns] objectAtIndex:1] setSortDescriptorPrototype:
         COMPANION_SORT(@"type", YES)];
      [sz setSortDescriptorPrototype:COMPANION_SORT(@"size", YES)];
      [dt setSortDescriptorPrototype:COMPANION_SORT(@"date", YES)];
   }
   entriesScroll = RETAIN_COMPAT(sr);
   [content addSubview:sr];
   grid = [[RACompanionGrid alloc] initWithOwner:self];

   itemsLabel = [self makeLabel:""];
   KEEP_IVAR(itemsLabel);
   [content addSubview:itemsLabel];
   zoomLabel = [self makeLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ZOOM)];
   KEEP_IVAR(zoomLabel);
   [zoomLabel setAlignment:NSTextAlignmentRight];
   [content addSubview:zoomLabel];
   zoomSlider = [[NSSlider alloc] initWithFrame:NSMakeRect(0, 0, 140, CC_CTRL_H)];
   [zoomSlider setMinValue:0];
   [zoomSlider setMaxValue:100];
   [zoomSlider setTarget:self];
   [zoomSlider setAction:@selector(zoomChanged:)];
   [content addSubview:zoomSlider];
   thumbPopup = [self makePopup:@selector(thumbTypeChanged:)];
   KEEP_IVAR(thumbPopup);
   [thumbPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART))];
   [thumbPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT))];
   [thumbPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN))];
   [thumbPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO))];
   [content addSubview:thumbPopup];
   viewPopup = [self makePopup:@selector(viewChanged:)];
   KEEP_IVAR(viewPopup);
   [viewPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST))];
   [viewPopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS))];
   [content addSubview:viewPopup];

   /* --- Right column: Core Info over Boxart (with its type tabs) ------ */
   infoTable  = RETAIN_COMPAT([self makeTable:NSMakeRect(0, 0, CC_PANE_W, 300)
         scroll:&si twoColumns:NO]);
   infoScroll = si;
   KEEP_IVAR(infoScroll);
   [infoTable setHeaderView:nil];
   [[[infoTable tableColumns] objectAtIndex:0] setWidth:800.0]; /* long lines scroll */
   [infoScroll setHasHorizontalScroller:YES];
   [content addSubview:infoScroll];

   /* The four thumbnail panes (Boxart, Title Screen, Screenshot, Logo),
    * each an image view that takes a dropped image as that type. */
   {
      int t;
      for (t = 0; t < 4; t++)
      {
         RACompanionBoxart *bv = [[RACompanionBoxart alloc] initWithFrame:NSMakeRect(0, 0, CC_PANE_W, 300)];
         bv->owner = self;
         bv->pane  = t;
         [bv registerForDraggedTypes:[NSArray arrayWithObject:companion_filenames_type()]];
         [bv setImageScaling:NSAppKitVersionNumber >= COMPANION_APPKIT_10_5
            ? COMPANION_SCALE_UP_DOWN : COMPANION_SCALE_DOWN];
         [bv setImageFrameStyle:NSImageFrameGrayBezel];
         [content addSubview:bv];
         boxart[t]      = bv;
         boxartEntry[t] = -1;
      }
   }

   /* The Log pane (hidden by default, as Qt's). */
   logScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, CC_STATUS_H, frame.size.width, 120)];
   logView   = [[NSTextView alloc] initWithFrame:[[logScroll contentView] bounds]];
   [logView setEditable:NO];
   [logView setRichText:NO];
   [logView setAutoresizingMask:NSViewWidthSizable];
   [logScroll setDocumentView:logView];
   [logScroll setHasVerticalScroller:YES];
   [content addSubview:logScroll];

   status = [[NSTextField alloc] initWithFrame:NSMakeRect(4, 0, frame.size.width - 8, CC_STATUS_H)];
   [status setEditable:NO];
   [status setBordered:NO];
   [status setDrawsBackground:NO];
   [status setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [[window contentView] addSubview:status];

   /* "Companion" menu on the main menu bar (Qt's File / View entries). */
   menu = [[[NSMenu alloc] initWithTitle:@"Companion"] autorelease_compat];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_LOAD_CORE))
      action:@selector(loadCore:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE))
      action:@selector(loadCustomCore:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:@"Load Content..." action:@selector(loadContent:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_START_CORE))
      action:@selector(startCore:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_UNLOAD_CORE))
      action:@selector(unloadCore:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_EXIT))
      action:@selector(quitRetroArch:) keyEquivalent:@""];
   [item setTarget:self];
   [menu addItem:[NSMenuItem separatorItem]];
   item = [menu addItemWithTitle:@"Browse Files" action:@selector(browseFiles:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:@"Scan Directory..." action:@selector(scanDirectory:) keyEquivalent:@""];
   [item setTarget:self];
   [menu addItem:[NSMenuItem separatorItem]];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_EDIT_SEARCH))
      action:@selector(focusSearch:) keyEquivalent:@"f"];
   [item setTarget:self];
   item = [menu addItemWithTitle:@"Run Selected" action:@selector(runWithPopup:) keyEquivalent:@"\r"];
   [item setTarget:self];
   item = [menu addItemWithTitle:@"Refresh Playlists" action:@selector(refreshPlaylists:) keyEquivalent:@"r"];
   [item setTarget:self];
   [menu addItem:[NSMenuItem separatorItem]];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST))
      action:@selector(viewList:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS))
      action:@selector(viewIcons:) keyEquivalent:@""];
   [item setTarget:self];
   [menu addItem:[NSMenuItem separatorItem]];
   /* Qt's View > Closed Docks: the hidden panes, filled as it opens. */
   closedDocksMenu = [[NSMenu alloc] initWithTitle:@""];
   [closedDocksMenu setDelegate:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CLOSED_DOCKS))
      action:NULL keyEquivalent:@""];
   [item setSubmenu:closedDocksMenu];
   [menu addItem:[NSMenuItem separatorItem]];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS))
      action:@selector(showCoreOptions:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS))
      action:@selector(showControls:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PARAMETERS))
      action:@selector(showShaderParams:) keyEquivalent:@""];
   [item setTarget:self];
   if (companion_cheats_available())
   {
      item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS))
         action:@selector(showCheats:) keyEquivalent:@""];
      [item setTarget:self];
   }
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS))
      action:@selector(showOptions:) keyEquivalent:@","];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS))
      action:@selector(showShortcuts:) keyEquivalent:@""];
   [item setTarget:self];
   [menu addItem:[NSMenuItem separatorItem]];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_DOCUMENTATION))
      action:@selector(openDocs:) keyEquivalent:@""];
   [item setTarget:self];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_ABOUT))
      action:@selector(aboutRetroArch:) keyEquivalent:@""];
   [item setTarget:self];

   menuItem = [[NSMenuItem alloc] initWithTitle:@"Companion" action:NULL keyEquivalent:@""];
   [menuItem setSubmenu:menu];
   [[NSApp mainMenu] addItem:menuItem];

   /* Context menus. */
   entriesMenu = [[NSMenu alloc] initWithTitle:@""];
   item = [entriesMenu addItemWithTitle:@"Run" action:@selector(runSelected:) keyEquivalent:@""];
   [item setTarget:self];
   [entriesMenu addItem:[NSMenuItem separatorItem]];
   item = [entriesMenu addItemWithTitle:@"Delete Entry" action:@selector(deleteEntry:) keyEquivalent:@""];
   [item setTarget:self];
   [entries setMenu:entriesMenu];
   [entries registerForDraggedTypes:[NSArray arrayWithObject:companion_filenames_type()]];
   item = [entriesMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FILES))
      action:@selector(addFiles:) keyEquivalent:@""];
   [item setTarget:self];

   playlistsMenu = [[NSMenu alloc] initWithTitle:@""];
   assocMenu     = [[NSMenu alloc] initWithTitle:@"Associate Core"];
   [assocMenu setDelegate:self];
   item = [playlistsMenu addItemWithTitle:@"Associate Core" action:NULL keyEquivalent:@""];
   [item setSubmenu:assocMenu];
   item = [playlistsMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NEW_PLAYLIST))
      action:@selector(newPlaylist:) keyEquivalent:@""];
   [item setTarget:self];
   item = [playlistsMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RENAME_PLAYLIST))
      action:@selector(renamePlaylist:) keyEquivalent:@""];
   [item setTarget:self];
   item = [playlistsMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_PLAYLIST))
      action:@selector(deletePlaylist:) keyEquivalent:@""];
   [item setTarget:self];
   [playlistsMenu addItem:[NSMenuItem separatorItem]];
   item = [playlistsMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_HIDE))
      action:@selector(hidePlaylist:) keyEquivalent:@""];
   [item setTarget:self];
   /* Qt's "Hidden Playlists": filled when the menu opens (the delegate
    * below), each entry putting that playlist back. */
   hiddenMenu = [[NSMenu alloc] initWithTitle:@""];
   item = [playlistsMenu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_HIDDEN_PLAYLISTS))
      action:NULL keyEquivalent:@""];
   [item setSubmenu:hiddenMenu];
   [playlistsMenu addItem:[NSMenuItem separatorItem]];
   item = [playlistsMenu addItemWithTitle:@"Refresh Playlists" action:@selector(refreshPlaylists:) keyEquivalent:@""];
   [item setTarget:self];
   [playlists setMenu:playlistsMenu];

   [self layoutViews];
   [self statusDefault];
   [self fillCorePopup:-1];
   [self applyTheme];
   thumbs   = companion_thumbs_new(0, 0);
   visFirst = visLast = -1;
   return YES;
}

/* Explicit layout (10.4-safe; no autolayout), recomputed on resize.
 * Cocoa coordinates run bottom-up, so y grows towards the top. */
/* --- Docks ------------------------------------------------------------
 *
 * The panes are docks in the sense the Qt companion's are: the shared
 * model (ui/companion/companion_dock.c) owns where every pane is, how
 * big, whether it is tabbed with others, floating or hidden, and this
 * backend renders it inside dockView, whose flipped coordinates are
 * the model's. Each pane is a set of views; layoutViews asks the model
 * for the rectangles and frames the views in them (a hidden pane's
 * views are hidden, a floating pane's move into a window of their
 * own); dockView draws the strips, tab bars and drop marker and takes
 * the mouse on them. */

- (const char*)paneTitle:(int)pane
{
   switch (pane)
   {
      case COMPANION_DOCK_SEARCH:     return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH);
      case COMPANION_DOCK_PLAYLISTS:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_DOCK_CONTENT_BROWSER);
      case COMPANION_DOCK_CORE:       return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE);
      case COMPANION_DOCK_BOXART:     return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART);
      case COMPANION_DOCK_TITLE:      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN);
      case COMPANION_DOCK_SCREENSHOT: return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT);
      case COMPANION_DOCK_LOGO:       return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO);
      case COMPANION_DOCK_CORE_INFO:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_INFO);
      case COMPANION_DOCK_LOG:        return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOG);
      case COMPANION_DOCK_SHORTCUTS:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS);
      default:                        break;
   }
   return "";
}

/* Every view of a pane, in a fixed order. */
- (int)paneViews:(int)pane into:(NSView* RARCH_UNSAFE_UNRETAINED *)views max:(int)max
{
   int n = 0;
#define CC_ADD(v) do { if ((v) && n < max) views[n++] = (v); } while (0)
   switch (pane)
   {
      case COMPANION_DOCK_SEARCH:
         CC_ADD(searchField); CC_ADD(clearButton);
         break;
      case COMPANION_DOCK_PLAYLISTS:
         CC_ADD(browserTabs); CC_ADD(brUp); CC_ADD(brStart); CC_ADD(brDownloads);
         CC_ADD(playlistsScroll);
         break;
      case COMPANION_DOCK_CORE:
         CC_ADD(corePopup); CC_ADD(infoButton); CC_ADD(runButton); CC_ADD(stopButton);
         break;
      case COMPANION_DOCK_CORE_INFO:
         CC_ADD(infoScroll);
         break;
      case COMPANION_DOCK_LOG:
         CC_ADD(logScroll);
         break;
      case COMPANION_DOCK_SHORTCUTS:
      {
         size_t i;
         for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
            CC_ADD(scutButton[i]);
         break;
      }
      default:
         if (pane >= COMPANION_DOCK_BOXART && pane <= COMPANION_DOCK_LOGO)
            CC_ADD(boxart[pane - COMPANION_DOCK_BOXART]);
         break;
   }
#undef CC_ADD
   return n;
}

/* Frame pane @pane's views in @r, in the coordinates of the view they
 * are subviews of (dockView, flipped, or a float window's content
 * view, not flipped: the caller passes a rectangle in that view). */
- (void)layoutPane:(int)pane in:(NSRect)r
{
   CGFloat x = r.origin.x + CC_PAD, w = r.size.width - 2 * CC_PAD;
   CGFloat h = r.size.height - 2 * CC_PAD;
   NSView *parent = nil;
   RARCH_UNSAFE_UNRETAINED NSView *vs[CC_PANE_MAX];
   BOOL flipped;
   if ([self paneViews:pane into:vs max:CC_PANE_MAX] > 0)
      parent = [vs[0] superview];
   flipped = parent ? [parent isFlipped] : YES;
   if (w < 0) w = 0;
   if (h < 0) h = 0;
   /* Rows from the top: in a flipped parent y grows downward; in an
    * unflipped one the top row's y is the rectangle's top less its
    * height. */
#define CC_ROW(top, hh) (flipped ? (r.origin.y + CC_PAD + (top)) : (r.origin.y + r.size.height - CC_PAD - (top) - (hh)))
   switch (pane)
   {
      case COMPANION_DOCK_SEARCH:
         [searchField setFrame:NSMakeRect(x, CC_ROW(0, CC_CTRL_H), w - CC_PAD - 60.0, CC_CTRL_H)];
         [clearButton setFrame:NSMakeRect(x + w - 60.0, CC_ROW(0, CC_CTRL_H), 60.0, CC_CTRL_H)];
         break;
      case COMPANION_DOCK_PLAYLISTS:
      {
         CGFloat strip = 28.0, top = 0;
         [browserTabs setFrame:NSMakeRect(x, CC_ROW(top, strip), w, strip)];
         top += strip + CC_PAD;
         if (browseMode)
         {
            CGFloat bw3 = (w - 2 * CC_PAD) / 3;
            [brUp        setFrame:NSMakeRect(x, CC_ROW(top, CC_CTRL_H), bw3, CC_CTRL_H)];
            [brStart     setFrame:NSMakeRect(x + bw3 + CC_PAD, CC_ROW(top, CC_CTRL_H), bw3, CC_CTRL_H)];
            [brDownloads setFrame:NSMakeRect(x + 2 * (bw3 + CC_PAD), CC_ROW(top, CC_CTRL_H), bw3, CC_CTRL_H)];
            top += CC_CTRL_H + CC_PAD;
         }
         [brUp setHidden:!browseMode]; [brStart setHidden:!browseMode]; [brDownloads setHidden:!browseMode];
         [playlistsScroll setFrame:NSMakeRect(x, CC_ROW(top, h - top), w, h - top > 0 ? h - top : 0)];
         break;
      }
      case COMPANION_DOCK_CORE:
         [corePopup  setFrame:NSMakeRect(x, CC_ROW(0, CC_CTRL_H), w - 3 * CC_PAD - 150.0, CC_CTRL_H)];
         [infoButton setFrame:NSMakeRect(x + w - 2 * CC_PAD - 150.0, CC_ROW(0, CC_CTRL_H), 50.0, CC_CTRL_H)];
         [runButton  setFrame:NSMakeRect(x + w - CC_PAD - 100.0, CC_ROW(0, CC_CTRL_H), 50.0, CC_CTRL_H)];
         [stopButton setFrame:NSMakeRect(x + w - 50.0, CC_ROW(0, CC_CTRL_H), 50.0, CC_CTRL_H)];
         break;
      case COMPANION_DOCK_CORE_INFO:
         [infoScroll setFrame:NSMakeRect(x, CC_ROW(0, h), w, h)];
         break;
      case COMPANION_DOCK_LOG:
         [logScroll setFrame:NSMakeRect(x, CC_ROW(0, h), w, h)];
         break;
      case COMPANION_DOCK_SHORTCUTS:
      {
         /* 36 pt buttons 2 pt apart, in rows as wide as the pane. */
         int cols = (int)((w + 2.0) / 38.0), n = 0;
         size_t k;
         if (cols < 1)
            cols = 1;
         for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         {
            size_t i = scutOrder[k];
            if (![self shortcutVisible:i])
               continue;
            [scutButton[i] setFrame:NSMakeRect(x + (n % cols) * 38.0,
                  CC_ROW((n / cols) * 38.0, 36.0), 36.0, 36.0)];
            n++;
         }
         break;
      }
      default:
         if (pane >= COMPANION_DOCK_BOXART && pane <= COMPANION_DOCK_LOGO)
            [boxart[pane - COMPANION_DOCK_BOXART] setFrame:NSMakeRect(x, CC_ROW(0, h), w, h)];
         break;
   }
#undef CC_ROW
}

/* Move pane @pane's views into @parent. */
- (void)reparentPane:(int)pane to:(NSView*)parent
{
   RARCH_UNSAFE_UNRETAINED NSView *vs[CC_PANE_MAX];
   int i, n = [self paneViews:pane into:vs max:CC_PANE_MAX];
   for (i = 0; i < n; i++)
      if ([vs[i] superview] != parent)
      {
         /* Every pane view is held by an ivar (+1), so it survives
          * leaving one superview for the other. */
         [vs[i] removeFromSuperview];
         [parent addSubview:vs[i]];
      }
}

- (void)setPane:(int)pane hidden:(BOOL)hidden
{
   RARCH_UNSAFE_UNRETAINED NSView *vs[CC_PANE_MAX];
   int i, n = [self paneViews:pane into:vs max:CC_PANE_MAX];
   if (pane == COMPANION_DOCK_SHORTCUTS)
   {
      size_t k;
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         if (scutButton[k])
            [scutButton[k] setHidden:hidden || ![self shortcutVisible:k]];
      return;
   }
   for (i = 0; i < n; i++)
   {
      if ((vs[i] == brUp || vs[i] == brStart || vs[i] == brDownloads) && !browseMode)
         [vs[i] setHidden:YES];
      else
         [vs[i] setHidden:hidden];
   }
}

/* A floating pane's window, made the first time the pane floats. */
- (NSWindow*)floatWindow:(int)pane
{
   RACompanionFloatWindow *fw;
   if (floats[pane])
      return floats[pane];
   fw = [[RACompanionFloatWindow alloc]
      initWithContentRect:NSMakeRect(100, 100, 300, 240)
      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
      backing:NSBackingStoreBuffered defer:NO];
   fw->owner = self;
   fw->pane  = pane;
   [fw setTitle:BOXSTRING([self paneTitle:pane])];
   [fw setReleasedWhenClosed:NO];
   [fw setDelegate:(id)self];
   floats[pane] = fw;
   [self applyTheme];
   return fw;
}

/* The model's rectangle of a floating pane (top-down, screen) <->
 * the window's frame (bottom-up). */
- (NSRect)floatFrame:(int)pane
{
   CGFloat sh = [[NSScreen mainScreen] frame].size.height;
   companion_rect_t *fr = &dock.floats[pane];
   CGFloat fw = (CGFloat)VIDEO_SCALE_W(fr->dims);
   CGFloat fh = (CGFloat)VIDEO_SCALE_H(fr->dims);
   return NSMakeRect(VIDEO_POS_X(fr->pos), sh - VIDEO_POS_Y(fr->pos) - fh, fw, fh);
}

- (void)floatRectFromWindow:(NSWindow*)fw pane:(int)pane
{
   CGFloat sh = [[NSScreen mainScreen] frame].size.height;
   NSRect f   = [fw frame];
   dock.floats[pane].pos  = VIDEO_POS_PACK((int)f.origin.x,
         (int)(sh - f.origin.y - f.size.height));
   dock.floats[pane].dims = VIDEO_SCALE_PACK((int)f.size.width,
         (int)f.size.height);
}

- (void)showFloat:(int)pane
{
   NSWindow *fw = [self floatWindow:pane];
   NSRect vis   = [[NSScreen mainScreen] visibleFrame];
   NSRect r;
   [self reparentPane:pane to:[fw contentView]];
   if (VIDEO_SCALE_W(dock.floats[pane].dims) > 0
         && VIDEO_SCALE_H(dock.floats[pane].dims) > 0)
   {
      r = [self floatFrame:pane];
      /* A saved position on a screen that is gone stays reachable. */
      if (r.origin.x + r.size.width  > vis.origin.x + vis.size.width)
         r.origin.x = vis.origin.x + vis.size.width  - r.size.width;
      if (r.origin.y + r.size.height > vis.origin.y + vis.size.height)
         r.origin.y = vis.origin.y + vis.size.height - r.size.height;
      if (r.origin.x < vis.origin.x) r.origin.x = vis.origin.x;
      if (r.origin.y < vis.origin.y) r.origin.y = vis.origin.y;
      [fw setFrame:r display:NO];
   }
   if (![fw isVisible])
      [fw orderFront:nil];
   [self layoutPane:pane in:[[fw contentView] bounds]];
   [self setPane:pane hidden:NO];
}

- (void)layoutViews
{
   NSRect b;
   companion_rect_t client;
   int i;
   if (!window || !dockView)
      return;
   b = [[window contentView] bounds];
   [status setFrame:NSMakeRect(4, 0, b.size.width - 8, CC_STATUS_H)];
   [dockView setFrame:NSMakeRect(0, CC_STATUS_H, b.size.width, b.size.height - CC_STATUS_H)];
   client.pos  = VIDEO_POS_PACK(0, 0);
   client.dims = VIDEO_SCALE_PACK((int)b.size.width,
         b.size.height - CC_STATUS_H < 0 ? 0 : (int)(b.size.height - CC_STATUS_H));

   dm.gap      = (int)CC_PAD;
   dm.strip_h  = 20;
   dm.tab_h    = 22;
   dm.min_pane = 40;
   dm.def_side = (int)CC_PANE_W;
   dm.def_bar  = 120;
   dm.def_slot = 200;
   dm.def_shortcuts = dm.strip_h + 36 + 2 * (int)CC_PAD;
   companion_dock_layout(&dock, &dm, &client, &geom);

   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
   {
      if (geom.laid_out[i])
      {
         [self reparentPane:i to:dockView];
         [self layoutPane:i in:NSMakeRect(VIDEO_POS_X(geom.pane[i].pos),
               VIDEO_POS_Y(geom.pane[i].pos),
               VIDEO_SCALE_W(geom.pane[i].dims),
               VIDEO_SCALE_H(geom.pane[i].dims))];
         [self setPane:i hidden:NO];
         if (floats[i] && [floats[i] isVisible])
            [floats[i] orderOut:nil];
      }
      else if (dock.area[i] == COMPANION_DOCK_FLOAT && dock.shown[i] && [window isVisible])
         [self showFloat:i];
      else
      {
         [self setPane:i hidden:YES];
         if (floats[i] && [floats[i] isVisible])
            [floats[i] orderOut:nil];
      }
   }

   /* Centre: the content view with Qt's footer. */
   {
      CGFloat cx  = VIDEO_POS_X(geom.content.pos);
      CGFloat cw  = VIDEO_SCALE_W(geom.content.dims), x;
      CGFloat top = VIDEO_POS_Y(geom.content.pos);
      CGFloat ch  = VIDEO_SCALE_H(geom.content.dims);
      CGFloat fy  = top + ch - CC_FOOTER_H; /* the footer row's top */
      [entriesScroll setFrame:NSMakeRect(cx + CC_PAD, top + CC_PAD, cw - 2 * CC_PAD, ch - CC_PAD - CC_FOOTER_H)];
      [itemsLabel setFrame:NSMakeRect(cx + CC_PAD, fy + (CC_FOOTER_H - CC_LABEL_H) / 2, 160.0, CC_LABEL_H)];
      x = cx + cw - CC_PAD;
      x -= 100.0;
      [viewPopup setFrame:NSMakeRect(x, fy + (CC_FOOTER_H - CC_CTRL_H) / 2, 100.0, CC_CTRL_H)];
      x -= CC_PAD + 120.0;
      [thumbPopup setFrame:NSMakeRect(x, fy + (CC_FOOTER_H - CC_CTRL_H) / 2, 120.0, CC_CTRL_H)];
      x -= CC_PAD + 140.0;
      [zoomSlider setFrame:NSMakeRect(x, fy + (CC_FOOTER_H - CC_CTRL_H) / 2, 140.0, CC_CTRL_H)];
      x -= CC_PAD + 44.0;
      [zoomLabel setFrame:NSMakeRect(x, fy + (CC_FOOTER_H - CC_LABEL_H) / 2, 44.0, CC_LABEL_H)];
      if (iconView && grid)
         [grid relayout];
   }
   [dockView setNeedsDisplay:YES];
   [[window contentView] setNeedsDisplay:YES];
   [window invalidateCursorRectsForView:dockView];

   /* Keep the shared rows current so a quit from RetroArch's own menu
    * writes what is on screen; nothing while the window is not up. */
   if ([window isVisible] && ![window isMiniaturized])
      [self dockStore];
}

/* The dock layout from the shared rows (the same rows the Qt companion
 * saves and restores), or Qt's default when there is nothing to
 * apply. Once, from applySharedSettings. */
- (void)dockLoad
{
   int i;
   companion_dock_from_rows(config_get_ptr(), &dock);
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
      lastSide[i] = dock.area[i] == COMPANION_DOCK_FLOAT ? COMPANION_DOCK_RIGHT : dock.area[i];
}

/* The layout on screen back into the dock rows so the Qt companion (or
 * this one next launch) opens to it. */
- (void)dockStore
{
   companion_dock_to_rows(config_get_ptr(), &dock);
}

- (void)showPane:(int)pane shown:(BOOL)show
{
   companion_dock_set_shown(&dock, (enum companion_dock_id)pane, show ? true : false);
   if (show)
      companion_dock_raise(&dock, (enum companion_dock_id)pane);
   [self layoutViews];
   if (!show)
      return;
   if (pane == COMPANION_DOCK_CORE_INFO)
      [self refreshInfo];
   if (pane >= COMPANION_DOCK_BOXART && pane <= COMPANION_DOCK_LOGO)
      [self refreshBoxart];
}

/* Float @pane at its docked rectangle, as Qt does on a strip
 * double-click or the float glyph. */
- (void)floatPane:(int)pane
{
   enum companion_dock_area side;
   int idx, rw, rh;
   companion_rect_t r;
   NSPoint p;
   CGFloat sh = [[NSScreen mainScreen] frame].size.height;
   if (!companion_dock_find(&dock, (enum companion_dock_id)pane, &side, &idx))
      return;
   lastSide[pane] = side;
   p   = [dockView convertPoint:NSMakePoint(VIDEO_POS_X(geom.strip[pane].pos),
         VIDEO_POS_Y(geom.strip[pane].pos)) toView:nil];
   p   = companion_window_to_screen(window, p);
   rw  = (int)VIDEO_SCALE_W(geom.strip[pane].dims);
   rh  = VIDEO_POS_Y(geom.pane[pane].pos) + (int)VIDEO_SCALE_H(geom.pane[pane].dims)
       + (int)VIDEO_SCALE_H(geom.tabbar[pane].dims) - VIDEO_POS_Y(geom.strip[pane].pos);
   if (rw < dm.min_pane) rw = dm.def_side;
   if (rh < dm.min_pane) rh = dm.def_slot;
   r.pos  = VIDEO_POS_PACK((int)p.x, (int)(sh - p.y));
   r.dims = VIDEO_SCALE_PACK(rw, rh);
   companion_dock_float(&dock, (enum companion_dock_id)pane, &r);
   [self layoutViews];
}

/* Dock a floating pane back: the end of the side it came from. */
- (void)redockPane:(int)pane
{
   if (dock.area[pane] != COMPANION_DOCK_FLOAT)
      return;
   companion_dock_place(&dock, (enum companion_dock_id)pane,
         (enum companion_dock_area)lastSide[pane], COMPANION_DOCK_COUNT);
   [self layoutViews];
}

/* A floating pane's window dragged by its title bar: the pointer,
 * against the dock geometry, as a strip drag's (the marker shows
 * where the pane would dock); nothing while it is off the docks. */
- (void)floatDragUpdate:(int)pane screenPoint:(NSPoint)sp
{
   NSPoint p = [dockView convertPoint:companion_screen_to_window(window, sp) fromView:nil];
   companion_rect_t client = [self dockClient];
   dragPane  = pane;
   dragMoved = YES;
   companion_dock_drop_target(&dock, &geom, &dm, &client,
         (enum companion_dock_id)pane, (int)p.x, (int)p.y, &drop);
   dropValid = ([window isVisible] && NSPointInRect(p, [dockView bounds])
         && drop.kind != COMPANION_DOCK_DROP_FLOAT) ? YES : NO;
   [dockView setNeedsDisplay:YES];
}

/* The drag ended: dock the pane where the marker was, or leave it
 * floating where it was put. */
- (void)floatDragEnd:(int)pane
{
   if (dragPane != pane)
      return;
   dragPane = -1;
   if (dropValid)
      companion_dock_apply_drop(&dock, (enum companion_dock_id)pane, &drop, NULL);
   dropValid = NO;
   [self layoutViews];
}

/* The title-bar drag of a floating pane's window, run here rather
 * than by AppKit so the window's position is ours to track: the
 * window follows the pointer; a release over the docks drops it in. */
- (void)trackFloat:(int)pane from:(NSEvent*)e
{
   NSWindow *fw = floats[pane];
   NSPoint start;
   NSRect f0;
   if (!fw)
      return;
   start = companion_window_to_screen(fw, [e locationInWindow]);
   f0    = [fw frame];
   for (;;)
   {
      NSEvent *ev = [fw nextEventMatchingMask:COMPANION_MASK_LEFT_DRAGGED | COMPANION_MASK_LEFT_UP
         untilDate:[NSDate distantFuture] inMode:NSEventTrackingRunLoopMode dequeue:YES];
      NSPoint sp;
      if (!ev)
         break;
      sp = companion_window_to_screen(fw, [ev locationInWindow]);
      if ([ev type] == COMPANION_EVT_LEFT_UP)
         break;
      [fw setFrameOrigin:NSMakePoint(f0.origin.x + sp.x - start.x, f0.origin.y + sp.y - start.y)];
      [self floatDragUpdate:pane screenPoint:sp];
   }
   [self floatDragEnd:pane];
}

- (companion_rect_t)dockClient
{
   companion_rect_t c;
   NSRect b = [dockView bounds];
   c.pos  = VIDEO_POS_PACK(0, 0);
   c.dims = VIDEO_SCALE_PACK((int)b.size.width, (int)b.size.height);
   return c;
}

/* The two glyphs at the right of a strip: float, then close. */
- (void)stripGlyphs:(int)pane floatRect:(NSRect*)fl closeRect:(NSRect*)cl
{
   const companion_rect_t *st = &geom.strip[pane];
   CGFloat sx = VIDEO_POS_X(st->pos);
   CGFloat sy = VIDEO_POS_Y(st->pos);
   CGFloat sz = (CGFloat)VIDEO_SCALE_H(st->dims) - 6;
   *cl = NSMakeRect(sx + VIDEO_SCALE_W(st->dims) - 4 - sz, sy + 3, sz, sz);
   *fl = NSMakeRect(cl->origin.x - 4 - sz, sy + 3, sz, sz);
}

- (int)stripGlyphHit:(int)pane at:(NSPoint)pt
{
   NSRect fl, cl;
   [self stripGlyphs:pane floatRect:&fl closeRect:&cl];
   if (NSPointInRect(pt, cl)) return 2;
   if (NSPointInRect(pt, fl)) return 1;
   return 0;
}

- (void)dockMouseDown:(NSPoint)pt clicks:(NSInteger)clicks
{
   companion_dock_hit_t hit;
   companion_dock_hit_test(&dock, &geom, &dm, (int)pt.x, (int)pt.y, &hit);
   switch (hit.kind)
   {
      case COMPANION_DOCK_HIT_GAP:
         dragGap = hit.gap;
         break;
      case COMPANION_DOCK_HIT_STRIP:
         switch ([self stripGlyphHit:hit.pane at:pt])
         {
            case 2: [self showPane:hit.pane shown:NO]; return;
            case 1: [self floatPane:hit.pane];         return;
            default: break;
         }
         if (clicks == 2)
         {
            [self floatPane:hit.pane];
            return;
         }
         dragPane  = hit.pane;
         dragMoved = NO;
         dropValid = NO;
         dragStart = pt;
         break;
      case COMPANION_DOCK_HIT_TAB:
         companion_dock_raise(&dock, hit.pane);
         [self layoutViews];
         [self showPane:hit.pane shown:YES];
         break;
      default:
         break;
   }
}

- (void)dockMouseDragged:(NSPoint)pt
{
   if (dragGap >= 0)
   {
      companion_rect_t client = [self dockClient];
      BOOL vertical = VIDEO_SCALE_H(geom.gaps[dragGap].rect.dims)
                    > VIDEO_SCALE_W(geom.gaps[dragGap].rect.dims);
      companion_dock_drag_gap(&dock, &geom, &dm, &client, dragGap,
            vertical ? (int)pt.x : (int)pt.y);
      [self layoutViews];
      return;
   }
   if (dragPane >= 0)
   {
      companion_rect_t client = [self dockClient];
      if (!dragMoved && fabs(pt.x - dragStart.x) < 4 && fabs(pt.y - dragStart.y) < 4)
         return;
      dragMoved = YES;
      companion_dock_drop_target(&dock, &geom, &dm, &client,
            (enum companion_dock_id)dragPane, (int)pt.x, (int)pt.y, &drop);
      dropValid = YES;
      [dockView setNeedsDisplay:YES];
   }
}

- (void)dockMouseUp:(NSPoint)pt
{
   if (dragGap >= 0)
   {
      dragGap = -1;
      return;
   }
   if (dragPane >= 0)
   {
      int p = dragPane;
      dragPane = -1;
      if (dragMoved && dropValid)
      {
         companion_rect_t r;
         enum companion_dock_area side;
         int idx, rw, rh;
         NSPoint sp = companion_window_to_screen(window, [dockView convertPoint:pt toView:nil]);
         CGFloat sh = [[NSScreen mainScreen] frame].size.height;
         /* A float lands with its strip under the pointer, at its
          * docked size. */
         rw = VIDEO_SCALE_W(geom.strip[p].dims) > 0
            ? (int)VIDEO_SCALE_W(geom.strip[p].dims) : dm.def_side;
         rh = geom.laid_out[p]
            ? VIDEO_POS_Y(geom.pane[p].pos) + (int)VIDEO_SCALE_H(geom.pane[p].dims)
              + (int)VIDEO_SCALE_H(geom.tabbar[p].dims) - VIDEO_POS_Y(geom.strip[p].pos)
            : dm.def_slot;
         r.pos  = VIDEO_POS_PACK((int)sp.x - rw / 2,
               (int)(sh - sp.y) - dm.strip_h / 2);
         r.dims = VIDEO_SCALE_PACK(rw, rh);
         if (companion_dock_find(&dock, (enum companion_dock_id)p, &side, &idx))
            lastSide[p] = side;
         companion_dock_apply_drop(&dock, (enum companion_dock_id)p, &drop, &r);
      }
      dropValid = NO;
      [self layoutViews];
   }
}

- (void)addGapCursorsTo:(NSView*)v
{
   int i;
   for (i = 0; i < geom.ngaps; i++)
   {
      const companion_rect_t *gr = &geom.gaps[i].rect;
      [v addCursorRect:NSMakeRect(VIDEO_POS_X(gr->pos), VIDEO_POS_Y(gr->pos),
            VIDEO_SCALE_W(gr->dims), VIDEO_SCALE_H(gr->dims))
         cursor:VIDEO_SCALE_H(gr->dims) > VIDEO_SCALE_W(gr->dims)
            ? [NSCursor resizeLeftRightCursor] : [NSCursor resizeUpDownCursor]];
   }
}

- (void)drawDocks:(NSRect)dirty
{
   NSDictionary *attrs = [NSDictionary dictionaryWithObjectsAndKeys:
      [NSFont systemFontOfSize:[NSFont smallSystemFontSize]], NSFontAttributeName,
      [NSColor controlTextColor], NSForegroundColorAttributeName, nil];
   int i, k;
   (void)dirty;
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
   {
      const companion_rect_t *st = &geom.strip[i];
      NSRect r, fl, cl;
      if (!geom.laid_out[i])
         continue;
      /* The strip: a light band with the title, the glyphs at the right. */
      r = NSMakeRect(VIDEO_POS_X(st->pos), VIDEO_POS_Y(st->pos),
            VIDEO_SCALE_W(st->dims), VIDEO_SCALE_H(st->dims));
      [[NSColor colorWithCalibratedWhite:0.85 alpha:1.0] set];
      NSRectFill(r);
      [BOXSTRING([self paneTitle:i]) drawAtPoint:NSMakePoint(r.origin.x + 6, r.origin.y + 3) withAttributes:attrs];
      [self stripGlyphs:i floatRect:&fl closeRect:&cl];
      [[NSColor colorWithCalibratedWhite:0.35 alpha:1.0] set];
      NSFrameRect(fl);
      NSFrameRect(NSMakeRect(fl.origin.x + 2, fl.origin.y + 2, fl.size.width - 4, fl.size.height - 4));
      {
         NSBezierPath *x = [NSBezierPath bezierPath];
         [x moveToPoint:NSMakePoint(cl.origin.x + 2, cl.origin.y + 2)];
         [x lineToPoint:NSMakePoint(cl.origin.x + cl.size.width - 2, cl.origin.y + cl.size.height - 2)];
         [x moveToPoint:NSMakePoint(cl.origin.x + cl.size.width - 2, cl.origin.y + 2)];
         [x lineToPoint:NSMakePoint(cl.origin.x + 2, cl.origin.y + cl.size.height - 2)];
         [x setLineWidth:1.5];
         [x stroke];
      }
      /* The tab bar of a group: one tab per shown member, the raised
       * one in the window colour. */
      if (VIDEO_SCALE_H(geom.tabbar[i].dims) > 0)
      {
         enum companion_dock_area side;
         int idx, shown = 0, n = 0;
         CGFloat x, tw;
         CGFloat bar_x = VIDEO_POS_X(geom.tabbar[i].pos);
         CGFloat bar_y = VIDEO_POS_Y(geom.tabbar[i].pos);
         CGFloat bar_w = VIDEO_SCALE_W(geom.tabbar[i].dims);
         CGFloat bar_h = VIDEO_SCALE_H(geom.tabbar[i].dims);
         const companion_dock_slot_t *sl;
         if (!companion_dock_find(&dock, (enum companion_dock_id)i, &side, &idx))
            continue;
         sl = &dock.slot[side][idx];
         for (k = 0; k < sl->n; k++)
            if (dock.shown[sl->members[k]])
               shown++;
         if (shown < 2)
            continue;
         tw = bar_w / shown;
         x  = bar_x;
         for (k = 0; k < sl->n; k++)
         {
            int m = sl->members[k];
            if (!dock.shown[m])
               continue;
            r = NSMakeRect(x, bar_y,
                  (n == shown - 1) ? bar_x + bar_w - x : tw, bar_h);
            [(m == i ? [NSColor whiteColor] : [NSColor colorWithCalibratedWhite:0.8 alpha:1.0]) set];
            NSRectFill(r);
            [[NSColor colorWithCalibratedWhite:0.5 alpha:1.0] set];
            NSFrameRect(r);
            [BOXSTRING([self paneTitle:m]) drawAtPoint:NSMakePoint(r.origin.x + 6, r.origin.y + 4) withAttributes:attrs];
            x += tw;
            n++;
         }
      }
   }
   /* The drop marker while a strip is being dragged. */
   if (dragPane >= 0 && dropValid && drop.kind != COMPANION_DOCK_DROP_FLOAT)
   {
      NSRect r = NSMakeRect(VIDEO_POS_X(drop.indicator.pos),
            VIDEO_POS_Y(drop.indicator.pos),
            VIDEO_SCALE_W(drop.indicator.dims),
            VIDEO_SCALE_H(drop.indicator.dims));
      [[[NSColor selectedControlColor] colorWithAlphaComponent:0.35] set];
      NSRectFillUsingOperation(r, NSCompositingOperationSourceOver);
      [[NSColor selectedControlColor] set];
      NSFrameRectWithWidth(r, 3.0);
   }
}

- (void)geometryStore
{
   settings_t *settings = config_get_ptr();
   NSRect r, screen;
   if (     !settings->bools.desktop_menu_save_geometry || !window
         || ![window isVisible] || [window isMiniaturized])
      return;
   r      = [window contentRectForFrameRect:[window frame]];
   screen = [([window screen] ? [window screen] : [NSScreen mainScreen]) frame];
   if (r.size.width <= 0 || r.size.height <= 0)
      return;
   {
      CGFloat flipped_y = screen.size.height - r.origin.y - r.size.height;

      settings->uints.desktop_menu_window_pos  = VIDEO_POS_PACK(
            (int)(r.origin.x < 0 ? 0 : r.origin.x),
            (int)(flipped_y  < 0 ? 0 : flipped_y));
      settings->uints.desktop_menu_window_dims = VIDEO_SCALE_PACK(
            (unsigned)r.size.width, (unsigned)r.size.height);
   }
}

/* Which floating pane a delegate notification is about, or -1. */
- (int)floatOf:(NSNotification*)note
{
   int p;
   for (p = 0; p < COMPANION_DOCK_COUNT; p++)
      if (floats[p] && [note object] == floats[p])
         return p;
   return -1;
}

- (void)windowDidResize:(NSNotification*)note
{
   int p = [self floatOf:note];
   if (p >= 0)
   {
      [self floatRectFromWindow:floats[p] pane:p];
      [self layoutPane:p in:[[floats[p] contentView] bounds]];
      [self dockStore];
      return;
   }
   /* the forms lay out to the width */
   if (optsWindow && [note object] == optsWindow)
   {
      [self windowRowStore:optsWindow row:COMPANION_WINDOW_CORE_OPTIONS];
      optsBuilt = NO;
      [self optsRefresh];
   }
   if (shpWindow && [note object] == shpWindow)
   {
      [self windowRowStore:shpWindow row:COMPANION_WINDOW_SHADER_PARAMS];
      shpBuilt = NO;
      [self shpRefresh];
   }
   if (ctlWindow && [note object] == ctlWindow)
      [self windowRowStore:ctlWindow row:COMPANION_WINDOW_CONTROLS];
   if (chtWindow && [note object] == chtWindow)
   {
      [self chtLayout];
      [self windowRowStore:chtWindow row:COMPANION_WINDOW_CHEATS];
   }
   if ([note object] != window)
      return;
   [self layoutViews];
   [self geometryStore];
}

- (void)windowDidMove:(NSNotification*)note
{
   int p = [self floatOf:note];
   if (p >= 0)
   {
      [self floatRectFromWindow:floats[p] pane:p];
      [self dockStore];
      return;
   }
   if (optsWindow && [note object] == optsWindow)
      [self windowRowStore:optsWindow row:COMPANION_WINDOW_CORE_OPTIONS];
   if (shpWindow && [note object] == shpWindow)
      [self windowRowStore:shpWindow row:COMPANION_WINDOW_SHADER_PARAMS];
   if (ctlWindow && [note object] == ctlWindow)
      [self windowRowStore:ctlWindow row:COMPANION_WINDOW_CONTROLS];
   if (chtWindow && [note object] == chtWindow)
      [self windowRowStore:chtWindow row:COMPANION_WINDOW_CHEATS];
   if ([note object] == window)
      [self geometryStore];
}

/* NSMenuDelegate (10.3+): rebuild the core list each time it opens so a
 * core installed while the window is up shows without a restart. */
- (void)menuNeedsUpdate:(NSMenu*)menu
{
   size_t i, n;
   NSMenuItem *item;

   if (!wimp)
      return;

   if (menu == closedDocksMenu)
   {
      int p, n = 0;
      /* GNUstep's NSMenu asks its delegate again from inside the item
       * edits below; one pass is the update. */
      if (updatingClosedDocks)
         return;
      updatingClosedDocks = YES;
      while ([menu numberOfItems] > 0)
         [menu removeItemAtIndex:0];
      for (p = 0; p < COMPANION_DOCK_COUNT; p++)
      {
         if (dock.shown[p])
            continue;
         item = [menu addItemWithTitle:BOXSTRING([self paneTitle:p])
            action:@selector(showClosedDock:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:p];
         n++;
      }
      if (!n)
         [[menu addItemWithTitle:@"(none)" action:NULL keyEquivalent:@""] setEnabled:NO];
      updatingClosedDocks = NO;
      return;
   }
   if (menu != assocMenu)
      return;

   while ([menu numberOfItems] > 0)
      [menu removeItemAtIndex:0];

   item = [menu addItemWithTitle:@"<Detect>" action:@selector(associateCore:)
      keyEquivalent:@""];
   [item setTarget:self];
   [item setTag:-1];

   n = companion_core_installed_core_count(wimp->core);
   if (n)
      [menu addItem:[NSMenuItem separatorItem]];
   for (i = 0; i < n; i++)
   {
      const char *name = companion_core_installed_core_name(wimp->core, i);
      item = [menu addItemWithTitle:BOXSTRING(name ? name : "")
         action:@selector(associateCore:) keyEquivalent:@""];
      [item setTarget:self];
      [item setTag:(NSInteger)i];
   }
}

- (void)teardown
{
   if (menuItem)
   {
      [[NSApp mainMenu] removeItem:menuItem];
      RELEASE(menuItem);
   }
   if (playlists)
   {
      [playlists setDataSource:nil];
      [playlists setDelegate:nil];
      RELEASE(playlists);
   }
   if (entries)
   {
      [entries setDataSource:nil];
      [entries setDelegate:nil];
      [entries setTarget:nil];
      RELEASE(entries);
   }
   if (thumbs)
   {
      companion_thumbs_free(thumbs); /* joins the decode threads first */
      thumbs = NULL;
   }
   free(thumbNone);
   thumbNone      = NULL;
   thumbNoneCount = 0;
   RELEASE(grid);
   RELEASE(entriesScroll);
   RELEASE(status);
   if (infoTable)
   {
      [infoTable setDataSource:nil];
      [infoTable setDelegate:nil];
      RELEASE(infoTable);
   }
   RELEASE(infoScroll);
   {
      int t;
      for (t = 0; t < 4; t++)
      {
         RELEASE(boxart[t]); RELEASE(boxartRep[t]); RELEASE(boxartImage[t]);
      }
      for (t = 0; t < COMPANION_DOCK_COUNT; t++)
         if (floats[t])
         {
            [floats[t] setDelegate:nil];
            [floats[t] orderOut:nil];
            RELEASE(floats[t]);
         }
   }
   RELEASE(closedDocksMenu);
   RELEASE(dockView);
   RELEASE(itemsLabel);
   RELEASE(zoomLabel);    RELEASE(searchField);  RELEASE(clearButton);
   {
      size_t k;
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         RELEASE(scutButton[k]);
   }
   RELEASE(infoButton);   RELEASE(runButton);    RELEASE(browserTabs);
   RELEASE(playlistsScroll); RELEASE(corePopup); RELEASE(corePaths);
   RELEASE(viewPopup);    RELEASE(thumbPopup);   RELEASE(zoomSlider);
   RELEASE(playlistIcons); RELEASE(folderIcon);
   RELEASE(brUp); RELEASE(brStart); RELEASE(brDownloads);
   RELEASE(stopButton);
   if (optsWindow) { [optsWindow orderOut:nil]; RELEASE(optsWindow); }
   if (shpWindow)  { [shpWindow orderOut:nil];  RELEASE(shpWindow); }
   if (chtEditor)  { [chtEditor orderOut:nil];  RELEASE(chtEditor); }
   if (chtWindow)  { [chtWindow orderOut:nil];  RELEASE(chtWindow); }
   RELEASE(chtTable); RELEASE(chtMatches);
   free(chtShown);
   free(chtMatch);
   chtShown = NULL;
   chtMatch = NULL;
   if (setWindow)  { [setWindow orderOut:nil];  RELEASE(setWindow); }
   if (scWindow)   { [scWindow orderOut:nil];   RELEASE(scWindow); }
   if (ctlWindow)  { [ctlWindow orderOut:nil];  RELEASE(ctlWindow); }
   RELEASE(optsBody); RELEASE(shpBody); RELEASE(setTable); RELEASE(scTable);
   RELEASE(ctlTable);
   RELEASE(ctlPort); RELEASE(ctlMapped); RELEASE(ctlDevice); RELEASE(ctlAdc);
   RELEASE(ctlMappedLbl); RELEASE(ctlDeviceLbl); RELEASE(ctlAdcLbl);
   RELEASE(ctlTitle); RELEASE(ctlDetect); RELEASE(ctlClear);
   RELEASE(ctlDefault); RELEASE(ctlPage); RELEASE(ctlManage);
   free(rowMap);
   rowMap = NULL;
   string_list_free(infoKeys);
   string_list_free(infoValues);
   infoKeys   = NULL;
   infoValues = NULL;
   if (coresTable)
   {
      [coresTable setDataSource:nil];
      [coresTable setDelegate:nil];
      [coresTable setTarget:nil];
      RELEASE(coresTable);
   }
   if (coresWindow)
   {
      [coresWindow orderOut:nil];
      [coresWindow setDelegate:nil];
      RELEASE(coresStatus);
      RELEASE(coresWindow);
   }
   RELEASE(logView);
   RELEASE(logScroll);
   if (assocMenu)
      [assocMenu setDelegate:nil];
   RELEASE(assocMenu);
   RELEASE(hiddenMenu);
   RELEASE(playlistsMenu);
   RELEASE(entriesMenu);
   if (window)
   {
      [window setDelegate:nil];
      [window orderOut:nil];
      RELEASE(window);
   }
}

/* NSTableDataSource (10.4 informal protocol) */
/* Search filter: map visible table rows to entry indices (identity when
 * the filter is empty), as Qt's proxy model does. */
- (void)rebuildRowMap
{
   size_t i, n = wimp ? companion_core_entry_count(wimp->core) : 0;
   free(rowMap);
   rowMap   = NULL;
   rowCount = 0;
   if (browseMode)
   {
      /* The browser's content view is the whole listing, folders
       * first, like Qt's table. */
      size_t bc = companion_core_browse_count(wimp->core);
      rowMap = (NSInteger*)malloc((bc ? bc : 1) * sizeof(NSInteger));
      if (!rowMap)
         return;
      for (i = 0; i < bc; i++)
         rowMap[i] = (NSInteger)i;
      rowCount = (NSInteger)bc;
      return;
   }
   if (!filter[0])
   {
      rowCount = (NSInteger)n;
      return;
   }
   rowMap = (NSInteger*)malloc((n ? n : 1) * sizeof(NSInteger));
   if (!rowMap)
      return;
   for (i = 0; i < n; i++)
   {
      const struct playlist_entry *e = companion_core_entry(wimp->core, i);
      const char *label = e ? (!string_is_empty(e->label) ? e->label : e->path) : NULL;
      char low[PATH_MAX_LENGTH];
      size_t k;
      if (!label)
         continue;
      for (k = 0; label[k] && k < sizeof(low) - 1; k++)
         low[k] = (char)tolower((unsigned char)label[k]);
      low[k] = '\0';
      if (strstr(low, filter))
         rowMap[rowCount++] = (NSInteger)i;
   }
}

- (NSInteger)entryForRow:(NSInteger)row
{
   if (row < 0)
      return -1;
   if (rowMap)
      return (row < rowCount) ? rowMap[row] : -1;
   return row;
}

/* Hover help: View > Options rows get the same one-line text the Qt
 * dialog and the Win32 companion show; Core Options rows get the
 * core's own description of the option. Other tables get nil. */
- (NSString*)tableView:(NSTableView*)tv toolTipForCell:(NSCell*)cell
      rect:(NSRectPointer)rect tableColumn:(NSTableColumn*)col
      row:(NSInteger)row mouseLocation:(NSPoint)loc
{
   const char *help = NULL;
   (void)cell; (void)rect; (void)col; (void)loc;
   if (!wimp || row < 0)
      return nil;
   if (tv == setTable)
      help = companion_core_setting_sublabel(wimp->core, (size_t)row);
   else if (tv == scTable)
   {
      static char sc_help[2048];
      help = companion_core_shortcut_help(wimp->core,
            companion_core_shortcut_is_macro(wimp->core, (size_t)row),
            sc_help, sizeof(sc_help));
   }
   return (help && *help) ? [NSString stringWithUTF8String:help] : nil;
}

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tv
{
   if (!wimp)
      return 0;
   if (tv == chtTable)
      return (NSInteger)chtShownN;
   if (tv == chtMatches)
      return (NSInteger)chtMatchN;
   if (tv == setTable)
      return (NSInteger)companion_core_setting_count(wimp->core);
   if (tv == scTable)
      return (NSInteger)companion_core_shortcut_count(wimp->core);
   if (tv == ctlTable)
      return [self ctlRowCount];
   if (tv == playlists)
      return browseMode
         ? (NSInteger)companion_core_browse_dir_count(wimp->core)
         : (NSInteger)companion_core_playlist_count(wimp->core);
   if (tv == entries)
      return rowCount; /* under the browser: the files (see rebuildRowMap) */
   if (tv == coresTable)
      return coresRows;
   if (tv == infoTable)
      return infoKeys ? (NSInteger)infoKeys->size : 0;
   return 0;
}

- (id)tableView:(NSTableView*)tv
   objectValueForTableColumn:(NSTableColumn*)col
   row:(NSInteger)row
{
   const char *s = NULL;

   if (!wimp || row < 0)
      return @"";

   if (tv == chtTable || tv == chtMatches)
      return [self chtValueForTable:tv column:[col identifier] row:row];

   if (tv == playlists)
   {
      if (browseMode)
      {
         /* Qt's File Browser: the folder pane. */
         static int logged = 0;
         if ([[col identifier] isEqualToString:@"icon"])
            return folderIcon;
         s = companion_core_browse_name(wimp->core, (size_t)row);
         if (!logged++)
            RARCH_LOG("[Companion] folder pane row %ld col '%s': name=[%s] utf8=%s\n",
                  (long)row, [[col identifier] UTF8String], s ? s : "(null)",
                  (s && [NSString stringWithUTF8String:s]) ? "ok" : "INVALID");
      }
      else if ([[col identifier] isEqualToString:@"icon"])
      {
         id im = ((NSUInteger)row < [playlistIcons count])
            ? [playlistIcons objectAtIndex:(NSUInteger)row] : nil;
         return (im && im != [NSNull null]) ? im : nil;
      }
      else
         s = companion_core_playlist_name(wimp->core, (size_t)row);
   }
   else if (tv == infoTable)
   {
      /* Qt renders "Key: value" on one line; do the same. */
      const char *k = (infoKeys   && (size_t)row < infoKeys->size)   ? infoKeys->elems[row].data   : "";
      const char *v = (infoValues && (size_t)row < infoValues->size) ? infoValues->elems[row].data : "";
      if (k && *k && v && *v)
         return [NSString stringWithFormat:@"%@ %@", BOXSTRING(k), BOXSTRING(v)];
      s = (k && *k) ? k : v;
   }
   else if (tv == ctlTable)
      return [self ctlValueAt:row column:[col identifier]];
   else if (tv == setTable)
   {
      static char sbuf[PATH_MAX_LENGTH];
      if ([[col identifier] isEqualToString:@"sval"])
      {
         companion_core_setting_get(wimp->core, (size_t)row, sbuf, sizeof(sbuf));
         if (companion_core_setting_kind(wimp->core, (size_t)row) == COMPANION_SETTING_BOOL)
            return sbuf[0] == '1' ? @"Yes" : @"No";
         s = sbuf;
      }
      else
         s = companion_core_setting_label(wimp->core, (size_t)row);
   }
   else if (tv == scTable)
   {
      static char scbuf[512];
      s = [[col identifier] isEqualToString:@"sctext"]
         ? companion_core_shortcut_get(wimp->core, (size_t)row, scbuf, sizeof(scbuf))
         : companion_core_shortcut_label(wimp->core, (size_t)row, scbuf, sizeof(scbuf));
   }
   else if (tv == coresTable)
      s = [[col identifier] isEqualToString:@"core"]
         ? companion_core_installed_core_version(wimp->core, (size_t)row)
         : companion_core_installed_core_name(wimp->core, (size_t)row);
   else if (tv == entries && browseMode)
   {
      NSInteger bi = [self entryForRow:row];
      if ([[col identifier] isEqualToString:@"core"]
            || [[col identifier] isEqualToString:@"size"]
            || [[col identifier] isEqualToString:@"date"])
      {
         /* Qt's Type / Size / Date columns, formatted by the core for
          * every backend. */
         char buf[64];
         NSString *id = [col identifier];
         if (bi < 0)
            return @"";
         if ([id isEqualToString:@"size"])
            s = companion_core_browse_size_str(wimp->core, (size_t)bi, buf, sizeof(buf));
         else if ([id isEqualToString:@"date"])
            s = companion_core_browse_date_str(wimp->core, (size_t)bi, buf, sizeof(buf));
         else
            s = companion_core_browse_type_str(wimp->core, (size_t)bi, buf, sizeof(buf));
         return BOXSTRING(s ? s : "");
      }
      else
         s = bi >= 0 ? companion_core_browse_name(wimp->core, (size_t)bi) : "";
   }
   else if (tv == entries)
   {
      NSInteger ei = [self entryForRow:row];
      const struct playlist_entry *e = ei >= 0
         ? companion_core_entry(wimp->core, (size_t)ei) : NULL;
      if (e)
      {
         if ([[col identifier] isEqualToString:@"core"])
            s = e->core_name;
         else
            s = !string_is_empty(e->label) ? e->label : e->path;
      }
   }

   return BOXSTRING(s ? s : "");
}

/* NSTableView delegate */
- (void)tableViewSelectionDidChange:(NSNotification*)note
{
   if (chtMatches && [note object] == chtMatches)
   {
      [self chtSearchLabels];
      return;
   }
   int row;
   if (!wimp)
      return;
   if ([note object] == entries)
   {
      NSInteger row = [self entryForRow:[entries selectedRow]];
      [self refreshBoxart];
      [self fillCorePopup:row];
      [self refreshInfo];
      return;
   }
   if ([note object] != playlists)
      return;
   if (browseMode)
      return; /* folders: double-click descends (-playlistsDoubleClick:) */
   row = (int)[playlists selectedRow];
   if (row < 0)
      return;
   if (companion_core_select_playlist(wimp->core, (size_t)row))
      [self setStatus:"Loading playlist..."];
}


/* NSWindow delegate: closing the companion never quits RetroArch. */
/* Hide the companion and hand the keyboard back to RetroArch's own
 * window (closing, or loading content), as the Qt companion does. */
- (void)hideAndFocusRetroArch
{
   NSWindow *host = nil;
   id rv          = nil;
   [window orderOut:nil];
   /* RetroArch's window is the one hosting the render view - asked of
    * the platform, not of CocoaView, which on a Metal build is not the
    * render view and sits in no window. The render view must be first
    * responder again too, or key events go nowhere. */
   if ([(id)apple_platform respondsToSelector:@selector(hostWindow)])
      host = [(id)apple_platform hostWindow];
   if ([(id)apple_platform respondsToSelector:@selector(renderView)])
      rv = [(id)apple_platform renderView];
   if (!host && rv && [rv respondsToSelector:@selector(window)])
      host = [rv window];
   if (!host)
      host = [[CocoaView get] window];
   if (host)
   {
      [NSApp activateIgnoringOtherApps:YES];
      [host makeKeyAndOrderFront:nil];
      if ([host canBecomeMainWindow])
         [host makeMainWindow];
      if (rv && [rv isKindOfClass:[NSView class]])
         [host makeFirstResponder:(NSView*)rv];
   }
}

/* AppKit re-arbitrates the key window as part of closing the one that
 * was key, which can run after windowShouldClose: returned - so the
 * hand-back is repeated once the close has completed, and once more on
 * the next run-loop pass, to win over that arbitration. */
- (void)focusRetroArchDeferred:(id)unused
{
   (void)unused;
   if ([window isVisible])
      return;                     /* re-shown meanwhile: leave it */
   [self focusHostWindow];
}

/* RetroArch's window key again, its render view first responder */
- (void)focusHostWindow
{
   NSWindow *host = nil;
   id rv          = nil;
   if ([(id)apple_platform respondsToSelector:@selector(hostWindow)])
      host = [(id)apple_platform hostWindow];
   if ([(id)apple_platform respondsToSelector:@selector(renderView)])
      rv = [(id)apple_platform renderView];
   if (!host)
   {
      RARCH_LOG("[Companion] focus hand-back: no host window\n");
      return;
   }
   [host makeKeyAndOrderFront:nil];
   if ([host canBecomeMainWindow])
      [host makeMainWindow];
   if (rv && [rv isKindOfClass:[NSView class]])
      [host makeFirstResponder:(NSView*)rv];
   RARCH_LOG("[Companion] focus hand-back: host key=%d main=%d appKey=%s\n",
         [host isKeyWindow] ? 1 : 0, [host isMainWindow] ? 1 : 0,
         [NSApp keyWindow] == host ? "host" : ([NSApp keyWindow] ? "other" : "none"));
}

- (void)windowWillClose:(NSNotification*)note
{
   int p = [self floatOf:note];
   if (p >= 0)
   {
      /* Closing a floating pane hides it (Qt's dock close). */
      [self showPane:p shown:NO];
      return;
   }
   if (coresWindow && [note object] == coresWindow)
   {
      [self coresDismiss];
      return;
   }
   if (ctlWindow && [note object] == ctlWindow)
      companion_controls_detect_stop(&ctl);
   if (     (optsWindow && [note object] == optsWindow)
         || (shpWindow && [note object] == shpWindow)
         || (ctlWindow && [note object] == ctlWindow)
         || (chtWindow && [note object] == chtWindow))
   {
      [self cycleWindowHidden:(NSWindow*)[note object]];
      return;
   }
   if ([note object] != window)
      return;
   [self focusRetroArchDeferred:nil];
   [self scheduleFocusHandback];
}

/* The companion window stopped being key. If it is on its way out (not
 * visible), the keyboard belongs to RetroArch's window: AppKit's own
 * choice of the next key window, made while a close is in progress,
 * has been seen to land on nothing - the mouse still works (it goes to
 * the window under it) but key events go nowhere. */
- (void)windowDidResignKey:(NSNotification*)note
{
   /* The cycle starts over once the key window is none of its own;
    * which one AppKit picks is known on the next pass */
   if (     [note object] == window
         || (optsWindow && [note object] == optsWindow)
         || (shpWindow && [note object] == shpWindow)
         || (ctlWindow && [note object] == ctlWindow)
         || (chtWindow && [note object] == chtWindow))
      [self performSelector:@selector(cycleCheckKey:) withObject:nil afterDelay:0];
   if ([note object] != window || [window isVisible])
      return;
   [self scheduleFocusHandback];
}

/* Re-assert the hand-back after AppKit's close processing, in every
 * run-loop mode (the close button's click is dispatched in the event-
 * tracking mode, where a default-mode timer would wait). Repeated on
 * three successive passes: the arbitration can run late. */
- (void)scheduleFocusHandback
{
   int i;
   for (i = 0; i < 3; i++)
      [self performSelector:@selector(focusRetroArchDeferred:) withObject:nil
         afterDelay:(0.02 * i) inModes:[NSArray arrayWithObjects:
            NSDefaultRunLoopMode, NSEventTrackingRunLoopMode, NSModalPanelRunLoopMode, nil]];
}

- (BOOL)windowShouldClose:(id)sender
{
   /* Let AppKit close it (setReleasedWhenClosed:NO keeps the object;
    * -show orders it back in). Returning NO and hiding it ourselves
    * left AppKit believing the window was still open - and still the
    * key window - so key events went to a hidden window and the
    * keyboard never came back to RetroArch. The hand-back runs from
    * windowWillClose: and windowDidResignKey:, which only fire on a
    * real close. */
   return YES;
}

/* Menu / double-click actions */
- (void)refreshPlaylists:(id)sender
{
   if (wimp)
      companion_core_refresh_playlists(wimp->core);
}

/* Row a menu action applies to: the right-clicked row when the action
 * came from a context menu, else the selection. */
- (NSInteger)actionRowIn:(NSTableView*)table
{
   NSInteger row = [table clickedRow];
   if (row < 0)
      row = [table selectedRow];
   return row;
}

- (void)runSelected:(id)sender
{
   char content[PATH_MAX_LENGTH];
   NSInteger row;
   if (!wimp)
      return;
   row = [self entryForRow:[self actionRowIn:entries]];
   if (row < 0)
      return;

   if (browseMode)
   {
      bool needs_core = false;
      int r = companion_core_browse_activate(wimp->core, (size_t)row,
            NULL, &needs_core, content, sizeof(content));
      if (r == 0)
         [self setStatus:"Loading..."]; /* entered a directory: lands via callback */
      else if (r == 1)
         [self hideAndFocusRetroArch]; /* content loaded */
      else if (needs_core)
         [self showCoresForContent:content];
      return;
   }

   /* No usable core: ask, filtered to what runs this content. */
   if (companion_core_entry_needs_core(wimp->core, (size_t)row,
            content, sizeof(content)))
   {
      [self showCoresForContent:content];
      return;
   }
   if (companion_core_request_load_entry(wimp->core, (size_t)row))
      [self hideAndFocusRetroArch];
}

/* Left pane double-click under the browser: descend into the folder. */
- (void)playlistsDoubleClick:(id)sender
{
   NSInteger sel;
   if (!browseMode)
      return;
   sel = [playlists clickedRow];
   if (sel < 0)
      sel = [playlists selectedRow];
   if (sel >= 0 && companion_core_browse_activate(wimp->core, (size_t)sel,
            NULL, NULL, NULL, 0) == 0)
      [self setStatus:"Loading..."];
}

- (void)browseUp:(id)sender
{
   if (browseMode && companion_core_browse_up(wimp->core))
      [self setStatus:"Loading..."];
}

- (void)browseStart:(id)sender
{
   settings_t *st = config_get_ptr();
   if (browseMode && companion_core_browse_open(wimp->core,
            !string_is_empty(st->paths.directory_menu_content)
            ? st->paths.directory_menu_content : NULL))
      [self setStatus:"Loading..."];
}

- (void)browseDownloads:(id)sender
{
   settings_t *st = config_get_ptr();
   if (browseMode && !string_is_empty(st->paths.directory_core_assets)
         && companion_core_browse_open(wimp->core, st->paths.directory_core_assets))
      [self setStatus:"Loading..."];
}

- (void)browseLanded
{
   if (browseMode)
      [self browseReload];
}

/* NSTableView: a header click changed the sort descriptors. */
- (void)tableView:(NSTableView*)tv sortDescriptorsDidChange:(NSArray*)old
{
   NSSortDescriptor *d;
   enum companion_browse_column col = COMPANION_BROWSE_SORT_NAME;
   NSString *key;
   if (tv != entries || !browseMode || syncingSort || ![[tv sortDescriptors] count])
      return;
   d   = [[tv sortDescriptors] objectAtIndex:0];
   key = [d key];
   if ([key isEqualToString:@"size"])      col = COMPANION_BROWSE_SORT_SIZE;
   else if ([key isEqualToString:@"type"]) col = COMPANION_BROWSE_SORT_TYPE;
   else if ([key isEqualToString:@"date"]) col = COMPANION_BROWSE_SORT_DATE;
   companion_core_browse_sort(wimp->core, col, [d ascending] ? true : false);
   /* on_browse_changed -> browseLanded -> browseReload */
}

/* The header's sort column and arrow follow the core's order - the
 * same rule as Qt's header and the Win32 header, whether the order came
 * from a click here or was remembered from before. */
- (void)syncSortIndicator
{
   NSString *key;
   NSSortDescriptor *d;
   NSTableColumn *col;
   switch (companion_core_browse_sort_column(wimp->core))
   {
      case COMPANION_BROWSE_SORT_SIZE: key = @"size"; break;
      case COMPANION_BROWSE_SORT_TYPE: key = @"type"; break;
      case COMPANION_BROWSE_SORT_DATE: key = @"date"; break;
      default:                         key = @"name"; break;
   }
   d = COMPANION_SORT(key,
         companion_core_browse_sort_ascending(wimp->core) ? YES : NO);
   syncingSort = YES;
   [entries setSortDescriptors:[NSArray arrayWithObject:d]];
   syncingSort = NO;
   /* the highlighted column + arrow: the column whose prototype key matches */
   col = nil;
   if ([key isEqualToString:@"name"])      col = [[entries tableColumns] objectAtIndex:0];
   else if ([key isEqualToString:@"type"]) col = [[entries tableColumns] objectAtIndex:1];
   else                                    col = [entries tableColumnWithIdentifier:key];
   if (col)
   {
      [entries setHighlightedTableColumn:col];
      [entries setIndicatorImage:[NSImage imageNamed:
         ([d ascending] ? @"NSAscendingSortIndicator" : @"NSDescendingSortIndicator")]
         inTableColumn:col];
   }
}

/* Both panes from the current browse listing. */
- (void)browseReload
{
   const char *dir = companion_core_browse_dir(wimp->core);
   [self rebuildRowMap];
   [playlists reloadData];
   [entries reloadData];
   [self syncSortIndicator];
   [self setStatus:(dir && *dir) ? dir : "/"];
   {
      char buf[64];
      const char *fmt = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ITEMS_COUNT);
      const char *p1  = strstr(fmt, "%1");
      if (p1)
         snprintf(buf, sizeof(buf), "%.*s%u%s", (int)(p1 - fmt), fmt,
               (unsigned)rowCount, p1 + 2);
      else
         snprintf(buf, sizeof(buf), "%u", (unsigned)rowCount);
      if (itemsLabel)
         [itemsLabel setStringValue:BOXSTRING(buf)];
   }
}

/* The browser's Size and Date columns: hidden by -[NSTableColumn
 * setHidden:] from 10.5 on, by a zero width on 10.4, which lacks it */
- (void)browserColumns:(BOOL)shown
{
   static const char *const idents[2] = { "size", "date" };
   static const CGFloat widths[2]     = { 90.0, 140.0 };
   SEL hide = @selector(setHidden:);
   int i;
   for (i = 0; i < 2; i++)
   {
      NSTableColumn *c = [entries tableColumnWithIdentifier:BOXSTRING(idents[i])];
      if (!c)
         continue;
      if ([c respondsToSelector:hide])
      {
         typedef void (*cc_set_bool_t)(id, SEL, BOOL);
         ((cc_set_bool_t)[c methodForSelector:hide])(c, hide, !shown);
      }
      else
      {
         [c setMinWidth:shown ? 40.0 : 0.0];
         [c setWidth:shown ? widths[i] : 0.0];
      }
   }
}

- (void)browseFiles:(id)sender
{
   browseMode = YES;
   [self browserColumns:YES];
   [self setIconView:NO];   /* the browser is a list */
   [self layoutViews];      /* the button row appears */
   if (!companion_core_browse_count(wimp->core) && !companion_core_browse_busy(wimp->core))
   {
      companion_core_browse_open(wimp->core, NULL); /* lands via callback */
      [self setStatus:"Loading..."];
   }
   else
      [self browseReload];
   /* Qt shows no boxart, and no entry's core, for the browser. */
   [self refreshBoxart];
   [self fillCorePopup:-1];
   [self refreshInfo];
   if (browserTabs && [browserTabs indexOfTabViewItem:[browserTabs selectedTabViewItem]] != 1)
      [browserTabs selectTabViewItemAtIndex:1];
   companion_core_pref_set_last_tab(wimp->core, 1);
}

/* NSTabView delegate: the second tab is the file browser. */
- (void)tabView:(NSTabView*)tv didSelectTabViewItem:(NSTabViewItem*)item
{
   NSInteger idx = [tv indexOfTabViewItem:item];
   if (idx == 1)
   {
      if (!browseMode)
         [self browseFiles:nil];
   }
   else if (browseMode)
   {
      browseMode = NO;
      [self browserColumns:NO];
      [entries setHighlightedTableColumn:nil];
      {
         NSUInteger k;
         for (k = 0; k < [[entries tableColumns] count]; k++)
            [entries setIndicatorImage:nil inTableColumn:[[entries tableColumns] objectAtIndex:k]];
      }
      [self reloadPlaylists];
      [self rebuildRowMap];
      [entries reloadData];
      [self layoutViews];
      companion_core_pref_set_last_tab(wimp->core, 0);
   }
}

- (void)tabChanged:(id)sender { }

- (void)reloadSelectedPlaylist
{
   size_t sel = companion_core_selected_playlist(wimp->core);
   if (sel != (size_t)-1)
      companion_core_select_playlist(wimp->core, sel);
}

- (void)deleteEntry:(id)sender
{
   NSInteger row;
   size_t sel;
   NSAlert *alert;

   if (!wimp)
      return;
   row = [self entryForRow:[self actionRowIn:entries]];
   sel = companion_core_selected_playlist(wimp->core);
   if (row < 0 || sel == (size_t)-1)
      return;

   alert = [[NSAlert alloc] init];
   [alert setMessageText:@"Delete this playlist entry?"];
   [alert addButtonWithTitle:@"Delete"];
   [alert addButtonWithTitle:@"Cancel"];
   if ([alert runModal] == NSAlertFirstButtonReturn)
   {
      /* The entry's own file and its index there (differ from the
       * selected slot / aggregate row under All Playlists). */
      const char *pl = companion_core_entry_playlist_path(wimp->core, (size_t)row);
      if (pl && companion_core_playlist_delete_entry(wimp->core, pl,
               companion_core_entry_index_in_playlist(wimp->core, (size_t)row)))
         [self reloadSelectedPlaylist];
   }
   RELEASE(alert);
}

- (void)associateCore:(id)sender
{
   NSInteger row, tag;
   const char *core_path = NULL;

   if (!wimp)
      return;
   /* The playlist the menu was opened on, not necessarily the loaded one. */
   row = [self actionRowIn:playlists];
   if (row < 0)
      return;
   tag = [(NSMenuItem*)sender tag];
   if (tag >= 0)
      core_path = companion_core_installed_core_path(wimp->core, (size_t)tag);

   companion_core_playlist_set_default_core(wimp->core,
         companion_core_playlist_path(wimp->core, (size_t)row), core_path);
}

- (void)startCore:(id)sender
{
   if (wimp && !companion_core_start_core(wimp->core))
      [self setStatus:"Failed to start the core."];
}

- (void)refreshInfo
{
   if (!wimp || !dock.shown[COMPANION_DOCK_CORE_INFO])
      return;
   string_list_free(infoKeys);
   string_list_free(infoValues);
   infoKeys   = string_list_new();
   infoValues = string_list_new();
   strlcpy(infoCore, [self popupCorePath], sizeof(infoCore));
   if (infoKeys && infoValues)
      companion_core_core_info_rows(infoCore, infoKeys, infoValues);
   [infoTable reloadData];
}

/* Called from the iterate hook: a short strcmp per frame while shown. */
- (void)infoFollowCore
{
   if (wimp && strcmp(infoCore, [self popupCorePath]))
   {
      if (dock.shown[COMPANION_DOCK_CORE_INFO])
         [self refreshInfo];
      else
         strlcpy(infoCore, [self popupCorePath], sizeof(infoCore));
      [self statusDefault];
   }
}

/* Boxart pane: from the engine cache at once, else an urgent request
 * that lands in -thumbDone:. Cleared meanwhile; never decodes on the UI
 * thread. */
/* The repository subdirectory thumbnail pane @t shows. */
static const char *cc_thumb_subdir(int t)
{
   switch (t)
   {
      case 1:  return COMPANION_THUMB_TITLE;
      case 2:  return COMPANION_THUMB_SCREENSHOT;
      case 3:  return COMPANION_THUMB_LOGO;
      default: return COMPANION_THUMB_BOXART;
   }
}

/* Every thumbnail pane on screen shows the selected entry's image of
 * its type (a browser selection previews an image file in each), from
 * the engine cache at once or through an urgent request. Never
 * decodes on the UI thread. */
- (void)refreshBoxart
{
   [self refreshBoxartKeeping:NO];
}

/* @keep: a pane still showing the same entry's same file is left as
 * it is, image and animation. */
- (void)refreshBoxartKeeping:(BOOL)keep
{
   NSInteger row = -1, ent = -1;
   char path[PATH_MAX_LENGTH];
   char db_name[NAME_MAX_LENGTH];
   const struct playlist_entry *e = NULL;
   const char *fp = NULL;
   int t;

   if (thumbs && !keep)
      companion_thumbs_animate_stop(thumbs); /* the old selection's animation */
   if (browseMode)
   {
      /* Qt previews an image file selected in the browser. */
      NSInteger bi = [self entryForRow:[entries selectedRow]];
      fp = bi >= 0 ? companion_core_browse_path(wimp->core, (size_t)bi) : NULL;
      if (fp && (companion_core_browse_is_dir(wimp->core, (size_t)bi)
            || image_texture_get_type(fp) == IMAGE_TYPE_NONE))
         fp = NULL;
      if (fp)
         ent = CC_BROWSE_ID | bi;
   }
   else
   {
      row = iconView ? [grid selectedRow] : [self entryForRow:[entries selectedRow]];
      if (row >= 0 && (e = companion_core_entry(wimp->core, (size_t)row)))
      {
         ent = row;
         companion_core_entry_thumbnail_system(wimp->core, (size_t)row,
               db_name, sizeof(db_name));
      }
   }
   for (t = 0; t < 4; t++)
   {
      const uint32_t *bits;
      NSSize sz;
      unsigned dims;
      if (!boxart[t] || [boxart[t] isHidden] || ![boxart[t] window])
         continue;
      path[0] = '\0';
      if (ent >= 0 && thumbs)
      {
         if (fp)
            strlcpy(path, fp, sizeof(path));
         else if (!companion_core_thumbnail_path(wimp->core, db_name, cc_thumb_subdir(t),
                  !string_is_empty(e->label) ? e->label : path_basename(e->path),
                  e->path, path, sizeof(path)))
            path[0] = '\0';
      }
      if (     keep && boxartImage[t] && boxartEntry[t] == ent
            && string_is_equal(path, boxartPath[t]))
         continue;
      [boxart[t] setImage:nil];
      RELEASE(boxartRep[t]);
      RELEASE(boxartImage[t]);
      boxartRep[t] = nil; boxartImage[t] = nil; boxartDims[t] = 0;
      boxartEntry[t] = ent;
      strlcpy(boxartPath[t], path, sizeof(boxartPath[t]));
      if (!*path)
         continue;
      sz = [boxart[t] bounds].size;
      if ((int)sz.width < 5 || (int)sz.height < 5)
         continue;
      dims = VIDEO_SCALE_PACK((int)sz.width - 4, (int)sz.height - 4);
      bits = companion_thumbs_get(thumbs, path, dims);
      if (bits)
         [self boxartBlit:t bits:bits dims:dims];
      else
         companion_thumbs_request(thumbs, path, dims, CC_TAG_MAKE(ent, t), true, 0x00000000u);
      /* Like RetroArch's File Browser: an animated file plays in the
       * pane (frames arrive in -thumbDone: with the pane's tag). */
      companion_thumbs_animate(thumbs, path, dims, CC_TAG_MAKE(ent, t), 0x00000000u);
   }
}

- (void)toggleBoxart:(id)sender
{
   [self showPane:COMPANION_DOCK_BOXART shown:!dock.shown[COMPANION_DOCK_BOXART]];
}

- (void)toggleInfo:(id)sender
{
   [self showPane:COMPANION_DOCK_CORE_INFO shown:!dock.shown[COMPANION_DOCK_CORE_INFO]];
}

- (void)showClosedDock:(id)sender
{
   NSInteger p = [sender tag];
   if (p >= 0 && p < COMPANION_DOCK_COUNT)
      [self showPane:(int)p shown:YES];
}

- (void)viewList:(id)sender  { [self setIconView:NO]; }
- (void)viewIcons:(id)sender { [self setIconView:YES]; }

- (void)toggleLog:(id)sender
{
   [self showPane:COMPANION_DOCK_LOG shown:!dock.shown[COMPANION_DOCK_LOG]];
}

/* Append a log line; trim the oldest half once the text passes 256 KiB
 * so appends stay proportional to the line, not to the buffer. */
- (void)appendLog:(const char*)msg
{
   NSTextStorage *storage;
   NSUInteger len;
   if (!logView || !msg)
      return;

   storage = [logView textStorage];
   len     = [storage length];
   if (len > 256 * 1024)
   {
      [storage deleteCharactersInRange:NSMakeRange(0, len / 2)];
      len = [storage length];
   }
   [logView replaceCharactersInRange:NSMakeRange(len, 0)
      withString:BOXSTRING(msg)];
   if (dock.shown[COMPANION_DOCK_LOG])
      [logView scrollRangeToVisible:NSMakeRange([storage length], 0)];
}

/* Same shape as the platform driver's open panel (ui_cocoa.m): the
 * 10.6+ URL API when present, else the 10.4 selectors through
 * objc_msgSend so a modern SDK does not see the removed declarations. */
/* Shared companion settings (retroarch.cfg), applied at startup. */
- (void)applySharedSettings
{
   unsigned z;
   if (!wimp)
      return;
   thumbSubdir = companion_core_pref_thumbnail_subdir(wimp->core);
   if (thumbPopup)
      [thumbPopup selectItemAtIndex:(NSInteger)companion_core_pref_thumbnail_type(wimp->core)];
   z = companion_core_pref_icon_view_zoom(wimp->core);
   if (zoomSlider)
      [zoomSlider setDoubleValue:(double)z];
   if (grid)
      [grid setThumbEdge:64.0 + (CGFloat)z * 256.0 / 100.0];
   if (companion_core_pref_icon_view(wimp->core))
      [self setIconView:YES];
   if (companion_core_pref_last_tab(wimp->core) == 1)
      [self browseFiles:nil];
   /* The dock layout the rows describe (or Qt's default), laid out. */
   [self dockLoad];
   [self layoutViews];
}

/* --- Qt-layout actions -------------------------------------------------- */

- (void)statusDefault
{
   char buf[NAME_MAX_LENGTH + 32];
   const char *core = wimp ? companion_core_current_core_name(wimp->core) : NULL;
   snprintf(buf, sizeof(buf), "%s - %s", PACKAGE_VERSION,
         (core && *core) ? core : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE));
   [self setStatus:buf];
}

/* Launch-with popup: the running / entry's / playlist-default cores for
 * @entryRow, then "Ask" and "Load Core..."; a parallel path per row. */
- (void)fillCorePopup:(NSInteger)entryRow
{
   companion_launch_option_t opts[6];
   size_t i, n = 0;
   const struct playlist_entry *e = NULL;
   char pl_name[NAME_MAX_LENGTH];
   char label[64];
   if (!wimp || !corePopup)
      return;
   [corePopup removeAllItems];
   [corePaths removeAllObjects];
   pl_name[0] = '\0';
   if (entryRow >= 0 && !browseMode)
      e = companion_core_entry(wimp->core, (size_t)entryRow);
   if (e && e->db_name)
   {
      strlcpy(pl_name, e->db_name, sizeof(pl_name));
      path_remove_extension(pl_name);
   }
   n = companion_core_launch_options(wimp->core,
         e ? e->core_path : NULL, e ? e->core_name : NULL, pl_name,
         companion_core_pref_suggest_loaded_core_first(wimp->core),
         opts, sizeof(opts) / sizeof(opts[0]));
   for (i = 0; i < n; i++)
   {
      [corePopup addItemWithTitle:BOXSTRING(opts[i].name)];
      [[corePopup lastItem] setTag:(NSInteger)opts[i].selection];
      [corePaths addObject:BOXSTRING(opts[i].path)];
   }
   [corePopup addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_SELECTION_ASK))];
   [[corePopup lastItem] setTag:COMPANION_LAUNCH_ASK];
   [corePaths addObject:@""];
   snprintf(label, sizeof(label), "%s...", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE));
   [corePopup addItemWithTitle:BOXSTRING(label)];
   [[corePopup lastItem] setTag:COMPANION_LAUNCH_LOAD_CORE];
   [corePaths addObject:@""];
   [corePopup selectItemAtIndex:0];
   coreLastIndex = 0;
}

/* Core the popup names, or the running core's path. */
- (const char*)popupCorePath
{
   NSInteger idx = corePopup ? [corePopup indexOfSelectedItem] : -1;
   if (idx >= 0 && (NSUInteger)idx < [corePaths count])
   {
      NSInteger tag = [[corePopup itemAtIndex:idx] tag];
      NSString *pth = [corePaths objectAtIndex:(NSUInteger)idx];
      if ((tag == COMPANION_LAUNCH_CURRENT || tag == COMPANION_LAUNCH_PLAYLIST_SAVED
               || tag == COMPANION_LAUNCH_PLAYLIST_DEFAULT) && [pth length])
         return [pth UTF8String];
   }
   return wimp ? companion_core_current_core_path(wimp->core) : "";
}

/* "Load Core..." is an action, not a pick: it opens the Load Core
 * window, as in Qt, and the popup goes back to its last pick when that
 * window is dismissed (-coresDismiss). */
- (void)corePopupChanged:(id)sender
{
   NSInteger idx = corePopup ? [corePopup indexOfSelectedItem] : -1;
   if (idx >= 0 && [[corePopup itemAtIndex:idx] tag] == COMPANION_LAUNCH_LOAD_CORE)
   {
      [self showCoresForContent:NULL];
      return;
   }
   coreLastIndex = idx;
   [self refreshInfo];
}

/* Every way out of the Load Core window (Load, Cancel, the close box)
 * comes through here. */
- (void)coresDismiss
{
   NSInteger idx;
   if (coresWindow && [coresWindow isVisible])
      [coresWindow orderOut:nil];
   idx = corePopup ? [corePopup indexOfSelectedItem] : -1;
   if (     idx >= 0 && coreLastIndex >= 0
         && coreLastIndex < [corePopup numberOfItems]
         && [[corePopup itemAtIndex:idx] tag] == COMPANION_LAUNCH_LOAD_CORE)
   {
      [corePopup selectItemAtIndex:coreLastIndex];
      [self refreshInfo];
   }
}

/* Run with the popup's choice (Qt's Run button). */
- (void)runWithPopup:(id)sender
{
   NSInteger row, idx, tag;
   const struct playlist_entry *e;
   if (!wimp)
      return;
   row = iconView ? [grid selectedRow] : [entries selectedRow];
   if (browseMode || row < 0)
   {
      [self runSelected:sender];
      return;
   }
   e = companion_core_entry(wimp->core, (size_t)row);
   if (!e)
      return;
   idx = [corePopup indexOfSelectedItem];
   tag = idx >= 0 ? [[corePopup itemAtIndex:idx] tag] : COMPANION_LAUNCH_ASK;
   switch (tag)
   {
      case COMPANION_LAUNCH_CURRENT:
      case COMPANION_LAUNCH_PLAYLIST_SAVED:
      case COMPANION_LAUNCH_PLAYLIST_DEFAULT:
         if (companion_core_request_load_content(wimp->core,
                  [[corePaths objectAtIndex:(NSUInteger)idx] UTF8String],
                  e->path, e->label, e->db_name, e->crc32))
            [self hideAndFocusRetroArch];
         else
            [self setStatus:"Failed to load the content."];
         return;
      case COMPANION_LAUNCH_LOAD_CORE:
         [self showCoresForContent:NULL];
         return;
      default:
         [self showCoresForContent:e->path];
         return;
   }
}

- (void)zoomChanged:(id)sender
{
   unsigned z = (unsigned)[zoomSlider doubleValue];
   companion_core_pref_set_icon_view_zoom(wimp->core, z);
   if (grid)
   {
      [grid setThumbEdge:64.0 + (CGFloat)z * 256.0 / 100.0];
      [grid setCount:(NSInteger)companion_core_entry_count(wimp->core)];
   }
   thumbGen++;
   if (thumbs)
      companion_thumbs_cancel(thumbs);
   visFirst = visLast = -1;
}

- (void)thumbTypeChanged:(id)sender
{
   unsigned t = (unsigned)[thumbPopup indexOfSelectedItem];
   companion_core_pref_set_thumbnail_type(wimp->core, t);
   thumbSubdir = companion_core_pref_thumbnail_subdir(wimp->core);
   /* redraw the grid at the new type: images come back from the engine
    * (cached per path, so a type already seen is instant) */
   if (grid)
   {
      [grid setCount:(NSInteger)companion_core_entry_count(wimp->core)];
   }
   thumbGen++;
   if (thumbs)
      companion_thumbs_cancel(thumbs);
   if (thumbNone && thumbNoneCount > 0)
      memset(thumbNone, 0, (size_t)thumbNoneCount);
   visFirst = visLast = -1;
}

- (void)viewChanged:(id)sender
{
   [self setIconView:[viewPopup indexOfSelectedItem] == 1];
}

- (void)clearSearch:(id)sender
{
   [searchField setStringValue:@""];
   filter[0] = '\0';
   [self rebuildRowMap];
   [entries reloadData];
}

- (void)focusSearch:(id)sender { [window makeFirstResponder:searchField]; }

/* Search: NSTextField's delegate hook for edits; filters the entry list
 * the way Qt's proxy model does (case-insensitive substring). Applied
 * at draw time for the table; the aggregate stays untouched. */
- (void)controlTextDidChange:(NSNotification*)note
{
   /* the Cheats window's boxes: its filter, and the value of a search */
   if (chtWindow && [note object] == chtFilter)
   {
      [self chtFill];
      return;
   }
   if (chtWindow && [note object] == chtValue)
   {
      [self chtSearchLabels];
      return;
   }
   if ([note object] == searchField)
   {
      const char *raw = [[searchField stringValue] UTF8String];
      size_t k;
      for (k = 0; raw && raw[k] && k < sizeof(filter) - 1; k++)
         filter[k] = (char)tolower((unsigned char)raw[k]);
      filter[k] = '\0';
      [self rebuildRowMap];
      [entries reloadData];
   }
}

- (void)searchChanged:(id)sender { }

/* Qt's Stop button and File > Unload Core: the same thing. */
- (void)stopContent:(id)sender
{
   if (!wimp)
      return;
   companion_core_unload_core(wimp->core);
   [self fillCorePopup:-1];
   [self refreshInfo];
}

- (void)unloadCore:(id)sender
{
   [self stopContent:sender];
}

- (void)quitRetroArch:(id)sender
{
   if (wimp)
      companion_core_event_command(wimp->core, CMD_EVENT_QUIT);
}

- (void)aboutRetroArch:(id)sender
{
   NSAlert *a = [[[NSAlert alloc] init] autorelease_compat];
   [a setMessageText:@"RetroArch"];
   [a setInformativeText:[NSString stringWithFormat:@"%s %s\n%s",
      msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_ABOUT), PACKAGE_VERSION,
      "www.libretro.com"]];
   [a runModal];
}

/* --- Qt's rename / add files / drops ------------------------------------- */

/* Rename the selected playlist: a sheet with a text field; the core
 * moves the file and refreshes the list (special playlists refused). */
/* Hide the selected playlist: the core drops it from the listing. */
/* Qt's "Hidden Playlists" submenu. The hidden set only changes when the
 * listing does, so it is rebuilt there rather than from a menu
 * delegate (which is also one less thing to go wrong while the menu is
 * being tracked). */
- (void)rebuildHiddenMenu
{
   size_t i, n;
   if (!hiddenMenu || !wimp)
      return;
   while ([hiddenMenu numberOfItems] > 0)
      [hiddenMenu removeItemAtIndex:0];
   n = companion_core_hidden_count(wimp->core);
   for (i = 0; i < n; i++)
   {
      const char *nm = companion_core_hidden_name(wimp->core, i);
      NSMenuItem *it = [hiddenMenu addItemWithTitle:BOXSTRING(nm ? nm : "")
         action:@selector(unhidePlaylist:) keyEquivalent:@""];
      [it setTarget:self];
      [it setTag:(NSInteger)i];
   }
   if (!n)
      [[hiddenMenu addItemWithTitle:@"(none)" action:NULL keyEquivalent:@""] setEnabled:NO];
}

- (void)hidePlaylist:(id)sender
{
   NSInteger row = [playlists selectedRow];
   const char *p;
   if (!wimp || browseMode || row < 0)
      return;
   p = companion_core_playlist_path(wimp->core, (size_t)row);
   if (!p || string_is_equal(p, COMPANION_ALL_PLAYLISTS_TOKEN))
      return;
   companion_core_playlist_set_hidden(wimp->core, p, true);
   companion_core_refresh_playlists(wimp->core);
}


- (void)unhidePlaylist:(id)sender
{
   const char *p;
   if (!wimp)
      return;
   p = companion_core_hidden_path(wimp->core, (size_t)[sender tag]);
   if (!p)
      return;
   companion_core_playlist_set_hidden(wimp->core, p, false);
   companion_core_refresh_playlists(wimp->core);
}

/* Qt's New Playlist...: a sheet for the name, then an empty .lpl. */
- (void)newPlaylist:(id)sender
{
   NSAlert *a = [[[NSAlert alloc] init] autorelease_compat];
   NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)] autorelease_compat];
   if (!wimp || browseMode)
      return;
   [a setMessageText:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NEW_PLAYLIST))];
   [a addButtonWithTitle:@"OK"];
   [a addButtonWithTitle:@"Cancel"];
   [field setStringValue:@"New Playlist"];
   if ([a respondsToSelector:@selector(setAccessoryView:)])
      [a performSelector:@selector(setAccessoryView:) withObject:field];
   if ([a runModal] != NSAlertFirstButtonReturn)
      return;
   [self createPlaylistNamed:[[field stringValue] UTF8String]];
}

/* The creation itself (the harness calls this without the sheet). */
- (BOOL)createPlaylistNamed:(const char*)name
{
   if (!wimp || !name || !*name)
      return NO;
   if (!companion_core_playlist_new(wimp->core, name, NULL, 0))
   {
      [self setStatus:"Could not create the playlist"];
      return NO;
   }
   return YES;
}

/* Qt's Delete Playlist...: confirmed, then the file goes. */
- (void)deletePlaylist:(id)sender
{
   NSInteger row = [playlists selectedRow];
   const char *p;
   NSAlert *a;
   if (!wimp || browseMode || row < 0)
      return;
   p = companion_core_playlist_path(wimp->core, (size_t)row);
   if (!p || string_is_equal(p, COMPANION_ALL_PLAYLISTS_TOKEN))
      return;
   a = [[[NSAlert alloc] init] autorelease_compat];
   [a setMessageText:[NSString stringWithFormat:@"Delete \"%s\"?",
      companion_core_playlist_name(wimp->core, (size_t)row)]];
   [a addButtonWithTitle:@"Delete"];
   [a addButtonWithTitle:@"Cancel"];
   if ([a runModal] != NSAlertFirstButtonReturn)
      return;
   [self deletePlaylistAtPath:p];
}

- (BOOL)deletePlaylistAtPath:(const char*)path
{
   if (!wimp || !companion_core_playlist_delete(wimp->core, path))
   {
      [self setStatus:"Could not delete the playlist"];
      return NO;
   }
   return YES;
}

- (void)renamePlaylist:(id)sender
{
   NSInteger row = [playlists selectedRow];
   const char *path;
   NSAlert *a;
   NSTextField *field;
   char name[NAME_MAX_LENGTH];
   if (!wimp || browseMode || row < 0)
      return;
   path = companion_core_playlist_path(wimp->core, (size_t)row);
   if (!path || string_is_equal(path, COMPANION_ALL_PLAYLISTS_TOKEN))
      return;
   fill_pathname(name, path_basename(path), "", sizeof(name));
   a = [[[NSAlert alloc] init] autorelease_compat];
   [a setMessageText:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RENAME_PLAYLIST))];
   [a addButtonWithTitle:@"OK"];
   [a addButtonWithTitle:@"Cancel"];
   field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)] autorelease_compat];
   [field setStringValue:BOXSTRING(name)];
   /* 10.5+ (and not GNUstep): the field sits in the alert */
   if ([a respondsToSelector:@selector(setAccessoryView:)])
      [a performSelector:@selector(setAccessoryView:) withObject:field];
   if ([a runModal] != NSAlertFirstButtonReturn)
      return;
   [self renamePlaylistAtRow:row to:[[field stringValue] UTF8String]];
}

/* The rename itself (the harness calls this without the sheet). */
- (BOOL)renamePlaylistAtRow:(NSInteger)row to:(const char*)newName
{
   const char *path;
   if (!wimp || row < 0 || !newName || !*newName)
      return NO;
   path = companion_core_playlist_path(wimp->core, (size_t)row);
   if (!path)
      return NO;
   if (!companion_core_playlist_rename(wimp->core, path, newName, NULL, 0))
   {
      [self setStatus:"Could not rename the playlist"];
      return NO;
   }
   return YES;   /* on_playlists_changed reloads the list */
}

/* Add @paths (files or directories) to the selected playlist. */
- (size_t)addPaths:(NSArray*)paths
{
   const char *pl = wimp ? companion_core_selected_playlist_path(wimp->core) : NULL;
   const char **cp;
   NSUInteger i, n = [paths count];
   size_t added;
   char msg[96];
   if (!pl || browseMode || !n)
      return 0;
   cp = (const char**)malloc(n * sizeof(char*));
   if (!cp)
      return 0;
   for (i = 0; i < n; i++)
      cp[i] = [[paths objectAtIndex:i] UTF8String];
   added = companion_core_playlist_add_files(wimp->core, pl, cp, (size_t)n, NULL, NULL);
   free((void*)cp);
   snprintf(msg, sizeof(msg), "%u file(s) added", (unsigned)added);
   [self setStatus:msg];
   return added;
}

- (void)addFiles:(id)sender
{
   NSOpenPanel *panel = [NSOpenPanel openPanel];
   [panel setCanChooseDirectories:YES];
   [panel setCanChooseFiles:YES];
   [panel setAllowsMultipleSelection:YES];
   [panel setTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FILES))];
   if ([panel runModal] != 1)
      return;
   {
      NSArray *urls = [panel performSelector:@selector(URLs)];
      NSMutableArray *paths = [NSMutableArray array];
      NSUInteger i;
      for (i = 0; i < [urls count]; i++)
         [paths addObject:[[urls objectAtIndex:i] path]];
      [self addPaths:paths];
   }
}

/* An image dropped on the boxart pane: the selected entry's thumbnail
 * of the pane's type (Qt's changeThumbnail), then shown again. */
- (BOOL)installThumbnailFromPath:(const char*)imagePath pane:(int)pane
{
   NSInteger row;
   const struct playlist_entry *e;
   char db_name[NAME_MAX_LENGTH], out[PATH_MAX_LENGTH];
   if (!wimp || browseMode || !imagePath || image_texture_get_type(imagePath) == IMAGE_TYPE_NONE)
      return NO;
   row = iconView ? [grid selectedRow] : [self entryForRow:[entries selectedRow]];
   if (row < 0 || !(e = companion_core_entry(wimp->core, (size_t)row)))
      return NO;
   companion_core_entry_thumbnail_system(wimp->core, (size_t)row,
         db_name, sizeof(db_name));
   if (!companion_core_thumbnail_install(wimp->core, db_name,
            cc_thumb_subdir(pane),
            !string_is_empty(e->label) ? e->label : path_basename(e->path),
            e->path, imagePath, out, sizeof(out)))
   {
      [self setStatus:"Could not save the thumbnail"];
      return NO;
   }
   if (thumbs)
      companion_thumbs_forget(thumbs, out);   /* the file changed on disk */
   boxartEntry[pane] = -1;
   [self refreshBoxart];
   thumbGen++;
   if (thumbNone && thumbNoneCount > 0)
      memset(thumbNone, 0, (size_t)thumbNoneCount);
   visFirst = visLast = -1;
   [self setStatus:"Thumbnail updated"];
   return YES;
}

/* NSTableView drop support (files onto the entries table). */
- (NSDragOperation)tableView:(NSTableView*)tv validateDrop:(id)info
      proposedRow:(NSInteger)row proposedDropOperation:(NSTableViewDropOperation)op
{
   (void)op; (void)info;
   if (tv == chtTable)
   {
      /* a cheat dragged between two others */
      [tv setDropRow:row dropOperation:NSTableViewDropAbove];
      return chtDragRow >= 0 ? NSDragOperationMove : NSDragOperationNone;
   }
   return (tv == entries && !browseMode) ? NSDragOperationCopy : NSDragOperationNone;
}

- (BOOL)tableView:(NSTableView*)tv acceptDrop:(id)info row:(NSInteger)row
      dropOperation:(NSTableViewDropOperation)op
{
   NSArray *files;
   (void)op;
   if (tv == chtTable)
   {
      NSInteger from = chtDragRow;
      NSInteger to   = row > from ? row - 1 : row;
      chtDragRow     = -1;
      if (from < 0 || (size_t)from >= chtShownN || to < 0 || (size_t)to >= chtShownN)
         return NO;
      return [self chtMoveFrom:(NSInteger)chtShown[from] to:(NSInteger)chtShown[to]];
   }
   if (tv != entries || browseMode)
      return NO;
   files = [[info draggingPasteboard] propertyListForType:companion_filenames_type()];
   return [self addPaths:files] > 0;
}

/* --- Core Options / Shader Parameters windows (Qt's dialogs) ---------- */

/* A window holding one table with the given columns and a row of
 * buttons; the table's data source and delegate are the controller. */
- (NSWindow*)makeTableWindow:(const char*)title columns:(NSArray*)titles
      ids:(NSArray*)ids widths:(NSArray*)widths table:(NSTableView**)tableOut
      buttons:(NSArray*)buttonTitles actions:(NSArray*)actions
{
   NSRect fr = NSMakeRect(0, 0, 600, 420);
   NSWindow *win = [[RACompanionCycleWindow alloc] initWithContentRect:fr
      styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable)
      backing:NSBackingStoreBuffered defer:NO];
   NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(0, 40, 600, 380)] autorelease_compat];
   NSTableView *tv  = [[[NSTableView alloc] initWithFrame:[[sv contentView] bounds]] autorelease_compat];
   NSUInteger i;
   CGFloat x = 8;
   ((RACompanionCycleWindow*)win)->owner = self;
   [win setTitle:BOXSTRING(title)];
   [win setReleasedWhenClosed:NO];
   for (i = 0; i < [titles count]; i++)
   {
      NSTableColumn *c = [[[NSTableColumn alloc] initWithIdentifier:[ids objectAtIndex:i]] autorelease_compat];
      [[c headerCell] setStringValue:[titles objectAtIndex:i]];
      [c setWidth:[[widths objectAtIndex:i] doubleValue]];
      [tv addTableColumn:c];
   }
   [tv setDataSource:self];
   [tv setDelegate:self];
   [tv setAllowsMultipleSelection:NO];
   [tv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
   [sv setDocumentView:tv];
   [sv setHasVerticalScroller:YES];
   [sv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
   [[win contentView] addSubview:sv];
   for (i = 0; i < [buttonTitles count]; i++)
   {
      NSButton *b = [self makeButton:[[buttonTitles objectAtIndex:i] UTF8String]
         action:NSSelectorFromString([actions objectAtIndex:i])];
      [b setFrame:NSMakeRect(x, 8, 100, 24)];
      [b setAutoresizingMask:NSViewMaxXMargin | NSViewMaxYMargin];
      [[win contentView] addSubview:b];
      x += 108;
   }
   [win center];
   *tableOut = RETAIN_COMPAT(tv);
   [self performSelector:@selector(applyTheme) withObject:nil afterDelay:0];
   return win;
}

/* --- Cheats window (Qt's Cheats) ----------------------------------------
 *
 * The same Cheats page as Qt's, over companion_cheats.h: a table of the
 * cheats the filter lets through (the first column the cheat's switch),
 * dragged or moved with Up and Down; Edit opens the fields of a cheat in a
 * window of its own; the search button turns the window to the cheat
 * search and back. The state and every action are the shared code's;
 * this only draws them. */

#define CHT_MAX_MATCHES 1000
static NSString *const cc_cht_row_type = @"org.libretro.retroarch.cheat-row";

/* The window's views of each page, by the order they are laid out */
- (void)chtPage:(BOOL)search
{
   NSUInteger i;
   NSView *lists[] = { chtManage, chtApply, chtAutoLoad, chtAutoToggle,
      chtFilterLabel, chtFilter, chtClear, chtListScroll, chtEdit, chtReset,
      chtUp, chtDown };
   NSView *finds[] = { chtMatchScroll, chtRun, chtAdd, chtSearchReset,
      chtCount, chtCmpTitle, chtSizeTitle, chtBigEndian, chtHex,
      chtValueLabel, chtValue };
   chtSearchPage = search;
   for (i = 0; i < sizeof(lists) / sizeof(lists[0]); i++)
      [lists[i] setHidden:search];
   for (i = 0; i < sizeof(finds) / sizeof(finds[0]); i++)
      [finds[i] setHidden:!search];
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      [chtCmp[i] setHidden:!search];
   for (i = 0; i < 6; i++)
      [chtSize[i] setHidden:!search];
   [chtSearchButton setTitle:BOXSTRING(msg_hash_to_str(search
            ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
            : MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT))];
}

/* The views in place, from the top (Cocoa counts from the bottom) */
- (void)chtLayout
{
   NSRect b;
   CGFloat W, H, m = 8.0, bh = CC_CTRL_H, x, y, half, rx, rw, gy;
   NSUInteger i;
   if (!chtWindow)
      return;
   b = [[chtWindow contentView] bounds];
   W = b.size.width;
   H = b.size.height;
#define CHT_TOP(top, h) (H - (top) - (h))
   [chtManage setFrame:NSMakeRect(m, CHT_TOP(m, bh), 90.0, bh)];
   [chtApply setFrame:NSMakeRect(m + 96.0, CHT_TOP(m, bh), 130.0, bh)];
   [chtSearchButton setFrame:NSMakeRect(W - m - 210.0, CHT_TOP(m, bh), 210.0, bh)];
   /* the current cheat: after the buttons of the list page, first on the search's */
   x = chtSearchPage ? m : m + 234.0;
   [chtFile setFrame:NSMakeRect(x, CHT_TOP(m + 3.0, CC_LABEL_H),
         W - m - 210.0 - 8.0 - x > 60.0 ? W - m - 210.0 - 8.0 - x : 60.0, CC_LABEL_H)];
   y = m + bh + m;

   /* the list page */
   [chtAutoLoad setFrame:NSMakeRect(m, CHT_TOP(y, 20.0), W - 2 * m, 20.0)];
   y += 22.0;
   [chtAutoToggle setFrame:NSMakeRect(m, CHT_TOP(y, 20.0), W - 2 * m, 20.0)];
   y += 26.0;
   [chtFilterLabel setFrame:NSMakeRect(m, CHT_TOP(y + 3.0, CC_LABEL_H), 50.0, CC_LABEL_H)];
   [chtFilter setFrame:NSMakeRect(m + 54.0, CHT_TOP(y, 22.0), W - 2 * m - 54.0 - 70.0, 22.0)];
   [chtClear setFrame:NSMakeRect(W - m - 64.0, CHT_TOP(y, 22.0), 64.0, 22.0)];
   y += 28.0;
   [chtListScroll setFrame:NSMakeRect(0, bh + 2 * m, W, H - y - bh - 2 * m)];
   [chtEdit setFrame:NSMakeRect(m, m, 70.0, bh)];
   [chtReset setFrame:NSMakeRect(m + 76.0, m, 70.0, bh)];
   [chtUp setFrame:NSMakeRect(m + 152.0, m, 60.0, bh)];
   [chtDown setFrame:NSMakeRect(m + 218.0, m, 60.0, bh)];

   /* the search page: the table has the left half, the rest the right */
   y    = m + bh + m;
   half = floor(W / 2.0);
   [chtMatchScroll setFrame:NSMakeRect(m, 2 * m + CC_LABEL_H, half - 2 * m,
         H - y - 2 * m - CC_LABEL_H)];
   [chtCount setFrame:NSMakeRect(m, m, half - 2 * m, CC_LABEL_H)];
   rx = half + m;
   rw = W - half - 2 * m;
   [chtRun setFrame:NSMakeRect(rx, CHT_TOP(y, bh), rw, bh)];
   y += bh + 4.0;
   [chtAdd setFrame:NSMakeRect(rx, CHT_TOP(y, bh), rw, bh)];
   y += bh + 4.0;
   [chtSearchReset setFrame:NSMakeRect(rx, CHT_TOP(y, bh), rw, bh)];
   y += bh + m;
   [chtSizeTitle setFrame:NSMakeRect(rx, CHT_TOP(y, CC_LABEL_H), rw, CC_LABEL_H)];
   y += CC_LABEL_H + 2.0;
   for (i = 0; i < 6; i++, y += 22.0)
      [chtSize[i] setFrame:NSMakeRect(rx + 8.0, CHT_TOP(y, 20.0), rw - 8.0, 20.0)];
   [chtBigEndian setFrame:NSMakeRect(rx + 8.0, CHT_TOP(y, 20.0), rw - 8.0, 20.0)];
   y += 22.0;
   [chtHex setFrame:NSMakeRect(rx + 8.0, CHT_TOP(y, 20.0), rw - 8.0, 20.0)];
   y += 22.0 + m;
   [chtCmpTitle setFrame:NSMakeRect(rx, CHT_TOP(y, CC_LABEL_H), rw, CC_LABEL_H)];
   y += CC_LABEL_H + 2.0;
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++, y += 22.0)
      [chtCmp[i] setFrame:NSMakeRect(rx + 8.0, CHT_TOP(y, 20.0), rw - 8.0, 20.0)];
   y += m;
   gy = y;
   [chtValueLabel setFrame:NSMakeRect(rx, CHT_TOP(gy + 3.0, CC_LABEL_H), 100.0, CC_LABEL_H)];
   [chtValue setFrame:NSMakeRect(rx + 104.0, CHT_TOP(gy, 22.0),
         rw > 110.0 ? rw - 104.0 : 20.0, 22.0)];
#undef CHT_TOP
}

/* The cheat the selected row is, -1 for none */
- (NSInteger)chtSelectedCheat
{
   NSInteger row = [chtTable selectedRow];
   if (row < 0 || (size_t)row >= chtShownN)
      return -1;
   return (NSInteger)chtShown[row];
}

/* The rows the filter lets through, the switches, the current cheat */
- (void)chtFill
{
   size_t n = companion_cheats_count();
   NSString *ftext;
   if (!chtWindow)
      return;
   ftext = [chtFilter stringValue];
   free(chtShown);
   chtShown  = (unsigned*)malloc((n ? n : 1) * sizeof(unsigned));
   chtShownN = chtShown ? companion_cheats_filter(
         [ftext UTF8String], chtShown, n ? n : 1) : 0;
   [chtTable reloadData];
   [chtFile setStringValue:[NSString stringWithFormat:@"%@ %@",
         BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURRENT)),
         BOXSTRING(companion_cheats_file())]];
   [chtAutoLoad setState:companion_cheats_apply_after_load()
      ? NSControlStateValueOn : NSControlStateValueOff];
   [chtAutoToggle setState:companion_cheats_apply_after_toggle()
      ? NSControlStateValueOn : NSControlStateValueOff];
   /* a row moved in a filtered list has no place to land */
   [chtUp setEnabled:[ftext length] == 0];
   [chtDown setEnabled:[ftext length] == 0];
}

- (id)chtValueForTable:(NSTableView*)tv column:(NSString*)cid row:(NSInteger)row
{
   char buf[96];
   if (tv == chtTable)
   {
      size_t idx;
      if ((size_t)row >= chtShownN)
         return @"";
      idx = chtShown[row];
      if ([cid isEqualToString:@"on"])
         return [NSNumber numberWithBool:companion_cheats_enabled(idx) ? YES : NO];
      if ([cid isEqualToString:@"addr"])
      {
         companion_cheats_location(idx, buf, sizeof(buf));
         return BOXSTRING(buf);
      }
      return BOXSTRING(companion_cheats_desc(idx));
   }
   if ((size_t)row >= chtMatchN)
      return @"";
   if ([cid isEqualToString:@"maddr"])
      snprintf(buf, sizeof(buf), "%06X", chtMatch[row].address);
   else
      companion_cheats_format_value(buf, sizeof(buf),
            [cid isEqualToString:@"mcurr"] ? chtMatch[row].curr : chtMatch[row].prev,
            [chtHex state] == NSControlStateValueOn);
   return BOXSTRING(buf);
}

/* --- Edit: the fields of one cheat ----------------------------------------- */

- (void)chtEditorBuild
{
   NSView *content;
   NSUInteger f, rows = 0;
   NSArray *old;
   NSButton *close;
   CGFloat y, label_w = 170.0, edit_x = 186.0, edit_w = 300.0, H;
   if (!chtEditor)
      return;
   content = [chtEditor contentView];
   old     = [NSArray arrayWithArray:[content subviews]];
   for (f = 0; f < [old count]; f++)
      [(NSView*)[old objectAtIndex:f] removeFromSuperview];
   for (f = 0; f < COMPANION_CHEAT_FIELD_COUNT; f++)
      if (companion_cheats_field(chtEditIdx, (enum companion_cheat_field)f, NULL))
         rows++;
   H = 8.0 + 28.0 * rows + 44.0;
   [chtEditor setContentSize:NSMakeSize(edit_x + edit_w + 12.0, H)];
   rows = 0;
   for (f = 0; f < COMPANION_CHEAT_FIELD_COUNT; f++)
   {
      companion_cheat_field_info_t info;
      NSTextField *label;
      NSControl *ctl = nil;
      unsigned v;
      if (!companion_cheats_field(chtEditIdx, (enum companion_cheat_field)f, &info))
         continue;
      y = H - 8.0 - 28.0 * (rows + 1);
      label = [self makeLabel:msg_hash_to_str((enum msg_hash_enums)info.label)];
      [label setFrame:NSMakeRect(8.0, y + 4.0, label_w, CC_LABEL_H)];
      [content addSubview:label];
      switch (info.kind)
      {
         case COMPANION_CHEAT_KIND_TEXT:
            {
               NSTextField *t = [[[NSTextField alloc] initWithFrame:
                  NSMakeRect(edit_x, y, edit_w, 22.0)] autorelease_compat];
               [t setStringValue:BOXSTRING(companion_cheats_field_text(
                        chtEditIdx, (enum companion_cheat_field)f))];
               ctl = t;
            }
            break;
         case COMPANION_CHEAT_KIND_CHOICE:
            {
               NSPopUpButton *p = [[[NSPopUpButton alloc] initWithFrame:
                  NSMakeRect(edit_x, y, edit_w, 22.0) pullsDown:NO] autorelease_compat];
               for (v = info.min; v <= info.max; v++)
                  [p addItemWithTitle:BOXSTRING(companion_cheats_field_choice(
                           (enum companion_cheat_field)f, v))];
               [p selectItemAtIndex:(NSInteger)(companion_cheats_field_value(
                        chtEditIdx, (enum companion_cheat_field)f) - info.min)];
               ctl = p;
            }
            break;
         case COMPANION_CHEAT_KIND_NUMBER:
            {
               NSTextField *t = [[[NSTextField alloc] initWithFrame:
                  NSMakeRect(edit_x, y, edit_w, 22.0)] autorelease_compat];
               v = companion_cheats_field_value(chtEditIdx, (enum companion_cheat_field)f);
               [t setStringValue:[NSString stringWithFormat:@"%u (0x%X)", v, v]];
               ctl = t;
            }
            break;
         default:
            {
               NSButton *c = [[[NSButton alloc] initWithFrame:
                  NSMakeRect(edit_x, y, 24.0, 22.0)] autorelease_compat];
               [c setButtonType:COMPANION_BTN_SWITCH];
               [c setTitle:@""];
               [c setState:companion_cheats_field_value(chtEditIdx,
                     (enum companion_cheat_field)f) ? NSControlStateValueOn : NSControlStateValueOff];
               ctl = c;
            }
            break;
      }
      [ctl setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
      [ctl setTag:(NSInteger)f];
      [ctl setTarget:self];
      [ctl setAction:@selector(chtFieldChanged:)];
      [content addSubview:ctl];
      rows++;
   }
   close = [self makeButton:"Close" action:@selector(chtEditorClose:)];
   [close setFrame:NSMakeRect(edit_x + edit_w - 80.0, 10.0, 80.0, CC_CTRL_H)];
   [content addSubview:close];
   [chtEditor setTitle:BOXSTRING(companion_cheats_desc(chtEditIdx))];
}

- (void)chtEditorClose:(id)sender
{
   [chtEditor orderOut:nil];
}

/* A field was changed: written to the cheat, as the menu's are */
- (void)chtFieldChanged:(id)sender
{
   companion_cheat_field_info_t info;
   enum companion_cheat_field f = (enum companion_cheat_field)[sender tag];
   unsigned v;
   if (!companion_cheats_field(chtEditIdx, f, &info))
      return;
   switch (info.kind)
   {
      case COMPANION_CHEAT_KIND_TEXT:
         companion_cheats_field_set_text(chtEditIdx, f,
               [[sender stringValue] UTF8String]);
         break;
      case COMPANION_CHEAT_KIND_NUMBER:
         {
            /* "262" or "0x106", with or without the part in brackets */
            NSString *s = [sender stringValue];
            NSRange par = [s rangeOfString:@"("];
            if (par.location != NSNotFound)
               s = [s substringToIndex:par.location];
            if (companion_cheats_parse_number([s UTF8String], &v))
               companion_cheats_field_set_value(chtEditIdx, f, v);
            v = companion_cheats_field_value(chtEditIdx, f);
            [sender setStringValue:[NSString stringWithFormat:@"%u (0x%X)", v, v]];
         }
         break;
      case COMPANION_CHEAT_KIND_CHOICE:
         companion_cheats_field_set_value(chtEditIdx, f,
               info.min + (unsigned)[sender indexOfSelectedItem]);
         /* a different handler or size: other fields apply; after this
          * action, which comes from a control that goes */
         if (f == COMPANION_CHEAT_HANDLER || f == COMPANION_CHEAT_SEARCH_SIZE)
            [self performSelector:@selector(chtEditorBuild) withObject:nil afterDelay:0];
         break;
      default:
         companion_cheats_field_set_value(chtEditIdx, f,
               [sender state] == NSControlStateValueOn ? 1 : 0);
         break;
   }
   [chtTable reloadData];
}

- (void)chtEditCheat:(id)sender
{
   NSInteger idx = [self chtSelectedCheat];
   if (idx < 0)
      return;
   if (!chtEditor)
   {
      chtEditor = [[RACompanionCycleWindow alloc] initWithContentRect:NSMakeRect(0, 0, 500, 400)
         styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
         backing:NSBackingStoreBuffered defer:NO];
      ((RACompanionCycleWindow*)chtEditor)->owner = self;
      [chtEditor setReleasedWhenClosed:NO];
   }
   chtEditIdx = (size_t)idx;
   [self chtEditorBuild];
   [chtEditor setAlphaValue:companion_core_quick_menu_opacity()];
   [chtEditor center];
   [chtEditor makeKeyAndOrderFront:nil];
}

- (void)chtResetCheat:(id)sender
{
   NSInteger idx = [self chtSelectedCheat];
   if (idx >= 0 && companion_cheats_reset((size_t)idx))
   {
      [chtTable reloadData];
      if (chtEditor && [chtEditor isVisible])
         [self chtEditorBuild];
   }
}

/* --- Manage, a row's menu, order -------------------------------------------- */

- (void)chtManagePopup:(id)sender
{
   unsigned i;
   NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
   [menu setAutoenablesItems:NO];
   for (i = 0; i < COMPANION_CHEATS_MANAGE_COUNT; i++)
   {
      NSMenuItem *item = [menu addItemWithTitle:[NSString stringWithFormat:@"%@%@",
            BOXSTRING(companion_cheats_manage_label((enum companion_cheats_manage)i)),
            i <= COMPANION_CHEATS_SAVE_AS ? @"..." : @""]
         action:@selector(chtManageChosen:) keyEquivalent:@""];
      [item setTarget:self];
      [item setTag:(NSInteger)i];
   }
   [NSMenu popUpContextMenu:menu withEvent:[NSApp currentEvent] forView:sender];
}

/* The action itself, with the file or name it needs (the harness calls
 * this without the panel) */
- (BOOL)chtManage:(enum companion_cheats_manage)what with:(const char*)arg
{
   BOOL ok;
   if (chtEditor)
      [chtEditor orderOut:nil];
   ok = companion_cheats_manage(what, arg) ? YES : NO;
   [self chtFill];
   return ok;
}

- (void)chtManageChosen:(id)sender
{
   enum companion_cheats_manage what = (enum companion_cheats_manage)[sender tag];
   char dir[PATH_MAX_LENGTH];
   if (what == COMPANION_CHEATS_LOAD_REPLACE || what == COMPANION_CHEATS_LOAD_APPEND)
   {
      NSString *path;
      if (!companion_cheats_browse_dir(0, dir, sizeof(dir)))
         companion_cheats_browse_dir(1, dir, sizeof(dir));
      path = [self pickFile:companion_cheats_manage_label(what) dir:dir save:NO];
      if (path)
         [self chtManage:what with:[path UTF8String]];
      return;
   }
   if (what == COMPANION_CHEATS_SAVE_AS)
   {
      NSAlert *a = [[[NSAlert alloc] init] autorelease_compat];
      NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)] autorelease_compat];
      [a setMessageText:BOXSTRING(companion_cheats_manage_label(what))];
      [a addButtonWithTitle:@"OK"];
      [a addButtonWithTitle:@"Cancel"];
      [field setStringValue:BOXSTRING(companion_cheats_file())];
      if ([a respondsToSelector:@selector(setAccessoryView:)])
         [a performSelector:@selector(setAccessoryView:) withObject:field];
      if ([a runModal] != NSAlertFirstButtonReturn || [[field stringValue] length] == 0)
         return;
      [self chtManage:what with:[[field stringValue] UTF8String]];
      return;
   }
   [self chtManage:what with:NULL];
}

/* The menu of a cheat: the actions on the row clicked */
- (void)chtRowChosen:(id)sender
{
   NSInteger row = [chtTable clickedRow];
   if (row < 0)
      row = [chtTable selectedRow];
   if (row < 0 || (size_t)row >= chtShownN)
      return;
   if (companion_cheats_row_action((enum companion_cheats_row)[sender tag], chtShown[row]))
   {
      if (chtEditor)
         [chtEditor orderOut:nil];
      [self chtFill];
   }
}

/* Cheat @from goes to place @to, and stays selected */
- (BOOL)chtMoveFrom:(NSInteger)from to:(NSInteger)to
{
   if (from < 0 || to < 0 || from == to || !companion_cheats_move((size_t)from, (size_t)to))
      return NO;
   if (chtEditor)
      [chtEditor orderOut:nil];
   [self chtFill];
   [chtTable selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)to]
      byExtendingSelection:NO];
   [chtTable scrollRowToVisible:to];
   return YES;
}

- (void)chtMoveUp:(id)sender
{
   NSInteger idx = [self chtSelectedCheat];
   if (idx > 0)
      [self chtMoveFrom:idx to:idx - 1];
}

- (void)chtMoveDown:(id)sender
{
   NSInteger idx = [self chtSelectedCheat];
   if (idx >= 0 && (size_t)(idx + 1) < companion_cheats_count())
      [self chtMoveFrom:idx to:idx + 1];
}

- (BOOL)tableView:(NSTableView*)tv writeRowsWithIndexes:(NSIndexSet*)rows
   toPasteboard:(NSPasteboard*)pb
{
   if (tv != chtTable || [[chtFilter stringValue] length] || ![rows count])
      return NO;
   chtDragRow = (NSInteger)[rows firstIndex];
   [pb declareTypes:[NSArray arrayWithObject:cc_cht_row_type] owner:self];
   [pb setString:@"row" forType:cc_cht_row_type];
   return YES;
}

- (void)chtFilterChanged:(id)sender
{
   [self chtFill];
}

- (void)chtClearFilter:(id)sender
{
   [chtFilter setStringValue:@""];
   [self chtFill];
}

- (void)chtApplyClicked:(id)sender
{
   companion_cheats_apply();
}

- (void)chtAutoLoadClicked:(id)sender
{
   companion_cheats_set_apply_after_load([chtAutoLoad state] == NSControlStateValueOn);
}

- (void)chtAutoToggleClicked:(id)sender
{
   companion_cheats_set_apply_after_toggle([chtAutoToggle state] == NSControlStateValueOn);
}

/* --- The search page ---------------------------------------------------------- */

/* The entered value; NO when it is not a number */
- (BOOL)chtSearchValue:(unsigned*)value
{
   NSString *s = [[chtValue stringValue] stringByTrimmingCharactersInSet:
      [NSCharacterSet whitespaceCharacterSet]];
   if ([chtHex state] == NSControlStateValueOn && ![s hasPrefix:@"0x"] && ![s hasPrefix:@"0X"])
      s = [@"0x" stringByAppendingString:s];
   return companion_cheats_parse_number([s UTF8String], value) ? YES : NO;
}

- (NSInteger)chtSearchKind
{
   NSInteger i;
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      if ([chtCmp[i] state] == NSControlStateValueOn)
         return i;
   return COMPANION_CHEATS_SEARCH_EQ;
}

/* The wording of the comparisons that hold the value, and what the
 * value box and the Search button may do */
- (void)chtSearchLabels
{
   NSInteger i;
   char text[160];
   unsigned value = 0;
   BOOL ok        = [self chtSearchValue:&value];
   BOOL uses      = companion_cheats_search_uses_value(
         (enum companion_cheats_search)[self chtSearchKind]) ? YES : NO;
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
   {
      companion_cheats_search_label((enum companion_cheats_search)i, value,
            text, sizeof(text));
      [chtCmp[i] setTitle:BOXSTRING(text)];
   }
   [chtValue setEnabled:uses];
   [chtRun setEnabled:!uses || ok];
   [chtAdd setEnabled:[chtMatches numberOfSelectedRows] > 0];
}

/* The matches, the first of them */
- (void)chtMatchFill
{
   char text[64];
   free(chtMatch);
   chtMatch  = (companion_cheats_match_t*)malloc(CHT_MAX_MATCHES * sizeof(*chtMatch));
   chtMatchN = chtMatch ? companion_cheats_search_matches(0, chtMatch, CHT_MAX_MATCHES) : 0;
   [chtMatches reloadData];
   /* the menu's wording is a C format */
   snprintf(text, sizeof(text), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_MATCHES),
         (unsigned)companion_cheats_search_count());
   [chtCount setStringValue:BOXSTRING(text)];
   snprintf(text, sizeof(text), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_MATCHES),
         (unsigned)companion_cheats_search_count());
   [chtAddAll setTitle:BOXSTRING(text)];
   [self chtSearchLabels];
}

/* Continues the search there is, or starts one, and shows its state */
- (void)chtSearchEnter
{
   NSInteger i;
   if (!companion_cheats_search_active())
      companion_cheats_search_start();
   for (i = 0; i < 6; i++)
      [chtSize[i] setState:(unsigned)i == companion_cheats_search_size()
         ? NSControlStateValueOn : NSControlStateValueOff];
   [chtBigEndian setState:companion_cheats_search_big_endian()
      ? NSControlStateValueOn : NSControlStateValueOff];
   [self chtMatchFill];
}

- (void)chtSearchToggle:(id)sender
{
   BOOL on = !chtSearchPage;
   [self chtPage:on];
   [self chtLayout];
   if (on)
      [self chtSearchEnter];
   else
      [self chtFill];
}

- (void)chtSearchRun:(id)sender
{
   unsigned value = 0;
   enum companion_cheats_search what = (enum companion_cheats_search)[self chtSearchKind];
   if (companion_cheats_search_uses_value(what) && ![self chtSearchValue:&value])
      return;
   companion_cheats_search_run(what, value);
   [self chtMatchFill];
}

- (void)chtSearchResetClicked:(id)sender
{
   companion_cheats_search_start();
   [self chtMatchFill];
}

/* A cheat on each selected row */
- (void)chtSearchAdd:(id)sender
{
   NSIndexSet *rows = [chtMatches selectedRowIndexes];
   NSUInteger i = [rows firstIndex];
   while (i != NSNotFound)
   {
      if (i < chtMatchN)
         companion_cheats_search_add(&chtMatch[i]);
      i = [rows indexGreaterThanIndex:i];
   }
}

- (void)chtCmpClicked:(id)sender
{
   NSInteger i;
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      [chtCmp[i] setState:chtCmp[i] == sender ? NSControlStateValueOn : NSControlStateValueOff];
   [self chtSearchLabels];
}

/* A new size starts the search over */
- (void)chtSizeClicked:(id)sender
{
   NSInteger i;
   for (i = 0; i < 6; i++)
      [chtSize[i] setState:chtSize[i] == sender ? NSControlStateValueOn : NSControlStateValueOff];
   companion_cheats_search_set_size((unsigned)[sender tag]);
   [self chtMatchFill];
}

- (void)chtBigEndianClicked:(id)sender
{
   companion_cheats_search_set_big_endian([chtBigEndian state] == NSControlStateValueOn);
   [self chtMatchFill];
}

- (void)chtHexClicked:(id)sender
{
   [chtMatches reloadData];
   [self chtSearchLabels];
}

/* The menu of the matches: add, remove, add them all */
- (void)chtMatchesChosen:(id)sender
{
   NSInteger what = [sender tag];
   if (what == 1)
      [self chtSearchAdd:nil];
   else if (what == 3)
      companion_cheats_search_add_all();
   else if (what == 2)
   {
      NSIndexSet *rows = [chtMatches selectedRowIndexes];
      NSUInteger i = [rows lastIndex];
      /* from the last: the matches after a removed one stay where they are */
      while (i != NSNotFound)
      {
         if (i < chtMatchN)
            companion_cheats_search_remove(&chtMatch[i]);
         i = [rows indexLessThanIndex:i];
      }
      [self chtMatchFill];
   }
}

/* --- The window ----------------------------------------------------------------- */

- (NSTableView*)chtMakeTable:(NSArray*)titles ids:(NSArray*)ids widths:(NSArray*)widths
   scroll:(NSScrollView**)scrollOut
{
   NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)] autorelease_compat];
   NSTableView *tv  = [[[NSTableView alloc] initWithFrame:[[sv contentView] bounds]] autorelease_compat];
   NSUInteger i;
   for (i = 0; i < [titles count]; i++)
   {
      NSTableColumn *c = [[[NSTableColumn alloc] initWithIdentifier:[ids objectAtIndex:i]] autorelease_compat];
      [[c headerCell] setStringValue:[titles objectAtIndex:i]];
      [c setWidth:[[widths objectAtIndex:i] doubleValue]];
      [c setEditable:NO];
      [tv addTableColumn:c];
   }
   [tv setDataSource:self];
   [tv setDelegate:self];
   [sv setDocumentView:tv];
   [sv setHasVerticalScroller:YES];
   *scrollOut = sv;
   return tv;
}

- (NSButton*)chtCheck:(const char*)title action:(SEL)sel type:(NSInteger)type
{
   NSButton *b = [self makeButton:title action:sel];
   [b setButtonType:(NSButtonType)type];
   return b;
}

- (void)showCheats:(id)sender
{
   if (!chtWindow)
   {
      NSView *content;
      NSMenu *menu;
      NSUInteger i;
      NSTableColumn *on;
      NSButtonCell *cell;
      chtWindow = [[RACompanionCycleWindow alloc] initWithContentRect:NSMakeRect(0, 0, 760, 560)
         styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable)
         backing:NSBackingStoreBuffered defer:NO];
      ((RACompanionCycleWindow*)chtWindow)->owner = self;
      [chtWindow setTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS))];
      [chtWindow setReleasedWhenClosed:NO];
      [chtWindow setMinSize:NSMakeSize(640, 460)];
      content = [chtWindow contentView];
      chtDragRow = -1;

      chtManage       = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MANAGE)
         action:@selector(chtManagePopup:)];
      chtApply        = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_CHANGES)
         action:@selector(chtApplyClicked:)];
      chtSearchButton = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT)
         action:@selector(chtSearchToggle:)];
      chtFile         = [self makeLabel:""];
      chtAutoLoad     = [self chtCheck:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_LOAD)
         action:@selector(chtAutoLoadClicked:) type:COMPANION_BTN_SWITCH];
      chtAutoToggle   = [self chtCheck:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_TOGGLE)
         action:@selector(chtAutoToggleClicked:) type:COMPANION_BTN_SWITCH];
      chtFilterLabel  = [self makeLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH)];
      chtFilter       = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 22)] autorelease_compat];
      [chtFilter setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
      [chtFilter setDelegate:(id)self];
      chtClear        = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR)
         action:@selector(chtClearFilter:)];
      chtEdit         = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_EDIT)
         action:@selector(chtEditCheat:)];
      chtReset        = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET)
         action:@selector(chtResetCheat:)];
      chtUp           = [self makeButton:"Up" action:@selector(chtMoveUp:)];
      chtDown         = [self makeButton:"Down" action:@selector(chtMoveDown:)];

      chtTable = [self chtMakeTable:[NSArray arrayWithObjects:@"", BOXSTRING(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CHEAT_DESC)), BOXSTRING(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS)), nil]
         ids:[NSArray arrayWithObjects:@"on", @"desc", @"addr", nil]
         widths:[NSArray arrayWithObjects:[NSNumber numberWithDouble:28.0],
            [NSNumber numberWithDouble:440.0], [NSNumber numberWithDouble:200.0], nil]
         scroll:&chtListScroll];
      chtTable = RETAIN_COMPAT(chtTable);
      /* the first column is a switch */
      on   = [chtTable tableColumnWithIdentifier:@"on"];
      cell = [[[NSButtonCell alloc] init] autorelease_compat];
      [cell setButtonType:COMPANION_BTN_SWITCH];
      [cell setTitle:@""];
      [on setDataCell:cell];
      [on setEditable:YES];
      [chtTable setAllowsMultipleSelection:NO];
      [chtTable registerForDraggedTypes:[NSArray arrayWithObject:cc_cht_row_type]];
      menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
      for (i = 0; i < COMPANION_CHEATS_ROW_COUNT; i++)
      {
         NSMenuItem *item = [menu addItemWithTitle:BOXSTRING(companion_cheats_row_label(
                  (enum companion_cheats_row)i)) action:@selector(chtRowChosen:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:(NSInteger)i];
      }
      [chtTable setMenu:menu];

      /* the search page */
      chtMatches = [self chtMakeTable:[NSArray arrayWithObjects:
            BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS)),
            BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURR_VALUE)),
            BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_PREV_VALUE)), nil]
         ids:[NSArray arrayWithObjects:@"maddr", @"mcurr", @"mprev", nil]
         widths:[NSArray arrayWithObjects:[NSNumber numberWithDouble:90.0],
            [NSNumber numberWithDouble:90.0], [NSNumber numberWithDouble:90.0], nil]
         scroll:&chtMatchScroll];
      chtMatches = RETAIN_COMPAT(chtMatches);
      [chtMatches setAllowsMultipleSelection:YES];
      menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
      {
         char text[96];
         NSMenuItem *item;
         item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD))
            action:@selector(chtMatchesChosen:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:1];
         item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_REMOVE_MATCH))
            action:@selector(chtMatchesChosen:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:2];
         /* "Add %u Matches to the List": the count is filled in with each search */
         snprintf(text, sizeof(text), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_MATCHES), 0u);
         item = [menu addItemWithTitle:BOXSTRING(text) action:@selector(chtMatchesChosen:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:3];
         chtAddAll = item;
      }
      [chtMatches setMenu:menu];
      chtRun         = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH)
         action:@selector(chtSearchRun:)];
      chtAdd         = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD)
         action:@selector(chtSearchAdd:)];
      chtSearchReset = [self makeButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET)
         action:@selector(chtSearchResetClicked:)];
      chtCount       = [self makeLabel:""];
      chtCmpTitle    = [self makeLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_COMPARISON)];
      chtSizeTitle   = [self makeLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_DATA_SIZE)];
      for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      {
         chtCmp[i] = [self chtCheck:"" action:@selector(chtCmpClicked:) type:COMPANION_BTN_RADIO];
         [chtCmp[i] setTag:(NSInteger)i];
      }
      [chtCmp[COMPANION_CHEATS_SEARCH_EQ] setState:NSControlStateValueOn];
      for (i = 0; i < 6; i++)
      {
         chtSize[i] = [self chtCheck:companion_cheats_field_choice(COMPANION_CHEAT_SEARCH_SIZE, (unsigned)i)
            action:@selector(chtSizeClicked:) type:COMPANION_BTN_RADIO];
         [chtSize[i] setTag:(NSInteger)i];
      }
      chtBigEndian   = [self chtCheck:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN)
         action:@selector(chtBigEndianClicked:) type:COMPANION_BTN_SWITCH];
      chtHex         = [self chtCheck:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_HEX)
         action:@selector(chtHexClicked:) type:COMPANION_BTN_SWITCH];
      chtValueLabel  = [self makeLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ENTER_VALUE)];
      chtValue       = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 22)] autorelease_compat];
      [chtValue setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
      [chtValue setDelegate:(id)self];

      [content addSubview:chtManage];      [content addSubview:chtApply];
      [content addSubview:chtSearchButton]; [content addSubview:chtFile];
      [content addSubview:chtAutoLoad];    [content addSubview:chtAutoToggle];
      [content addSubview:chtFilterLabel]; [content addSubview:chtFilter];
      [content addSubview:chtClear];       [content addSubview:chtListScroll];
      [content addSubview:chtEdit];        [content addSubview:chtReset];
      [content addSubview:chtUp];          [content addSubview:chtDown];
      [content addSubview:chtMatchScroll]; [content addSubview:chtRun];
      [content addSubview:chtAdd];         [content addSubview:chtSearchReset];
      [content addSubview:chtCount];       [content addSubview:chtCmpTitle];
      [content addSubview:chtSizeTitle];   [content addSubview:chtBigEndian];
      [content addSubview:chtHex];         [content addSubview:chtValueLabel];
      [content addSubview:chtValue];
      for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
         [content addSubview:chtCmp[i]];
      for (i = 0; i < 6; i++)
         [content addSubview:chtSize[i]];
      [chtWindow center];
      [self windowRowRestore:chtWindow row:COMPANION_WINDOW_CHEATS];
      [chtWindow setDelegate:(id)self];
      [self chtPage:NO];
   }
   else if (chtSearchPage)
      [self chtSearchEnter];
   [self chtLayout];
   [self chtFill];
   [chtWindow setAlphaValue:companion_core_quick_menu_opacity()];
   [chtWindow makeKeyAndOrderFront:nil];
}

/* --- Shortcuts pane ---------------------------------------------------
 *
 * Qt's Shortcuts dock from the shared table: an icon button per utility
 * window and per dock, a dock's button only while that dock is closed;
 * its right-click menu removes it or adds a removed one back. Order and
 * removals are the shared rows. */

- (BOOL)shortcutVisible:(size_t)i
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   if (!sc || !scutButton[i])
      return NO;
   return sc->kind != COMPANION_SHORTCUT_DOCK || !dock.shown[sc->target];
}

- (void)makeShortcut:(size_t)i
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   char path[PATH_MAX_LENGTH];
   NSImage *src = nil;
   NSButton *b;
   /* Where the pane's views live: its float window, or the docks. */
   NSView *parent = floats[COMPANION_DOCK_SHORTCUTS]
      && dock.area[COMPANION_DOCK_SHORTCUTS] == COMPANION_DOCK_FLOAT
      ? [floats[COMPANION_DOCK_SHORTCUTS] contentView]
      : dockView ? (NSView*)dockView : [window contentView];
   if (!sc || scutButton[i])
      return;
   if (!cc_scut_offered(sc))
      return;
   b = [self makeButton:"" action:@selector(shortcutClicked:)];
   [b setTag:(NSInteger)i];
   [b setToolTip:BOXSTRING(msg_hash_to_str((enum msg_hash_enums)sc->label))];
   if (companion_shortcut_icon_path(config_get_ptr(), i, path, sizeof(path)))
      src = [[[NSImage alloc] initWithContentsOfFile:BOXSTRING(path)] autorelease_compat];
   if (src && [src size].width > 0)
   {
      /* Qt's 24 px inset trimmed, tinted to the control text colour. */
      NSSize   sz  = [src size];
      NSRect   from = NSMakeRect(0, 0, sz.width, sz.height);
      NSImage *ico = [[[NSImage alloc] initWithSize:NSMakeSize(32, 32)] autorelease_compat];
      if (sz.width > 48 && sz.height > 48)
         from = NSInsetRect(from, 24, 24);
      [ico lockFocus];
      [src drawInRect:NSMakeRect(0, 0, 32, 32) fromRect:from
         operation:NSCompositingOperationSourceOver fraction:1.0];
      [[NSColor controlTextColor] set];
      NSRectFillUsingOperation(NSMakeRect(0, 0, 32, 32), COMPANION_COMPOSITE_ATOP);
      [ico unlockFocus];
      [b setImage:ico];
      [b setImagePosition:NSImageOnly];
   }
   else
      [b setTitle:BOXSTRING(msg_hash_to_str((enum msg_hash_enums)sc->label))];
   scutButton[i] = RETAIN_COMPAT(b);
   [parent addSubview:b];
}

/* Every button's right-click menu: Remove it, Add to Shortcuts what
 * was removed. Rebuilt whenever the set changes. */
- (void)shortcutMenus
{
   settings_t *settings = config_get_ptr();
   size_t i, k;
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
   {
      NSMenu *menu, *add = nil;
      NSMenuItem *item;
      if (!scutButton[i])
         continue;
      menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
      item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_REMOVE))
         action:@selector(shortcutRemove:) keyEquivalent:@""];
      [item setTarget:self];
      [item setTag:(NSInteger)i];
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
      {
         const companion_shortcut_t *sc = companion_shortcut_get(k);
         if (!companion_shortcut_removed(settings, k) || !cc_scut_offered(sc))
            continue;
         if (!add)
         {
            NSMenuItem *sub = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(
                     MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_ADD)) action:NULL keyEquivalent:@""];
            add = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
            [menu setSubmenu:add forItem:sub];
         }
         item = [add addItemWithTitle:BOXSTRING(msg_hash_to_str((enum msg_hash_enums)sc->label))
            action:@selector(shortcutAdd:) keyEquivalent:@""];
         [item setTarget:self];
         [item setTag:(NSInteger)k];
      }
      [scutButton[i] setMenu:menu];
   }
}

- (void)shortcutClicked:(id)sender
{
   const companion_shortcut_t *sc = companion_shortcut_get((size_t)[sender tag]);
   if (!sc)
      return;
   if (sc->kind == COMPANION_SHORTCUT_DOCK)
      [self showPane:sc->target shown:YES];
   else if (sc->target == COMPANION_WINDOW_CORE_OPTIONS)
      [self showCoreOptions:sender];
   else if (sc->target == COMPANION_WINDOW_SHADER_PARAMS)
      [self showShaderParams:sender];
   else if (sc->target == COMPANION_WINDOW_CONTROLS)
      [self showControls:sender];
   else if (sc->target == COMPANION_WINDOW_CHEATS)
      [self showCheats:sender];
}

/* The strip's order into the shared row, other companions' tokens
 * (Qt's pinned pages) left where they are. */
- (void)shortcutStoreOrder
{
   settings_t *settings = config_get_ptr();
   const char *keys[COMPANION_SHORTCUT_COUNT];
   size_t k, n = 0;
   for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
      if (scutButton[scutOrder[k]])
         keys[n++] = companion_shortcut_get(scutOrder[k])->key;
   companion_list_merge_order(settings->arrays.desktop_menu_shortcuts_order,
         sizeof(settings->arrays.desktop_menu_shortcuts_order), keys, n);
}

- (void)shortcutRemove:(id)sender
{
   settings_t *settings = config_get_ptr();
   size_t i = (size_t)[sender tag];
   if (i >= COMPANION_SHORTCUT_COUNT || !scutButton[i])
      return;
   companion_list_add(settings->arrays.desktop_menu_shortcuts_removed,
         sizeof(settings->arrays.desktop_menu_shortcuts_removed),
         companion_shortcut_get(i)->key);
   [scutButton[i] removeFromSuperview];
   RELEASE(scutButton[i]);
   scutButton[i] = nil;
   [self shortcutStoreOrder];
   [self shortcutMenus];
   [self layoutViews];
}

- (void)shortcutAdd:(id)sender
{
   settings_t *settings = config_get_ptr();
   size_t i = (size_t)[sender tag];
   if (i >= COMPANION_SHORTCUT_COUNT)
      return;
   companion_list_remove(settings->arrays.desktop_menu_shortcuts_removed,
         companion_shortcut_get(i)->key);
   [self makeShortcut:i];
   [self shortcutStoreOrder];
   [self shortcutMenus];
   [self layoutViews];
}

/* The shared desktop_menu_*_window rows: the content rect, top-left
 * origin on the primary screen, as Qt's geometry() keeps it. */
- (void)windowRowRestore:(NSWindow*)win row:(enum companion_window)row
{
   settings_t *settings = config_get_ptr();
   NSArray *screens     = [NSScreen screens];
   companion_rect_t r;
   size_t len;
   NSRect cr;
   CGFloat top;
   if (     !win || !settings->bools.desktop_menu_save_geometry || ![screens count]
         || !companion_window_row_parse(companion_window_row(settings, row, &len), &r))
      return;
   top = [[screens objectAtIndex:0] frame].size.height;
   cr  = NSMakeRect(VIDEO_POS_X(r.pos),
         top - VIDEO_POS_Y(r.pos) - (CGFloat)VIDEO_SCALE_H(r.dims),
         VIDEO_SCALE_W(r.dims), VIDEO_SCALE_H(r.dims));
   [win setFrame:[win frameRectForContentRect:cr] display:NO];
}

- (void)windowRowStore:(NSWindow*)win row:(enum companion_window)row
{
   settings_t *settings = config_get_ptr();
   NSArray *screens     = [NSScreen screens];
   companion_rect_t r;
   size_t len;
   char *s;
   NSRect cr;
   if (     !win || !settings->bools.desktop_menu_save_geometry || ![screens count]
         || ![win isVisible] || [win isMiniaturized]
         || !(s = companion_window_row(settings, row, &len)))
      return;
   cr = [win contentRectForFrameRect:[win frame]];
   if (cr.size.width <= 0 || cr.size.height <= 0)
      return;
   r.pos  = VIDEO_POS_PACK((int)cr.origin.x,
         (int)([[screens objectAtIndex:0] frame].size.height
            - cr.origin.y - cr.size.height));
   r.dims = VIDEO_SCALE_PACK((unsigned)cr.size.width, (unsigned)cr.size.height);
   companion_window_row_format(s, len, &r);
}

/* --- Forms (Core Options, Shader Parameters) --------------------------
 * Laid out top down in a flipped view inside a scroll view, as Qt's and
 * the Win32 companion's: frames only, and only AppKit there is on 10.4,
 * newer calls behind respondsToSelector:. */

#define CC_FORM_M     8.0
#define CC_FORM_H     22.0
#define CC_FORM_PITCH 28.0

/* tags of the form views found again when syncing (Win32's ids) */
#define CC_OPTS_FILE      900001
#define CC_OPTS_OVR_FILE  900002
#define CC_SHP_TOP        900
#define CC_SHP_SIM_W      910
#define CC_SHP_SIM_H      911
#define CC_SHP_SIM_RESET  912
#define CC_SHP_SIM_SET    913
#define CC_SHP_PARAM      1000
#define CC_SHP_PASS       30000
#define CC_SHP_STEP       4
#define CC_SHP_TOP_MAX    5

/* The window, its form's body in *@bodyOut (retained, as the tables of
 * makeTableWindow are) */
- (NSWindow*)makeFormWindow:(const char*)title body:(RACompanionFormView**)bodyOut
{
   NSRect fr = NSMakeRect(0, 0, 640, 480);
   NSWindow *win = [[RACompanionCycleWindow alloc] initWithContentRect:fr
      styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable)
      backing:NSBackingStoreBuffered defer:NO];
   NSScrollView *sv = [[[NSScrollView alloc] initWithFrame:fr] autorelease_compat];
   RACompanionFormView *body = [[[RACompanionFormView alloc]
      initWithFrame:NSMakeRect(0, 0, [sv contentSize].width, 10)] autorelease_compat];
   ((RACompanionCycleWindow*)win)->owner = self;
   [win setTitle:BOXSTRING(title)];
   [win setReleasedWhenClosed:NO];
   [body setAutoresizingMask:NSViewWidthSizable];
   [sv setDocumentView:body];
   [sv setHasVerticalScroller:YES];
   [sv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
   [[win contentView] addSubview:sv];
   [win center];
   [win setDelegate:(id)self];
   *bodyOut = RETAIN_COMPAT(body);
   [self performSelector:@selector(applyTheme) withObject:nil afterDelay:0];
   return win;
}

/* The width a form lays out to */
- (CGFloat)formWidth:(RACompanionFormView*)body
{
   NSScrollView *sv = [body enclosingScrollView];
   CGFloat w        = sv ? [sv contentSize].width : [body bounds].size.width;
   return w < 420.0 ? 420.0 : w;
}

- (void)formClear:(RACompanionFormView*)body
{
   NSArray *views = [[[body subviews] copy] autorelease_compat];
   NSUInteger i;
   for (i = 0; i < [views count]; i++)
      [[views objectAtIndex:i] removeFromSuperview];
}

/* The laid out height in place, the scroll position kept */
- (void)formFinish:(RACompanionFormView*)body height:(CGFloat)h
{
   NSScrollView *sv = [body enclosingScrollView];
   NSPoint at       = sv ? [[sv contentView] bounds].origin : NSZeroPoint;
   CGFloat least    = sv ? [sv contentSize].height : h;
   [body setFrame:NSMakeRect(0, 0, [self formWidth:body], h > least ? h : least)];
   [body scrollPoint:at];
   [body setNeedsDisplay:YES];
}

- (void)formTruncate:(NSControl*)c
{
   if ([[c cell] respondsToSelector:@selector(setLineBreakMode:)])
      [[c cell] setLineBreakMode:NSLineBreakByTruncatingTail];
}

- (NSTextField*)formLabel:(RACompanionFormView*)body text:(const char*)text
      frame:(NSRect)fr bold:(BOOL)bold
{
   NSTextField *l = [self makeLabel:text];
   [l setFrame:fr];
   if (bold)
      [l setFont:[NSFont boldSystemFontOfSize:[NSFont smallSystemFontSize]]];
   [self formTruncate:l];
   [body addSubview:l];
   return l;
}

- (NSButton*)formButton:(RACompanionFormView*)body title:(const char*)title
      action:(SEL)sel tag:(NSInteger)tag frame:(NSRect)fr
{
   NSButton *b = [self makeButton:title action:sel];
   [b setFrame:fr];
   [b setTag:tag];
   [body addSubview:b];
   return b;
}

- (NSButton*)formCheck:(RACompanionFormView*)body title:(const char*)title
      action:(SEL)sel tag:(NSInteger)tag frame:(NSRect)fr
{
   NSButton *b = [self formButton:body title:title action:sel tag:tag frame:fr];
   [b setButtonType:COMPANION_BUTTON_SWITCH];
   [self formTruncate:b];
   return b;
}

- (NSPopUpButton*)formPopup:(RACompanionFormView*)body action:(SEL)sel
      tag:(NSInteger)tag frame:(NSRect)fr
{
   NSPopUpButton *p = [self makePopup:sel];
   [p setFrame:fr];
   [p setTag:tag];
   [body addSubview:p];
   return p;
}

/* An item each, whatever the titles: addItemWithTitle: drops a twin */
- (void)formPopup:(NSPopUpButton*)p add:(const char*)title tag:(NSInteger)tag
{
   [p addItemWithTitle:@""];
   [[p lastItem] setTitle:BOXSTRING(title ? title : "")];
   [[p lastItem] setTag:tag];
}

- (NSTextField*)formField:(RACompanionFormView*)body action:(SEL)sel
      tag:(NSInteger)tag frame:(NSRect)fr
{
   NSTextField *t = [[[NSTextField alloc] initWithFrame:fr] autorelease_compat];
   [t setFont:[NSFont systemFontOfSize:[NSFont smallSystemFontSize]]];
   [t setAlignment:NSRightTextAlignment];
   [t setTarget:self];
   [t setAction:sel];
   [t setTag:tag];
   if ([[t cell] respondsToSelector:@selector(setSendsActionOnEndEditing:)])
      [[t cell] setSendsActionOnEndEditing:YES];
   [body addSubview:t];
   return t;
}

/* A box: titled, a group; untitled and one high, a separator line */
- (NSBox*)formBox:(RACompanionFormView*)body title:(const char*)title
      frame:(NSRect)fr
{
   NSBox *b = [[[NSBox alloc] initWithFrame:fr] autorelease_compat];
   if (title && *title)
   {
      [b setTitle:BOXSTRING(title)];
      [b setTitleFont:[NSFont boldSystemFontOfSize:[NSFont smallSystemFontSize]]];
   }
   else
      [b setTitlePosition:NSNoTitle];
   [body addSubview:b];
   return b;
}

/* --- Core Options form ------------------------------------------------
 * The options file and Manage Core Options, a button per category that
 * opens and closes it, a row per option (description, its values, Reset)
 * and the override files in effect with Overrides, as Qt's and Win32's. */

- (void)showCoreOptions:(id)sender
{
   if (!optsWindow)
   {
      RACompanionFormView *body = nil;
      optsWindow = [self makeFormWindow:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS) body:&body];
      optsBody   = body;
      [self windowRowRestore:optsWindow row:COMPANION_WINDOW_CORE_OPTIONS];
   }
   optsBuilt = NO;
   [self optsRefresh];
   [optsWindow setAlphaValue:companion_core_quick_menu_opacity()];
   [optsWindow makeKeyAndOrderFront:nil];
}

- (void)optsFileRow:(const char*)label file:(const char*)file tag:(NSInteger)tag
      button:(const char*)title action:(SEL)sel bw:(CGFloat)bw y:(CGFloat)y
{
   char text[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   CGFloat w = [self formWidth:optsBody];
   if (label && file)
   {
      snprintf(text, sizeof(text), "%s: %s", label, file);
      [[self formLabel:optsBody text:text frame:NSMakeRect(CC_FORM_M, y + 4,
            w - 3 * CC_FORM_M - bw, 18) bold:NO] setTag:tag];
   }
   [self formButton:optsBody title:title action:sel tag:0
      frame:NSMakeRect(w - CC_FORM_M - bw, y, bw, 24)];
}

- (void)optsBuild:(const companion_option_extras_t*)ex extras:(uint32_t)extras
{
   companion_option_row_t row;
   const char *layer;
   size_t r, n, len, i;
   bool open   = true;
   CGFloat w   = [self formWidth:optsBody];
   CGFloat m   = CC_FORM_M;
   CGFloat y   = m;
   CGFloat lw  = (w - 2 * m) * 2 / 5;
   CGFloat rw  = 60;
   CGFloat cx  = m + lw + 4;

   [self formClear:optsBody];
   companion_core_option_take_changed(wimp->core);
   if (ex->options)
   {
      [self optsFileRow:ex->options_label file:ex->options_file
         tag:CC_OPTS_FILE button:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_CORE_OPTION_OVERRIDE_LIST)
         action:@selector(optionManage:) bw:170 y:y];
      y += CC_FORM_PITCH;
   }

   n = companion_core_option_rows(wimp->core, &optsSerial);
   for (r = 0; r < n && companion_core_option_row(wimp->core, r, &row); r++)
   {
      CGFloat indent;
      NSPopUpButton *p;
      NSTextField *l;
      size_t v, nv;
      if (row.kind == COMPANION_OPTION_ROW_CATEGORY)
      {
         NSButton *b;
         open = companion_core_option_category_open(wimp->core, row.key);
         b    = [self formButton:optsBody title:row.desc
            action:@selector(optionCategory:) tag:(NSInteger)r
            frame:NSMakeRect(m, y, w - 2 * m, 24)];
         [b setButtonType:COMPANION_BUTTON_ONOFF];
         [b setState:open ? NSControlStateValueOn : NSControlStateValueOff];
         if (*row.info)
            [b setToolTip:BOXSTRING(row.info)];
         y += CC_FORM_PITCH;
         continue;
      }
      /* the options of a closed category are not laid out */
      if (row.heading != (size_t)-1 && !open)
         continue;
      indent = row.heading != (size_t)-1 ? 12 : 0;
      l = [self formLabel:optsBody text:row.desc frame:NSMakeRect(m + indent,
            y + 4, lw - indent, 18) bold:NO];
      p = [self formPopup:optsBody action:@selector(optionChosen:)
         tag:(NSInteger)row.option frame:NSMakeRect(cx, y,
            w - m - rw - 4 - cx, 24)];
      nv = companion_core_option_value_count(wimp->core, row.option);
      for (v = 0; v < nv; v++)
         [self formPopup:p add:companion_core_option_value_label(wimp->core,
            row.option, v) tag:(NSInteger)v];
      [p selectItemAtIndex:(NSInteger)companion_core_option_current(
            wimp->core, row.option)];
      if (*row.info)
      {
         [l setToolTip:BOXSTRING(row.info)];
         [p setToolTip:BOXSTRING(row.info)];
      }
      [self formButton:optsBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET)
         action:@selector(optionResetRow:) tag:(NSInteger)row.option
         frame:NSMakeRect(w - m - rw, y, rw, 24)];
      y += CC_FORM_PITCH;
   }
   if (!n)
   {
      [[self formLabel:optsBody text:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_NO_CORE_OPTIONS_AVAILABLE)
         frame:NSMakeRect(m, y + 4, w - 2 * m, 18) bold:NO]
         setAlignment:NSCenterTextAlignment];
      y += CC_FORM_PITCH;
   }

   if (ex->overrides)
   {
      y += m / 2;
      [self formBox:optsBody title:NULL frame:NSMakeRect(m, y, w - 2 * m, 1)];
      y += m;
      [self optsFileRow:ex->overrides_label file:ex->overrides_file
         tag:CC_OPTS_OVR_FILE button:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QUICK_MENU_OVERRIDE_OPTIONS)
         action:@selector(optionOverrides:) bw:110 y:y];
      y += CC_FORM_PITCH;
      /* each file in effect, in the order applied: a click opens it */
      for (i = 0; (len = companion_core_override_layer(wimp->core, i, &layer)); i++)
      {
         NSString *path = [[[NSString alloc] initWithBytes:layer length:len
            encoding:NSUTF8StringEncoding] autorelease_compat];
         NSButton *b    = [self formButton:optsBody title:""
            action:@selector(optionOpenLayer:) tag:(NSInteger)i
            frame:NSMakeRect(m, y, w - 2 * m, 18)];
         [b setBordered:NO];
         [b setAlignment:NSLeftTextAlignment];
         [b setTitle:path ? path : @""];
         [self formTruncate:b];
         y += 20;
      }
   }

   optsExtras = extras;
   optsBuilt  = YES;
   [self formFinish:optsBody height:y + m];
}

/* The values and file names as they are now, without a layout */
- (void)optsSync:(const companion_option_extras_t*)ex
{
   NSArray *views = [optsBody subviews];
   NSUInteger i;
   char text[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   id c;
   companion_core_option_take_changed(wimp->core);
   for (i = 0; i < [views count]; i++)
   {
      NSPopUpButton *p = [views objectAtIndex:i];
      NSInteger now;
      if (     ![p isKindOfClass:[NSPopUpButton class]]
            || [p action] != @selector(optionChosen:))
         continue;
      now = (NSInteger)companion_core_option_current(wimp->core, (size_t)[p tag]);
      if ([p indexOfSelectedItem] != now)
         [p selectItemAtIndex:now];
   }
   if ((c = [optsBody viewWithTag:CC_OPTS_FILE]) && ex->options_label && ex->options_file)
   {
      snprintf(text, sizeof(text), "%s: %s", ex->options_label, ex->options_file);
      [c setStringValue:BOXSTRING(text)];
   }
   if ((c = [optsBody viewWithTag:CC_OPTS_OVR_FILE]) && ex->overrides_label && ex->overrides_file)
   {
      snprintf(text, sizeof(text), "%s: %s", ex->overrides_label, ex->overrides_file);
      [c setStringValue:BOXSTRING(text)];
   }
}

/* Values move in place; a new layout or other files lay it out again */
- (void)optsRefresh
{
   companion_option_extras_t ex;
   unsigned serial;
   uint32_t extras;
   if (!wimp || !optsBody)
      return;
   companion_core_option_rows(wimp->core, &serial);
   /* the Manage and Overrides lists built once, for either path */
   extras = companion_core_option_extras(wimp->core, &ex);
   if (!optsBuilt || serial != optsSerial || extras != optsExtras)
      [self optsBuild:&ex extras:extras];
   else
      [self optsSync:&ex];
}

/* Laid out again on the next pass: the sender is among what goes */
- (void)optsRefreshSoon
{
   optsBuilt = NO;
   [self performSelector:@selector(optsRefresh) withObject:nil afterDelay:0];
}

- (void)optionChosen:(id)sender
{
   if (wimp && [sender indexOfSelectedItem] >= 0)
      companion_core_option_set(wimp->core, (size_t)[sender tag],
            (size_t)[sender indexOfSelectedItem]);
}

- (void)optionResetRow:(id)sender
{
   if (!wimp)
      return;
   companion_core_option_reset(wimp->core, (size_t)[sender tag]);
   [self optsRefresh];
}

- (void)optionCategory:(id)sender
{
   companion_option_row_t row;
   if (     wimp && companion_core_option_row(wimp->core, (size_t)[sender tag], &row)
         && row.kind == COMPANION_OPTION_ROW_CATEGORY)
      companion_core_option_category_set_open(wimp->core, row.key,
            [sender state] == NSControlStateValueOn);
   [self optsRefreshSoon];
}

- (void)optionOpenLayer:(id)sender
{
   const char *layer;
   size_t len = wimp ? companion_core_override_layer(wimp->core,
         (size_t)[sender tag], &layer) : 0;
   NSString *path;
   if (!len)
      return;
   path = [[[NSString alloc] initWithBytes:layer length:len
      encoding:NSUTF8StringEncoding] autorelease_compat];
   if (path)
      [[NSWorkspace sharedWorkspace] openFile:path];
}

/* RetroArch says the options changed: one wake for any number */
- (void)coreOptionsChanged:(id)unused
{
   if (!wimp)
      return;
   companion_core_option_take_changed(wimp->core);
   if (optsWindow && [optsWindow isVisible])
      [self optsRefresh];
}

- (void)shaderChanged:(id)unused
{
   if (shpWindow && [shpWindow isVisible])
      [self shpRefresh];
}

/* An open or save panel in @dir; the chosen path, or nil. The 10.6+
 * URL API when present, else the 10.4 selectors through objc_msgSend
 * so a modern SDK does not see the removed declarations. */
- (NSString*)pickFile:(const char*)title dir:(const char*)dir save:(BOOL)save
{
   NSSavePanel *panel = save ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
   NSString *start    = (dir && *dir) ? BOXSTRING(dir) : nil;
   NSInteger response = 0;
   id path            = nil;
   [panel setTitle:BOXSTRING(title)];
   if (!save)
   {
      [(NSOpenPanel*)panel setCanChooseDirectories:NO];
      [(NSOpenPanel*)panel setCanChooseFiles:YES];
      [(NSOpenPanel*)panel setAllowsMultipleSelection:NO];
   }
   if ([panel respondsToSelector:@selector(URL)])
   {
      if (start && [panel respondsToSelector:@selector(setDirectoryURL:)])
         [panel performSelector:@selector(setDirectoryURL:)
               withObject:[NSURL fileURLWithPath:start]];
      response = [panel runModal];
      if (response == 1)
         path = [[panel performSelector:@selector(URL)] path];
   }
#ifndef GNUSTEP
   else
   {
      response = ((NSInteger (*)(id, SEL, id, id))objc_msgSend)(panel,
            @selector(runModalForDirectory:file:), start, nil);
      if (response == 1)
         path = ((id (*)(id, SEL))objc_msgSend)(panel, @selector(filename));
   }
#endif
   return response == 1 ? path : nil;
}

/* A menu action list (Manage Core Options, Overrides, presets) as the
 * menu builds it, popped up at @sender; the in-use file heads it. */
- (void)actionsPopup:(enum companion_action_list)which sender:(id)sender
      extra:(NSMenu*)extra
{
   size_t i, n;
   NSMenuItem *item;
   NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
   if (!wimp)
      return;
   [menu setAutoenablesItems:NO];
   if (extra)
   {
      item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_LOAD)) action:NULL keyEquivalent:@""];
      [item setSubmenu:extra];
      [menu addItem:[NSMenuItem separatorItem]];
   }
   actionList = (int)which;
   n          = companion_core_actions_build(wimp->core, which);
   for (i = 0; i < n; i++)
   {
      char value[NAME_MAX_LENGTH];
      enum companion_action_kind kind;
      const char *label = companion_core_action(wimp->core, i, &kind,
            value, sizeof(value));
      if (!label)
         continue;
      if (kind == COMPANION_ACTION_INFO)
      {
         item = [menu addItemWithTitle:[NSString stringWithFormat:@"%@: %@",
               BOXSTRING(label), BOXSTRING(value)] action:NULL keyEquivalent:@""];
         [item setEnabled:NO];
         [menu addItem:[NSMenuItem separatorItem]];
         continue;
      }
      item = [menu addItemWithTitle:kind == COMPANION_ACTION_RUN
            ? BOXSTRING(label)
            : [NSString stringWithFormat:@"%@...", BOXSTRING(label)]
         action:@selector(actionChosen:) keyEquivalent:@""];
      [item setTarget:self];
      [item setTag:(NSInteger)i];
   }
   [NSMenu popUpContextMenu:menu withEvent:[NSApp currentEvent] forView:sender];
}

- (void)actionChosen:(id)sender
{
   NSString *arg = nil;
   enum companion_action_kind kind;
   size_t i = (size_t)[sender tag];
   const char *label;
   if (!wimp)
      return;
   companion_core_actions_build(wimp->core,
         (enum companion_action_list)actionList);
   if (!(label = companion_core_action(wimp->core, i, &kind, NULL, 0)))
      return;
   if (kind != COMPANION_ACTION_RUN)
   {
      char dir[PATH_MAX_LENGTH];
      companion_core_action_browse(wimp->core, i, dir, sizeof(dir));
      if (!(arg = [self pickFile:label dir:dir
                  save:kind == COMPANION_ACTION_NAME]))
         return;
      /* a name is saved under the entry's own folder */
      if (kind == COMPANION_ACTION_NAME)
         arg = [[arg lastPathComponent] stringByDeletingPathExtension];
   }
   companion_core_action_run(wimp->core, i, arg ? [arg UTF8String] : NULL);
   /* what the action changed, on the next pass */
   if (optsWindow)
      [self performSelector:@selector(optsRefresh) withObject:nil afterDelay:0];
   if (shpWindow)
      [self shpRefreshSoon];
}

- (void)optionManage:(id)sender
{
   [self actionsPopup:COMPANION_ACTIONS_CORE_OPTIONS sender:sender extra:nil];
}

- (void)optionOverrides:(id)sender
{
   [self actionsPopup:COMPANION_ACTIONS_OVERRIDES sender:sender extra:nil];
}

- (void)presetLoadChosen:(id)sender
{
   char dir[PATH_MAX_LENGTH];
   NSString *path;
   if (!wimp)
      return;
   companion_core_shader_preset_browse(wimp->core, false, dir, sizeof(dir), NULL, 0);
   if ((path = [self pickFile:msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET) dir:dir save:NO]))
      companion_core_shader_preset_load(wimp->core, [path UTF8String],
            (enum companion_shader_load)[sender tag]);
   [self shpRefreshSoon];
}

/* A pass's edit k as tag n * 16 + k: k < 3 a filter, then 3 + a
 * scale, then up, down and remove; -1 adds a pass, -2 removes all */
#define CC_PASS_UP     (3 + COMPANION_SHADER_SCALE_MAX + 1)
#define CC_PASS_DOWN   (CC_PASS_UP + 1)
#define CC_PASS_REMOVE (CC_PASS_UP + 2)

- (NSMenuItem*)addPassItem:(NSMenu*)menu title:(NSString*)title tag:(NSInteger)tag
{
   NSMenuItem *item = [menu addItemWithTitle:title action:@selector(passChosen:)
      keyEquivalent:@""];
   [item setTarget:self];
   [item setTag:tag];
   return item;
}

- (void)passChosen:(id)sender
{
   companion_shader_pass_t pass;
   NSInteger tag = [sender tag];
   size_t i;
   unsigned k;
   if (!wimp)
      return;
   if (tag == -2)
      companion_core_shader_pass_remove(wimp->core, (size_t)-1);
   else if (tag == -1)
   {
      char dir[PATH_MAX_LENGTH];
      NSString *path;
      companion_core_shader_preset_browse(wimp->core, true, dir, sizeof(dir),
            NULL, 0);
      if ((path = [self pickFile:msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS) dir:dir save:NO]))
         companion_core_shader_pass_add(wimp->core, [path UTF8String]);
   }
   else if (tag >= 0)
   {
      i = (size_t)(tag / 16);
      k = (unsigned)(tag % 16);
      if (companion_core_shader_pass(wimp->core, i, &pass))
      {
         if (k < 3)
            companion_core_shader_pass_set(wimp->core, i, k, pass.scale);
         else if (k < CC_PASS_UP)
            companion_core_shader_pass_set(wimp->core, i, pass.filter, k - 3);
         else if (k == CC_PASS_UP || k == CC_PASS_DOWN)
            companion_core_shader_pass_move(wimp->core, i, k == CC_PASS_UP);
         else if (k == CC_PASS_REMOVE)
            companion_core_shader_pass_remove(wimp->core, i);
      }
   }
   [self shpRefreshSoon];
}

/* --- Shader Parameters form -------------------------------------------
 * The shader settings, Load / Save / Remove Passes / Apply, then a box
 * per pass (filter, scale, order) with its parameters: a check box, or
 * a slider and its value, and Reset; as Qt's and Win32's. */

- (void)showShaderParams:(id)sender
{
   if (!shpWindow)
   {
      RACompanionFormView *body = nil;
      shpWindow = [self makeFormWindow:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS) body:&body];
      shpBody   = body;
      [self windowRowRestore:shpWindow row:COMPANION_WINDOW_SHADER_PARAMS];
   }
   shpBuilt = NO;
   [self shpRefresh];
   [shpWindow setAlphaValue:companion_core_quick_menu_opacity()];
   [shpWindow makeKeyAndOrderFront:nil];
}

- (void)shpSimText:(unsigned)dims
{
   char text[16];
   id c;
   if ((c = [shpBody viewWithTag:CC_SHP_SIM_W]))
   {
      snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_W(dims));
      [c setStringValue:BOXSTRING(text)];
   }
   if ((c = [shpBody viewWithTag:CC_SHP_SIM_H]))
   {
      snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_H(dims));
      [c setStringValue:BOXSTRING(text)];
   }
}

- (CGFloat)shpBuildTop:(CGFloat)y width:(CGFloat)w
{
   static const enum msg_hash_enums top[CC_SHP_TOP_MAX] = {
      MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE,
      MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_REFERENCE,
      MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES,
      MENU_ENUM_LABEL_VIDEO_SHADER_REMEMBER_LAST_DIR,
      MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES
   };
   size_t k;
   CGFloat m    = CC_FORM_M;
   CGFloat step = 26;
   CGFloat colw = (w - 3 * m) / 2;
   CGFloat gh   = 30 + 3 * step + 6;
   CGFloat rx   = 2 * m + colw;
   rarch_setting_t *wset, *hset;

   for (k = 0; k < CC_SHP_TOP_MAX; k++)
      shpTop[k] = companion_msetting_find(top[k]);
   wset = companion_msetting_find(MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_WIDTH);
   hset = companion_msetting_find(MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_HEIGHT);
   if (!shpTop[0])
      return y;

   [self formBox:shpBody title:NULL frame:NSMakeRect(m, y, colw, gh)];
   for (k = 0; k < CC_SHP_TOP_MAX - 1; k++)
      if (shpTop[k])
         [self formCheck:shpBody title:shpTop[k]->short_description
            action:@selector(shpTopChosen:) tag:CC_SHP_TOP + (NSInteger)k
            frame:NSMakeRect(m + 8, y + 6 + (k ? 24 + (k - 1) * step : 0),
               colw - 16, CC_FORM_H)];

   if (shpTop[CC_SHP_TOP_MAX - 1] && wset && hset)
   {
      CGFloat lw = 100, bw = 56;
      CGFloat ex = rx + 8 + lw;
      CGFloat ew = rx + colw - 8 - bw - 4 - ex;
      [self formBox:shpBody title:NULL frame:NSMakeRect(rx, y, colw, gh)];
      [self formCheck:shpBody title:shpTop[CC_SHP_TOP_MAX - 1]->short_description
         action:@selector(shpTopChosen:) tag:CC_SHP_TOP + CC_SHP_TOP_MAX - 1
         frame:NSMakeRect(rx + 8, y + 6, colw - 16, CC_FORM_H)];
      [self formLabel:shpBody text:wset->short_description
         frame:NSMakeRect(rx + 8, y + 34, lw, 18) bold:NO];
      [self formField:shpBody action:NULL tag:CC_SHP_SIM_W
         frame:NSMakeRect(ex, y + 30, ew, CC_FORM_H)];
      [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET)
         action:@selector(shpSimReset:) tag:CC_SHP_SIM_RESET
         frame:NSMakeRect(rx + colw - 8 - bw, y + 29, bw, 24)];
      [self formLabel:shpBody text:hset->short_description
         frame:NSMakeRect(rx + 8, y + 34 + step, lw, 18) bold:NO];
      [self formField:shpBody action:NULL tag:CC_SHP_SIM_H
         frame:NSMakeRect(ex, y + 30 + step, ew, CC_FORM_H)];
      [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SET)
         action:@selector(shpSimSet:) tag:CC_SHP_SIM_SET
         frame:NSMakeRect(rx + colw - 8 - bw, y + 29 + step, bw, 24)];
      [self shpSimText:companion_core_shader_sim_res(wimp->core,
            COMPANION_SIM_RES_CURRENT)];
   }
   return y + gh + m;
}

- (CGFloat)shpBuildParam:(size_t)j y:(CGFloat)y x0:(CGFloat)x0 x1:(CGFloat)x1
{
   enum companion_shader_param_kind kind =
      companion_core_shader_param_kind(wimp->core, j);
   NSInteger tag    = CC_SHP_PARAM + CC_SHP_STEP * (NSInteger)j;
   CGFloat rw       = 60, ew = 70;
   CGFloat lw       = (x1 - x0) * 2 / 5;
   CGFloat cx       = x0 + lw + 8;
   CGFloat cw       = x1 - rw - 8 - cx;
   const char *desc = companion_core_shader_param_desc(wimp->core, j);

   if (kind == COMPANION_SHADER_PARAM_NONE || !desc)
      return y;
   if (kind == COMPANION_SHADER_PARAM_HEADING)
   {
      [self formLabel:shpBody text:desc frame:NSMakeRect(x0, y + 4,
            x1 - x0, 18) bold:YES];
      [self formBox:shpBody title:NULL frame:NSMakeRect(x0, y + 24, x1 - x0, 1)];
      return y + 32;
   }
   [self formLabel:shpBody text:desc frame:NSMakeRect(x0, y + 4, lw, 18) bold:NO];
   if (kind == COMPANION_SHADER_PARAM_CHECK)
      [self formCheck:shpBody title:"" action:@selector(shpParamCheck:)
         tag:tag frame:NSMakeRect(cx, y, cw, CC_FORM_H)];
   else
   {
      NSSlider *s = [[[NSSlider alloc] initWithFrame:NSMakeRect(cx, y,
               cw - ew - 4, CC_FORM_H)] autorelease_compat];
      [s setMinValue:0];
      [s setMaxValue:COMPANION_SHADER_SLIDER_MAX];
      [s setContinuous:YES];
      [s setTarget:self];
      [s setAction:@selector(shpParamSlid:)];
      [s setTag:tag];
      [shpBody addSubview:s];
      [self formField:shpBody action:@selector(shpParamTyped:) tag:tag + 2
         frame:NSMakeRect(cx + cw - ew, y, ew, CC_FORM_H)];
   }
   [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET)
      action:@selector(shpParamReset:) tag:tag + 1
      frame:NSMakeRect(x1 - rw, y - 1, rw, 24)];
   [self shpSyncParam:j];
   return y + 30;
}

- (CGFloat)shpBuildPass:(size_t)i passes:(size_t)passes params:(size_t)params
      y:(CGFloat)y width:(CGFloat)w
{
   companion_shader_pass_t pass;
   char name[NAME_MAX_LENGTH], text[NAME_MAX_LENGTH];
   unsigned k;
   size_t j;
   NSBox *box;
   NSPopUpButton *p;
   NSButton *b;
   NSMenu *menu;
   NSMenuItem *item;
   CGFloat m   = CC_FORM_M;
   CGFloat top = y;
   CGFloat x0  = m + 10;
   CGFloat x1  = w - m - 10;
   CGFloat x   = x1;
   CGFloat bw  = 50;
   CGFloat lw  = 50;
   NSInteger tag = CC_SHP_PASS + CC_SHP_STEP * (NSInteger)i;

   if (!companion_core_shader_pass(wimp->core, i, &pass))
      return y;
   companion_core_shader_pass_name(wimp->core, i, name, sizeof(name));
   if (!name[0] || !pass.path || !pass.path[0])
      return y;

   box = [self formBox:shpBody title:name frame:NSMakeRect(m, top, w - 2 * m, 40)];
   /* Qt's right-click on a pass: reset it, or all passes */
   menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_RESET_PASS))
      action:@selector(shaderResetPass:) keyEquivalent:@""];
   [item setTarget:self];
   [item setTag:(NSInteger)i];
   item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_RESET_ALL_PASSES))
      action:@selector(shaderResetPass:) keyEquivalent:@""];
   [item setTarget:self];
   [item setTag:-1];
   [box setMenu:menu];
   y += 24;

   x -= bw;
   b  = [self formButton:shpBody title:"Down" action:@selector(shpPassMove:)
      tag:tag + 3 frame:NSMakeRect(x, y, bw, 24)];
   [b setEnabled:i + 1 < passes];
   x -= bw + 4;
   b  = [self formButton:shpBody title:"Up" action:@selector(shpPassMove:)
      tag:tag + 2 frame:NSMakeRect(x, y, bw, 24)];
   [b setEnabled:i > 0];
   x -= 16 + 90;
   p  = [self formPopup:shpBody action:@selector(shpPassChosen:) tag:tag + 1
      frame:NSMakeRect(x, y, 90, 24)];
   for (k = 0; k <= COMPANION_SHADER_SCALE_MAX; k++)
   {
      if (k)
         snprintf(text, sizeof(text), "%ux", k);
      else
         strlcpy(text, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE), sizeof(text));
      [self formPopup:p add:text tag:(NSInteger)k];
   }
   [p selectItemAtIndex:(NSInteger)pass.scale];
   x -= lw;
   snprintf(text, sizeof(text), "%s:", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCALE));
   [[self formLabel:shpBody text:text frame:NSMakeRect(x, y + 4, lw - 4, 18) bold:NO]
      setAlignment:NSRightTextAlignment];
   x -= 8 + 110;
   p  = [self formPopup:shpBody action:@selector(shpPassChosen:) tag:tag
      frame:NSMakeRect(x, y, 110, 24)];
   for (k = 0; companion_core_shader_filter_label(k); k++)
      [self formPopup:p add:companion_core_shader_filter_label(k) tag:(NSInteger)k];
   [p selectItemAtIndex:(NSInteger)pass.filter];
   x -= lw;
   snprintf(text, sizeof(text), "%s:", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILTER));
   [[self formLabel:shpBody text:text frame:NSMakeRect(x, y + 4, lw - 4, 18) bold:NO]
      setAlignment:NSRightTextAlignment];
   y += 32;

   for (j = 0; j < params; j++)
      if (companion_core_shader_param_pass(wimp->core, j) == (int)i)
         y = [self shpBuildParam:j y:y x0:x0 x1:x1];

   y += 6;
   [box setFrame:NSMakeRect(m, top, w - 2 * m, y - top)];
   return y + m;
}

- (void)shpBuild
{
   char title[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   size_t i, passes, params;
   BOOL any    = NO;
   CGFloat w   = [self formWidth:shpBody];
   CGFloat m   = CC_FORM_M;
   CGFloat bw  = 110;
   CGFloat y   = m;

   [self formClear:shpBody];
   companion_core_shader_title(wimp->core, title, sizeof(title));
   [shpWindow setTitle:BOXSTRING(title)];
   y = [self shpBuildTop:y width:w];
   [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD)
      action:@selector(shpLoad:) tag:0 frame:NSMakeRect(m, y, bw, 26)];
   [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SAVE)
      action:@selector(shpSave:) tag:0 frame:NSMakeRect(2 * m + bw, y, bw, 26)];
   [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_REMOVE_PASSES)
      action:@selector(shpRemove:) tag:0
      frame:NSMakeRect(3 * m + 2 * bw, y, bw + 20, 26)];
   [self formButton:shpBody title:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_APPLY)
      action:@selector(shaderApply:) tag:0
      frame:NSMakeRect(4 * m + 3 * bw + 20, y, bw, 26)];
   y += 26 + m;

   passes = companion_core_shader_pass_count(wimp->core);
   params = companion_core_shader_param_count(wimp->core);
   for (i = 0; i < passes; i++)
   {
      CGFloat before = y;
      y   = [self shpBuildPass:i passes:passes params:params y:y width:w];
      any = any || y != before;
   }
   if (!any)
   {
      [[self formLabel:shpBody text:msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_SHADER_NO_PASSES)
         frame:NSMakeRect(m, y + m, w - 2 * m, 18) bold:NO]
         setAlignment:NSCenterTextAlignment];
      y += 26 + 2 * m;
   }
   shpStructure = companion_core_shader_structure(wimp->core);
   shpBuilt     = YES;
   [self shpSyncTop];
   [self formFinish:shpBody height:y];
}

/* A parameter's value in its controls, without a layout */
- (void)shpSyncParam:(size_t)j
{
   char text[64];
   NSInteger tag = CC_SHP_PARAM + CC_SHP_STEP * (NSInteger)j;
   enum companion_shader_param_kind kind =
      companion_core_shader_param_kind(wimp->core, j);
   id c = [shpBody viewWithTag:tag];
   if (!c || kind == COMPANION_SHADER_PARAM_HEADING)
      return;
   shpSyncing = YES;
   if (kind == COMPANION_SHADER_PARAM_CHECK)
   {
      float min = 0, max = 0, step = 0;
      companion_core_shader_param_range(wimp->core, j, &min, &max, &step, NULL);
      [c setState:companion_core_shader_param_current(wimp->core, j) == max
         ? NSControlStateValueOn : NSControlStateValueOff];
   }
   else
   {
      [c setIntValue:(int)companion_core_shader_param_slider(wimp->core, j)];
      if ((c = [shpBody viewWithTag:tag + 2]))
      {
         companion_core_shader_param_text(wimp->core, j, text, sizeof(text));
         [c setStringValue:BOXSTRING(text)];
      }
   }
   shpSyncing = NO;
}

- (void)shpSyncTop
{
   static const NSInteger sim[] = {
      CC_SHP_SIM_W, CC_SHP_SIM_H, CC_SHP_SIM_RESET, CC_SHP_SIM_SET
   };
   size_t k;
   id c;
   BOOL on  = shpTop[0] && companion_msetting_get(shpTop[0]) != 0.0;
   BOOL simOn = shpTop[CC_SHP_TOP_MAX - 1]
      && companion_msetting_get(shpTop[CC_SHP_TOP_MAX - 1]) != 0.0;
   shpSyncing = YES;
   for (k = 0; k < CC_SHP_TOP_MAX; k++)
   {
      if (!shpTop[k] || !(c = [shpBody viewWithTag:CC_SHP_TOP + (NSInteger)k]))
         continue;
      [c setState:companion_msetting_get(shpTop[k]) != 0.0
         ? NSControlStateValueOn : NSControlStateValueOff];
      if (k && k < CC_SHP_TOP_MAX - 1)
         [c setEnabled:on];
   }
   for (k = 0; k < ARRAY_SIZE(sim); k++)
      if ((c = [shpBody viewWithTag:sim[k]]))
         [c setEnabled:simOn];
   shpSyncing = NO;
}

/* The same layout takes the values in place, another is laid out again */
- (void)shpRefresh
{
   size_t j, n;
   char title[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   if (!wimp || !shpBody)
      return;
   if (!shpBuilt || shpStructure != companion_core_shader_structure(wimp->core))
   {
      [self shpBuild];
      return;
   }
   companion_core_shader_title(wimp->core, title, sizeof(title));
   [shpWindow setTitle:BOXSTRING(title)];
   n = companion_core_shader_param_count(wimp->core);
   for (j = 0; j < n; j++)
      [self shpSyncParam:j];
   [self shpSyncTop];
}

/* Laid out again on the next pass: the sender is among what goes */
- (void)shpRefreshSoon
{
   [self performSelector:@selector(shpRefresh) withObject:nil afterDelay:0];
}

- (void)shpParamSlid:(id)sender
{
   size_t j = (size_t)(([sender tag] - CC_SHP_PARAM) / CC_SHP_STEP);
   char text[64];
   id c;
   if (!wimp || shpSyncing)
      return;
   companion_core_shader_param_set_slider(wimp->core, j, (unsigned)[sender intValue]);
   if ((c = [shpBody viewWithTag:[sender tag] + 2]))
   {
      companion_core_shader_param_text(wimp->core, j, text, sizeof(text));
      [c setStringValue:BOXSTRING(text)];
   }
}

- (void)shpParamTyped:(id)sender
{
   size_t j = (size_t)(([sender tag] - 2 - CC_SHP_PARAM) / CC_SHP_STEP);
   if (!wimp || shpSyncing)
      return;
   companion_core_shader_param_set(wimp->core, j, [sender floatValue]);
   [self shpSyncParam:j];
}

- (void)shpParamCheck:(id)sender
{
   size_t j = (size_t)(([sender tag] - CC_SHP_PARAM) / CC_SHP_STEP);
   float min = 0, max = 0, step = 0;
   if (     !wimp || shpSyncing
         || !companion_core_shader_param_range(wimp->core, j, &min, &max, &step, NULL))
      return;
   companion_core_shader_param_set(wimp->core, j,
         [sender state] == NSControlStateValueOn ? max : min);
}

- (void)shpParamReset:(id)sender
{
   size_t j = (size_t)(([sender tag] - 1 - CC_SHP_PARAM) / CC_SHP_STEP);
   if (!wimp)
      return;
   companion_core_shader_param_reset(wimp->core, j);
   [self shpSyncParam:j];
}

- (void)shaderResetPass:(id)sender
{
   if (!wimp)
      return;
   companion_core_shader_param_reset_pass(wimp->core, (int)[sender tag]);
   [self shpRefresh];
}

- (void)shpPassChosen:(id)sender
{
   companion_shader_pass_t pass;
   NSInteger off = [sender tag] - CC_SHP_PASS;
   size_t i      = (size_t)(off / CC_SHP_STEP);
   unsigned v    = (unsigned)[[sender selectedItem] tag];
   if (!wimp || !companion_core_shader_pass(wimp->core, i, &pass))
      return;
   if (off % CC_SHP_STEP == 0)
      companion_core_shader_pass_set(wimp->core, i, v, pass.scale);
   else
      companion_core_shader_pass_set(wimp->core, i, pass.filter, v);
}

- (void)shpPassMove:(id)sender
{
   NSInteger off = [sender tag] - CC_SHP_PASS;
   if (!wimp)
      return;
   companion_core_shader_pass_move(wimp->core, (size_t)(off / CC_SHP_STEP),
         off % CC_SHP_STEP == 2);
   [self shpRefreshSoon];
}

- (void)shpTopChosen:(id)sender
{
   rarch_setting_t *setting;
   NSInteger k = [sender tag] - CC_SHP_TOP;
   if (shpSyncing || k < 0 || k >= CC_SHP_TOP_MAX || !(setting = shpTop[k]))
      return;
   companion_msetting_set(setting,
         [sender state] == NSControlStateValueOn ? 1.0 : 0.0);
   [self shpSyncTop];
}

- (void)shpSimReset:(id)sender
{
   if (wimp)
      [self shpSimText:companion_core_shader_sim_res(wimp->core,
            COMPANION_SIM_RES_DEFAULT)];
}

- (void)shpSimSet:(id)sender
{
   id cw = [shpBody viewWithTag:CC_SHP_SIM_W];
   id ch = [shpBody viewWithTag:CC_SHP_SIM_H];
   if (wimp && cw && ch)
      companion_core_shader_sim_res_set(wimp->core,
            VIDEO_SCALE_PACK([cw intValue], [ch intValue]));
}

/* Load: a preset as it is, before or after the passes; or a pass */
- (void)shpLoad:(id)sender
{
   static const enum msg_hash_enums labels[] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET,
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_PREPEND,
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_APPEND
   };
   NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
   NSInteger i;
   for (i = 0; i < 3; i++)
   {
      NSMenuItem *item = [menu addItemWithTitle:[NSString stringWithFormat:@"%@...",
            BOXSTRING(msg_hash_to_str(labels[i]))]
         action:@selector(presetLoadChosen:) keyEquivalent:@""];
      [item setTarget:self];
      /* the order of enum companion_shader_load */
      [item setTag:i];
   }
   [self addPassItem:menu title:BOXSTRING(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS)) tag:-1];
   [NSMenu popUpContextMenu:menu withEvent:[NSApp currentEvent] forView:sender];
}

- (void)shpSave:(id)sender
{
   [self actionsPopup:COMPANION_ACTIONS_SHADER_PRESETS sender:sender extra:nil];
}

/* Remove Passes: one of them, or all */
- (void)shpRemove:(id)sender
{
   char name[NAME_MAX_LENGTH];
   size_t i, n;
   NSMenu *menu = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
   if (!wimp)
      return;
   n = companion_core_shader_pass_count(wimp->core);
   for (i = 0; i < n; i++)
   {
      companion_core_shader_pass_name(wimp->core, i, name, sizeof(name));
      if (!name[0])
         snprintf(name, sizeof(name), "%u", (unsigned)(i + 1));
      [self addPassItem:menu title:BOXSTRING(name)
         tag:(NSInteger)i * 16 + CC_PASS_REMOVE];
   }
   [self addPassItem:menu title:BOXSTRING(msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_SHADER_CLEAR_ALL_PASSES)) tag:-2];
   [NSMenu popUpContextMenu:menu withEvent:[NSApp currentEvent] forView:sender];
}

/* --- Controls window (companion_controls) -----------------------------
 * The port, its mapped port, device type and analog to digital type
 * above a table of the core's inputs and the controller buttons that
 * give them; double-click (or Detect) sets one by pressing a button.
 * The settings page lists turbo, haptic and analog settings in the same
 * table: a check box toggles, a choice cycles, a number is typed. */

#define CC_CTL_ROWS_MAX (3 * (COMPANION_CONTROLS_SETTINGS_MAX + 1))

- (NSPopUpButton*)ctlPopup:(SEL)sel frame:(NSRect)fr
{
   NSPopUpButton *pb = [self makePopup:sel];
   [pb setFrame:fr];
   [pb setAutoresizingMask:NSViewMinYMargin | NSViewMaxXMargin];
   [[ctlWindow contentView] addSubview:pb];
   return RETAIN_COMPAT(pb);
}

- (NSTextField*)ctlLabel:(const char*)text frame:(NSRect)fr
{
   NSTextField *l = [self makeLabel:text];
   [l setFrame:fr];
   [l setAutoresizingMask:NSViewMinYMargin | NSViewMaxXMargin];
   [[ctlWindow contentView] addSubview:l];
   return RETAIN_COMPAT(l);
}

- (NSButton*)ctlButton:(const char*)title action:(SEL)sel frame:(NSRect)fr
      mask:(NSUInteger)mask
{
   NSButton *b = [self makeButton:title action:sel];
   [b setFrame:fr];
   [b setAutoresizingMask:mask];
   [[ctlWindow contentView] addSubview:b];
   return RETAIN_COMPAT(b);
}

- (void)showControls:(id)sender
{
   (void)sender;
   if (!wimp)
      return;
   if (!ctlWindow)
   {
      NSTableView *tv = nil;
      NSView *cv;
      NSScrollView *sv;
      CGFloat top;
      companion_controls_init(&ctl);
      ctlHintRow = -1;
      ctlWindow = [self makeTableWindow:msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS)
         columns:[NSArray arrayWithObjects:@"Input", @"Mapped To", nil]
         ids:[NSArray arrayWithObjects:@"clabel", @"cval", nil]
         widths:[NSArray arrayWithObjects:[NSNumber numberWithDouble:200.0],
            [NSNumber numberWithDouble:380.0], nil]
         table:&tv
         buttons:[NSArray array] actions:[NSArray array]];
      ctlTable = tv;
      [ctlWindow setContentSize:NSMakeSize(640, 480)];
      cv  = [ctlWindow contentView];
      sv  = [ctlTable enclosingScrollView];
      top = [cv bounds].size.height;
      [sv setFrame:NSMakeRect(0, 40, 640, top - 40 - 96)];
      ctlPort      = [self ctlPopup:@selector(ctlPortChosen:)
         frame:NSMakeRect(8, top - 32, 110, 24)];
      ctlMappedLbl = [self ctlLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_REMAP_PORT)
         frame:NSMakeRect(126, top - 30, 110, 18)];
      ctlMapped    = [self ctlPopup:@selector(ctlMappedChosen:)
         frame:NSMakeRect(240, top - 32, 110, 24)];
      ctlPage      = [self ctlButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS_TAB)
         action:@selector(ctlPageToggle:) frame:NSMakeRect(640 - 128, top - 32, 120, 24)
         mask:NSViewMinYMargin | NSViewMinXMargin];
      ctlDeviceLbl = [self ctlLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_TYPE)
         frame:NSMakeRect(8, top - 62, 110, 18)];
      ctlDevice    = [self ctlPopup:@selector(ctlDeviceChosen:)
         frame:NSMakeRect(122, top - 64, 200, 24)];
      ctlAdcLbl    = [self ctlLabel:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_ADC_TYPE)
         frame:NSMakeRect(330, top - 62, 130, 18)];
      ctlAdc       = [self ctlPopup:@selector(ctlAdcChosen:)
         frame:NSMakeRect(464, top - 64, 168, 24)];
      ctlTitle     = [self ctlLabel:"" frame:NSMakeRect(8, top - 90, 624, 18)];
      [ctlTitle setAutoresizingMask:NSViewMinYMargin | NSViewWidthSizable];
      ctlDetect    = [self ctlButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DETECT)
         action:@selector(ctlDetect:) frame:NSMakeRect(8, 8, 100, 24)
         mask:NSViewMaxXMargin | NSViewMaxYMargin];
      ctlClear     = [self ctlButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CLEAR_SETTING)
         action:@selector(ctlClear:) frame:NSMakeRect(116, 8, 100, 24)
         mask:NSViewMaxXMargin | NSViewMaxYMargin];
      ctlDefault   = [self ctlButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_BIND_DEFAULT)
         action:@selector(ctlDefault:) frame:NSMakeRect(224, 8, 100, 24)
         mask:NSViewMaxXMargin | NSViewMaxYMargin];
      ctlManage    = [self ctlButton:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_REMAP_FILE_MANAGER_LIST)
         action:@selector(ctlManage:) frame:NSMakeRect(640 - 208, 8, 200, 24)
         mask:NSViewMinXMargin | NSViewMaxYMargin];
      [ctlTable setTarget:self];
      [ctlTable setDoubleAction:@selector(ctlActivate:)];
      [[ctlTable tableColumnWithIdentifier:@"cval"] setEditable:YES];
      [self windowRowRestore:ctlWindow row:COMPANION_WINDOW_CONTROLS];
      [ctlWindow setDelegate:(id)self];
   }
   ctl.built = false;
   [self ctlRefresh];
   [ctlWindow setAlphaValue:companion_core_quick_menu_opacity()];
   [ctlWindow makeKeyAndOrderFront:nil];
}

- (void)ctlFillPopups
{
   char text[NAME_MAX_LENGTH];
   unsigned i, mapped = companion_controls_mapped_port(&ctl);
   unsigned remap     = companion_controls_remap_port(&ctl);
   size_t n, types    = companion_controls_device_count(&ctl);
   rarch_setting_t *adc;

   [ctlPort removeAllItems];
   for (i = 0; i < MAX_USERS; i++)
   {
      companion_controls_port_label(i, text, sizeof(text));
      [ctlPort addItemWithTitle:BOXSTRING(text)];
      [[ctlPort lastItem] setTag:(NSInteger)i];
   }
   [ctlPort selectItemAtIndex:(NSInteger)ctl.user];

   [ctlMapped removeAllItems];
   [ctlMapped addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE))];
   [[ctlMapped lastItem] setTag:MAX_USERS];
   for (i = 0; i < MAX_USERS; i++)
   {
      companion_controls_port_label(i, text, sizeof(text));
      [ctlMapped addItemWithTitle:BOXSTRING(text)];
      [[ctlMapped lastItem] setTag:(NSInteger)i];
   }
   [ctlMapped selectItemAtIndex:remap >= MAX_USERS ? 0 : (NSInteger)remap + 1];

   [ctlDevice removeAllItems];
   if (mapped < MAX_USERS)
   {
      for (n = 0; n < types; n++)
      {
         unsigned device;
         bool current;
         if (!companion_controls_device(&ctl, n, &device, text,
                  sizeof(text), &current))
            break;
         /* titles can repeat: an item each regardless */
         [ctlDevice addItemWithTitle:@""];
         [[ctlDevice lastItem] setTitle:BOXSTRING(text)];
         [[ctlDevice lastItem] setTag:(NSInteger)device];
         if (current)
            [ctlDevice selectItem:[ctlDevice lastItem]];
      }
      [ctlDevice setEnabled:YES];
   }
   else
   {
      [ctlDevice addItemWithTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE))];
      [ctlDevice setEnabled:NO];
   }

   [ctlAdc removeAllItems];
   adc = companion_controls_adc_setting(&ctl);
   [ctlAdc setHidden:adc ? NO : YES];
   [ctlAdcLbl setHidden:adc ? NO : YES];
   if (adc)
   {
      unsigned cur = (unsigned)companion_msetting_get(adc);
      n = companion_msetting_choice_count(adc);
      for (i = 0; i < n; i++)
      {
         unsigned value;
         if (!companion_msetting_choice(adc, i, &value, text, sizeof(text)))
            break;
         [ctlAdc addItemWithTitle:@""];
         [[ctlAdc lastItem] setTitle:BOXSTRING(text)];
         [[ctlAdc lastItem] setTag:(NSInteger)value];
         if (value == cur)
            [ctlAdc selectItem:[ctlAdc lastItem]];
      }
   }
}

/* The settings page's rows: a group's title, then its settings */
- (void)ctlBuildSettings
{
   static const enum msg_hash_enums titles[3] = {
      MENU_ENUM_LABEL_VALUE_INPUT_TURBO_FIRE_SETTINGS,
      MENU_ENUM_LABEL_VALUE_INPUT_HAPTIC_FEEDBACK_SETTINGS,
      MENU_ENUM_LABEL_VALUE_QT_CONTROLS_ANALOG
   };
   unsigned g;
   ctlRows = 0;
   for (g = 0; g < 3; g++)
   {
      rarch_setting_t *list[COMPANION_CONTROLS_SETTINGS_MAX];
      size_t i, n = companion_controls_settings(
            (enum companion_controls_group)g, list, ARRAY_SIZE(list));
      if (!n || ctlRows >= CC_CTL_ROWS_MAX)
         continue;
      ctlSetting[ctlRows]  = NULL;
      ctlHeading[ctlRows++] = titles[g];
      for (i = 0; i < n && ctlRows < CC_CTL_ROWS_MAX; i++)
      {
         ctlSetting[ctlRows]  = list[i];
         ctlHeading[ctlRows++] = (enum msg_hash_enums)0;
      }
   }
}

- (void)ctlRefresh
{
   char core[NAME_MAX_LENGTH], who[NAME_MAX_LENGTH + 64];
   BOOL page = ctl.settings_page ? YES : NO;
   if (!ctlWindow)
      return;
   if (page)
      [self ctlBuildSettings];
   else if (companion_controls_stale(&ctl))
   {
      [self ctlFillPopups];
      companion_controls_mark_built(&ctl);
   }
   companion_controls_title(&ctl, core, sizeof(core), who, sizeof(who));
   [ctlTitle setStringValue:page ? @"" : [NSString stringWithFormat:@"%@  %@",
      BOXSTRING(core), BOXSTRING(who)]];
   [ctlPort setHidden:page];
   [ctlMapped setHidden:page];
   [ctlMappedLbl setHidden:page];
   [ctlDevice setHidden:page];
   [ctlDeviceLbl setHidden:page];
   [ctlAdc setHidden:page || !companion_controls_adc_setting(&ctl)];
   [ctlAdcLbl setHidden:page || !companion_controls_adc_setting(&ctl)];
   [ctlDetect setHidden:page];
   [ctlClear setHidden:page];
   [ctlManage setHidden:page
      || !companion_core_actions_build(wimp->core, COMPANION_ACTIONS_REMAPS)];
   [ctlDefault setTitle:BOXSTRING(msg_hash_to_str(page
            ? MENU_ENUM_LABEL_VALUE_QT_RESET
            : MENU_ENUM_LABEL_VALUE_QT_BIND_DEFAULT))];
   [ctlPage setTitle:BOXSTRING(msg_hash_to_str(page
            ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
            : MENU_ENUM_LABEL_VALUE_SETTINGS_TAB))];
   [ctlTable reloadData];
}

/* Once a frame while a button is being looked for */
- (void)controlsIterate
{
   if (     ctlWindow && ctl.detecting
         && companion_controls_detect_iterate(&ctl))
      [ctlTable reloadData];
}

- (void)ctlPortChosen:(id)sender
{
   companion_controls_detect_stop(&ctl);
   ctl.user  = (unsigned)[[sender selectedItem] tag];
   ctl.built = false;
   [self ctlRefresh];
}

- (void)ctlMappedChosen:(id)sender
{
   companion_controls_detect_stop(&ctl);
   companion_controls_set_remap_port(&ctl, (unsigned)[[sender selectedItem] tag]);
   ctl.built = false;
   [self ctlRefresh];
}

- (void)ctlDeviceChosen:(id)sender
{
   companion_controls_detect_stop(&ctl);
   companion_controls_set_device(&ctl, (unsigned)[[sender selectedItem] tag]);
   ctl.built = false;
   [self ctlRefresh];
}

- (void)ctlAdcChosen:(id)sender
{
   rarch_setting_t *adc = companion_controls_adc_setting(&ctl);
   if (adc)
      companion_msetting_set(adc, (double)[[sender selectedItem] tag]);
}

- (void)ctlPageToggle:(id)sender
{
   (void)sender;
   companion_controls_detect_stop(&ctl);
   ctl.settings_page = !ctl.settings_page;
   ctl.built         = false;
   [self ctlRefresh];
}

- (void)ctlManage:(id)sender
{
   [self actionsPopup:COMPANION_ACTIONS_REMAPS sender:sender extra:nil];
}

- (BOOL)ctlInputRow:(NSInteger)row into:(companion_controls_row_t*)dst
      mapped:(BOOL)mapped
{
   size_t cursor = 0;
   NSInteger i   = 0;
   if (row < 0 || ctl.settings_page)
      return NO;
   if (ctlHintRow >= 0 && row >= ctlHintRow)
   {
      i      = ctlHintRow;
      cursor = ctlHintCursor;
   }
   for (; i < row; i++)
      if (!companion_controls_row_next(&ctl, &cursor, NULL, false))
         return NO;
   ctlHintRow    = row;
   ctlHintCursor = cursor;
   return companion_controls_row_next(&ctl, &cursor, dst, mapped ? true : false);
}

- (rarch_setting_t*)ctlSettingRow:(NSInteger)row
{
   return (ctl.settings_page && row >= 0 && (size_t)row < ctlRows)
      ? ctlSetting[row] : NULL;
}

- (void)ctlDetect:(id)sender
{
   companion_controls_row_t r;
   (void)sender;
   if ([self ctlInputRow:[self actionRowIn:ctlTable] into:&r mapped:NO])
   {
      companion_controls_detect_start(&ctl, r.descriptor, r.keyboard);
      [ctlTable reloadData];
   }
}

- (void)ctlClear:(id)sender
{
   companion_controls_row_t r;
   (void)sender;
   if ([self ctlInputRow:[self actionRowIn:ctlTable] into:&r mapped:NO])
   {
      companion_controls_detect_stop(&ctl);
      companion_controls_clear(&ctl, r.descriptor, r.keyboard);
      [ctlTable reloadData];
   }
}

/* Default on the inputs page, Reset on the settings page */
- (void)ctlDefault:(id)sender
{
   companion_controls_row_t r;
   NSInteger row = [self actionRowIn:ctlTable];
   rarch_setting_t *setting;
   (void)sender;
   if ((setting = [self ctlSettingRow:row]))
      companion_msetting_reset(setting);
   else if ([self ctlInputRow:row into:&r mapped:NO] && r.has_default)
   {
      companion_controls_detect_stop(&ctl);
      companion_controls_set_default(&ctl, r.descriptor);
   }
   [ctlTable reloadData];
}

- (void)ctlActivate:(id)sender
{
   NSInteger row = [ctlTable clickedRow];
   rarch_setting_t *setting;
   (void)sender;
   if (row < 0)
      return;
   if (!ctl.settings_page)
   {
      [self ctlDetect:nil];
      return;
   }
   if (!(setting = [self ctlSettingRow:row]))
      return;
   switch (companion_msetting_kind(setting))
   {
      case COMPANION_MSETTING_CHECK:
         companion_msetting_set(setting,
               companion_msetting_get(setting) != 0.0 ? 0.0 : 1.0);
         break;
      case COMPANION_MSETTING_COMBO:
         {
            char text[NAME_MAX_LENGTH];
            unsigned value = 0, first = 0, cur = (unsigned)companion_msetting_get(setting);
            size_t i, n = companion_msetting_choice_count(setting);
            bool take = false;
            for (i = 0; i < n; i++)
            {
               if (!companion_msetting_choice(setting, i, &value, text, sizeof(text)))
                  break;
               if (!i)
                  first = value;
               if (take)
                  break;
               take = value == cur;
            }
            companion_msetting_set(setting,
                  (double)(take && i < n ? value : first));
         }
         break;
      default:
         [ctlTable editColumn:1 row:row withEvent:nil select:YES];
         return;
   }
   [ctlTable reloadData];
}

- (NSInteger)ctlRowCount
{
   /* the table reloads: the rows may be others now */
   ctlHintRow = -1;
   if (ctl.settings_page)
      return (NSInteger)ctlRows;
   if (companion_controls_kind(&ctl) == COMPANION_CONTROLS_NONE)
      return 1;
   return (NSInteger)companion_controls_row_count(&ctl);
}

- (id)ctlValueAt:(NSInteger)row column:(NSString*)cid
{
   static char text[COMPANION_CONTROLS_BIND_LEN];
   BOOL value = [cid isEqualToString:@"cval"];
   if (ctl.settings_page)
   {
      rarch_setting_t *setting = [self ctlSettingRow:row];
      double v, min, max, step;
      unsigned decimals;
      if (!setting)
         return (row >= 0 && (size_t)row < ctlRows && !value)
            ? BOXSTRING(msg_hash_to_str(ctlHeading[row])) : @"";
      if (!value)
         return [NSString stringWithFormat:@"    %@", BOXSTRING(
               setting->short_description ? setting->short_description : "")];
      v = companion_msetting_get(setting);
      switch (companion_msetting_kind(setting))
      {
         case COMPANION_MSETTING_CHECK:
            return v != 0.0 ? @"On" : @"Off";
         case COMPANION_MSETTING_COMBO:
            {
               unsigned c;
               size_t i, n = companion_msetting_choice_count(setting);
               for (i = 0; i < n; i++)
                  if (     companion_msetting_choice(setting, i, &c, text, sizeof(text))
                        && c == (unsigned)v)
                     return BOXSTRING(text);
            }
            break;
         default:
            break;
      }
      companion_msetting_range(setting, &min, &max, &step, &decimals);
      snprintf(text, sizeof(text), "%.*f", (int)decimals, v);
      return BOXSTRING(text);
   }
   if (companion_controls_kind(&ctl) == COMPANION_CONTROLS_NONE)
      return value ? @"" : BOXSTRING(msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_CONTROLS_NO_MAPPING));
   {
      companion_controls_row_t r;
      if (![self ctlInputRow:row into:&r mapped:value])
         return @"";
      if (!value)
         return BOXSTRING(r.label);
      if (     ctl.detecting && ctl.detect_descriptor == r.descriptor
            && ctl.detect_keyboard == r.keyboard)
         return BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DETECT));
      return BOXSTRING(r.mapped);
   }
}

- (void)ctlSetValue:(id)obj row:(NSInteger)row
{
   rarch_setting_t *setting = [self ctlSettingRow:row];
   double v, min, max, step;
   unsigned decimals;
   if (!setting)
      return;
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   v = [[obj description] doubleValue];
   if (v < min) v = min;
   if (v > max) v = max;
   companion_msetting_set(setting, v);
   [ctlTable reloadData];
}

- (BOOL)ctlEditable:(NSInteger)row
{
   rarch_setting_t *setting = [self ctlSettingRow:row];
   switch (companion_msetting_kind(setting))
   {
      case COMPANION_MSETTING_SPIN:
      case COMPANION_MSETTING_FLOAT:
      case COMPANION_MSETTING_SLIDER:
         return YES;
      default:
         break;
   }
   return NO;
}

/* --- Window cycle (companion_core_cycle_*) --- */

- (enum companion_cycle_window)cycleWindowOf:(NSWindow*)win
{
   if (!win)
      return COMPANION_CYCLE_INACTIVE;
   if (win == window)
      return COMPANION_CYCLE_MAIN;
   if (win == optsWindow)
      return COMPANION_CYCLE_CORE_OPTIONS;
   if (win == shpWindow)
      return COMPANION_CYCLE_SHADERS;
   if (win == ctlWindow)
      return COMPANION_CYCLE_CONTROLS;
   if (win == chtWindow)
      return COMPANION_CYCLE_CHEATS;
   return COMPANION_CYCLE_INACTIVE;
}

- (NSWindow*)cycleNSWindow:(enum companion_cycle_window)which
{
   switch (which)
   {
      case COMPANION_CYCLE_MAIN:         return window;
      case COMPANION_CYCLE_CORE_OPTIONS: return optsWindow;
      case COMPANION_CYCLE_SHADERS:      return shpWindow;
      case COMPANION_CYCLE_CONTROLS:     return ctlWindow;
      case COMPANION_CYCLE_CHEATS:       return chtWindow;
      default:                           break;
   }
   return nil;
}

/* A toggle press; NO with the cycle off (the plain toggle then) */
- (BOOL)cycleStep:(BOOL)fromRetroArch
{
   enum companion_cycle_window show, hide;
   NSWindow *old;
   if (!wimp || !companion_core_cycle_step(wimp->core, fromRetroArch ? true : false,
            COMPANION_CYCLE_MASK(COMPANION_CYCLE_MAIN)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_CORE_OPTIONS)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_CONTROLS)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_SHADERS)
          | (companion_cheats_available()
             ? COMPANION_CYCLE_MASK(COMPANION_CYCLE_CHEATS) : 0), &show, &hide))
      return NO;
   switch (show)
   {
      case COMPANION_CYCLE_CONTROLS:
         [self showControls:nil];
         if ([window isVisible])
            [window orderBack:nil]; /* orderBack: would show it */
         break;
      case COMPANION_CYCLE_CORE_OPTIONS:
         [self showCoreOptions:nil];
         if ([window isVisible])
            [window orderBack:nil]; /* orderBack: would show it */
         break;
      case COMPANION_CYCLE_SHADERS:
         [self showShaderParams:nil];
         if ([window isVisible])
            [window orderBack:nil]; /* orderBack: would show it */
         break;
      case COMPANION_CYCLE_CHEATS:
         [self showCheats:nil];
         if ([window isVisible])
            [window orderBack:nil]; /* orderBack: would show it */
         break;
      default:
         [window makeKeyAndOrderFront:nil];
         break;
   }
   /* Out after the next is up, so the main window never shows between
    * two quick menu windows */
   if ((old = [self cycleNSWindow:hide]))
      [old orderOut:nil];
   companion_core_cycle_step_done(wimp->core);
   return YES;
}

- (BOOL)cycleKeyEvent:(NSEvent*)event
{
   if (!wimp || [event isARepeat])
      return NO;
   if (!companion_core_cycle_key(wimp->core,
            apple_input_keycode_to_retrok([event keyCode]),
            [event type] == COMPANION_EVT_KEY_DOWN))
      return NO;
   [self cycleStep:NO];
   return YES;
}

/* A quick menu window closed by hand */
- (void)cycleWindowHidden:(NSWindow*)win
{
   unsigned todo;
   if (!wimp)
      return;
   todo = companion_core_cycle_window_hidden(wimp->core,
         [self cycleWindowOf:win], [win isKeyWindow] ? true : false);
   if ((todo & COMPANION_CYCLE_LOWER_MAIN) && [window isVisible])
      [window orderBack:nil];
   if (todo & COMPANION_CYCLE_RETURN_FOCUS)
      [self performSelector:@selector(cycleFocusVideo:) withObject:win afterDelay:0];
}

/* Once AppKit's close has run: the video's window gets the keyboard,
 * unless the user went to another of ours meanwhile */
- (void)cycleFocusVideo:(id)closed
{
   NSWindow *key = [NSApp keyWindow];
   if ([(NSWindow*)closed isVisible])
      return;
   if (key && key != (NSWindow*)closed
         && [self cycleWindowOf:key] != COMPANION_CYCLE_INACTIVE)
      return;
   [self focusHostWindow];
}

- (void)cycleCheckKey:(id)unused
{
   (void)unused;
   if (wimp && [self cycleWindowOf:[NSApp keyWindow]] == COMPANION_CYCLE_INACTIVE)
      companion_core_cycle_deactivate(wimp->core);
}

/* Once a frame: one float compare, the windows touched only on a change */
- (void)updateQuickMenuOpacity
{
   float opacity = companion_core_quick_menu_opacity();
   if (opacity == quickMenuOpacity)
      return;
   quickMenuOpacity = opacity;
   if (optsWindow)
      [optsWindow setAlphaValue:opacity];
   if (shpWindow)
      [shpWindow setAlphaValue:opacity];
   if (ctlWindow)
      [ctlWindow setAlphaValue:opacity];
   if (chtWindow)
      [chtWindow setAlphaValue:opacity];
   if (chtEditor)
      [chtEditor setAlphaValue:opacity];
}

- (void)shaderApply:(id)sender
{
   if (wimp)
      companion_core_shader_apply(wimp->core);
}

- (BOOL)tableView:(NSTableView*)tv shouldEditTableColumn:(NSTableColumn*)col
      row:(NSInteger)row
{
   (void)col;
   if (tv == ctlTable)
      return [self ctlEditable:row];
   return YES;
}

/* Editing a table's value column */
- (void)tableView:(NSTableView*)tv setObjectValue:(id)obj forTableColumn:(NSTableColumn*)col row:(NSInteger)row
{
   if (tv == chtTable)
   {
      /* the switch in front of a row */
      if ([[col identifier] isEqualToString:@"on"] && row >= 0 && (size_t)row < chtShownN)
         companion_cheats_set_enabled(chtShown[row], [obj boolValue] ? true : false);
      [chtTable reloadData];
      return;
   }
   if (tv == ctlTable && wimp && [[col identifier] isEqualToString:@"cval"])
      [self ctlSetValue:obj row:row];
   if (tv == scTable && wimp && [[col identifier] isEqualToString:@"sctext"])
   {
      /* the rows follow what there is: the empty row moves on */
      if (!companion_core_shortcut_set(wimp->core, (size_t)row, [[obj description] UTF8String]))
         NSBeep();
      [scTable reloadData];
   }
   else if (tv == setTable && wimp && [[col identifier] isEqualToString:@"sval"])
   {
      if (!companion_core_setting_set(wimp->core, (size_t)row, [[obj description] UTF8String]))
         NSBeep();
      [self applyTheme];
   }
}

/* --- Options window (Qt's View > Options) ------------------------------
 * setting | value, the Value column editable; a bool toggles and a
 * choice cycles on double-click. Each edit sets through the core. */
- (void)showOptions:(id)sender
{
   if (!setWindow)
   {
      NSTableView *tv = nil;
      setWindow = [self makeTableWindow:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS)
         columns:[NSArray arrayWithObjects:@"Setting", @"Value", nil]
         ids:[NSArray arrayWithObjects:@"setting", @"sval", nil]
         widths:[NSArray arrayWithObjects:[NSNumber numberWithDouble:330.0], [NSNumber numberWithDouble:240.0], nil]
         table:&tv
         buttons:[NSArray array] actions:[NSArray array]];
      setTable = tv;
      [[setTable tableColumnWithIdentifier:@"sval"] setEditable:YES];
      [setTable setTarget:self];
      [setTable setDoubleAction:@selector(settingActivate:)];
      {
         /* Qt's right-click Reset to Default, on the row clicked */
         NSMenu *menu     = [[[NSMenu alloc] initWithTitle:@""] autorelease_compat];
         NSMenuItem *item = [menu addItemWithTitle:BOXSTRING(msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_QT_RESET_TO_DEFAULT))
            action:@selector(settingResetToDefault:) keyEquivalent:@""];
         [item setTarget:self];
         [setTable setMenu:menu];
      }
   }
   [setTable reloadData];
   [setWindow makeKeyAndOrderFront:nil];
}

/* --- Controller Shortcuts window ----------------------------------------
 * The hotkeys list's combinations and macros as rows of text, the text
 * editable; how a row is written is its tooltip. An empty text takes
 * the row out. */
- (void)showShortcuts:(id)sender
{
   if (!scWindow)
   {
      NSTableView *tv = nil;
      scWindow = [self makeTableWindow:msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS)
         columns:[NSArray arrayWithObjects:@"Shortcut", @"As written", nil]
         ids:[NSArray arrayWithObjects:@"sclabel", @"sctext", nil]
         widths:[NSArray arrayWithObjects:[NSNumber numberWithDouble:160.0], [NSNumber numberWithDouble:450.0], nil]
         table:&tv
         buttons:[NSArray array] actions:[NSArray array]];
      scTable = tv;
      [[scTable tableColumnWithIdentifier:@"sctext"] setEditable:YES];
   }
   [scTable reloadData];
   [scWindow makeKeyAndOrderFront:nil];
}

- (void)settingResetToDefault:(id)sender
{
   NSInteger row = [self actionRowIn:setTable];
   (void)sender;
   if (wimp && row >= 0
         && companion_core_setting_row_reset(wimp->core, (size_t)row))
   {
      [setTable reloadData];
      [self applyTheme];
   }
}

- (void)settingActivate:(id)sender
{
   NSInteger row = [setTable clickedRow] >= 0 ? [setTable clickedRow] : [setTable selectedRow];
   char buf[PATH_MAX_LENGTH];
   if (!wimp || row < 0)
      return;
   companion_core_setting_get(wimp->core, (size_t)row, buf, sizeof(buf));
   switch (companion_core_setting_kind(wimp->core, (size_t)row))
   {
      case COMPANION_SETTING_BOOL:
         companion_core_setting_set(wimp->core, (size_t)row, buf[0] == '1' ? "0" : "1");
         break;
      case COMPANION_SETTING_CHOICE:
         {
            size_t c, n = companion_core_setting_choice_count(wimp->core, (size_t)row);
            for (c = 0; c < n; c++)
               if (string_is_equal(companion_core_setting_choice(wimp->core, (size_t)row, c), buf))
                  break;
            if (n)
               companion_core_setting_set(wimp->core, (size_t)row,
                     companion_core_setting_choice(wimp->core, (size_t)row, (c + 1) % n));
            [self applyTheme];
         }
         break;
      default:
         [setTable editColumn:1 row:row withEvent:nil select:YES];
         return;
   }
   [setTable reloadData];
}

/* The shared theme setting, honoured on 10.14+: every companion window
 * takes the dark appearance; "System default" (nil) follows the system. */
- (void)applyTheme
{
#if defined(MAC_OS_X_VERSION_MAX_ALLOWED) && MAC_OS_X_VERSION_MAX_ALLOWED >= 101400 && !defined(GNUSTEP)
   NSAppearance *ap = nil;
   NSWindow *wins[6 + COMPANION_DOCK_COUNT];
   size_t i, n = 0;
   if (     companion_theme_is_dark(config_get_ptr()->uints.desktop_menu_theme, false)
         && [NSAppearance respondsToSelector:@selector(appearanceNamed:)])
      ap = [NSAppearance appearanceNamed:@"NSAppearanceNameDarkAqua"];
   wins[n++] = window;
   wins[n++] = optsWindow;
   wins[n++] = shpWindow;
   wins[n++] = setWindow;
   wins[n++] = scWindow;
   wins[n++] = ctlWindow;
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
      wins[n++] = floats[i];
   for (i = 0; i < n; i++)
      if (wins[i] && [wins[i] respondsToSelector:@selector(setAppearance:)])
         [wins[i] performSelector:@selector(setAppearance:) withObject:ap];
#endif
}

- (void)openDocs:(id)sender
{
   [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://docs.libretro.com/"]];
}

- (void)scanDirectory:(id)sender
{
   NSOpenPanel *panel;
   NSString *path = nil;
   NSInteger response;

   if (!wimp)
      return;

   panel = [NSOpenPanel openPanel];
   [panel setTitle:@"Select a directory to scan for content"];
   [panel setCanChooseDirectories:YES];
   [panel setCanChooseFiles:NO];
   [panel setAllowsMultipleSelection:NO];

   if ([panel respondsToSelector:@selector(URL)])
   {
      response = [panel runModal];
      if (response == 1)
         path = [[panel performSelector:@selector(URL)] path];
   }
#ifndef GNUSTEP
   else
   {
      /* 10.4 / 10.5: the pre-URL API, called through the Apple runtime
       * (the GNU runtime, used by the Linux regression harness, has no
       * objc_msgSend and never lacks -URL). */
      response = ((NSInteger (*)(id, SEL, id, id))objc_msgSend)(panel,
            @selector(runModalForDirectory:file:), nil, nil);
      if (response == 1)
         path = ((id (*)(id, SEL))objc_msgSend)(panel, @selector(filename));
   }
#else
   else
      response = 0;
#endif

   if (response != 1 || !path)
      return;

   if (companion_core_request_scan(wimp->core, [path UTF8String]))
      [self setStatus:"Scanning..."];
   else
      [self setStatus:companion_core_scan_refusal()];
}

/* The companion's own Load Core window (like Qt's LoadCoreWindow):
 * a table of installed cores, Load / Cancel. Non-modal; the tables'
 * data source is this controller, keyed on the table object. */
- (void)buildCoresWindow
{
   if (coresWindow || !wimp)
      return;
   {
      NSRect frame       = NSMakeRect(0, 0, 420, 400);
      NSScrollView *sc   = nil;
      NSView *content    = nil;
      NSButton *load     = nil;
      NSButton *cancel   = nil;

      coresWindow = [[NSWindow alloc] initWithContentRect:frame
         styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
               | NSWindowStyleMaskResizable)
         backing:NSBackingStoreBuffered defer:NO];
      [coresWindow setTitle:@"Load Core"];
      [coresWindow setReleasedWhenClosed:NO];
      [coresWindow setDelegate:self];
      [coresWindow center];
      content = [coresWindow contentView];

      coresTable = RETAIN_COMPAT([self makeTable:NSMakeRect(0, 40, 420, 360)
            scroll:&sc twoColumns:YES]);
      [[[coresTable tableColumns] objectAtIndex:0] setWidth:280.0];
      [[[[coresTable tableColumns] objectAtIndex:1] headerCell]
         setStringValue:@"Version"];
      /* The Version column tracks the table's width through AppKit's
       * own tiling (10.4 API), whatever the timing of the window's
       * resize against the layout in coresLayout. */
      [coresTable setColumnAutoresizingStyle:NSTableViewLastColumnOnlyAutoresizingStyle];
      [coresTable setDoubleAction:@selector(loadSelectedCore:)];
      [coresTable setTarget:self];
      [content addSubview:sc];

      /* Qt's LoadCoreWindow chrome: "Load Custom Core..." at the bottom
       * left, "<version> - <core>" at the bottom right; a double-click
       * or Return loads the row, Escape closes. Return and Escape ride
       * on two zero-size buttons with those key equivalents: the window
       * has no responder of ours in its chain to take cancelOperation:,
       * and a key-equivalent button need not be visible, only present. */
      load = [[[NSButton alloc] initWithFrame:NSMakeRect(8, 8, 150, 24)] autorelease_compat];
      [load setTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE))];
      [load setBezelStyle:COMPANION_BEZEL_ROUNDED];
      [load setTarget:self];
      [load setAction:@selector(loadCustomCore:)];
      [load setAutoresizingMask:NSViewMaxXMargin | NSViewMaxYMargin];
      [content addSubview:load];

      coresStatus = [self makeLabel:""];
      KEEP_IVAR(coresStatus);
      [coresStatus setAlignment:NSTextAlignmentRight];
      [coresStatus setFrame:NSMakeRect(170, 12, 242, 18)];
      [coresStatus setAutoresizingMask:NSViewMinXMargin | NSViewWidthSizable | NSViewMaxYMargin];
      [content addSubview:coresStatus];

      cancel = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 0, 0)] autorelease_compat];
      [cancel setKeyEquivalent:@"\r"];
      [cancel setTarget:self];
      [cancel setAction:@selector(loadSelectedCore:)];
      [content addSubview:cancel];
      cancel = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 0, 0)] autorelease_compat];
      [cancel setKeyEquivalent:@"\033"];
      [cancel setTarget:self];
      [cancel setAction:@selector(cancelLoadCore:)];
      [content addSubview:cancel];
   }
}

/* Qt's Load Custom Core: pick a core library from disk and load it;
 * from the Load Core window, which goes away on success. */
- (void)loadCustomCore:(id)sender
{
   NSOpenPanel *panel = [NSOpenPanel openPanel];
   NSString *path;
   if (!wimp)
      return;
   [panel setCanChooseDirectories:NO];
   [panel setCanChooseFiles:YES];
   [panel setAllowsMultipleSelection:NO];
   [panel setTitle:BOXSTRING(msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE))];
   if ([panel runModal] != 1)
      return;
   path = [[[panel performSelector:@selector(URLs)] objectAtIndex:0] path];
   if (!path || ![path length])
      return;
   if (companion_core_load_core(wimp->core, [path UTF8String]))
   {
      [self coresDismiss];
      [self setStatus:"Core loaded."];
   }
   else
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* Held back by the load check, which says why */
      if (core_load_check_refused([path UTF8String]))
         [self setStatus:""];
      else
#endif
      [self setStatus:"Failed to load the core."];
   }
}

- (void)loadCore:(id)sender
{
   [self showCoresForContent:NULL];
}

/* Populate and raise the Load Core window. @content NULL: every core,
 * a plain "load a core". Non-NULL: the cores that run it first and only
 * those, and the pick launches that content. */
- (void)showCoresForContent:(const char*)content
{
   if (!wimp)
      return;
   [self buildCoresWindow];
   if (!coresWindow)
      return;

   if (content && *content)
   {
      NSInteger supported;
      strlcpy(coresContent, content, sizeof(coresContent));
      supported = (NSInteger)companion_core_installed_cores_supporting(
            wimp->core, coresContent);
      coresRows = (supported > 0) ? supported
         : (NSInteger)companion_core_installed_core_count(wimp->core);
   }
   else
   {
      coresContent[0] = '\0';
      coresRows = (NSInteger)companion_core_installed_core_count(wimp->core);
   }

   [coresTable reloadData];
   if ([coresTable numberOfRows] > 0)
      [coresTable selectRowIndexes:[NSIndexSet indexSetWithIndex:0]
         byExtendingSelection:NO];
   [self placeCoresWindow];
   if (coresStatus)
   {
      char buf[NAME_MAX_LENGTH + 32];
      const char *core = companion_core_current_core_name(wimp->core);
      snprintf(buf, sizeof(buf), "%s - %s", PACKAGE_VERSION,
            (core && *core) ? core : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE));
      [coresStatus setStringValue:BOXSTRING(buf)];
   }
   [coresWindow makeKeyAndOrderFront:nil];
}

/* Size and place the picker: the Name column at its widest name, every
 * row visible without a scrollbar when the screen allows it, clamped
 * to the visible frame of the companion's screen otherwise, centred
 * over the companion window (companion_place_window: the same rule the
 * Qt and Win32 pickers use, in top-down coordinates; Cocoa's run
 * bottom-up so the frame is flipped on the way in and out). The need
 * is the two columns plus a scroller's worth in case the height is
 * clamped, the header and the rows, the button strip and the window
 * frame; the Version column takes any spare width. */
- (void)placeCoresWindow
{
   NSScreen *scr;
   NSRect screen, vis, owner, frame, r;
   NSTableColumn *nameCol, *verCol;
   NSFont *font;
   CGFloat name_w = 200.0, ver_w = 90.0, row_h, hdr_h, list_w, list_h;
   NSInteger i, rows;
   companion_rect_t avail, ownr, out;

   if (!coresWindow || !coresTable || !wimp)
      return;
   scr = [window screen] ? [window screen] : [NSScreen mainScreen];
   if (!scr)
      return;
   screen  = [scr frame];
   vis     = [scr visibleFrame];
   owner   = [window frame];
   nameCol = [[coresTable tableColumns] objectAtIndex:0];
   verCol  = [[coresTable tableColumns] objectAtIndex:1];
   font    = [(NSCell *)[nameCol dataCell] font];
   if (!font)
      font = [NSFont systemFontOfSize:[NSFont systemFontSize]];
   rows    = [coresTable numberOfRows];
   for (i = 0; i < rows; i++)
   {
      const char *name = companion_core_installed_core_name(wimp->core, (size_t)i);
      NSSize sz;
      if (!name || !*name)
         continue;
      sz = [BOXSTRING(name) sizeWithAttributes:
         [NSDictionary dictionaryWithObject:font forKey:NSFontAttributeName]];
      if (sz.width + 12.0 > name_w)
         name_w = sz.width + 12.0;
   }
   [nameCol setWidth:name_w];
   row_h  = [coresTable rowHeight] + [coresTable intercellSpacing].height;
   hdr_h  = [coresTable headerView] ? [[coresTable headerView] frame].size.height : 23.0;
   list_w = name_w + ver_w + 16.0 /* scroller */ + 2.0;
   list_h = hdr_h + (CGFloat)rows * row_h + 2.0;
   r      = NSMakeRect(0, 0, list_w, list_h + 40.0 /* the button strip */);
   frame  = [NSWindow frameRectForContentRect:r styleMask:[coresWindow styleMask]];

   /* Top-down: y counted from the top of the screen. */
   avail.pos  = VIDEO_POS_PACK((int)vis.origin.x,
         (int)(screen.size.height - (vis.origin.y + vis.size.height)));
   avail.dims = VIDEO_SCALE_PACK((int)vis.size.width, (int)vis.size.height);
   ownr.pos   = VIDEO_POS_PACK((int)owner.origin.x,
         (int)(screen.size.height - (owner.origin.y + owner.size.height)));
   ownr.dims  = VIDEO_SCALE_PACK((int)owner.size.width, (int)owner.size.height);
   companion_place_window(&avail, &ownr,
         VIDEO_SCALE_PACK((int)frame.size.width, (int)frame.size.height),
         VIDEO_SCALE_PACK(420, 400), &out);
   frame = NSMakeRect((CGFloat)VIDEO_POS_X(out.pos),
         screen.size.height - (CGFloat)(VIDEO_POS_Y(out.pos)
            + (int)VIDEO_SCALE_H(out.dims)),
         (CGFloat)VIDEO_SCALE_W(out.dims), (CGFloat)VIDEO_SCALE_H(out.dims));
   [coresWindow setFrame:frame display:NO];
   /* The Version column takes what is left of the table's width, from
    * the clip view the table sits in: the table's own frame is not
    * always re-tiled by the time the window's frame has been set. */
   {
      NSView *clip = [coresTable superview];
      CGFloat tw   = clip ? [clip bounds].size.width : [coresTable frame].size.width;
      [verCol setWidth:(tw - name_w > ver_w) ? tw - name_w : ver_w];
      [coresTable sizeLastColumnToFit];
   }
}

- (void)loadSelectedCore:(id)sender
{
   NSInteger row;
   if (!wimp || !coresTable)
      return;
   row = [self actionRowIn:coresTable];
   if (row < 0)
      return;
   [self coresDismiss];

   if (coresContent[0])
   {
      const char *core_path =
         companion_core_installed_core_path(wimp->core, (size_t)row);
      if (companion_core_request_load_content(wimp->core, core_path,
               coresContent, NULL, NULL, NULL))
         [self hideAndFocusRetroArch];
      else
         [self setStatus:"Failed to load the content."];
      coresContent[0] = '\0';
   }
   else if (companion_core_load_core(wimp->core,
            companion_core_installed_core_path(wimp->core, (size_t)row)))
      [self setStatus:"Core loaded."];
   else
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* Held back by the load check, which says why. The list's path
       * went with the load's rebuild of the list. */
      if (core_load_check_refused(path_get(RARCH_PATH_CORE)))
         [self setStatus:""];
      else
#endif
      [self setStatus:"Failed to load the core."];
   }
}

- (void)cancelLoadCore:(id)sender
{
   [self coresDismiss];
}

- (void)loadContent:(id)sender
{
   id delegate = [[NSApplication sharedApplication] delegate];
   if ([delegate respondsToSelector:@selector(openDocument:)])
      [delegate performSelector:@selector(openDocument:) withObject:sender];
}

@end

/* --- Driver entry points ---------------------------------------------- */

static void *ui_companion_cocoa_wimp_init(void)
{
   RACompanionController *ctrl  = nil;
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)
      calloc(1, sizeof(*w));
   if (!w)
      return NULL;

   w->core = companion_core_new(&cc_callbacks, w);
   ctrl    = [[RACompanionController alloc] initWithWimp:w];

   if (!w->core || !ctrl || ![ctrl buildWindow])
   {
      if (ctrl)
      {
         [ctrl teardown];
         RELEASE(ctrl);
      }
      companion_core_free(w->core);
      free(w);
      return NULL;
   }

   w->controller = CC_OWN(ctrl);
#if !(defined(__clang__) && __has_feature(objc_arc))
   ctrl = nil; /* ownership moved into w->controller */
#endif

   [CC_CTRL(w) applySharedSettings];
   companion_core_refresh_playlists(w->core);
   return w;
}

static void ui_companion_cocoa_wimp_deinit(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (!w)
      return;
   if (w->controller)
   {
      [CC_CTRL(w) teardown];
      CC_DISOWN(w->controller);
      w->controller = NULL;
   }
   companion_core_free(w->core);
   free(w);
}

static void ui_companion_cocoa_wimp_toggle(void *data, bool force)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   settings_t *settings         = config_get_ptr();

   if (!w || !w->controller)
      return;
   if (!(settings->bools.ui_companion_toggle || force))
      return;

   if (![CC_CTRL(w) cycleStep:YES])
   {
      companion_core_prepare_show_window(w->core);
      [[CC_CTRL(w) window] makeKeyAndOrderFront:nil];
   }
   /* The keys that opened us (a hotkey, Enter in the menu) will be
    * released into this window, not RetroArch's: forget them there, or
    * the menu waits for a release that never comes and the keyboard is
    * dead after the companion closes. RetroArch's window delegate does
    * the same on resigning key; this covers a toggle from a non-key
    * state too. */
   apple_input_keyboard_reset();
}

static void ui_companion_cocoa_wimp_iterate(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (!w)
      return;
   companion_core_iterate(w->core, COMPANION_COCOA_ITER_US);
   if (w->controller)
   {
      [CC_CTRL(w) iconTick];
      [CC_CTRL(w) controlsIterate];
      [CC_CTRL(w) infoFollowCore];
      [CC_CTRL(w) updateQuickMenuOpacity];
   }
}

static void ui_companion_cocoa_wimp_event_command(void *data,
      enum event_command cmd)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (!w || !w->controller)
      return;
   switch (cmd)
   {
      /* RetroArch is about to write retroarch.cfg (quit, or "Save
       * Current Configuration"): put the layout on screen into
       * settings_t first, as the Qt companion does. */
      case CMD_EVENT_QUIT:
      case CMD_EVENT_MENU_SAVE_CURRENT_CONFIG:
         [CC_CTRL(w) dockStore];
         [CC_CTRL(w) geometryStore];
         break;
      /* the shader changed, here or in the menu: as Qt's dialog; on the
       * next pass, not inside the edit that caused it */
      case CMD_EVENT_SHADERS_APPLY_CHANGES:
      case CMD_EVENT_SHADER_PRESET_LOADED:
         [CC_CTRL(w) performSelector:@selector(shaderChanged:)
            withObject:nil afterDelay:0];
         break;
      default:
         break;
   }
}

static void ui_companion_cocoa_wimp_notify_refresh(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (w)
      companion_core_notify_refresh(w->core);
}

static void ui_companion_cocoa_wimp_notify_thumbnails(void *data,
      const char *playlist_path)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (w)
      companion_core_notify_thumbnails(w->core, playlist_path);
}

static void ui_companion_cocoa_wimp_notify_core_options(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   /* any thread: one wake on the main thread for any number of changes */
   if (w && w->controller && companion_core_option_mark_changed(w->core))
      [CC_CTRL(w) performSelectorOnMainThread:@selector(coreOptionsChanged:)
         withObject:nil waitUntilDone:NO];
}

static void ui_companion_cocoa_wimp_msg_queue_push(void *data,
      const char *msg, unsigned priority, unsigned duration, bool flush)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (w)
      companion_core_status_message(w->core, msg, priority, duration, flush);
}

static void ui_companion_cocoa_wimp_log_msg(void *data, const char *msg)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (w && w->controller)
      [CC_CTRL(w) appendLog:msg];
}

static void *ui_companion_cocoa_wimp_get_main_window(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   if (!w || !w->controller)
      return NULL;
   return (BRIDGE void*)[CC_CTRL(w) window];
}

static bool ui_companion_cocoa_wimp_is_active(void *data)
{
   ui_companion_cocoa_wimp_t *w = (ui_companion_cocoa_wimp_t*)data;
   return w && w->controller && [[CC_CTRL(w) window] isVisible];
}

ui_companion_driver_t ui_companion_wimp_cocoa = {
   ui_companion_cocoa_wimp_init,
   ui_companion_cocoa_wimp_deinit,
   ui_companion_cocoa_wimp_toggle,
   ui_companion_cocoa_wimp_iterate,
   ui_companion_cocoa_wimp_event_command,
   ui_companion_cocoa_wimp_notify_refresh,
   ui_companion_cocoa_wimp_notify_thumbnails,
   NULL, /* notify_core_updater_list */
   ui_companion_cocoa_wimp_notify_core_options,
   ui_companion_cocoa_wimp_msg_queue_push,
   NULL, /* render_messagebox */
   ui_companion_cocoa_wimp_get_main_window,
   ui_companion_cocoa_wimp_log_msg,
   ui_companion_cocoa_wimp_is_active,
   NULL, /* get_app_icons */
   NULL, /* set_app_icon */
   NULL, /* get_app_icon_texture */
   NULL, /* browser_window: platform driver's */
   NULL, /* msg_window:     platform driver's */
   NULL, /* window:         platform driver's */
   NULL, /* application:    pumped by the platform driver */
   "cocoa",
};
