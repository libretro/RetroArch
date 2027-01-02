/* Ozone sidebar and entry artwork in a 64-unit design grid. Each output pixel
 * temporarily holds a 4 x 8 sample mask. Combining shapes before resolving
 * coverage keeps shared edges solid and needs no second image buffer. */
#ifndef OZONE_SIDEBAR_ICONS_H
#define OZONE_SIDEBAR_ICONS_H

#include "menu_icon_size.h"
#include "menu_core_platform.h"
#include "menu_icon_raster.h"
#include "menu_settings_icons.h"

/* Switch footer silhouette. The first 28 rows of the 64-unit grid
 * hold the 69:30 artwork. The screen and controls show the footer
 * through the mask, so one upload serves every colour theme. */
static INLINE void ozone_switch_mask(uint32_t *p)
{
   unsigned i;
   memset(p, 0, OZONE_ICON_SIZE * OZONE_ICON_SIZE * sizeof(*p));
   OZ_BOX(32, 14, 32, 14, 3.5, false);
   OZ_BOX(32, 14, 19, 10.25, 0.25, true);
   for (i = 0; i < 2; i++)
   {
      int x = i ? 58 : 6;
      /* Centre the diamonds on pixel centres at the 69 x 30 footer size. */
      double y = i ? 8 : 16.375;
      OZ_DISC(x, i ? 18.25 : 6.125, 2.375, true);
      OZ_DISC(x - 3, y, 1.125, true);
      OZ_DISC(x + 3, y, 1.125, true);
      OZ_DISC(x, y - 3, 1.125, true);
      OZ_DISC(x, y + 3, 1.125, true);
   }
   ozone_icon_resolve(p);
}

/* Rotate a local shape around the centre of the icon. */
static MENU_ICON_GCC_SIZE void ozone_icon_radial(uint32_t *p, const ozone_point_t *v,
      unsigned count, unsigned copies, bool erase)
{
   unsigned i, j;
   if (count > 8)
      return;
   for (i = 0; i < copies; i++)
   {
      ozone_point_t rotated[8];
      double angle = (i + (erase ? 0.5 : 0)) * (6.283185307179586 / copies);
      double c = cos(angle);
      double s = sin(angle);
      for (j = 0; j < count; j++)
      {
         rotated[j].x = 32 + v[j].x * c - v[j].y * s;
         rotated[j].y = 32 + v[j].x * s + v[j].y * c;
      }
      ozone_icon_polygon(p, rotated, count, erase);
   }
}

/* Round the joins in the same coverage mask as the outline. */
static MENU_ICON_GCC_SIZE void ozone_icon_face(uint32_t *p, const ozone_point_t *v,
      unsigned count, double radius)
{
   ozone_icon_polygon(p,v,count,false);
   ozone_icon_outline(p,v,count,radius);
}

enum ozone_entry_shape
{
   OZONE_SHAPE_FOLDER = OZONE_TAB_TEXTURE_LAST,
   OZONE_SHAPE_FILE,
   OZONE_SHAPE_ZIP,
   OZONE_SHAPE_CLOCK,
   OZONE_SHAPE_CHECK,
   OZONE_SHAPE_PLAY,
   OZONE_SHAPE_PAUSE,
   OZONE_SHAPE_CLOSE,
   OZONE_SHAPE_ADD,
   OZONE_SHAPE_BATTERY_20,
   OZONE_SHAPE_BATTERY_40,
   OZONE_SHAPE_BATTERY_60,
   OZONE_SHAPE_BATTERY_80,
   OZONE_SHAPE_BATTERY_FULL,
   OZONE_SHAPE_BATTERY_CHARGING,
   OZONE_SHAPE_SWITCH_ON,
   OZONE_SHAPE_SWITCH_OFF,
   OZONE_SHAPE_WIFI,
   OZONE_SHAPE_BLUETOOTH,
   OZONE_SHAPE_POWER,
   OZONE_SHAPE_MIXER,
   OZONE_SHAPE_BRIGHTNESS,
   OZONE_SHAPE_INFO,
   OZONE_SHAPE_USER,
   OZONE_SHAPE_PRIVACY,
   OZONE_SHAPE_RECORD,
   OZONE_SHAPE_SHUTDOWN,
   OZONE_SHAPE_NETWORK,
   OZONE_SHAPE_PLAYLIST,
   OZONE_SHAPE_NOTIFICATIONS,
   OZONE_SHAPE_DISC,
   OZONE_SHAPE_PAD_DPAD_U,
   OZONE_SHAPE_PAD_DPAD_D,
   OZONE_SHAPE_PAD_DPAD_L,
   OZONE_SHAPE_PAD_DPAD_R,
   OZONE_SHAPE_PAD_STCK_U,
   OZONE_SHAPE_PAD_STCK_D,
   OZONE_SHAPE_PAD_STCK_L,
   OZONE_SHAPE_PAD_STCK_R,
   OZONE_SHAPE_PAD_BTN_U,
   OZONE_SHAPE_PAD_BTN_D,
   OZONE_SHAPE_PAD_BTN_L,
   OZONE_SHAPE_PAD_BTN_R,
   OZONE_SHAPE_PAD_LB,
   OZONE_SHAPE_PAD_RB,
   OZONE_SHAPE_PAD_LT,
   OZONE_SHAPE_PAD_RT,
   OZONE_SHAPE_PAD_SELECT,
   OZONE_SHAPE_PAD_START,
   OZONE_SHAPE_PAD_STCK_P,
   OZONE_SHAPE_PAD_ADC,
   OZONE_SHAPE_PAD_BIND_ALL,
   OZONE_SHAPE_PAD_MOUSE,
   OZONE_SHAPE_PAD_LGUN,
   OZONE_SHAPE_PAD_TURBO,
   OZONE_SHAPE_PAD_SETTINGS,
   OZONE_SHAPE_SAVESTATE,
   OZONE_SHAPE_LOADSTATE,
   OZONE_SHAPE_UNDO,
   OZONE_SHAPE_RELOAD,
   OZONE_SHAPE_SCREENSHOT,
   OZONE_SHAPE_RENAME,
   OZONE_SHAPE_CORE_OPTIONS,
   OZONE_SHAPE_CHEAT_OPTIONS,
   OZONE_SHAPE_SHADER_OPTIONS,
   OZONE_SHAPE_ACHIEVEMENT_LIST,
   OZONE_SHAPE_REWIND,
   OZONE_SHAPE_FRAMESKIP,
   OZONE_SHAPE_LATENCY,
   OZONE_SHAPE_OVERLAY,
   OZONE_SHAPE_VIDEO_VIEWS,
   OZONE_SHAPE_VIEW_FULL,
   OZONE_SHAPE_VIEW_MENU,
   OZONE_SHAPE_VIEW_QUEUE,
   OZONE_SHAPE_VIEW_GAME,
   OZONE_SHAPE_VIEW_SWAP,
   OZONE_SHAPE_VIEW_PREVIOUS,
   OZONE_SHAPE_VIEW_NEXT,
   OZONE_SHAPE_VIEW_STEREO,
   OZONE_SHAPE_OVERRIDE,
   OZONE_SHAPE_STREAM,
   OZONE_SHAPE_SETTING,
   OZONE_SHAPE_SUBSETTING,
   OZONE_SHAPE_ARROW,
   OZONE_SHAPE_CURSOR,
   OZONE_SHAPE_ROOM_LAN,
   OZONE_SHAPE_ROOM_RELAY,
   OZONE_SHAPE_DRIVERS,
   OZONE_SHAPE_LOG,
   OZONE_SHAPE_UI,
   OZONE_SHAPE_MENU_APPLY_TOGGLE,
   OZONE_SHAPE_MENU_APPLY_COG,
   OZONE_SHAPE_GRID_FILTER,
   OZONE_SHAPE_GRID_SORT,
   OZONE_SHAPE_GRID_BUTTON,
   OZONE_SHAPE_CARD,
   OZONE_SHAPE_HOUSE,
   OZONE_SHAPE_HOME_CIRCLE,
   OZONE_SHAPE_HOME_ROUNDED,
   OZONE_SHAPE_DIALOG,
   OZONE_SHAPE_SETTINGS_FIRST,
   OZONE_SHAPE_BORDER = OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_COMMON_COUNT,
#define OZ_PLATFORM_ID(key, name) OZ_SYS_##key,
   MENU_CORE_PLATFORMS(OZ_PLATFORM_ID)
#undef OZ_PLATFORM_ID
   OZONE_SHAPE_LAST
};

static MENU_ICON_GCC_SIZE unsigned ozone_entry_shape(unsigned id)
{
   switch (id)
   {
#ifndef HAVE_LAKKA
      case OZONE_ENTRIES_ICONS_TEXTURE_MAIN_MENU:
         return OZONE_TAB_TEXTURE_MAIN_MENU;
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS:
         return OZONE_TAB_TEXTURE_SETTINGS;
      case OZONE_ENTRIES_ICONS_TEXTURE_HISTORY:
         return OZONE_TAB_TEXTURE_HISTORY;
      case OZONE_ENTRIES_ICONS_TEXTURE_FAVORITES:
      case OZONE_ENTRIES_ICONS_TEXTURE_FAVORITE:
         return OZONE_TAB_TEXTURE_FAVORITES;
      case OZONE_ENTRIES_ICONS_TEXTURE_IMAGES:
      case OZONE_ENTRIES_ICONS_TEXTURE_IMAGE:
         return OZONE_TAB_TEXTURE_IMAGE;
      case OZONE_ENTRIES_ICONS_TEXTURE_MUSICS:
      case OZONE_ENTRIES_ICONS_TEXTURE_MUSIC:
         return OZONE_TAB_TEXTURE_MUSIC;
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV)
      case OZONE_ENTRIES_ICONS_TEXTURE_MOVIES:
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_MOVIE:
         return OZONE_TAB_TEXTURE_VIDEO;
      case OZONE_ENTRIES_ICONS_TEXTURE_RDB:
         return OZONE_TAB_TEXTURE_EXPLORE;
      case OZONE_ENTRIES_ICONS_TEXTURE_FOLDER:
         return OZONE_SHAPE_FOLDER;
      case OZONE_ENTRIES_ICONS_TEXTURE_FILE:
         return OZONE_SHAPE_FILE;
      case OZONE_ENTRIES_ICONS_TEXTURE_ZIP:
         return OZONE_SHAPE_ZIP;
      case OZONE_ENTRIES_ICONS_TEXTURE_CLOCK:
         return OZONE_SHAPE_CLOCK;
      case OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK:
         return OZONE_SHAPE_CHECK;
      case OZONE_ENTRIES_ICONS_TEXTURE_RUN:
      case OZONE_ENTRIES_ICONS_TEXTURE_RESUME:
         return OZONE_SHAPE_PLAY;
      case OZONE_ENTRIES_ICONS_TEXTURE_PAUSE:
         return OZONE_SHAPE_PAUSE;
      case OZONE_ENTRIES_ICONS_TEXTURE_CLOSE:
      case OZONE_ENTRIES_ICONS_TEXTURE_HALTREPLAY:
         return OZONE_SHAPE_CLOSE;
      case OZONE_ENTRIES_ICONS_TEXTURE_ADD:
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_ADD:
         return OZONE_SHAPE_ADD;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_20:
         return OZONE_SHAPE_BATTERY_20;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_40:
         return OZONE_SHAPE_BATTERY_40;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_60:
         return OZONE_SHAPE_BATTERY_60;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_80:
         return OZONE_SHAPE_BATTERY_80;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL:
         return OZONE_SHAPE_BATTERY_FULL;
      case OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_CHARGING:
         return OZONE_SHAPE_BATTERY_CHARGING;
      case OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_ON:
         return OZONE_SHAPE_SWITCH_ON;
      case OZONE_ENTRIES_ICONS_TEXTURE_SWITCH_OFF:
         return OZONE_SHAPE_SWITCH_OFF;
      case OZONE_ENTRIES_ICONS_TEXTURE_WIFI:
         return OZONE_SHAPE_WIFI;
      case OZONE_ENTRIES_ICONS_TEXTURE_BLUETOOTH:
         return OZONE_SHAPE_BLUETOOTH;
      case OZONE_ENTRIES_ICONS_TEXTURE_POWER:
         return OZONE_SHAPE_POWER;
      case OZONE_ENTRIES_ICONS_TEXTURE_MIXER:
         return OZONE_SHAPE_MIXER;
      case OZONE_ENTRIES_ICONS_TEXTURE_BRIGHTNESS:
         return OZONE_SHAPE_BRIGHTNESS;
      case OZONE_ENTRIES_ICONS_TEXTURE_INFO:
         return OZONE_SHAPE_INFO;
      case OZONE_ENTRIES_ICONS_TEXTURE_USER:
         return OZONE_SHAPE_USER;
      case OZONE_ENTRIES_ICONS_TEXTURE_PRIVACY:
         return OZONE_SHAPE_PRIVACY;
      case OZONE_ENTRIES_ICONS_TEXTURE_RECORD:
         return OZONE_SHAPE_RECORD;
      case OZONE_ENTRIES_ICONS_TEXTURE_SHUTDOWN:
         return OZONE_SHAPE_SHUTDOWN;
      case OZONE_ENTRIES_ICONS_TEXTURE_NETWORK:
         return OZONE_SHAPE_NETWORK;
      case OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST:
         return OZONE_SHAPE_PLAYLIST;
      case OZONE_ENTRIES_ICONS_TEXTURE_NOTIFICATIONS:
         return OZONE_SHAPE_NOTIFICATIONS;
      case OZONE_ENTRIES_ICONS_TEXTURE_DISC:
         return OZONE_SHAPE_DISC;
      case OZONE_ENTRIES_ICONS_TEXTURE_AUDIO:
         return OZONE_TAB_TEXTURE_MUSIC;
      case OZONE_ENTRIES_ICONS_TEXTURE_VIDEO:
         return OZONE_TAB_TEXTURE_VIDEO;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U:
         return OZONE_SHAPE_PAD_DPAD_U;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D:
         return OZONE_SHAPE_PAD_DPAD_D;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L:
         return OZONE_SHAPE_PAD_DPAD_L;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R:
         return OZONE_SHAPE_PAD_DPAD_R;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_U:
         return OZONE_SHAPE_PAD_STCK_U;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_D:
         return OZONE_SHAPE_PAD_STCK_D;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_L:
         return OZONE_SHAPE_PAD_STCK_L;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_R:
         return OZONE_SHAPE_PAD_STCK_R;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U:
         return OZONE_SHAPE_PAD_BTN_U;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_D:
         return OZONE_SHAPE_PAD_BTN_D;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L:
         return OZONE_SHAPE_PAD_BTN_L;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_R:
         return OZONE_SHAPE_PAD_BTN_R;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LB:
         return OZONE_SHAPE_PAD_LB;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RB:
         return OZONE_SHAPE_PAD_RB;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LT:
         return OZONE_SHAPE_PAD_LT;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_RT:
         return OZONE_SHAPE_PAD_RT;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SELECT:
         return OZONE_SHAPE_PAD_SELECT;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_START:
         return OZONE_SHAPE_PAD_START;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_P:
         return OZONE_SHAPE_PAD_STCK_P;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_ADC:
         return OZONE_SHAPE_PAD_ADC;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BIND_ALL:
         return OZONE_SHAPE_PAD_BIND_ALL;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_MOUSE:
         return OZONE_SHAPE_PAD_MOUSE;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_LGUN:
         return OZONE_SHAPE_PAD_LGUN;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_TURBO:
         return OZONE_SHAPE_PAD_TURBO;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS:
         return OZONE_SHAPE_PAD_SETTINGS;
      case OZONE_ENTRIES_ICONS_TEXTURE_SAVESTATE:
         return OZONE_SHAPE_SAVESTATE;
      case OZONE_ENTRIES_ICONS_TEXTURE_LOADSTATE:
         return OZONE_SHAPE_LOADSTATE;
      case OZONE_ENTRIES_ICONS_TEXTURE_UNDO:
         return OZONE_SHAPE_UNDO;
      case OZONE_ENTRIES_ICONS_TEXTURE_RELOAD:
         return OZONE_SHAPE_RELOAD;
      case OZONE_ENTRIES_ICONS_TEXTURE_SCREENSHOT:
         return OZONE_SHAPE_SCREENSHOT;
      case OZONE_ENTRIES_ICONS_TEXTURE_RENAME:
         return OZONE_SHAPE_RENAME;
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE_OPTIONS:
         return OZONE_SHAPE_CORE_OPTIONS;
      case OZONE_ENTRIES_ICONS_TEXTURE_CHEAT_OPTIONS:
         return OZONE_SHAPE_CHEAT_OPTIONS;
      case OZONE_ENTRIES_ICONS_TEXTURE_SHADER_OPTIONS:
         return OZONE_SHAPE_SHADER_OPTIONS;
      case OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENT_LIST:
         return OZONE_SHAPE_ACHIEVEMENT_LIST;
      case OZONE_ENTRIES_ICONS_TEXTURE_REWIND:
         return OZONE_SHAPE_REWIND;
      case OZONE_ENTRIES_ICONS_TEXTURE_FRAMESKIP:
         return OZONE_SHAPE_FRAMESKIP;
      case OZONE_ENTRIES_ICONS_TEXTURE_LATENCY:
         return OZONE_SHAPE_LATENCY;
      case OZONE_ENTRIES_ICONS_TEXTURE_OVERLAY:
         return OZONE_SHAPE_OVERLAY;
      case OZONE_ENTRIES_ICONS_TEXTURE_OVERRIDE:
         return OZONE_SHAPE_OVERRIDE;
      case OZONE_ENTRIES_ICONS_TEXTURE_STREAM:
         return OZONE_SHAPE_STREAM;
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE:
         return OZONE_TAB_TEXTURE_CONTENTLESS_CORES;
      case OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO:
         return OZONE_SHAPE_INFO;
      case OZONE_ENTRIES_ICONS_TEXTURE_INPUT_REMAPPING_OPTIONS:
         return OZONE_SHAPE_PAD_SETTINGS;
      case OZONE_ENTRIES_ICONS_TEXTURE_DISK_OPTIONS:
         return OZONE_SHAPE_DISC;
      case OZONE_ENTRIES_ICONS_TEXTURE_ADD_FAVORITE:
         return OZONE_TAB_TEXTURE_FAVORITES;
      case OZONE_ENTRIES_ICONS_TEXTURE_QUICKMENU:
         return OZONE_TAB_TEXTURE_MAIN_MENU;
      case OZONE_ENTRIES_ICONS_TEXTURE_SAVING:
         return OZONE_SHAPE_SAVESTATE;
      case OZONE_ENTRIES_ICONS_TEXTURE_UPDATER:
         return OZONE_SHAPE_NETWORK;
      case OZONE_ENTRIES_ICONS_TEXTURE_EXIT:
         return OZONE_SHAPE_CLOSE;
      case OZONE_ENTRIES_ICONS_TEXTURE_RECORDREPLAY:
         return OZONE_SHAPE_SAVESTATE;
      case OZONE_ENTRIES_ICONS_TEXTURE_PLAYREPLAY:
         return OZONE_SHAPE_LOADSTATE;
      case OZONE_ENTRIES_ICONS_TEXTURE_ACHIEVEMENTS:
         return OZONE_SHAPE_ACHIEVEMENT_LIST;
      case OZONE_ENTRIES_ICONS_TEXTURE_SETTING:
         return OZONE_SHAPE_SETTING;
      case OZONE_ENTRIES_ICONS_TEXTURE_SUBSETTING:
         return OZONE_SHAPE_SUBSETTING;
      case OZONE_ENTRIES_ICONS_TEXTURE_ARROW:
         return OZONE_SHAPE_ARROW;
      case OZONE_ENTRIES_ICONS_TEXTURE_CURSOR:
         return OZONE_SHAPE_CURSOR;
#ifdef HAVE_NETWORKING
      case OZONE_ENTRIES_ICONS_TEXTURE_NETPLAY:
         return OZONE_TAB_TEXTURE_NETWORK;
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM:
         return OZONE_SHAPE_NETWORK;
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM_LAN:
         return OZONE_SHAPE_ROOM_LAN;
      case OZONE_ENTRIES_ICONS_TEXTURE_ROOM_RELAY:
         return OZONE_SHAPE_ROOM_RELAY;
#endif
      case OZONE_ENTRIES_ICONS_TEXTURE_STATE_STACK:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_STATE_STACK;
      case OZONE_ENTRIES_ICONS_TEXTURE_FILE_BROWSER:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_FILE_BROWSER;
      case OZONE_ENTRIES_ICONS_TEXTURE_REPLAY:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_REPLAY;
      case OZONE_ENTRIES_ICONS_TEXTURE_PALETTE:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_PALETTE;
      case OZONE_ENTRIES_ICONS_TEXTURE_VISIBILITY:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_VISIBILITY;
      case OZONE_ENTRIES_ICONS_TEXTURE_SPEAKER:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_SPEAKER;
      case OZONE_ENTRIES_ICONS_TEXTURE_MIC:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_MIC;
      case OZONE_ENTRIES_ICONS_TEXTURE_RESIZE:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_RESIZE;
      case OZONE_ENTRIES_ICONS_TEXTURE_HAPTIC:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_HAPTIC;
      case OZONE_ENTRIES_ICONS_TEXTURE_STEREO:
         return OZONE_SHAPE_SETTINGS_FIRST + MENU_GLYPH_STEREO;
      case OZONE_ENTRIES_ICONS_TEXTURE_DRIVERS:
         return OZONE_SHAPE_DRIVERS;
      case OZONE_ENTRIES_ICONS_TEXTURE_LOG:
         return OZONE_SHAPE_LOG;
      case OZONE_ENTRIES_ICONS_TEXTURE_OSD:
         return OZONE_SHAPE_OVERLAY;
      case OZONE_ENTRIES_ICONS_TEXTURE_UI:
         return OZONE_SHAPE_UI;
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_TOGGLE:
         return OZONE_SHAPE_MENU_APPLY_TOGGLE;
      case OZONE_ENTRIES_ICONS_TEXTURE_MENU_APPLY_COG:
         return OZONE_SHAPE_MENU_APPLY_COG;
      case OZONE_ENTRIES_ICONS_TEXTURE_DIALOG_SLICE:
         return OZONE_SHAPE_DIALOG;
      default:
         return OZONE_SHAPE_LAST;
   }
}

/* Each direction uses the same local coordinates. Positive y points
 * away from the centre, positive x across the face of the control. */
static MENU_ICON_GCC_SIZE ozone_point_t ozone_pad_point(unsigned dir, double x, double y)
{
   static const ozone_point_t axis[] = {{0,-1},{0,1},{-1,0},{1,0}};
   ozone_point_t v;
   v.x = 32 + axis[dir].x * y - axis[dir].y * x;
   v.y = 32 + axis[dir].y * y + axis[dir].x * x;
   return v;
}

static MENU_ICON_GCC_SIZE void ozone_pad_line(uint32_t *p, unsigned dir,
      double x, double y, double u, double v, double radius)
{
   ozone_point_t a = ozone_pad_point(dir,x,y);
   ozone_point_t b = ozone_pad_point(dir,u,v);
   ozone_icon_stroke(p,a.x,a.y,b.x,b.y,radius);
}

static MENU_ICON_GCC_SIZE void ozone_input_mask(uint32_t *p, unsigned icon)
{
   unsigned i;
   switch (icon)
   {
      case OZONE_SHAPE_PAD_DPAD_U:
      case OZONE_SHAPE_PAD_DPAD_D:
      case OZONE_SHAPE_PAD_DPAD_L:
      case OZONE_SHAPE_PAD_DPAD_R:
         for (i = 0; i < 4; i++)
         {
            ozone_point_t key[5];
            key[0] = ozone_pad_point(i,0,6);
            key[1] = ozone_pad_point(i,-6,12);
            key[2] = ozone_pad_point(i,-6,21);
            key[3] = ozone_pad_point(i,6,21);
            key[4] = ozone_pad_point(i,6,12);
            if (i == icon - OZONE_SHAPE_PAD_DPAD_U)
               ozone_icon_face(p,key,5,2.1);
            else
               ozone_icon_outline(p,key,5,1.35);
         }
         break;
      case OZONE_SHAPE_PAD_BTN_U:
      case OZONE_SHAPE_PAD_BTN_D:
      case OZONE_SHAPE_PAD_BTN_L:
      case OZONE_SHAPE_PAD_BTN_R:
         for (i = 0; i < 4; i++)
         {
            ozone_point_t pos = ozone_pad_point(i,0,15);
            bool active = i == icon - OZONE_SHAPE_PAD_BTN_U;
            OZ_DISC(pos.x,pos.y,active ? 9.5 : 6.8,false);
            if (!active)
               OZ_DISC(pos.x,pos.y,4.1,true);
         }
         break;
      case OZONE_SHAPE_PAD_STCK_U:
      case OZONE_SHAPE_PAD_STCK_D:
      case OZONE_SHAPE_PAD_STCK_L:
      case OZONE_SHAPE_PAD_STCK_R:
         {
            unsigned dir = icon - OZONE_SHAPE_PAD_STCK_U;
            ozone_point_t base = ozone_pad_point(dir,0,-9);
            ozone_point_t cap = ozone_pad_point(dir,0,-4);
            OZ_DISC(base.x,base.y,14,false);
            OZ_DISC(base.x,base.y,11,true);
            OZ_DISC(cap.x,cap.y,11.5,true);
            OZ_DISC(cap.x,cap.y,8,false);
            ozone_pad_line(p,dir,-9,12,0,21,2.5);
            ozone_pad_line(p,dir,9,12,0,21,2.5);
            ozone_pad_line(p,dir,0,10,0,20,2.5);
         }
         break;
      case OZONE_SHAPE_PAD_LB:
      case OZONE_SHAPE_PAD_RB:
      case OZONE_SHAPE_PAD_LT:
      case OZONE_SHAPE_PAD_RT:
         {
            static const ozone_point_t trigger[] = {
               {22,29},{22,16},{28,9},{39,9},{43,9},{45,11},{45,15},
               {45,20},{45,25},{45,30},{45,33},{43,34},{40,34},
               {34,34},{29,33},{25,32},{23,31.5},{22,31},{22,29}
            };
            static const ozone_point_t inset[] = {
               {25,29},{25,18},{30,12},{39,12},{41,12},{42,13},{42,15},
               {42,20},{42,25},{42,30},{42,31},{41,31},{40,31},
               {34,31},{29,30},{25,29}
            };
            static const ozone_point_t bumper[] = {
               {12,44},{12,39},{15,34},{21,35},{30,37},{38,38},{48,38},
               {51,38},{52,40},{52,43},{52,46},{52,48},{52,50},
               {52,53},{50,54},{47,54},{36,54},{24,52},{16,49},
               {13,48},{12,47},{12,44}
            };
            static const ozone_point_t gap[] = {
               {15,44},{15,41},{17,37},{21,38},{30,40},{38,41},{48,41},
               {49,41},{49,42},{49,43},{49,46},{49,48},{49,50},
               {49,51},{48,51},{47,51},{36,51},{24,49},{17,46.2},
               {15,45.5},{15,45},{15,44}
            };
            bool mirror = icon == OZONE_SHAPE_PAD_RB || icon == OZONE_SHAPE_PAD_RT;
            OZ_CONTOUR(trigger,mirror,false);
            OZ_CONTOUR(bumper,mirror,false);
            if (icon == OZONE_SHAPE_PAD_LB || icon == OZONE_SHAPE_PAD_RB)
               OZ_CONTOUR(inset,mirror,true);
            else
               OZ_CONTOUR(gap,mirror,true);
         }
         break;
      case OZONE_SHAPE_PAD_SELECT:
      case OZONE_SHAPE_PAD_START:
         for (i = 0; i < 2; i++)
         {
            double x = 20 + i * 24;
            OZ_BOX(x,32,10,7,5,false);
            if (i != icon - OZONE_SHAPE_PAD_SELECT)
               OZ_BOX(x,32,7,4,2.5,true);
            else if (!i)
               OZ_BOX(x,32,5,1.5,1.5,true);
            else
            {
               static const ozone_point_t play[] = {{41,28},{48,32},{41,36}};
               OZ_POLY(play,true);
            }
         }
         break;
      case OZONE_SHAPE_PAD_STCK_P:
         ozone_pad_line(p,1,-7,-17,0,-10,2.2);
         ozone_pad_line(p,1,7,-17,0,-10,2.2);
         ozone_pad_line(p,1,0,-22,0,-11,2.2);
         OZ_BOX(32,31,14,4.5,4.5,false);
         OZ_BOX(32,40,4,7,1,false);
         ozone_icon_box(p,32,47,19,6,19,6,false);
         break;
      case OZONE_SHAPE_PAD_ADC:
         {
            static const ozone_point_t wave[] = {
               {9,32},{15,32},{13,46},{20,46},{27,46},{25,32},{32,32},
               {32,32},{32,35},{32,35},{29,35},{29,49},{20,49},
               {11,49},{12,35},{9,35},{9,35},{9,32},{9,32}
            };
            OZ_CONTOUR(wave,false,false);
            OZ_BOX(35,26,1.7,9,1.5,false);
            OZ_BOX(40,18,6.7,1.7,1.5,false);
            OZ_BOX(45,26,1.7,9,1.5,false);
            OZ_BOX(50,33.3,6.7,1.7,1.5,false);
            OZ_BOX(32,33.3,3,1.7,1,false);
         }
         break;
      case OZONE_SHAPE_PAD_BIND_ALL:
         OZ_BOX(32,14,12,1.6,1.6,false);
         OZ_BOX(32,20,16,1.6,1.6,false);
         OZ_BOX(32,39,20,14,4.5,false);
         OZ_DISC(32,39,11,true);
         ozone_icon_stroke(p,26,39,30.5,43.5,1.8);
         ozone_icon_stroke(p,30.5,43.5,38,35,1.8);
         break;
      case OZONE_SHAPE_PAD_MOUSE:
         OZ_BOX(32,32,15.5,22,14,false);
         OZ_BOX(32,32,12.5,19,11,true);
         OZ_BOX(32,28,14,1.5,1,false);
         OZ_BOX(32,20,1.5,8,1,false);
         OZ_BOX(32,23,5,8,4.5,true);
         OZ_BOX(32,22,2.4,5,2.4,false);
         break;
      case OZONE_SHAPE_PAD_LGUN:
         {
            static const ozone_point_t frame[] = {
               {8,19},{44,19},{48,22},{55,22},{55,28},{47,28},
               {44,33},{51,48},{40,48},{32,31},{20,31},{18,28},{8,28}
            };
            ozone_icon_face(p,frame,ARRAY_SIZE(frame),1.5);
            OZ_BOX(13,18,2,2.5,1,false);
            OZ_BOX(24,24,12,1.5,1.5,true);
            ozone_icon_stroke(p,23,31,27,38,1.5);
            ozone_icon_stroke(p,27,38,36,38,1.5);
            OZ_DISC(43,42,2,true);
         }
         break;
      case OZONE_SHAPE_PAD_TURBO:
         for (i = 0; i < 2; i++)
         {
            double y = 12 + i * 11;
            ozone_icon_stroke(p,20,y,32,y + 8,2.7);
            ozone_icon_stroke(p,44,y,32,y + 8,2.7);
         }
         OZ_BOX(32,42,13,4.5,4.5,false);
         OZ_BOX(32,52,19,1.8,1.8,false);
         break;
      case OZONE_SHAPE_PAD_SETTINGS:
         {
            static const ozone_point_t shell[] = {
               {32,18},{40,18},{50,11},{55,24},
               {59,35},{62,52},{53,52},{47,52},{44,43},{39,43},
               {35,43},{29,43},{25,43},{20,43},{17,52},{11,52},
               {2,52},{5,35},{9,24},{14,11},{24,18},{32,18}
            };
            OZ_CONTOUR(shell,false,false);
            OZ_BOX(19,28,6.5,2,1,true);
            OZ_BOX(19,28,2,6.5,1,true);
            for (i = 0; i < 4; i++)
            {
               ozone_point_t pos = ozone_pad_point(i,0,5.1);
               OZ_DISC(pos.x + 13,pos.y - 4,2.1,true);
            }
            OZ_BOX(32,26,4,1.5,1.5,true);
            OZ_DISC(26,37,3.8,true);
            OZ_DISC(38,37,3.8,true);
         }
         break;
   }
}
/* A round-ended arc with shared inner and outer sample angles. */
static MENU_ICON_GCC_SIZE void ozone_icon_arc(uint32_t *p, double radius, double half_width,
      double start, double sweep)
{
   ozone_point_t edge[82];
   unsigned i;
   for (i = 0; i <= 40; i++)
   {
      double angle = (start + sweep * i / 40) * 0.017453292519943295;
      double x = cos(angle), y = sin(angle);
      edge[i].x = 32 + (radius + half_width) * x;
      edge[i].y = 32 + (radius + half_width) * y;
      edge[81-i].x = 32 + (radius - half_width) * x;
      edge[81-i].y = 32 + (radius - half_width) * y;
      if (!i || i == 40)
         OZ_DISC(32 + radius*x,32 + radius*y,half_width,false);
   }
   OZ_POLY(edge,false);
}

static MENU_ICON_GCC_SIZE void ozone_quick_mask(uint32_t *p, unsigned icon)
{
   unsigned i;
   switch (icon)
   {
      case OZONE_SHAPE_SAVESTATE:
      case OZONE_SHAPE_LOADSTATE:
         {
            double sign = icon == OZONE_SHAPE_SAVESTATE ? 1 : -1;
            double end = 26 + sign * 14;
            OZ_BOX(32,26,2.7,15,2.7,false);
            ozone_icon_stroke(p,20,end - sign*12,32,end,2.7);
            ozone_icon_stroke(p,44,end - sign*12,32,end,2.7);
            OZ_BOX(32,51,20,2.4,2.4,false);
         }
         break;
      case OZONE_SHAPE_UNDO:
         ozone_icon_arc(p,17,2.4,-90,256);
         ozone_icon_stroke(p,33,15,23,15,2.4);
         ozone_icon_stroke(p,23,15,30,8,2.4);
         ozone_icon_stroke(p,23,15,30,22,2.4);
         break;
      case OZONE_SHAPE_RELOAD:
         for (i = 0; i < 2; i++)
         {
            double side = i ? -1 : 1;
            double x = 32 + side * 16;
            double y = 32 - side * 6;
            ozone_icon_arc(p,17,2.1,195 + i*180,144);
            ozone_icon_stroke(p,x,y,x - 9*side,y - 2*side,2.1);
            ozone_icon_stroke(p,x,y,x + 2*side,y - 9*side,2.1);
         }
         break;
      case OZONE_SHAPE_SCREENSHOT:
         {
            static const ozone_point_t hump[] = {{23,21},{28,14},{39,14},{44,21}};
            ozone_icon_face(p,hump,4,1.8);
            OZ_BOX(32,34,22,15,4,false);
            OZ_DISC(34,34,11,true);
            OZ_DISC(34,34,7.2,false);
            OZ_DISC(17,26,2.2,true);
         }
         break;
      case OZONE_SHAPE_RENAME:
         {
            static const ozone_point_t barrel[] = {{14,37},{36,15},{48,27},{26,49}};
            static const ozone_point_t cap[] = {{40,11},{43,8},{55,20},{52,23}};
            static const ozone_point_t lead[] = {{12,42},{21,51},{10,53}};
            ozone_icon_face(p,barrel,4,0.9);
            ozone_icon_face(p,cap,4,1.1);
            ozone_icon_face(p,lead,3,1);
         }
         break;
      case OZONE_SHAPE_CHEAT_OPTIONS:
         {
            static const ozone_point_t spade[] = {
               {32,9},{27,16},{13,23},{13,34},{13,45},{25,47},{30,40},
               {30,45},{28,49},{25,54},{29,54},{35,54},{39,54},
               {36,49},{34,45},{34,40},{39,47},{51,45},{51,34},
               {51,23},{37,16},{32,9}
            };
            OZ_CONTOUR(spade,false,false);
         }
         break;
      case OZONE_SHAPE_SHADER_OPTIONS:
         {
            static const ozone_point_t eye[] = {
               {8,32},{20,11},{44,11},{56,32},{44,53},{20,53},{8,32}
            };
            static const ozone_point_t opening[] = {
               {13,32},{23,16},{41,16},{51,32},{41,48},{23,48},{13,32}
            };
            OZ_CONTOUR(eye,false,false);
            OZ_CONTOUR(opening,false,true);
            OZ_DISC(32,32,9,false);
            OZ_DISC(35,29,3,true);
         }
         break;
      case OZONE_SHAPE_ACHIEVEMENT_LIST:
         OZ_BOX(32,22,21,10,5,false);
         OZ_BOX(32,22,17.5,6.5,2,true);
         ozone_icon_box(p,32,24,13,14,13,13,false);
         OZ_BOX(32,16,13,6,1,false);
         OZ_BOX(32,41,2.6,7,1,false);
         OZ_BOX(32,49,11,2.5,2.5,false);
         break;
      case OZONE_SHAPE_REWIND:
      case OZONE_SHAPE_FRAMESKIP:
         for (i = 0; i < 2; i++)
         {
            double sign = icon == OZONE_SHAPE_REWIND ? -1 : 1;
            double x = 32 + sign * (i ? 4 : -19);
            ozone_point_t tri[3];
            tri[0].x = x; tri[0].y = 18;
            tri[1].x = x + sign * 17; tri[1].y = 32;
            tri[2].x = x; tri[2].y = 46;
            ozone_icon_face(p,tri,3,1.8);
         }
         break;
      case OZONE_SHAPE_LATENCY:
         OZ_DISC(32,35,18.5,false);
         OZ_DISC(32,35,15,true);
         OZ_BOX(32,11,6,2,2,false);
         ozone_icon_stroke(p,46,16,50,20,1.8);
         ozone_icon_stroke(p,32,35,40,26,1.9);
         OZ_DISC(32,35,3.3,false);
         break;
      case OZONE_SHAPE_VIEW_FULL:
      case OZONE_SHAPE_VIEW_MENU:
      case OZONE_SHAPE_VIEW_QUEUE:
         {
            static const ozone_point_t full[] = {{27,22},{42,31},{27,40}};
            static const ozone_point_t menu[] = {{39,24},{51,31},{39,38}};
            static const ozone_point_t queue[] = {{15,24},{27,31},{15,38}};
            OZ_BOX(32,32,29,20,4,false);
            OZ_BOX(32,32,26,17,2,true);
            if (icon == OZONE_SHAPE_VIEW_FULL)
               OZ_POLY(full,false);
            else
            {
               bool left = icon == OZONE_SHAPE_VIEW_MENU;
               int cx = left ? 16 : 48;
               OZ_BOX(left ? 27 : 37,32,1.4,18,0,false);
               for (i = 0; i < 4; i++)
                  OZ_BOX(cx,21 + 7*i,6,1.4,1,false);
               if (left)
                  OZ_POLY(menu,false);
               else
                  OZ_POLY(queue,false);
            }
         }
         break;
      case OZONE_SHAPE_VIEW_PREVIOUS:
      case OZONE_SHAPE_VIEW_NEXT:
         {
            static const ozone_point_t back[] = {{48,14},{20,32},{48,50}};
            static const ozone_point_t next[] = {{16,14},{44,32},{16,50}};
            if (icon == OZONE_SHAPE_VIEW_PREVIOUS)
            {
               OZ_BOX(15,32,3,18,1,false);
               OZ_POLY(back,false);
            }
            else
            {
               OZ_BOX(49,32,3,18,1,false);
               OZ_POLY(next,false);
            }
         }
         break;
      case OZONE_SHAPE_VIEW_SWAP:
         {
            static const ozone_point_t right[] = {{40,9},{57,21},{40,33}};
            static const ozone_point_t left[] = {{24,31},{7,43},{24,55}};
            OZ_BOX(26,21,17,3,2,false);
            OZ_BOX(38,43,17,3,2,false);
            OZ_POLY(right,false);
            OZ_POLY(left,false);
         }
         break;
      case OZONE_SHAPE_VIEW_GAME:
         OZ_BOX(32,32,23,7,2,false);
         OZ_BOX(32,32,7,23,2,false);
         break;
      case OZONE_SHAPE_VIEW_STEREO:
         OZ_BOX(32,32,27,15,5,false);
         OZ_BOX(19,31,9,9,3,true);
         OZ_BOX(45,31,9,9,3,true);
         OZ_DISC(32,48,5,true);
         break;
      case OZONE_SHAPE_VIDEO_VIEWS:
         OZ_BOX(32,32,23,17,4,false);
         OZ_BOX(25,32,12,13,1.5,true);
         OZ_BOX(46,25,5,6,1,true);
         OZ_BOX(46,39,5,5,1,true);
         break;
      case OZONE_SHAPE_OVERLAY:
         OZ_BOX(32,28,22,16,3,false);
         OZ_BOX(32,28,18.5,12.5,1.5,true);
         OZ_BOX(32,47,3,4,0,false);
         OZ_BOX(32,51,11,1.8,1.8,false);
         OZ_BOX(22,31,5.5,1.6,0.8,false);
         OZ_BOX(22,31,1.6,5.5,0.8,false);
         OZ_DISC(38,33,2.5,false);
         OZ_DISC(44,28,2.5,false);
         break;
      case OZONE_SHAPE_OVERRIDE:
         OZ_BOX(32,44,21,1.7,1.7,false);
         OZ_BOX(13,33,1.7,11,1,false);
         OZ_BOX(51,33,1.7,11,1,false);
         OZ_BOX(18,22,6.7,1.7,1.7,false);
         OZ_BOX(46,22,6.7,1.7,1.7,false);
         ozone_icon_stroke(p,23,22,37,12,1.8);
         for (i = 0; i < 3; i++)
            OZ_DISC(13 + i * 19,44,4.6,false);
         break;
      case OZONE_SHAPE_STREAM:
         OZ_DISC(32,32,5,false);
         for (i = 0; i < 2; i++)
         {
            ozone_icon_arc(p,13,2,180*i - 48.0,96);
            ozone_icon_arc(p,21,2,180*i - 48.0,96);
         }
         break;
   }
}

/* Rounded teeth overlap the hub before the centre is punched out. */
static MENU_ICON_GCC_SIZE void ozone_icon_gear(uint32_t *p, double x, double y,
      double radius, bool hollow)
{
   unsigned i;
   OZ_DISC(x,y,radius * 0.79,false);
   for (i = 0; i < 8; i++)
   {
      double a = i * 0.7853981633974483;
      double dx = cos(a) * radius, dy = sin(a) * radius;
      ozone_icon_stroke(p,x + dx * 0.73,y + dy * 0.73,
            x + dx * 0.86,y + dy * 0.86,radius * 0.14);
   }
   if (hollow)
      OZ_DISC(x,y,radius * 0.36,true);
}

static MENU_ICON_GCC_SIZE void ozone_settings_mask(uint32_t *p, unsigned icon)
{
   unsigned i;
   switch (icon)
   {
      case OZONE_SHAPE_SETTING:
         ozone_icon_gear(p,24,24,15,true);
         ozone_icon_gear(p,44,44,10.5,true);
         break;
      case OZONE_SHAPE_SUBSETTING:
         ozone_icon_gear(p,32,32,19,true);
         break;
      case OZONE_SHAPE_ARROW:
         ozone_icon_stroke(p,36,23,27,32,1.9);
         ozone_icon_stroke(p,27,32,36,41,1.9);
         break;
      case OZONE_SHAPE_CURSOR:
         OZ_DISC(32,32,18,false);
         OZ_DISC(32,32,15.2,true);
         OZ_DISC(32,32,9,false);
         OZ_DISC(32,32,6.2,true);
         OZ_DISC(32,32,2.4,false);
         for (i = 0; i < 4; i++)
            ozone_pad_line(p,i,0,12,0,22,1.5);
         break;
      case OZONE_SHAPE_ROOM_LAN:
         {
            static const ozone_point_t house[] = {
               {16,33},{32,19},{48,33},{48,51},{16,51}
            };
            ozone_icon_stroke(p,11,30,32,12,2.4);
            ozone_icon_stroke(p,32,12,53,30,2.4);
            OZ_BOX(46,19,3,5,1,false);
            ozone_icon_face(p,house,5,0.9);
            OZ_BOX(32,46,5,8,1,true);
         }
         break;
      case OZONE_SHAPE_ROOM_RELAY:
         OZ_BOX(32,32,17,22,4,false);
         for (i = 0; i < 3; i++)
         {
            double y = 20 + i * 12;
            OZ_BOX(32,y,13.5,4.6,1.6,true);
            OZ_BOX(28,y,6,1.3,1.3,false);
            OZ_DISC(40.5,y,1.65,false);
         }
         break;
      case OZONE_SHAPE_DRIVERS:
         {
            static const ozone_point_t jaw[] = {
               {7,14},{14,7},{24,17},{24,21},{21,24},{17,24}
            };
            static const ozone_point_t clearance[] = {
               {18,28},{28,18},{46,36},{36,46}
            };
            static const ozone_point_t head[] = {
               {40,20},{45,12},{49,11},{53,15},{52,19},{44,24}
            };
            ozone_icon_stroke(p,15,49,29,35,4.5);
            ozone_icon_stroke(p,32,32,45,19,1.9);
            ozone_icon_face(p,head,6,0.7);
            OZ_POLY(clearance,true);
            ozone_icon_stroke(p,21,21,49,49,4);
            OZ_DISC(20,20,10,false);
            OZ_POLY(jaw,true);
            OZ_DISC(48,48,5,false);
            OZ_DISC(49,49,1.7,true);
         }
         break;
      case OZONE_SHAPE_LOG:
         {
            static const ozone_point_t page[] = {
               {16,11},{35,11},{48,24},{48,53},{16,53}
            };
            static const ozone_point_t fold[] = {{36,13},{46,23},{36,23}};
            ozone_icon_face(p,page,5,1.5);
            OZ_BOX(41,17,8,9,2,true);
            ozone_icon_face(p,fold,3,0.7);
            for (i = 0; i < 3; i++)
               OZ_BOX(i == 2 ? 28 : 32,31 + i*7,i == 2 ? 7 : 11,1.5,1.5,true);
         }
         break;
      case OZONE_SHAPE_UI:
         OZ_BOX(32,32,21,20,4,false);
         OZ_BOX(32,35,18,14,1.7,true);
         OZ_DISC(17,16.5,1.5,true);
         OZ_DISC(22,16.5,1.5,true);
         for (i = 0; i < 3; i++)
         {
            double y = 26 + 9*i;
            OZ_BOX(21,y,2.5,2.5,0.8,false);
            OZ_BOX(36,y,9,1.4,1.4,false);
         }
         break;
      case OZONE_SHAPE_MENU_APPLY_TOGGLE:
         for (i = 0; i < 2; i++)
         {
            double sign = i ? -1 : 1;
            ozone_icon_arc(p,19,2.1,195 + i*180,144);
            ozone_icon_stroke(p,32 + 18*sign,32 - 7*sign,
                  32 + 11*sign,32 - 10*sign,2.1);
            ozone_icon_stroke(p,32 + 18*sign,32 - 7*sign,
                  32 + 20*sign,32 - 15*sign,2.1);
         }
         ozone_icon_stroke(p,24,32,30,38,1.9);
         ozone_icon_stroke(p,30,38,39,28,1.9);
         break;
      case OZONE_SHAPE_MENU_APPLY_COG:
         {
            static const ozone_point_t tick[] = {
               {21,32},{24,29},{30,35},{40,24},{43,27},{30,41}
            };
            ozone_icon_gear(p,32,32,22,false);
            OZ_POLY(tick,true);
         }
         break;
   }
}

static MENU_ICON_GCC_SIZE unsigned ozone_system_shape(const char *name)
{
   unsigned platform = menu_playlist_icon_id(name);
   if (platform >= MENU_PLATFORM_COUNT)
      return OZ_SYS_CPC + platform; /* Skip the pointer sentinel. */
   return platform ? OZ_SYS_CPC + platform - 1 : OZONE_SHAPE_LAST;
}

static MENU_ICON_GCC_SIZE unsigned ozone_core_shape(const char *display)
{
   unsigned platform = menu_core_art_platform(display);
   return platform ? OZ_SYS_CPC + platform - 1 : OZONE_SHAPE_LAST;
}

#undef OZ_CONTOUR

static MENU_ICON_GCC_SIZE unsigned ozone_sidebar_mask(uint32_t *p,
      unsigned icon, unsigned limit)
{
   unsigned i;
   if (icon >= OZONE_SHAPE_SETTINGS_FIRST && icon < OZONE_SHAPE_BORDER)
      return menu_settings_icon_render(p, icon - OZONE_SHAPE_SETTINGS_FIRST, limit);
   if (icon >= OZ_SYS_CPC && icon != OZONE_SHAPE_LAST)
   {
      unsigned id = icon - OZ_SYS_CPC + (icon < OZONE_SHAPE_LAST ? 1 : 0);
      menu_system_icon_render(p, id, MENU_ART_MONO);
      return OZONE_ICON_SIZE;
   }
   for (i = 0; i < OZONE_ICON_SIZE * OZONE_ICON_SIZE; i++)
      p[i] = 0;
   switch (icon)
   {
      case OZONE_SHAPE_BORDER:
         /* 80-unit selection slice with eight units of outside padding. */
         OZ_BOX(32,32,25.6,25.6,3.2,false);
         OZ_BOX(32,32,23.2,23.2,.8,true);
         break;
      case OZONE_SHAPE_HOME_ROUNDED:
         OZ_BOX(32,32,32,32,14,false);
         break;
      case OZONE_SHAPE_CARD:
         OZ_BOX(32,32,32,32,2,false);
         break;
      case OZONE_SHAPE_GRID_FILTER:
      {
         static const ozone_point_t outer[] = {
            {7,10},{57,10},{57,15},{36,36},{36,51},{27,56},{27,36},{7,15}
         };
         static const ozone_point_t inner[] = {{13,14},{51,14},{32,34}};
         OZ_POLY(outer,false);
         OZ_POLY(inner,true);
         break;
      }
      case OZONE_SHAPE_GRID_SORT:
      {
         static const ozone_point_t down[] = {
            {18,12},{22,12},{22,46},{31,37},{34,40},{20,54},{6,40},{9,37},{18,46}
         };
         static const ozone_point_t up[] = {
            {42,52},{46,52},{46,18},{55,27},{58,24},{44,10},{30,24},{33,27},{42,18}
         };
         OZ_POLY(down,false);
         OZ_POLY(up,false);
         break;
      }
      case OZONE_SHAPE_GRID_BUTTON:
         for (i = 0; i < 4; i++)
         {
            int x = 20 + 24 * (i % 2);
            int y = 20 + 24 * (i / 2);
            OZ_BOX(x,y,10,10,2,false);
            OZ_BOX(x,y,7,7,1,true);
         }
         break;
      case OZONE_SHAPE_HOUSE:
      {
         static const ozone_point_t roof[] = {
            {5,30}, {32,7}, {59,30}, {55,35}, {32,15}, {9,35}
         };
         OZ_POLY(roof,false);
         OZ_BOX(32,42,18,13,3,false);
         OZ_BOX(32,37,12,12,1,true);
         OZ_BOX(32,49,5,8,1,true);
         break;
      }
      case OZONE_SHAPE_HOME_CIRCLE:
         OZ_BOX(32,32,31,31,31,false);
         break;
      case OZONE_SHAPE_DIALOG:
         /* Keep the straight edges opaque up to the 16/256 slice cuts. */
         OZ_BOX(32,32,32,32,4,false);
         break;
      case OZONE_SHAPE_FOLDER:
         {
            static const ozone_point_t front[] = {
               {12,29},{52,29},{47,46},{17,46}
            };
            OZ_BOX(24,19,10,5,2.5,false);
            OZ_BOX(32,23,18,5,3,false);
            OZ_BOX(32,28,20,4,0,true);
            ozone_icon_face(p,front,4,2.8);
         }
         break;
      case OZONE_SHAPE_FILE:
      case OZONE_SHAPE_ZIP:
         {
            static const ozone_point_t fold[] = {{37,14},{45,22},{37,22}};
            OZ_BOX(32,32,16,21,3,false);
            OZ_BOX(42,17,8,8,2,true);
            ozone_icon_face(p,fold,3,1);
            if (icon == OZONE_SHAPE_ZIP)
            {
               for (i = 0; i < 7; i++)
                  OZ_BOX(25.75 + (i & 1) * 3.5,13 + 3 * i,2.4,1.7,0.65,true);
               OZ_BOX(27.5,34,2,3,1,true);
               OZ_BOX(27.5,40,5,6,2.5,true);
               OZ_BOX(27.5,42,2.6,1.6,1,false);
            }
         }
         break;
      case OZONE_SHAPE_CLOCK:
         /* The status row reserves a 14-unit dial inside its 64-unit
          * quad. Align with the battery and the time's text centre. */
         OZ_DISC(31.5,29.5,7,false);
         OZ_DISC(31.5,29.5,5.75,true);
         OZ_BOX(31.5,27.7,0.65,2.45,0.65,false);
         OZ_BOX(30,29.5,2.15,0.65,0.65,false);
         break;
      case OZONE_SHAPE_CHECK:
         ozone_icon_stroke(p,13,32,26,45,2.8);
         ozone_icon_stroke(p,26,45,51,20,2.8);
         break;
      case OZONE_SHAPE_PLAY:
         {
            static const ozone_point_t play[] = {{22,15},{49,32},{22,49}};
            ozone_icon_face(p,play,3,2);
         }
         break;
      case OZONE_SHAPE_PAUSE:
         OZ_BOX(24,32,4,18,1.5,false);
         OZ_BOX(40,32,4,18,1.5,false);
         break;
      case OZONE_SHAPE_CLOSE:
         ozone_icon_stroke(p,17,17,47,47,2.8);
         ozone_icon_stroke(p,17,47,47,17,2.8);
         break;
      case OZONE_SHAPE_ADD:
         OZ_BOX(32,32,19,2.5,2.5,false);
         OZ_BOX(32,32,2.5,19,2.5,false);
         break;
      case OZONE_SHAPE_BATTERY_20:
      case OZONE_SHAPE_BATTERY_40:
      case OZONE_SHAPE_BATTERY_60:
      case OZONE_SHAPE_BATTERY_80:
      case OZONE_SHAPE_BATTERY_FULL:
      case OZONE_SHAPE_BATTERY_CHARGING:
         /* The status row draws a larger quad than the menu entries.
          * Match its clock baseline and keep the terminal distinct. */
         OZ_BOX(31,21.5,2.4,1.1,0.65,false);
         OZ_BOX(31,29.5,5,7.5,2,false);
         OZ_BOX(31,29.5,3.8,6.3,1,true);
         if (icon == OZONE_SHAPE_BATTERY_CHARGING)
         {
            static const ozone_point_t bolt[] = {
               {31.8,24.3},{28.4,30.2},{30.8,30.2},
               {30.2,34.7},{33.6,28.8},{31.2,28.8}
            };
            OZ_POLY(bolt,false);
         }
         else
         {
            double h = 1.08 * (1 + icon - OZONE_SHAPE_BATTERY_20);
            OZ_BOX(31,34.9 - h,2.9,h,0.55,false);
         }
         break;
      case OZONE_SHAPE_SWITCH_ON:
      case OZONE_SHAPE_SWITCH_OFF:
         OZ_BOX(32,32,21,10,10,false);
         OZ_BOX(32,32,18.6,7.6,7.6,true);
         if (icon == OZONE_SHAPE_SWITCH_ON)
            OZ_DISC(43,32,5.6,false);
         else
         {
            OZ_DISC(21,32,5.6,false);
            OZ_DISC(21,32,3.5,true);
         }
         break;
      case OZONE_SHAPE_WIFI:
         {
            static const ozone_point_t left[] = {{0,16},{32,48},{0,48}};
            static const ozone_point_t right[] = {{64,16},{32,48},{64,48}};
            for (i = 0; i < 3; i++)
            {
               double r = 30 - i * 8.5;
               OZ_DISC(32,48,r,false);
               OZ_DISC(32,48,r - 4.2,true);
            }
            OZ_POLY(left,true);
            OZ_POLY(right,true);
            OZ_BOX(32,56,32,8,0,true);
            OZ_DISC(32,45,2.8,false);
         }
         break;
      case OZONE_SHAPE_BLUETOOTH:
         ozone_icon_stroke(p,30,12,30,52,2.1);
         ozone_icon_stroke(p,30,12,45,22,2.1);
         ozone_icon_stroke(p,45,22,19,40.5,2.1);
         ozone_icon_stroke(p,30,52,45,42,2.1);
         ozone_icon_stroke(p,45,42,19,23.5,2.1);
         break;
      case OZONE_SHAPE_POWER:
         {
            static const ozone_point_t bolt[] = {
               {34,10},{21,36},{31,32},{29,54},{43,27},{33,31}
            };
            ozone_icon_face(p,bolt,6,0.7);
         }
         break;
      case OZONE_SHAPE_MIXER:
         for (i = 0; i < 3; i++)
         {
            double x = 18 + i * 14;
            double y = i == 0 ? 40 : i == 1 ? 24 : 34;
            OZ_BOX(x,32,1.9,16,1.9,false);
            OZ_BOX(x,y,6,2.2,2.2,false);
         }
         break;
      case OZONE_SHAPE_BRIGHTNESS:
         OZ_DISC(32,32,9,false);
         for (i = 0; i < 8; i++)
         {
            double a = i * 0.7853981633974483;
            double x = cos(a), y = sin(a);
            ozone_icon_stroke(p,32 + 13*x,32 + 13*y,32 + 19*x,32 + 19*y,1.6);
         }
         break;
      case OZONE_SHAPE_INFO:
         OZ_DISC(32,32,18,false);
         OZ_DISC(32,32,14.7,true);
         OZ_DISC(32,24,2.4,false);
         OZ_BOX(32,35.5,2.1,6.5,1,false);
         break;
      case OZONE_SHAPE_USER:
         OZ_BOX(32,44,16,8,7,false);
         OZ_DISC(32,24,15,true);
         OZ_DISC(32,24,12,false);
         break;
      case OZONE_SHAPE_PRIVACY:
         {
            static const ozone_point_t mask[] = {
               {8,23},{10,25},{13,26},{16,26},{21,25},{25,25.3},
               {29,26.8},{32,29},{35,26.8},{39,25.3},{43,25},{48,26},
               {51,26},{54,25},{56,23},{55.5,29},{54,33},{52,36},
               {49,38.5},{45,40.5},{41,41},{37,40.5},{32,38},
               {27,40.5},{23,41},{19,40.5},{15,38.5},{12,36},{10,33},{8.5,29}
            };
            static const ozone_point_t eye[] = {
               {15,30},{19,29.5},{23,30},{26,31},{28.5,33},
               {25,35},{21,35},{18,33.5}
            };
            ozone_point_t mirrored[ARRAY_SIZE(eye)];
            ozone_icon_face(p,mask,ARRAY_SIZE(mask),0.7);
            OZ_POLY(eye,true);
            for (i = 0; i < ARRAY_SIZE(eye); i++)
            {
               mirrored[i].x = 64 - eye[i].x;
               mirrored[i].y = eye[i].y;
            }
            OZ_POLY(mirrored,true);
         }
         break;
      case OZONE_SHAPE_RECORD:
         {
            static const ozone_point_t lens[] = {{43,30},{52,26},{52,40},{43,36}};
            OZ_BOX(28,33,15,8,2.5,false);
            ozone_icon_face(p,lens,4,1);
            for (i = 0; i < 2; i++)
            {
               double x = 20 + i * 16;
               OZ_DISC(x,19,7.5,false);
               OZ_DISC(x,19,2.5,true);
            }
            ozone_icon_stroke(p,28,40,19,52,1.5);
            ozone_icon_stroke(p,28,40,37,52,1.5);
            OZ_BOX(28,46,1.5,7,1.5,false);
         }
         break;
      case OZONE_SHAPE_SHUTDOWN:
         OZ_DISC(32,34,18,false);
         OZ_DISC(32,34,14,true);
         OZ_BOX(32,17,6,6,0,true);
         OZ_BOX(32,21,2.2,10,2.2,false);
         break;
      case OZONE_SHAPE_NETWORK:
         OZ_DISC(32,32,20,false);
         OZ_DISC(32,32,17,true);
         ozone_icon_box(p,32,32,10,19,10,19,false);
         ozone_icon_box(p,32,32,7,17,7,17,true);
         OZ_BOX(32,32,19,1.5,1,false);
         break;
      case OZONE_SHAPE_PLAYLIST:
         for (i = 0; i < 3; i++)
         {
            double y = 20 + i * 12;
            OZ_DISC(16,y,2.8,false);
            OZ_BOX(38,y,13.5,2,2,false);
         }
         break;
      case OZONE_SHAPE_NOTIFICATIONS:
         {
            static const ozone_point_t bell[] = {
               {20,27},{44,27},{45,37},{49,42},{15,42},{19,37}
            };
            OZ_DISC(32,47,5,false);
            OZ_BOX(32,44,8,2,0,true);
            OZ_DISC(32,15,3.4,false);
            OZ_DISC(32,27,13,false);
            ozone_icon_face(p,bell,5,1);
         }
         break;
      case OZONE_SHAPE_DISC:
         OZ_DISC(32,32,20,false);
         OZ_DISC(32,32,8,true);
         OZ_DISC(32,32,6,false);
         OZ_DISC(32,32,3,true);
         break;
      case OZONE_TAB_TEXTURE_MAIN_MENU:
         ozone_icon_invader(p);
         break;
      case OZONE_TAB_TEXTURE_SETTINGS:
         {
            static const ozone_point_t tooth[] = {
               {-2.8,-14},{-1.6,-19.8},{-1,-20.4},{1,-20.4},{1.6,-19.8},{2.8,-14}
            };
            OZ_DISC(32,32,15.6,false);
            ozone_icon_radial(p,tooth,6,12,false);
            for (i = 0; i < 8; i++)
            {
               double a = (i + 0.33) * 0.7853981633974483;
               OZ_DISC(32 + 9.6 * cos(a),32 + 9.6 * sin(a),2.55,true);
            }
            OZ_DISC(32,32,5,true);
         }
         break;
      case OZONE_TAB_TEXTURE_HISTORY:
         {
            static const ozone_point_t gap[] = {{9,32.5},{33,32.5},{15,52},{9,52}};
            static const ozone_point_t arrow[] = {{10,32.5},{22,32.5},{16,39.5}};
            static const ozone_point_t hand[] = {{31,32},{38,24},{40.3,26},{33.5,34}};
            OZ_DISC(33,32.5,18.8,false);
            OZ_DISC(33,32.5,15.3,true);
            OZ_POLY(gap,true);
            OZ_POLY(arrow,false);
            OZ_POLY(hand,false);
            OZ_BOX(32.5,38.5,1.5,6.8,1.5,false);
            OZ_DISC(32.5,32.6,1.9,false);
         }
         break;
      case OZONE_TAB_TEXTURE_FAVORITES:
         {
            ozone_point_t star[10];
            for (i = 0; i < 10; i++)
            {
               double a = i * 0.6283185307179586;
               double r = (i & 1) ? 10 : 22;
               star[i].x = 32 + r * sin(a);
               star[i].y = 32 - r * cos(a);
            }
            OZ_POLY(star,false);
         }
         break;
      case OZONE_TAB_TEXTURE_IMAGE:
         {
            static const ozone_point_t peaks[] = {
               {20,42},{20,37},{26.5,32},{30,35},{36,29},{44,35},{44,42}
            };
            OZ_BOX(32,32,16,18,2,false);
            OZ_BOX(32,30,14,14,1,true);
            OZ_DISC(25,23,3,false);
            OZ_POLY(peaks,false);
         }
         break;
      case OZONE_TAB_TEXTURE_MUSIC:
         {
            static const ozone_point_t beam[] = {
               {19,26},{19,17},{19.5,15.7},{20.5,15.2},{44.8,11.3},
               {45.8,11.6},{46.2,12.5},{46.2,22},
               {43,20.5},{22,23.5},{21,25}
            };
            OZ_POLY(beam,false);
            for (i = 0; i < 2; i++)
            {
               double x = 17 + 25 * i;
               double y = 49 - 4 * i;
               OZ_DISC(x,y,4.2,false);
               OZ_BOX(x + 3.1,y - 15,1.1,15,1,false);
            }
         }
         break;
      case OZONE_TAB_TEXTURE_VIDEO:
         {
            static const ozone_point_t play[] = {{29,28},{37,32},{29,36}};
            OZ_BOX(32,32,19,13,1.6,false);
            OZ_BOX(32,32,11,11,1,true);
            for (i = 0; i < 4; i++)
            {
               OZ_BOX(17,23 + 6 * i,2,2,0.65,true);
               OZ_BOX(47,23 + 6 * i,2,2,0.65,true);
            }
            OZ_POLY(play,false);
         }
         break;
      case OZONE_TAB_TEXTURE_NETWORK:
         {
            static const ozone_point_t mic[] = {{47,36},{49,38},{37,48},{35,46}};
            OZ_DISC(32,28,16,false);
            OZ_DISC(32,28,12,true);
            OZ_BOX(32,43,18,15,0,true);
            OZ_BOX(16,32,4,6,3,false);
            OZ_BOX(48,32,4,6,3,false);
            OZ_BOX(18,33,2,5,0.5,false);
            OZ_BOX(46,33,2,5,0.5,false);
            OZ_POLY(mic,false);
            OZ_BOX(35.5,46,3.5,2,2,false);
         }
         break;
      case OZONE_TAB_TEXTURE_SCAN_CONTENT:
         {
            static const ozone_point_t cut[] = {{-1,-32},{1,-32},{1,-20},{-1,-20}};
            OZ_BOX(32,32,25.5,25.5,15,false);
            OZ_BOX(32,32,23.5,23.5,13,true);
            ozone_icon_radial(p,cut,4,20,true);
            OZ_BOX(32,32,12,1,1,false);
            OZ_BOX(32,32,1,12,1,false);
         }
         break;
      case OZONE_SHAPE_CORE_OPTIONS:
      case OZONE_TAB_TEXTURE_CONTENTLESS_CORES:
         {
            static const ozone_point_t hull[] = {
               {21,39},{21.6,34},{23,30},{25,26},{28,23},{32,20},
               {36,18.3},{41,17},{48,16},{47,23},{45.7,28},{44,32},
               {41,36},{38,39},{34,41},{30,42.4},{25,43}
            };
            static const ozone_point_t fin[] = {{16,32},{19,28},{24,25},{20,32}};
            static const ozone_point_t tail[] = {{32,48},{36,45},{39,40},{32,44}};
            static const ozone_point_t flame[] = {{17,47},{20,41},{23,44}};
            OZ_POLY(hull,false);
            OZ_DISC(38,26,2.7,true);
            OZ_POLY(fin,false);
            OZ_POLY(tail,false);
            OZ_POLY(flame,false);
            if (icon == OZONE_SHAPE_CORE_OPTIONS)
            {
               OZ_DISC(29.5,34.5,5,true);
               for (i = 0; i < 8; i++)
               {
                  double a = i * 0.7853981633974483;
                  OZ_DISC(29.5 + 5*cos(a),34.5 + 5*sin(a),1.25,true);
               }
               OZ_DISC(29.5,34.5,2.5,false);
            }
         }
         break;
      case OZONE_TAB_TEXTURE_EXPLORE:
         for (i = 0; i < 3; i++)
         {
            double y = 42 - i * 10;
            ozone_icon_box(p,32,y,16,6,16,4,false);
            if (i < 2)
               ozone_icon_box(p,32,y - 8,17,6.5,17,5,true);
         }
         break;
      default:
         if (icon >= OZONE_SHAPE_SETTING)
            ozone_settings_mask(p, icon);
         else if (icon >= OZONE_SHAPE_SAVESTATE)
            ozone_quick_mask(p, icon);
         else
            ozone_input_mask(p, icon);
         break;
   }

   return ozone_icon_resolve_size(p, limit);
}

#undef OZ_BOX
#undef OZ_DISC
#undef OZ_POLY
#endif
