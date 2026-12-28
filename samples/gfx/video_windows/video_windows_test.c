/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#include <stdio.h>
#include <string.h>

#include "gfx/video_windows.h"
#include "gfx/video_defines.h"

static unsigned failures;
#define CHECK(cond) do { if (!(cond)) { \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
   failures++; } } while (0)

static void mono_map(video_views_map_t *map, unsigned count)
{
   unsigned i;
   memset(map, 0, sizeof(*map));
   for (i = 0; i < count; i++)
   {
      map->views[i].screen = i;
      map->views[i].y = i * 100;
      map->views[i].width = map->views[i].height = 100;
   }
   map->num_views = map->num_screens = count;
}

static void test_windows_policy(void)
{
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   unsigned i;
   memset(screens, 0, sizeof(screens));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      screens[i].mode = VIDEO_WINDOW_SEPARATE;
   mono_map(&map, 3);
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 1u && plan.separate_mask == 6u);
   video_windows_plan(&map, screens, true, true, 2u, NULL, &plan);
   CHECK(plan.main_mask == 3u && plan.separate_mask == 4u);
   screens[2].mode = VIDEO_WINDOW_HIDDEN;
   video_windows_plan(&map, screens, true, true, 4u, NULL, &plan);
   CHECK(plan.hidden_mask == 4u && plan.separate_mask == 2u);
   video_windows_plan(&map, screens, false, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 7u && plan.hidden_mask == 0u);
   video_windows_plan(&map, screens, true, false, 0, NULL, &plan);
   CHECK(plan.main_mask == 3u && plan.separate_mask == 0u && plan.hidden_mask == 4u);
   screens[0].mode = VIDEO_WINDOW_HIDDEN;
   screens[1].mode = VIDEO_WINDOW_ATTACHED;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 3u && plan.hidden_mask == 4u);
   screens[1].mode = 99;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 3u);
   mono_map(&map, 0);
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0u && plan.separate_mask == 0u && plan.hidden_mask == 0u);
   mono_map(&map, RETRO_VIDEO_VIEWS_MAX);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      screens[i].mode = VIDEO_WINDOW_SEPARATE;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 1u && plan.separate_mask == 254u);
}

static void test_windows_attached(void)
{
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_route_t route;
   video_windows_plan_t plan;
   unsigned i;
   memset(screens, 0, sizeof(screens));
   memset(&route, 0, sizeof(route));
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      screens[i].mode = VIDEO_WINDOW_SEPARATE;
   mono_map(&map, 3);
   /* No route: screen 0 stays, whatever its mode */
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 1u && plan.separate_mask == 6u);
   screens[0].mode = VIDEO_WINDOW_HIDDEN;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 1u && plan.hidden_mask == 0u);
   /* A route puts screen 0 out, whatever its mode */
   screens[0].mode = VIDEO_WINDOW_ATTACHED;
   route.own       = 1;
   route.display   = 2;
   route.screens   = 1u;
   video_windows_plan(&map, screens, true, true, 0, &route, &plan);
   CHECK(plan.main_mask == 6u && plan.separate_mask == 1u);
   /* and a Separate screen it leaves out stays */
   route.screens = 5u;
   video_windows_plan(&map, screens, true, true, 0, &route, &plan);
   CHECK(plan.main_mask == 2u && plan.separate_mask == 5u);
   /* A close of screen 0's window puts it back */
   video_windows_plan(&map, screens, true, true, 1u, &route, &plan);
   CHECK(plan.main_mask == 3u && plan.separate_mask == 4u);
   /* Hidden stays hidden */
   screens[1].mode = VIDEO_WINDOW_HIDDEN;
   video_windows_plan(&map, screens, true, true, 0, &route, &plan);
   CHECK(plan.main_mask == 0u && plan.hidden_mask == 2u);
   CHECK(plan.separate_mask == 5u);
   screens[1].mode = VIDEO_WINDOW_SEPARATE;
   /* Off, or no window support: every screen in the main window */
   video_windows_plan(&map, screens, false, true, 0, &route, &plan);
   CHECK(plan.main_mask == 7u);
   video_windows_plan(&map, screens, true, false, 0, &route, &plan);
   CHECK(plan.main_mask == 7u && plan.separate_mask == 0u);
   /* No settings: all attached */
   video_windows_plan(&map, NULL, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 7u && plan.separate_mask == 0u && plan.hidden_mask == 0u);
}

static void monitor_display(video_window_display_t *d, unsigned ordinal,
      const char *name, bool own)
{
   memset(d, 0, sizeof(*d));
   d->ordinal  = ordinal;
   d->valid    = true;
   d->on       = true;
   d->physical = true;
   d->monitor  = true;
   d->own      = own;
   strcpy(d->name, name);
}

/* Desktop: the overlay goes across the lowest screen window past Game
 * Screen 1 that is on a touch monitor other than RetroArch's, by its
 * Display, Auto's monitor or where its saved bounds have it */
static void test_overlay_window(void)
{
   video_window_display_t d[2];
   video_window_settings_t s[RETRO_VIDEO_VIEWS_MAX];
   static char keys[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_windows_route_t r;
   memset(s, 0, sizeof(s));
   memset(keys, 0, sizeof(keys));
   /* Two touch panels, one above the other: RetroArch on the top one */
   monitor_display(&d[0], 1, "\\\\.\\DISPLAY1", true);
   monitor_display(&d[1], 2, "\\\\.\\DISPLAY2", false);
   d[0].dims  = VIDEO_SCALE_PACK(2880, 1800);
   d[1].dims  = VIDEO_SCALE_PACK(2880, 1800);
   d[0].pos   = VIDEO_POS_PACK(0, 0);
   d[1].pos   = VIDEO_POS_PACK(0, 1800);
   d[0].touch = true;
   d[1].touch = true;
#define OKEYS ((const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys)
   /* Game Screen 2 on the lower one, by Auto */
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(r.target[1] == 2);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 1);
   /* By name too */
   strcpy(keys[1], d[1].name);
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 1);
   /* Not without touch there */
   d[1].touch = false;
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   /* A v2 page explicitly assigned to the secondary output. */
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, true) == 1);
   CHECK(video_windows_overlay_window(d, 1, s, &r, 2, true) == 0);
   d[1].touch = true;
   /* Not on RetroArch's own monitor: its touches are the main window's */
   strcpy(keys[1], d[0].name);
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(r.target[1] == 1);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   /* Saved bounds: where their centre is */
   keys[1][0]    = '\0';
   s[1].dims     = VIDEO_SCALE_PACK(1000, 800);
   s[1].pos      = VIDEO_POS_PACK(400, 2000);
   s[1].pos_set  = true;
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(r.target[1] == 0);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 1);
   s[1].pos      = VIDEO_POS_PACK(400, 1000);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   /* Off the monitors: none */
   s[1].pos      = VIDEO_POS_PACK(9000, 2000);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   memset(&s[1], 0, sizeof(s[1]));
   /* Game Screen 1's own window never: its id is a spare one */
   strcpy(keys[0], d[1].name);
   strcpy(keys[1], VIDEO_WINDOW_DISPLAY_OFF);
   strcpy(keys[2], VIDEO_WINDOW_DISPLAY_OFF);
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(r.target[0] == 2 && !(r.screens & 2u));
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   /* The lowest of two */
   strcpy(keys[1], d[1].name);
   strcpy(keys[2], d[1].name);
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 3, false) == 1);
   strcpy(keys[1], VIDEO_WINDOW_DISPLAY_OFF);
   video_windows_resolve(d, 2, OKEYS, s, &r);
   CHECK(video_windows_overlay_window(d, 2, s, &r, 3, false) == 2);
   /* Only the content's screens */
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   /* Not a placed route */
   r.monitors = false;
   CHECK(video_windows_overlay_window(d, 2, s, &r, 2, false) == 0);
   CHECK(video_windows_overlay_window(NULL, 0, s, &r, 2, false) == 0);
#undef OKEYS
}

static void test_resolve(void)
{
   video_window_display_t d[3];
   video_window_settings_t s[RETRO_VIDEO_VIEWS_MAX];
   static char keys[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_windows_route_t r;
   video_views_map_t map;
   video_windows_plan_t plan;
   /* ISO C will not add const under a pointer to array by itself */
#define KEYS ((const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys)
   memset(s, 0, sizeof(s));
   memset(keys, 0, sizeof(keys));
   /* RetroArch on DP-1; HDMI-A-1; a second DP-1 */
   monitor_display(&d[0], 1, "DP-1", true);
   monitor_display(&d[1], 2, "HDMI-A-1", false);
   monitor_display(&d[2], 3, "DP-1", false);

   /* All Auto: Game Screen 1 in the main window, the others on the
    * first monitor RetroArch is not on */
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.monitors && !r.own && !r.display && !r.ui && !r.move);
   CHECK(r.main_screens == 1u && r.screens == 0xfeu);
   CHECK(r.target[1] == 2 && r.target[7] == 2);
   /* A size without a position set, as the menu sets it from Auto,
    * keeps Auto's monitor */
   s[1].dims = VIDEO_SCALE_PACK(320, 240);
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 2);
   s[1].pos = VIDEO_POS_PACK(-100, 50);
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 2);
   /* Saved bounds say where an Auto window goes, the origin too */
   s[1].pos_set = true;
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 0 && r.target[2] == 2);
   s[1].pos = 0;
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 0);
   /* A position without a size is not bounds */
   s[1].dims = 0;
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 2);
   s[1].pos_set = false;

   /* By name: a duplicate by its key, RetroArch's own monitor too */
   strcpy(keys[1], "DP-1 2");
   strcpy(keys[2], "DP-1");
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK(r.target[1] == 3 && r.target[2] == 1);
   CHECK(r.screens & 6u);

   /* Game Screen 1 on a monitor, 2 in the main window, 3 Off */
   strcpy(keys[0], "HDMI-A-1");
   strcpy(keys[1], VIDEO_WINDOW_DISPLAY_MAIN);
   strcpy(keys[2], VIDEO_WINDOW_DISPLAY_OFF);
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK((r.screens & 1u) && r.target[0] == 2);
   CHECK(r.main_screens == 2u);
   CHECK(!(r.screens & 4u) && !(r.main_screens & 4u) && !r.target[2]);
   /* The plan, from modes as the frame derives them */
   mono_map(&map, 3);
   s[0].mode = VIDEO_WINDOW_ATTACHED;
   s[1].mode = VIDEO_WINDOW_ATTACHED;
   s[2].mode = VIDEO_WINDOW_HIDDEN;
   video_windows_plan(&map, s, true, true, 0, &r, &plan);
   CHECK(plan.separate_mask == 1u && plan.main_mask == 2u
         && plan.hidden_mask == 4u);
   /* A close puts Game Screen 1 back in the main window */
   video_windows_plan(&map, s, true, true, 1u, &r, &plan);
   CHECK(plan.separate_mask == 0u && plan.main_mask == 3u);

   /* A name not listed is Auto */
   strcpy(keys[0], "DP-9");
   strcpy(keys[1], "DP-9");
   video_windows_resolve(d, 3, KEYS, s, &r);
   CHECK((r.main_screens & 1u) && !(r.screens & 1u));
   CHECK((r.screens & 2u) && r.target[1] == 2);
   /* Only RetroArch's monitor: Auto there; none listed: the platform's */
   video_windows_resolve(d, 1, KEYS, s, &r);
   CHECK(r.target[1] == 1);
   video_windows_resolve(NULL, 0, KEYS, s, &r);
   CHECK((r.screens & 2u) && r.target[1] == 0 && (r.main_screens & 1u));
   /* No settings at all: Auto everywhere */
   video_windows_resolve(d, 3, NULL, NULL, &r);
   CHECK(r.main_screens == 1u && r.target[1] == 2);

   /* Every listed ordinal is present; a screen naming one is named */
   monitor_display(&d[0], 1, "RA-A", true);
   monitor_display(&d[1], 2, "RA-B", false);
   memset(keys, 0, sizeof(keys));
   strcpy(keys[1], "RA-B");
   video_windows_resolve(d, 2, KEYS, s, &r);
   CHECK(r.named == 2u && r.present == 3u);
   CHECK(r.target[1] == 2);
   /* Not listed: no named bit */
   video_windows_resolve(d, 1, KEYS, s, &r);
   CHECK(r.named == 0u && r.present == 1u);
   video_windows_resolve(NULL, 0, KEYS, s, &r);
   CHECK(r.named == 0u && r.present == 0u);
#undef KEYS
}

static void test_spare_window(void)
{
   /* Past the content's screens */
   CHECK(video_windows_spare_window(1u, 2) == 2);
   CHECK(video_windows_spare_window(3u, 2) == 2);
   CHECK(video_windows_spare_window(1u, 1) == 1);
   CHECK(video_windows_spare_window(1u, 0) == 1);
   /* Eight screens: one whose screen has no window */
   CHECK(video_windows_spare_window(0xfbu, 8) == 2);
   CHECK(video_windows_spare_window(0xffu, 8) == 0);
}

static void test_title_screen(void)
{
   video_window_request_t r;
   memset(&r, 0, sizeof(r));
   r.screen = 2;
   CHECK(video_window_title_screen(&r) == 2);
   r.screens = 1u;
   CHECK(video_window_title_screen(&r) == 0);
   r.screens = 6u;
   CHECK(video_window_title_screen(&r) == 1);
}

static void test_title(void)
{
   char s[64];
   video_window_request_t r;
   memset(&r, 0, sizeof(r));
   r.screen  = 3;
   r.screens = 0x2;
   strcpy(r.name, "VMU A1");
   CHECK(video_window_title(&r, s, sizeof(s)) == strlen(s));
   CHECK(!strcmp(s, "RetroArch - VMU A1"));
   r.name[0] = '\0';
   CHECK(video_window_title(&r, s, sizeof(s)) == strlen(s));
   CHECK(!strcmp(s, "RetroArch - Screen 2"));
}

static void test_display_own(void)
{
   char keys[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_windows_route_t r;
   video_window_display_t d;
   memset(keys, 0, sizeof(keys));
   memset(&d, 0, sizeof(d));
   d.ordinal = 1;
   d.valid   = true;
   d.monitor = true;
   strcpy(d.name, "DP-1");
   CHECK(!video_windows_display_own(&d, 1, "", 0));
   CHECK(video_windows_display_own(&d, 1, "", 1));
   CHECK(video_windows_display_own(&d, 1, "DP-1", 0));
   CHECK(!video_windows_display_own(&d, 1, VIDEO_WINDOW_DISPLAY_MAIN, 1));
   CHECK(!video_windows_display_own(&d, 1, VIDEO_WINDOW_DISPLAY_OFF, 0));
   /* Game Screen 1 on a monitor not listed is in the main window, as
    * video_windows_resolve() has it; the others get their own */
   CHECK(!video_windows_display_own(&d, 1, "DP-2", 0));
   CHECK(!video_windows_display_own(NULL, 0, "DP-1", 0));
   CHECK(video_windows_display_own(&d, 1, "DP-2", 1));
   strcpy(keys[0], "DP-2");
   video_windows_resolve(&d, 1,
         (const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys, NULL, &r);
   CHECK((r.main_screens & 1u) && !(r.screens & 1u));
   strcpy(keys[0], "DP-1");
   video_windows_resolve(&d, 1,
         (const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys, NULL, &r);
   CHECK(r.screens & 1u);
   memset(&d, 0, sizeof(d));
   CHECK(video_windows_offer_main(NULL, 0));
   d.monitor = true;
   CHECK(video_windows_offer_main(&d, 1));
   d.monitor = false;
   CHECK(!video_windows_offer_main(&d, 1));
}

static void test_display(video_window_display_t *d, unsigned ordinal,
      unsigned connection, bool own)
{
   memset(d, 0, sizeof(*d));
   d->ordinal    = ordinal;
   d->connection = connection;
   d->own        = own;
   d->valid      = true;
   d->on         = true;
   d->physical   = true;
}

/* The Thor: the top panel, the bottom one and a DP monitor */
static void test_thor(video_window_display_t *d, unsigned own)
{
   test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, own == 1);
   test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, own == 2);
   test_display(&d[2], 3, VIDEO_WINDOW_CONNECTION_UNKNOWN, own == 3);
   strcpy(d[0].name, "Built-in Screen");
   strcpy(d[1].name, "Screen-2");
   strcpy(d[2].name, "DP Screen");
   d[0].id = 0;
   d[1].id = 4;
   d[2].id = 9;
}

static void test_display_key(void)
{
   video_window_display_t d[3];
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char small[6];
   unsigned i;
   memset(d, 0, sizeof(d));
   strcpy(d[0].name, "Built-in Screen");
   strcpy(d[1].name, "Screen-2");
   video_windows_display_key(d, 0, key, sizeof(key));
   CHECK(!strcmp(key, "Built-in Screen"));
   video_windows_display_key(d, 1, key, sizeof(key));
   CHECK(!strcmp(key, "Screen-2"));
   /* A repeated name counts in list order */
   strcpy(d[0].name, "HDMI");
   strcpy(d[1].name, "HDMI");
   strcpy(d[2].name, "HDMI");
   video_windows_display_key(d, 0, key, sizeof(key));
   CHECK(!strcmp(key, "HDMI"));
   video_windows_display_key(d, 1, key, sizeof(key));
   CHECK(!strcmp(key, "HDMI 2"));
   video_windows_display_key(d, 2, key, sizeof(key));
   CHECK(!strcmp(key, "HDMI 3"));
   /* A long name gives way to its count */
   for (i = 0; i < VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1; i++)
      d[0].name[i] = d[1].name[i] = 'a';
   d[0].name[i] = d[1].name[i] = '\0';
   video_windows_display_key(d, 1, key, sizeof(key));
   CHECK(strlen(key) == VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1);
   CHECK(!strcmp(key + VIDEO_WINDOW_DISPLAY_NAME_SIZE - 3, " 2"));
   video_windows_display_key(d, 0, small, sizeof(small));
   CHECK(!strcmp(small, "aaaaa"));
   video_windows_display_key(d, 1, small, sizeof(small));
   CHECK(!strcmp(small, "aaa 2"));
   /* Sizes 0 to 3: nothing past the size, ended inside it, no room for
    * a count */
   strcpy(d[0].name, "HDMI");
   strcpy(d[1].name, "HDMI");
   for (i = 0; i < 4; i++)
   {
      memset(small, '#', sizeof(small));
      video_windows_display_key(d, 1, small, i);
      CHECK(small[i] == '#');
      if (i)
      {
         CHECK(strlen(small) == i - 1);
         CHECK(!strncmp(small, "HDMI", i - 1));
      }
   }
   /* A 63-character name, the longest a key holds, keys whole */
   for (i = 0; i < VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1; i++)
      d[0].name[i] = 'b';
   d[0].name[i] = '\0';
   strcpy(d[1].name, "Screen-2");
   video_windows_display_key(d, 0, key, sizeof(key));
   CHECK(strlen(key) == VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1);
   CHECK(!strcmp(key, d[0].name));
}

static void test_display_key_unnamed(void)
{
   video_window_display_t d[3];
   char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   memset(d, 0, sizeof(d));
   d[0].ordinal = 1;
   d[1].ordinal = 2;
   d[2].ordinal = 3;
   strcpy(d[2].name, "Monitor 2");
   /* No name: one by its ordinal, never "" (Auto) or " 2" */
   video_windows_display_key(d, 0, key, sizeof(key));
   CHECK(!strcmp(key, "Monitor 1"));
   video_windows_display_key(d, 1, key, sizeof(key));
   CHECK(!strcmp(key, "Monitor 2"));
   /* A name that is another's fallback is a duplicate of it */
   video_windows_display_key(d, 2, key, sizeof(key));
   CHECK(!strcmp(key, "Monitor 2 2"));
}

/* A screen's Display finds its display by the key it was saved as, read
 * in place: duplicates, names that fill their array, names with none */
static void test_display_key_named(void)
{
   video_window_display_t d[7];
   video_window_settings_t s[RETRO_VIDEO_VIEWS_MAX];
   static char keys[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_windows_route_t r;
   unsigned i, j;
   memset(s, 0, sizeof(s));
   memset(keys, 0, sizeof(keys));
   monitor_display(&d[0], 1, "Screen-2", true);
   monitor_display(&d[1], 2, "Screen-2", false);
   monitor_display(&d[2], 3, "", false);
   monitor_display(&d[3], 4, "Monitor 3", false);
   monitor_display(&d[4], 5, "", false);
   monitor_display(&d[5], 6, "", false);
   monitor_display(&d[6], 7, "", false);
   /* Two that fill the array, the second a duplicate of the first */
   for (j = 0; j < VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1; j++)
   {
      d[4].name[j] = 'a';
      d[5].name[j] = 'a';
   }
   /* A name the first's key would cut to */
   memmove(d[6].name, d[4].name, VIDEO_WINDOW_DISPLAY_NAME_SIZE - 3);
#define NKEYS ((const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys)
   for (i = 0; i < 7; i++)
   {
      video_windows_display_key(d, i, keys[0], sizeof(keys[0]));
      video_windows_resolve(d, 7, NKEYS, s, &r);
      CHECK(r.target[0] == i + 1);
   }
   /* Near misses name nothing */
   strcpy(keys[0], "Screen-2 3");
   video_windows_resolve(d, 7, NKEYS, s, &r);
   CHECK(r.target[0] == 0);
   strcpy(keys[0], "Screen-2 2x");
   video_windows_resolve(d, 7, NKEYS, s, &r);
   CHECK(r.target[0] == 0);
   strcpy(keys[0], "Screen-");
   video_windows_resolve(d, 7, NKEYS, s, &r);
   CHECK(r.target[0] == 0);
#undef NKEYS
}

/* A key's slot in a table of names that lie apart, as a layout set's do */
static void test_key_slot(void)
{
   static struct
   {
      unsigned other;
      char name[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   } table[8];
   video_window_display_t d[8];
   unsigned i;
#define SLOT(key, count, create) video_windows_key_slot(table[0].name, \
      sizeof(table[0]), 8, key, d, count, create)
   memset(table, 0, sizeof(table));
   monitor_display(&d[0], 1, "DP-1", true);
   monitor_display(&d[1], 2, "DP-1", false);
   CHECK(SLOT("DP-1", 2, false) == -1);
   CHECK(SLOT("DP-1", 2, true) == 0);
   /* The one that has the name, else the first free, left for the caller
    * to fill */
   strcpy(table[0].name, "U1");
   strcpy(table[2].name, "DP-1");
   CHECK(SLOT("DP-1", 2, false) == 2);
   CHECK(SLOT("DP-1", 2, true) == 2);
   CHECK(SLOT("DP-1 2", 2, false) == -1);
   CHECK(SLOT("DP-1 2", 2, true) == 1);
   CHECK(!table[1].name[0]);
   /* No key names no slot, not even a free one */
   CHECK(SLOT("", 2, true) == -1);
   CHECK(SLOT(NULL, 2, true) == -1);
   /* None free: the lowest whose display is not listed, by its key */
   for (i = 0; i < 8; i++)
   {
      strcpy(table[i].name, "U1");
      table[i].name[1] = (char)('1' + i);
   }
   strcpy(table[0].name, "DP-1");
   strcpy(table[1].name, "DP-1 2");
   CHECK(SLOT("HDMI-1", 2, false) == -1);
   CHECK(SLOT("HDMI-1", 2, true) == 2);
   CHECK(SLOT("HDMI-1", 1, true) == 1);
   CHECK(SLOT("HDMI-1", 0, true) == 0);
   CHECK(SLOT("U8", 2, true) == 7);
   strcpy(table[1].name, "U2");
   strcpy(table[2].name, "DP-1 2");
   CHECK(SLOT("HDMI-1", 2, true) == 1);
   /* Every one's display listed */
   for (i = 0; i < 8; i++)
      monitor_display(&d[i], i + 1, table[i].name, !i);
   CHECK(SLOT("HDMI-1", 8, true) == -1);
#undef SLOT
}

/* Eight records sit on the display list's JNI frame: a field that
 * grows them is a choice, not an accident. A monitor's desktop place
 * and whether it takes touch, for the overlay's window. */
static void test_display_record(void)
{
   CHECK(sizeof(video_window_display_t) == 128);
}

/* Auto falls back on the default display, which can take a Presentation
 * unless the platform marks it as refusing */
static void test_display_default(void)
{
   video_window_display_t d[2];
   video_windows_place_in_t in;
   video_windows_host_t host;
   video_windows_route_t r;
   test_display(&d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, true);
   test_display(&d[1], 2, VIDEO_WINDOW_CONNECTION_UNKNOWN, false);
   d[1].physical   = false;
   d[1].is_default = true;
   memset(&in, 0, sizeof(in));
   memset(&host, 0, sizeof(host));
   in.displays  = d;
   in.count     = 2;
   in.menu_open = true;
   in.fixed     = true;
   video_windows_host_reset(&host);
   video_windows_place(&host, &in, &r);
   CHECK(r.menu == 2 && r.display == 2);
   CHECK(!host.refused);
   d[1].refused = true;
   video_windows_place(&host, &in, &r);
   CHECK(r.menu == 2 && !r.display);
   d[1].is_default = false;
   d[1].refused    = false;
   video_windows_host_reset(&host);
   video_windows_place(&host, &in, &r);
   CHECK(r.menu == 1);
}

#define PLACE_MENU VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU)
#define PLACE_NOTE VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS)
#define PLACE_OVL  VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY)

static video_window_display_t place_d[3];
static char place_screen[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
static char place_menu[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
static video_windows_place_in_t place_in;
static video_windows_host_t place_host;
static video_windows_route_t place_r;

/* The Thor with RetroArch on display @own, the top panel the default
 * one, @count displays listed: Auto everywhere, Menu Follows Game Screen 1,
 * no content, the menu open, a host that decides afresh */
static void place_reset(unsigned own, unsigned count)
{
   test_thor(place_d, own);
   place_d[0].is_default = true;
   place_d[0].refused    = true;
   memset(place_screen, 0, sizeof(place_screen));
   place_menu[0] = '\0';
   memset(&place_in, 0, sizeof(place_in));
   place_in.displays       = place_d;
   place_in.count          = count;
   place_in.screen_display =
      (const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])place_screen;
   place_in.menu_display   = place_menu;
   place_in.menu_open      = true;
   memset(&place_r, 0, sizeof(place_r));
   video_windows_host_reset(&place_host);
}

/* Content with @num_screens screens, 0 for none; the menu closes with
 * it and is open without */
static void place_game(unsigned num_screens, bool mapless)
{
   place_in.num_screens = num_screens;
   place_in.mapless     = mapless;
   place_in.menu_open   = !num_screens;
}

/* RetroArch now on display @own, 0 for none */
static void place_own(unsigned own)
{
   unsigned i;
   for (i = 0; i < place_in.count; i++)
      place_d[i].own = place_d[i].ordinal == own;
}

static void place_at(retro_time_t now)
{
   place_in.now = now;
   video_windows_place(&place_host, &place_in, &place_r);
}

static bool placed(unsigned display, unsigned screens,
      unsigned main_screens, unsigned ui, unsigned move)
{
   if (     place_r.display == display && place_r.screens == screens
         && place_r.main_screens == main_screens && place_r.ui == ui
         && place_r.move == move)
      return true;
   printf("placed display %u screens %u main %u ui %u move %u\n",
         place_r.display, place_r.screens, place_r.main_screens,
         place_r.ui, place_r.move);
   return false;
}

/* Presentations asked on the default display */
static unsigned place_offered_default;

/* Android's side, @frames frames of 100 ms from @now: the move asked
 * lands, a Presentation on the default display is refused and any other
 * shows; returns the time after them */
static retro_time_t place_android(retro_time_t now, unsigned frames)
{
   unsigned f, i;
   for (f = 0; f < frames; f++)
   {
      if (place_r.move)
         place_own(place_r.move);
      place_at(now);
      /* Under a keep the Presentation shown stays */
      if (!place_r.keep)
      {
         place_in.shown = place_r.display;
         for (i = 0; i < place_in.count; i++)
            if (     place_r.display && place_d[i].is_default
                  && place_d[i].ordinal == place_r.display)
            {
               place_d[i].refused = true;
               place_in.shown     = 0;
               place_offered_default++;
            }
      }
      now += 100000;
   }
   return now;
}

/* A one-panel handheld, RetroArch on @own: "Built-in Screen" and, listed
 * only with @plugged, "HDMI Screen", a monitor */
static void place_reset_monitor(unsigned own, bool plugged)
{
   place_reset(own, plugged ? 2 : 1);
   test_display(&place_d[0], 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, own == 1);
   test_display(&place_d[1], 2, VIDEO_WINDOW_CONNECTION_DIRECT, own == 2);
   strcpy(place_d[0].name, "Built-in Screen");
   strcpy(place_d[1].name, "HDMI Screen");
   strcpy(place_d[1].model, "LG HDR 4K");
   place_d[0].id         = 0;
   place_d[1].id         = 2;
   place_d[0].type       = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type       = VIDEO_WINDOW_TYPE_EXTERNAL;
   place_d[0].is_default = true;
   place_d[0].refused    = true;
}

/* Where the screens, the menu and the notifications go, with RetroArch
 * already on the display placement decides for it */
static void test_place_where(void)
{
   /* place: targets */
   place_reset(1, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   CHECK(place_r.own == 1 && place_r.menu == 1 && !place_r.target[0]);
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 2u, 1u, 0u, 0));
   CHECK(place_r.target[0] == 1 && place_r.target[1] == 2);
   CHECK(!place_r.target[2] && !place_r.logo);
   /* Off: not shown */
   strcpy(place_screen[1], VIDEO_WINDOW_DISPLAY_OFF);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0) && !place_r.target[1]);
   /* A name; one not listed is Auto */
   strcpy(place_screen[1], "DP Screen");
   place_at(0);
   CHECK(placed(3, 2u, 1u, 0u, 0));
   strcpy(place_screen[1], "Nowhere");
   place_at(0);
   CHECK(placed(2, 2u, 1u, 0u, 0));
   /* Names shared: the second listed is " 2", cut to fit when long */
   {
      char key[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
      strcpy(place_d[1].name, "HDMI");
      strcpy(place_d[2].name, "HDMI");
      strcpy(place_screen[1], "HDMI 2");
      place_at(0);
      CHECK(place_r.target[1] == 3);
      strcpy(place_screen[1], "HDMI");
      place_at(0);
      CHECK(place_r.target[1] == 2);
      memset(place_d[1].name, 'x', VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1);
      place_d[1].name[VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1] = '\0';
      memcpy(place_d[2].name, place_d[1].name, sizeof(place_d[2].name));
      video_windows_display_key(place_d, 2, key, sizeof(key));
      strcpy(place_screen[1], key);
      place_at(0);
      CHECK(place_r.target[1] == 3);
      strcpy(place_screen[1], place_d[1].name);
      place_at(0);
      CHECK(place_r.target[1] == 2);
   }
   /* Both on RetroArch's display: no Presentation */
   place_reset(2, 3);
   place_game(2, false);
   strcpy(place_screen[0], "Screen-2");
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 0));
   /* At most RETRO_VIDEO_VIEWS_MAX screens */
   place_reset(1, 3);
   place_game(99, false);
   place_at(0);
   CHECK(placed(2, 2u, 0xfdu, 0u, 0));
   /* Nothing routed without a list or an own display */
   place_in.displays = NULL;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.own && !place_r.menu);
   place_in.displays = place_d;
   place_in.count    = 0;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.own);
   place_in.count    = 3;
   place_own(0);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.own);
   /* A game without a map shows even when Off, in the main window */
   place_reset(1, 3);
   place_game(1, true);
   strcpy(place_screen[0], VIDEO_WINDOW_DISPLAY_OFF);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.target[0] == 1);
   /* and only there, with RetroArch moved off Game Screen 1's display: the
    * open menu has that display */
   place_reset(2, 3);
   place_game(1, true);
   strcpy(place_screen[0], "Screen-2");
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_own(1);
   place_at(0);
   CHECK(place_r.target[0] == 2 && placed(0, 0u, 1u, PLACE_MENU, 0));
   place_in.menu_open = true;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_MENU, 0) && !place_r.logo);

   /* place: Auto */
   /* A DIRECT or TRANSITIVE monitor takes Game Screen 1, and Game Screen 2 the
    * default display */
   place_reset(1, 3);
   place_d[2].connection = VIDEO_WINDOW_CONNECTION_DIRECT;
   place_game(2, false);
   place_at(0);
   CHECK(placed(3, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_r.target[0] == 3 && place_r.target[1] == 1);
   CHECK(place_r.menu == 3);
   place_d[2].connection = VIDEO_WINDOW_CONNECTION_TRANSITIVE;
   place_at(0);
   CHECK(placed(3, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   /* not without product info */
   place_d[2].physical = false;
   place_at(0);
   CHECK(placed(2, 2u, 1u, 0u, 0) && place_r.target[0] == 1);
   /* No default display listed: RetroArch's own stands in */
   place_reset(2, 3);
   place_d[0].is_default = false;
   place_d[0].refused    = false;
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 2 && place_r.target[1] == 1);
   CHECK(placed(1, 2u, 1u, 0u, 0));
   /* Game Screens 3 and up: the default display */
   place_reset(1, 3);
   place_game(3, false);
   place_at(0);
   CHECK(placed(2, 2u, 5u, 0u, 0) && place_r.target[2] == 1);
   /* Private, off or invalid: not Auto's */
   place_d[1].is_private = true;
   place_at(0);
   CHECK(place_r.target[1] == 3);
   place_d[1].is_private = false;
   place_d[1].on         = false;
   place_at(0);
   CHECK(place_r.target[1] == 3);
   place_d[1].on         = true;
   place_d[1].valid      = false;
   place_at(0);
   CHECK(place_r.target[1] == 3);
   place_d[1].valid      = true;
   /* A refused display is still Auto's */
   place_d[1].refused = true;
   place_at(0);
   CHECK(place_r.target[1] == 2);
   CHECK(placed(0, 0u, 7u, 0u, 0));
   /* Menu Display Auto is Game Screen 1's Auto choice */
   place_reset(1, 3);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   place_at(0);
   CHECK(place_r.menu == 1);
   strcpy(place_menu, VIDEO_WINDOW_DISPLAY_OFF);
   place_at(0);
   CHECK(place_r.menu == 1);
   strcpy(place_menu, "Nowhere");
   place_at(0);
   CHECK(place_r.menu == 1);
   place_d[2].connection = VIDEO_WINDOW_CONNECTION_DIRECT;
   place_own(3);
   place_menu[0] = '\0';
   place_at(0);
   CHECK(place_r.menu == 3 && placed(0, 0u, 0u, 0u, 0));
   strcpy(place_menu, "Screen-2");
   place_own(2);
   place_at(0);
   CHECK(place_r.menu == 2 && placed(0, 0u, 0u, 0u, 0));

   /* place: menu follows an Off screen */
   place_reset(2, 3);
   place_in.menu_follows = 1;
   strcpy(place_screen[1], VIDEO_WINDOW_DISPLAY_OFF);
   place_at(0);
   CHECK(place_r.menu == 2 && placed(0, 0u, 0u, 0u, 0));
   /* the default display while a monitor has Game Screen 1 */
   place_reset(1, 3);
   place_d[2].connection = VIDEO_WINDOW_CONNECTION_DIRECT;
   place_in.menu_follows = 1;
   strcpy(place_screen[1], VIDEO_WINDOW_DISPLAY_OFF);
   place_at(0);
   CHECK(place_r.menu == 1 && placed(0, 0u, 0u, 0u, 0));
   /* or a screen the content does not have */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   strcpy(place_screen[1], "DP Screen");
   place_game(1, false);
   place_at(0);
   CHECK(place_r.menu == 3 && !place_r.target[1]);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));
   place_in.menu_follows = 5;
   place_at(0);
   CHECK(place_r.menu == 1 && placed(0, 0u, 1u, 0u, 0));
   /* Out of range: Separate */
   place_in.menu_follows = 99;
   strcpy(place_menu, "Screen-2");
   place_at(0);
   CHECK(place_r.menu == 2);

   /* place: in use */
   /* A display is in use while it shows a screen or the open menu */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_game(1, false);
   place_at(0);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));
   place_in.menu_open = true;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_MENU, 0));
   /* Notifications never put one in use */
   place_in.menu_open     = false;
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   place_at(0);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));

   /* place: three displays */
   /* One Presentation, the lowest screen's; a third display's screens
    * join the main window */
   place_reset(1, 3);
   place_game(3, false);
   strcpy(place_screen[1], "DP Screen");
   strcpy(place_screen[2], "Screen-2");
   place_at(0);
   CHECK(placed(3, 2u, 5u, 0u, 0));
   /* and so does the menu's */
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Screen-2");
   place_in.menu_open    = true;
   place_at(0);
   CHECK(placed(3, 2u, 5u, 0u, 0));
   /* A refused display never has it: the next one does */
   place_d[2].refused = true;
   place_at(0);
   CHECK(placed(2, 4u, 3u, PLACE_MENU, 0));

   /* place: logo */
   /* The menu on a refusing display, the screens elsewhere: the main
    * window has nothing to show until the menu opens there */
   place_reset(1, 3);
   place_d[0].refused    = true;
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Built-in Screen");
   strcpy(place_screen[0], "Screen-2");
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 3u, 0u, PLACE_NOTE, 0) && place_r.logo);
   place_in.menu_open = true;
   place_at(0);
   CHECK(placed(2, 3u, 0u, PLACE_NOTE, 0) && !place_r.logo);
   /* Not with no game */
   place_game(0, false);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.logo);
   /* A game whose screens are all Off */
   place_reset(1, 3);
   strcpy(place_screen[0], VIDEO_WINDOW_DISPLAY_OFF);
   strcpy(place_screen[1], VIDEO_WINDOW_DISPLAY_OFF);
   place_game(2, false);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.logo);

   /* place: notifications */
   /* With the Menu: a closed menu's display has no window for a
    * mapless game; open, the menu's window has them */
   place_reset(1, 3);
   place_in.menu_follows  = 1;
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   place_game(1, true);
   place_at(0);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));
   place_in.menu_open = true;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_MENU | PLACE_NOTE, 0));
   /* With the Game: a game without a map has them in the main window */
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_GAME;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_MENU, 0));
   /* With the Menu, the menu in the main window: there too */
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   place_in.menu_follows  = 0;
   place_game(2, false);
   place_in.menu_open     = true;
   place_at(0);
   CHECK(placed(2, 2u, 1u, 0u, 0));
   /* Closed, in Game Screen 2's window on the menu's display */
   place_in.menu_follows = 1;
   place_in.menu_open    = false;
   place_at(0);
   CHECK(placed(2, 2u, 1u, PLACE_MENU | PLACE_NOTE, 0));
   /* No window there, the game's: a one-screen game */
   place_game(1, false);
   place_at(0);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));
   /* or a menu display with no screen */
   place_game(2, false);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "DP Screen");
   place_at(0);
   CHECK(placed(2, 2u, 1u, 0u, 0));
   /* With the Menu, the menu closed on the refusing display RetroArch
    * has: the main window, not the game's */
   place_reset(1, 3);
   place_d[0].refused     = true;
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   place_in.menu_follows  = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Built-in Screen");
   strcpy(place_screen[0], "Screen-2");
   place_game(2, false);
   place_at(0);
   CHECK(place_r.menu == 1 && placed(2, 3u, 0u, 0u, 0));
   /* Game Screen 2 on it, an open menu drawn off its display: they stay
    * with the menu, in the main window */
   strcpy(place_menu, "Screen-2");
   strcpy(place_screen[0], "DP Screen");
   strcpy(place_screen[1], "Built-in Screen");
   place_in.menu_open = true;
   place_at(0);
   CHECK(place_r.menu == 2 && placed(3, 1u, 2u, 0u, 0));
}

/* Auto's monitor: the platform's type where it gives one, else the
 * connection, else a product name off the default display. */
static void test_place_external(void)
{
   /* Typed external: Game Screen 1 and the menu on the monitor, Game
    * Screen 2 on the default display */
   place_reset(1, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[2].type = VIDEO_WINDOW_TYPE_EXTERNAL;
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 3 && place_r.target[1] == 1);
   CHECK(place_r.menu == 3);
   /* Typed internal: never, whatever its connection and name */
   place_reset(1, 3);
   place_d[2].type       = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[2].connection = VIDEO_WINDOW_CONNECTION_DIRECT;
   strcpy(place_d[2].model, "LG HDR 4K");
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 1 && place_r.target[1] == 2);
   /* Untyped on an unknown connection: the named display is the
    * monitor, the unnamed panel below it is not */
   place_reset(1, 3);
   strcpy(place_d[2].model, "LG HDR 4K");
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 3 && place_r.target[1] == 1);
   /* A one-screen phone and a named monitor: Game Screen 2 stays off
    * the monitor */
   place_reset(1, 2);
   strcpy(place_d[1].model, "LG HDR 4K");
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 2 && place_r.target[1] == 1);
   /* A named default display is never the monitor */
   place_reset(1, 2);
   strcpy(place_d[0].model, "AMOLED");
   strcpy(place_d[1].model, "LG HDR 4K");
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 2 && place_r.target[1] == 1);
   /* Nor one without product info, typed and named or not */
   place_reset(1, 3);
   place_d[1].physical = false;
   place_d[1].type     = VIDEO_WINDOW_TYPE_EXTERNAL;
   strcpy(place_d[1].model, "Cast");
   place_d[2].type     = VIDEO_WINDOW_TYPE_EXTERNAL;
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[0] == 3 && place_r.target[1] == 1);
}

/* When RetroArch moves, and the order its windows come and go in */
static void test_place_moves(void)
{
   unsigned seq;
   /* place: main window's display */
   /* Cocoon starts RetroArch on the bottom panel: it moves to the menu's
    * display, the top one, and the bottom one is free */
   place_reset(2, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 1));
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_host.moving == 1);
   place_own(1);
   place_at(200000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_host.moving);
   /* A setting changing while a move is under way: deferred, decided
    * once it arrives */
   place_reset(2, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 1));
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "DP Screen");
   place_at(100000);
   CHECK(placed(3, 0u, 0u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.moving == 1);
   place_own(1);
   place_at(200000);
   CHECK(placed(0, 0u, 0u, 0u, 3));
   /* Menu Follows alone decides again, and so does Menu Display */
   place_reset(1, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   place_in.menu_follows = 1;
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   place_reset(1, 3);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   strcpy(place_menu, "DP Screen");
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 3));
   /* A display this game may use that refuses: RetroArch goes there,
    * once its own display's Presentation shows */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   CHECK(placed(3, 2u, 1u, 0u, 0));
   place_d[2].refused = true;
   place_at(100000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.make == 2 && place_host.host == 3);
   place_in.shown = 2;
   place_at(200000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 3));
   place_own(3);
   place_at(300000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(!place_host.moving && !place_host.make);
   /* A refusal clearing decides nothing */
   place_d[2].refused = false;
   place_at(400000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   /* Nor when it clears as RetroArch arrives */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   place_d[2].refused = true;
   place_at(100000);
   place_in.shown = 2;
   place_at(200000);
   CHECK(place_r.move == 3);
   place_own(3);
   place_d[2].refused = false;
   place_at(300000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   /* A names change forgets the refusal but moves nothing */
   strcpy(place_d[0].name, "Screen-3");
   place_at(400000);
   CHECK(!place_r.move && !place_host.moving);
   CHECK(!(place_host.refused & VIDEO_WINDOWS_ORDINAL_BIT(3)));
   /* RetroArch's window cannot move (the 3DS's top screen): the same
    * refusal moves nothing */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_in.fixed = true;
   place_d[0].refused = false;
   place_game(2, false);
   place_at(0);
   place_d[2].refused = true;
   place_at(100000);
   place_in.shown = 2;
   place_at(200000);
   CHECK(!place_r.move && !place_host.moving && place_r.own == 2);
   /* and Game Screen 1 sent elsewhere goes there on the Presentation,
    * RetroArch staying put */
   place_reset(1, 3);
   strcpy(place_screen[0], "Screen-2");
   place_in.fixed = true;
   place_d[0].refused = false;
   place_game(1, false);
   place_at(0);
   CHECK(!place_r.move && place_r.own == 1);
   CHECK(place_r.display == 2 && (place_r.screens & 1u)
      && !(place_r.main_screens & 1u));
   /* Two displays that refuse: Game Screen 2's before the menu's */
   place_reset(2, 3);
   place_d[0].refused    = true;
   place_d[2].refused    = true;
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Built-in Screen");
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   place_at(100000);
   CHECK(place_r.move == 3);
   /* Game Screen 1's before Game Screen 2's */
   place_reset(1, 3);
   place_d[1].refused = true;
   place_d[2].refused = true;
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 2));

   /* place: one-screen game, menu on a refusing display */
   /* The game wins: the menu opens over it */
   place_reset(2, 3);
   place_d[2].refused    = true;
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "DP Screen");
   strcpy(place_screen[0], "Screen-2");
   place_game(1, true);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0) && !place_r.logo);
   place_in.menu_open = true;
   place_at(100000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && !place_r.logo);
   /* One that takes a Presentation: the menu there while open, the
    * display free while it is closed */
   place_d[2].refused = false;
   place_in.menu_open = false;
   place_at(200000);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0));
   place_in.menu_open = true;
   place_at(300000);
   CHECK(placed(3, 0u, 1u, PLACE_MENU, 0));
   /* Its map arriving, the screen count the same: the menu's refusing
    * display, once Game Screen 1's Presentation shows */
   place_reset(2, 3);
   place_d[0].refused    = true;
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Built-in Screen");
   strcpy(place_screen[0], "Screen-2");
   place_game(1, true);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_in.mapless = false;
   place_at(100000);
   CHECK(placed(2, 1u, 0u, PLACE_NOTE, 0));
   place_in.shown = 2;
   place_at(200000);
   CHECK(placed(2, 1u, 0u, PLACE_NOTE, 1));

   /* place: make before break at start */
   /* Long after RetroArch last moved, a game still waits for its
    * Presentation; Android putting RetroArch elsewhere drops the wait */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   place_own(2);
   place_at(100000);
   place_game(2, false);
   place_at(3000000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_host.make == 2);
   place_own(3);
   place_in.shown = 2;
   place_at(3100000);
   CHECK(!place_r.move && !place_host.make);
   /* Menu Follows Game Screen 2, on the bottom panel: with no game,
    * RetroArch there */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   place_own(2);
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   /* A two-screen game: Game Screen 2's Presentation on the bottom panel
    * first, the main window showing Game Screen 1, then the move */
   place_game(2, false);
   place_at(200000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_host.make == 2);
   place_at(300000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0));
   place_in.shown = 2;
   place_at(400000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 1));
   place_at(500000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0));
   place_own(1);
   place_at(600000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0));
   CHECK(!place_host.moving && !place_host.make);

   /* place: keep at close */
   /* RetroArch moves under the Presentation, which stays, not drawn,
    * until the main window has drawn there */
   place_game(0, false);
   place_at(700000);
   CHECK(placed(2, 0u, 0u, 0u, 2) && place_r.keep == 2);
   place_at(800000);
   CHECK(placed(2, 0u, 0u, 0u, 0) && place_r.keep == 2);
   place_own(2);
   place_at(900000);
   CHECK(placed(2, 0u, 0u, 0u, 0) && place_r.keep == 2);
   place_at(1000000);
   CHECK(place_r.keep == 2);
   place_at(1100000);
   CHECK(place_r.keep == 2);
   place_at(1200000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.keep);
   /* A swap: the move comes first, under the Presentation; the display
    * left gets one after the keep */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   CHECK(placed(3, 2u, 1u, 0u, 0));
   place_in.shown = 3;
   strcpy(place_screen[0], "DP Screen");
   strcpy(place_screen[1], "Screen-2");
   place_at(100000);
   CHECK(placed(3, 0u, 3u, 0u, 3) && place_r.keep == 3);
   place_own(3);
   place_at(200000);
   place_at(300000);
   place_at(400000);
   CHECK(place_r.keep == 3);
   place_at(500000);
   CHECK(placed(2, 2u, 1u, 0u, 0) && !place_r.keep);
   /* The same swap on the panels: the top one takes no Presentation, so
    * RetroArch stays there and the bottom one's Presentation shows Game
    * Screen 1 */
   place_reset(1, 3);
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "Built-in Screen");
   place_at(100000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0) && !place_r.keep);
   /* Kept, not drawn: the menu that follows Game Screen 2 is not in it */
   place_reset(2, 3);
   place_in.menu_follows = 1;
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   CHECK(placed(3, 2u, 1u, PLACE_MENU, 0));
   place_in.shown = 3;
   strcpy(place_screen[0], "DP Screen");
   strcpy(place_screen[1], "Screen-2");
   place_at(100000);
   CHECK(placed(3, 0u, 3u, 0u, 3) && place_r.keep == 3);
   /* A list change ends a keep */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   place_game(0, false);
   place_at(100000);
   CHECK(place_r.keep == 2 && place_r.move == 2);
   place_own(2);
   place_at(200000);
   CHECK(place_r.keep == 2);
   strcpy(place_d[2].name, "HDMI Screen");
   place_at(300000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_r.keep);
   /* So does RetroArch being put elsewhere */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   place_game(0, false);
   place_at(100000);
   place_own(2);
   place_at(200000);
   CHECK(place_r.keep == 2);
   place_own(3);
   place_at(300000);
   CHECK(!place_r.keep);
   /* And the move under the Presentation failing, though a setting
    * changed meanwhile moves RetroArch on at once */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   place_game(0, false);
   place_at(100000);
   CHECK(place_r.keep == 2 && place_host.moving == 2);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "DP Screen");
   place_in.failed_move = place_host.move_seq;
   place_at(200000);
   place_in.failed_move = 0;
   CHECK(place_r.move == 3 && !place_r.keep);

   /* place: menu open and close never move */
   place_reset(1, 3);
   place_d[0].refused    = true;
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Built-in Screen");
   strcpy(place_screen[0], "Screen-2");
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 3u, 0u, PLACE_NOTE, 0) && place_r.logo);
   place_in.menu_open = true;
   place_at(100000);
   CHECK(placed(2, 3u, 0u, PLACE_NOTE, 0) && !place_r.logo);
   place_in.menu_open = false;
   place_at(200000);
   CHECK(placed(2, 3u, 0u, PLACE_NOTE, 0) && place_r.logo);
   /* Nor does RetroArch's own display changing */
   place_own(2);
   place_at(300000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_host.host == 1);
   /* Nor Notifications */
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   place_at(400000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_host.host == 1);

   /* place: failures */
   /* A move that does not show in time gives its display up: what it
    * would show stays in the main window, until the list changes and
    * placement runs again */
   place_reset(2, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 1));
   place_at(VIDEO_WINDOWS_MOVE_USEC - 1);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_host.moving == 1);
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   CHECK(place_host.unable == 1u && !place_host.moving);
   CHECK(place_host.host == 2);
   strcpy(place_screen[2], "DP Screen");
   place_at(VIDEO_WINDOWS_MOVE_USEC + 100000);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   place_in.count = 2;
   place_at(VIDEO_WINDOWS_MOVE_USEC + 200000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_host.unable);
   /* A setting change places again */
   place_screen[2][0] = '\0';
   place_at(VIDEO_WINDOWS_MOVE_USEC + 250000);
   CHECK(placed(0, 0u, 0u, 0u, 1));
   /* One the platform could not start: given up at once */
   place_in.failed_move = place_r.move_seq;
   place_at(VIDEO_WINDOWS_MOVE_USEC + 300000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_host.unable == 1u);
   place_in.failed_move = 0;
   /* A display unplugged and back that a stalled app thread hears as
    * one list: its new id makes it a new list */
   place_reset(2, 3);
   place_at(0);
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(place_host.unable == 1u);
   place_d[0].id = 5;
   place_at(VIDEO_WINDOWS_MOVE_USEC + 100000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_host.unable);
   /* A failure names its move: a late one for a move given up on ends
    * no later move */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   seq = place_r.move_seq;
   CHECK(seq && seq == place_host.move_seq);
   place_in.count = 2;
   /* A setting change places again */
   strcpy(place_screen[2], "Screen-2");
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 2) && place_r.move_seq != seq);
   place_in.failed_move = seq;
   place_at(200000);
   place_in.failed_move = 0;
   CHECK(place_host.moving == 2 && !place_host.unable);
   place_in.failed_move = place_host.move_seq;
   place_at(300000);
   place_in.failed_move = 0;
   CHECK(!place_host.moving && place_host.unable == 2u);
   /* Numbers wrap inside a Java int and outlast a reset, so a failure
    * from before the reset ends no move after it */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_host.move_seq   = 0x7fffffffu;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2) && place_r.move_seq == 1);
   video_windows_host_reset(&place_host);
   CHECK(place_host.move_seq == 1);
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 2) && place_r.move_seq == 2);
   place_in.failed_move = 1;
   place_at(200000);
   place_in.failed_move = 0;
   CHECK(place_host.moving == 2 && !place_host.unable);
   /* A Presentation that never shows: the move after the time */
   place_reset(2, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   place_game(2, false);
   place_at(100000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_host.make == 2);
   place_at(100000 + VIDEO_WINDOWS_MOVE_USEC);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 1) && !place_host.make);
   /* A display going away: Android moves RetroArch, placement decides
    * again */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   place_own(2);
   place_at(100000);
   place_in.count = 1;
   place_own(1);
   place_at(200000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.menu == 1);
   /* A list change while a move is under way drops the move and asks
    * none */
   place_reset(2, 3);
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 1));
   strcpy(place_d[2].name, "HDMI Screen");
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && !place_host.moving);
   /* A move that lands after its time: the display RetroArch is on is
    * not unable, and arriving decides nothing */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(place_host.unable == 2u && !place_host.moving);
   place_own(2);
   place_at(VIDEO_WINDOWS_MOVE_USEC + 100000);
   CHECK(placed(0, 0u, 0u, 0u, 0));
   CHECK(!place_host.unable && place_host.host == 1);
   /* So a two-screen game's start makes Game Screen 2's Presentation there
    * before the move */
   place_game(2, false);
   place_at(VIDEO_WINDOWS_MOVE_USEC + 200000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_host.make == 2);
   place_in.shown = 2;
   place_at(VIDEO_WINDOWS_MOVE_USEC + 300000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 1));

   /* place: map change mid-game */
   /* Routed again once the start's time is up, RetroArch staying: it
    * moved onto Game Screen 2's refusing display, and the game dropping
    * Game Screen 2 leaves it there with Game Screen 1 on the Presentation */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   place_in.shown = 2;
   place_at(100000);
   CHECK(place_r.move == 3);
   place_own(3);
   place_at(200000);
   place_game(1, false);
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(placed(2, 1u, 0u, PLACE_MENU | PLACE_NOTE, 0) && place_r.logo);
   CHECK(place_host.host == 3 && !place_host.make);
   /* The map cleared: the frame in the main window */
   place_game(1, true);
   place_at(VIDEO_WINDOWS_MOVE_USEC + 100000);
   CHECK(placed(0, 0u, 1u, PLACE_MENU, 0) && !place_r.logo);
   /* Content close still moves */
   place_in.shown = 0;
   place_game(0, false);
   place_at(VIDEO_WINDOWS_MOVE_USEC + 200000);
   CHECK(placed(0, 0u, 0u, 0u, 2));
   /* A first map a frame after a start without one is the start's */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, true);
   place_at(1000000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_game(2, false);
   place_at(1016667);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.make == 2 && place_host.host == 3);
   /* Not one that comes after the move's time */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, true);
   place_at(1000000);
   place_game(2, false);
   place_at(1000000 + VIDEO_WINDOWS_MOVE_USEC);
   CHECK(placed(0, 0u, 3u, 0u, 0) && !place_host.make);
   /* Any map change soon after a start is the start's: a second screen
    * a few frames in gets a two-screen start's make before break, and
    * dropping it again decides again */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, false);
   place_at(1000000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_game(2, false);
   place_at(1050000);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.make == 2 && place_host.host == 3);
   place_game(1, false);
   place_at(1100000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   CHECK(!place_host.make && place_host.host == 2);
   /* A start's make, Game Screen 2 dropped as its Presentation shows: no
    * move onto a display the game no longer uses */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(2, false);
   place_at(1000000);
   CHECK(place_host.make == 2 && place_host.host == 3);
   place_in.shown = 2;
   place_game(1, false);
   place_at(1050000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   CHECK(!place_host.make && place_host.host == 2);
   /* A start's move under way: the change is decided on arrival, and
    * RetroArch may move again */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(2, false);
   place_at(1000000);
   place_in.shown = 2;
   place_at(1050000);
   CHECK(place_r.move == 3);
   place_game(1, false);
   place_at(1100000);
   CHECK(!place_r.move && place_host.moving == 3);
   place_own(3);
   place_at(1150000);
   CHECK(place_r.move == 2 && place_r.keep == 2);
   /* A make asked late in the start, its map gone once the start's time
    * is up: no move, though the Presentation shows or never does */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, false);
   place_at(0);
   place_game(2, false);
   place_at(1900000);
   CHECK(place_host.make == 2 && place_host.host == 3);
   place_game(1, false);
   place_at(2050000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && !place_host.make);
   place_in.shown = 2;
   place_at(2100000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_in.shown = 0;
   place_at(1900000 + VIDEO_WINDOWS_MOVE_USEC);
   CHECK(placed(0, 0u, 1u, 0u, 0) && !place_host.moving);
   /* One a setting asked mid-game survives a map change: the move once
    * the Presentation shows */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[2], "Screen-2");
   place_d[2].refused = true;
   place_game(2, false);
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 0));
   strcpy(place_screen[1], "DP Screen");
   place_at(3000000);
   CHECK(place_host.make == 2 && place_host.host == 3);
   place_game(3, false);
   place_at(3050000);
   CHECK(place_host.make == 2 && !place_r.move);
   place_in.shown = 2;
   place_at(3100000);
   CHECK(place_r.move == 3);
   /* Content replaced is a close and a start, decided once the new one
    * is up: the old one closing and the new map coming move nothing */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, false);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_in.switching = true;
   place_game(1, true);
   place_at(100000);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_game(2, false);
   place_at(116667);
   CHECK(placed(0, 0u, 3u, 0u, 0) && !place_host.make);
   place_in.switching = false;
   place_at(133333);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.make == 2 && place_host.host == 3);
   /* One whose load fails ends on the dummy core: a close */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0));
   place_in.shown     = 2;
   place_in.switching = true;
   place_game(0, false);
   place_at(100000);
   CHECK(!place_r.move && place_host.host == 1);
   place_in.switching = false;
   place_at(116667);
   CHECK(placed(2, 0u, 0u, 0u, 2) && place_r.keep == 2);
   /* A start without a map: its first map soon after is the start's */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_d[2].refused = true;
   place_game(1, false);
   place_at(0);
   place_in.switching = true;
   place_game(1, true);
   place_at(5000000);
   place_in.switching = false;
   place_at(5016667);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_game(2, false);
   place_at(5033333);
   CHECK(placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_host.make == 2);
}

/* A display listed without an ordinal is never Auto's, even listed
 * after the panel it would replace */
/* Overlay on Touch Screen: the overlay goes with a Presentation on a
 * built-in touch panel, one made for it if need be, and never on a
 * monitor or the default display */
static void test_place_overlay(void)
{
   /* A one-screen game on the top panel: the bottom panel's
    * Presentation is made for the overlay */
   place_reset(1, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(1, true);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_in.overlay = true;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_OVL, 0));
   /* with a map, too */
   place_game(1, false);
   place_in.overlay = true;
   strcpy(place_screen[0], "Built-in Screen");
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_OVL, 0));
   /* Hidden: no Presentation for it */
   place_in.overlay = false;
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   /* A two-screen game with its second screen there: the overlay over
    * it, with the notifications */
   place_reset(1, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(2, false);
   place_in.overlay = true;
   place_at(0);
   CHECK(place_r.display == 2 && (place_r.ui & PLACE_OVL)
         && place_r.screens == 2u);
   /* A Presentation on a monitor: no overlay there */
   strcpy(place_screen[1], "DP Screen");
   place_at(0);
   CHECK(place_r.display == 3 && !(place_r.ui & PLACE_OVL));
   place_in.overlay_any_display = true;
   place_at(0);
   CHECK(place_r.display == 3 && (place_r.ui & PLACE_OVL));

   /* An untyped panel is not known to take touches */
   place_reset(1, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(1, true);
   place_in.overlay = true;
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   /* RetroArch on the bottom panel, the game's to be on the top one:
    * the Presentation for the overlay is made there before it moves */
   place_reset(2, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(1, true);
   place_in.overlay = true;
   place_at(0);
   CHECK(place_r.display == 2 && (place_r.ui & PLACE_OVL));
   /* The game kept on the bottom panel: the top one is the default
    * display, which takes no Presentation */
   place_reset(2, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(1, true);
   strcpy(place_screen[0], "Screen-2");
   place_in.overlay = true;
   place_at(0);
   CHECK(place_r.display == 0 && !(place_r.ui & PLACE_OVL));
}

/* A frame placed from what the last settled one was keeps its route,
 * placed nothing again; anything placement reads changing, a move or
 * a failure under way, places it again */
static void test_place_kept(void)
{
   video_windows_route_t before;
   place_reset(1, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(2, false);
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   CHECK(placed(2, 2u, 1u, 0u, 0));
   before = place_r;
   /* the same again, later: kept as it is */
   place_in.now = 5000000;
   CHECK(!video_windows_place(&place_host, &place_in, &place_r));
   CHECK(!memcmp(&before, &place_r, sizeof(before)));
   /* a route the caller lost is not made up: it is the caller's */
   memset(&place_r, 0, sizeof(place_r));
   CHECK(!video_windows_place(&place_host, &place_in, &place_r));
   place_r = before;
   /* each input places it again */
   place_in.menu_open = true;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   CHECK(!video_windows_place(&place_host, &place_in, &place_r));
   strcpy(place_screen[1], "DP Screen");
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   CHECK(place_r.display == 3);
   CHECK(!video_windows_place(&place_host, &place_in, &place_r));
   strcpy(place_menu, "DP Screen");
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.overlay = true;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.shown = 3;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.menu_follows = 1;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.notifications = VIDEO_NOTIFICATIONS_WITH_MENU;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.num_screens = 3;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_d[2].on = false;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   CHECK(!video_windows_place(&place_host, &place_in, &place_r));
   place_in.failed_move = 7;
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   place_in.failed_move = 0;
   /* a reset host places again */
   video_windows_host_reset(&place_host);
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   /* a move under way is never kept: each frame places it */
   place_reset(2, 3);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(1, true);
   strcpy(place_screen[0], "Built-in Screen");
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
   CHECK(place_host.moving || place_host.make);
   CHECK(video_windows_place(&place_host, &place_in, &place_r));
}

static void test_place_no_ordinal(void)
{
   place_reset(1, 3);
   test_display(&place_d[2], 0, VIDEO_WINDOW_CONNECTION_UNKNOWN, false);
   strcpy(place_d[2].name, "No Ordinal");
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(place_r.menu == 2);
}

/* Why placement put the main window where it is */
static void test_place_reason(void)
{
   /* No list: nothing decided */
   place_reset(1, 3);
   place_in.displays = NULL;
   place_at(0);
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_NONE);
   /* No game: the menu's display, still the reason while the move runs */
   place_reset(1, 3);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(place_r.move == 2 && place_r.reason == VIDEO_WINDOWS_REASON_MENU);
   place_at(100000);
   CHECK(!place_r.move && place_r.reason == VIDEO_WINDOWS_REASON_MENU);
   /* A game without a map: Game Screen 1's display */
   place_reset(1, 3);
   strcpy(place_screen[0], "Screen-2");
   place_game(1, true);
   place_at(0);
   CHECK(place_r.move == 2 && place_r.reason == VIDEO_WINDOWS_REASON_MAPLESS);
   /* The lowest shown screen's display, then a screen's refusing one */
   place_reset(2, 3);
   strcpy(place_screen[0], "Screen-2");
   strcpy(place_screen[1], "DP Screen");
   place_game(2, false);
   place_at(0);
   CHECK(placed(3, 2u, 1u, 0u, 0));
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_SCREEN);
   place_d[2].refused = true;
   place_at(100000);
   CHECK(place_host.make == 2 && place_host.host == 3);
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_SCREEN_REFUSED);
   /* The menu's refusing display */
   place_reset(1, 3);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Screen-2");
   place_d[1].refused = true;
   place_at(0);
   CHECK(place_r.move == 2);
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_MENU_REFUSED);
   /* A move given up on: RetroArch stays */
   place_reset(2, 3);
   place_at(0);
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(place_host.unable == 1u);
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_UNABLE);
}

/* The Thor, with and without a monitor, from app start to content
 * close: no Presentation is asked on the default display, and opening
 * or closing the menu asks no move */
static void test_place_default_refused(void)
{
   static const char *const keys[] =
   {
      "", "Built-in Screen", "Screen-2", "DP Screen", VIDEO_WINDOW_DISPLAY_OFF
   };
   static const char *const menus[] =
      { "", "Screen-2", "DP Screen", "Built-in Screen" };
   unsigned n;
   unsigned layouts = 0;
   unsigned offered = 0;
   unsigned moved   = 0;
   for (n = 0; n < 2 * 2 * 4 * 5 * 6 * 3; n++)
   {
      /* A monitor, RetroArch's display, the screens' and the menu's
       * settings (Menu Follows 1 or 2, else Separate) and the content */
      unsigned monitor = n % 2;
      unsigned own     = n / 2 % 2 + 1;
      unsigned s0      = n / 4 % 4;
      unsigned s1      = n / 16 % 5;
      unsigned menu    = n / 80 % 6;
      unsigned content = n / 480;
      unsigned moves   = 0;
      unsigned i;
      retro_time_t t;
      if (!monitor && (s0 == 3 || s1 == 3 || menu == 4))
         continue;
      layouts++;
      place_reset(own, monitor ? 3 : 2);
      place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
      place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
      place_d[2].type = VIDEO_WINDOW_TYPE_EXTERNAL;
      strcpy(place_screen[0], keys[s0]);
      strcpy(place_screen[1], keys[s1]);
      if (menu < 2)
         place_in.menu_follows = menu;
      else
      {
         place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
         strcpy(place_menu, menus[menu - 2]);
      }
      place_offered_default = 0;
      t = place_android(0, 30);
      place_game(content == 2 ? 2 : 1, !content);
      t = place_android(t, 30);
      /* The menu open, then closed */
      for (i = 0; i < 20; i++)
      {
         place_in.menu_open = i < 10;
         t = place_android(t, 1);
         if (place_r.move)
            moves++;
      }
      place_game(0, false);
      place_android(t, 30);
      if (place_offered_default)
         offered++;
      if (moves)
         moved++;
   }
   if (offered || moved)
      printf("default display offered in %u of %u layouts, menu moved in %u\n",
            offered, layouts, moved);
   CHECK(!offered);
   CHECK(!moved);
}

/* One panel and a monitor, a two-screen game, Auto: RetroArch on the
 * panel with Game Screen 2, Game Screen 1 and the menu in the monitor's
 * Presentation, and no Presentation asked on the panel */
static void test_place_monitor_two_screen(void)
{
   retro_time_t t;
   place_reset_monitor(1, true);
   place_offered_default = 0;
   t = place_android(0, 30);
   CHECK(place_r.own == 2);
   place_game(2, false);
   t = place_android(t, 30);
   CHECK(place_r.own == 1 && placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_r.target[0] == 2 && place_r.target[1] == 1
         && place_r.menu == 2);
   CHECK(place_offered_default == 0);
}

/* The screens swapped by hand: Game Screen 1 on the panel with
 * RetroArch, Game Screen 2 in the monitor's Presentation */
static void test_place_monitor_swap(void)
{
   retro_time_t t;
   place_reset_monitor(1, true);
   strcpy(place_screen[0], "Built-in Screen");
   strcpy(place_screen[1], "HDMI Screen");
   place_offered_default = 0;
   t = place_android(0, 30);
   place_game(2, false);
   t = place_android(t, 30);
   CHECK(place_r.own == 1 && placed(2, 2u, 1u, 0u, 0));
   CHECK(place_offered_default == 0);
}

/* Below API 31 the monitor has no type or product info: Auto leaves it
 * alone, and a pick by name uses it */
static void test_place_monitor_old_android(void)
{
   retro_time_t t;
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      place_reset_monitor(1, true);
      place_d[1].type       = VIDEO_WINDOW_TYPE_UNKNOWN;
      place_d[1].connection = VIDEO_WINDOW_CONNECTION_UNKNOWN;
      place_d[1].physical   = false;
      place_d[1].model[0]   = '\0';
      if (pass)
         strcpy(place_screen[0], "HDMI Screen");
      place_offered_default = 0;
      t = place_android(0, 30);
      place_game(2, false);
      t = place_android(t, 30);
      if (!pass)
         CHECK(place_r.target[0] == 1 && place_r.target[1] == 1
               && placed(0, 0u, 3u, 0u, 0));
      else
         CHECK(place_r.own == 1
               && placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
      CHECK(place_offered_default == 0);
   }
}

/* A one-screen game moves RetroArch to the monitor at its start, and so
 * does app start with the menu following Game Screen 1 */
static void test_place_monitor_one_screen(void)
{
   place_reset_monitor(1, true);
   place_in.menu_follows = 1;
   place_at(0);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.menu == 1);
   place_game(1, true);
   place_at(100000);
   CHECK(place_r.move == 2 && place_r.reason == VIDEO_WINDOWS_REASON_MAPLESS);
   place_own(2);
   place_at(200000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.own == 2);
   place_reset_monitor(1, true);
   place_at(0);
   CHECK(place_r.move == 2 && place_r.reason == VIDEO_WINDOWS_REASON_MENU);
}

/* A monitor plugged in mid-game, a two-screen game: Game Screen 1 in a
 * Presentation at once, no move; the menu stays on the panel */
static void test_place_monitor_plug_two_screen(void)
{
   retro_time_t t;
   place_reset_monitor(1, false);
   place_game(2, false);
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 0));
   place_in.count = 2;
   place_offered_default = 0;
   place_at(100000);
   CHECK(placed(2, 1u, 2u, PLACE_NOTE, 0) && place_r.menu == 1);
   t = place_android(200000, 30);
   CHECK(place_r.own == 1 && placed(2, 1u, 2u, PLACE_NOTE, 0));
   CHECK(place_offered_default == 0);
   place_in.menu_open = true;
   place_at(t);
   CHECK(placed(2, 1u, 2u, PLACE_NOTE, 0) && place_r.menu == 1);
}

/* A monitor plugged in mid-game, a one-screen game: nothing moves, the
 * menu opens in the main window, and closing the game moves */
static void test_place_monitor_plug_one_screen(void)
{
   place_reset_monitor(1, false);
   place_game(1, true);
   place_at(0);
   CHECK(placed(0, 0u, 1u, 0u, 0));
   place_in.count = 2;
   place_at(100000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.target[0] == 2);
   CHECK(place_r.reason == VIDEO_WINDOWS_REASON_LISTED);
   place_in.menu_open = true;
   place_at(200000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.menu == 1);
   place_game(0, false);
   place_at(300000);
   CHECK(place_r.move == 2);
}

/* A monitor plugged in at the menu: nothing moves until a game starts */
static void test_place_monitor_plug_menu(void)
{
   retro_time_t t;
   place_reset_monitor(1, false);
   place_at(0);
   place_in.count = 2;
   place_offered_default = 0;
   t = place_android(100000, 30);
   CHECK(place_r.own == 1 && placed(0, 0u, 0u, 0u, 0) && place_r.menu == 1);
   place_game(2, false);
   t = place_android(t, 30);
   CHECK(place_r.own == 1 && placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   CHECK(place_offered_default == 0);
   place_reset_monitor(1, false);
   place_at(0);
   place_in.count = 2;
   place_at(100000);
   place_game(1, true);
   place_at(200000);
   CHECK(place_r.move == 2);
}

/* The monitor unplugged with RetroArch on it: Android puts RetroArch on
 * the panel, placement follows and asks no move */
static void test_place_monitor_unplug_own(void)
{
   place_reset_monitor(1, true);
   place_game(1, true);
   place_at(0);
   CHECK(place_r.move == 2);
   place_own(2);
   place_at(100000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.own == 2);
   place_in.count = 1;
   place_own(1);
   place_at(200000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.own == 1 && place_r.target[0] == 1);
}

/* The monitor unplugged mid-game, a two-screen game: Game Screen 1 back
 * in the main window */
static void test_place_monitor_unplug_two_screen(void)
{
   retro_time_t t;
   place_reset_monitor(1, true);
   t = place_android(0, 30);
   place_game(2, false);
   t = place_android(t, 30);
   CHECK(place_r.own == 1 && placed(2, 1u, 2u, PLACE_MENU | PLACE_NOTE, 0));
   place_in.count = 1;
   place_at(t);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_r.own == 1);
}

/* A list change moves nothing and keeps the menu's display until the
 * next start, close or setting change */
static void test_place_list_held(void)
{
   retro_time_t t;
   /* during a move: a list change drops it and asks none; Android
    * landing it anyway is followed */
   place_reset_monitor(1, true);
   place_game(1, true);
   place_at(0);
   CHECK(place_r.move == 2);
   place_d[1].id = 7;
   place_at(100000);
   CHECK(!place_r.move && !place_host.moving);
   place_own(2);
   place_at(200000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.own == 2 && !place_r.move);
   /* sleep: the Thor's panels off and on mid-game, the menu following
    * Game Screen 2 into a Presentation on the bottom panel: with
    * RetroArch while they are off, back on the bottom panel on wake */
   place_reset(1, 2);
   place_in.menu_follows = 1;
   place_game(1, true);
   place_in.menu_open = true;
   place_at(0);
   CHECK(placed(2, 0u, 1u, PLACE_MENU, 0) && place_r.menu == 2);
   place_d[0].on = place_d[1].on = false;
   place_at(100000);
   CHECK(placed(0, 0u, 1u, 0u, 0) && place_r.menu == 1);
   place_d[0].on = place_d[1].on = true;
   place_at(200000);
   CHECK(placed(2, 0u, 1u, PLACE_MENU, 0) && place_r.own == 1);
   CHECK(place_r.menu == 2);
   /* panel off: the bottom panel alone off in a two-screen game, the
    * menu following Game Screen 2 there: it opens with RetroArch and
    * goes back when the panel is on */
   place_reset(1, 2);
   place_in.menu_follows = 1;
   place_game(2, false);
   place_at(0);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_r.menu == 2);
   place_d[1].on = false;
   place_at(100000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_r.menu == 1);
   place_in.menu_open = true;
   place_at(200000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_r.menu == 1);
   place_d[1].on = true;
   place_at(300000);
   CHECK(placed(2, 2u, 1u, PLACE_MENU, 0) && place_r.menu == 2);
   /* monitor refuses: its Presentation fails after a mid-game plug-in */
   place_reset_monitor(1, false);
   place_game(2, false);
   place_at(0);
   place_in.count = 2;
   place_at(100000);
   place_d[1].refused = true;
   place_at(200000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && place_r.own == 1);
   /* setting: changed after a plug-in, it acts at once */
   place_reset_monitor(1, false);
   place_game(1, true);
   place_at(0);
   place_in.count = 2;
   place_at(100000);
   CHECK(!place_r.move);
   strcpy(place_screen[0], "HDMI Screen");
   place_at(200000);
   CHECK(place_r.move == 2);
   /* replaced: Load Content after a plug-in is a start */
   place_reset_monitor(1, false);
   place_game(1, true);
   place_at(0);
   place_in.count = 2;
   place_at(100000);
   place_in.switching = true;
   place_at(116667);
   place_in.switching = false;
   place_at(133333);
   CHECK(place_r.move == 2);
   /* unplugged and back at the menu: the menu stays on the panel */
   place_reset_monitor(1, true);
   t = place_android(0, 30);
   CHECK(place_r.own == 2 && place_r.menu == 2);
   place_in.count = 1;
   place_own(1);
   t = place_android(t, 10);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.own == 1 && place_r.menu == 1);
   place_in.count = 2;
   place_own(1);
   place_android(t, 10);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.own == 1 && place_r.menu == 1);
   /* fixed: the 3DS's bottom screen off and back on at the menu takes
    * the menu back at once; ctr_gfx gives both screens id 0 */
   place_reset(1, 2);
   place_in.fixed        = true;
   place_in.menu_follows = 1;
   place_d[1].id         = 0;
   place_d[0].refused    = false;
   place_at(0);
   CHECK(placed(2, 0u, 0u, PLACE_MENU | PLACE_NOTE, 0));
   place_d[1].on = false;
   place_at(100000);
   CHECK(placed(0, 0u, 0u, 0u, 0) && place_r.menu == 1);
   place_d[1].on = true;
   place_at(200000);
   CHECK(placed(2, 0u, 0u, PLACE_MENU | PLACE_NOTE, 0) && place_r.menu == 2);
}

/* An inset is placed as its base: no display or Presentation of its
 * own, its Auto its base's */
static void test_place_inset(void)
{
   /* The core's Game Screen 2 over Game Screen 1 on the panels: both in
    * the main window, the bottom panel left to blank */
   place_reset(1, 2);
   place_d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   place_game(2, false);
   place_in.over   = 0x2u;
   place_in.base   = 0u;
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 0));
   CHECK(place_r.target[0] == 1 && place_r.target[1] == 1);
   CHECK(video_windows_blank_ids(place_d, 2, place_r.display, NULL) == 1);
   /* The user's Game Screen 1 over Game Screen 2: RetroArch goes where
    * Game Screen 2 is */
   place_reset(1, 2);
   place_game(2, false);
   place_in.over   = 0x1u;
   place_in.base   = 1u;
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 2));
   CHECK(place_r.target[0] == 2 && place_r.target[1] == 2);
   place_own(2);
   place_at(100000);
   CHECK(placed(0, 0u, 3u, 0u, 0) && !place_host.moving);
   /* ... and stays off a monitor Game Screen 1 alone would have had */
   place_reset(1, 3);
   place_d[2].type = VIDEO_WINDOW_TYPE_EXTERNAL;
   place_game(2, false);
   place_in.over   = 0x1u;
   place_in.base   = 1u;
   place_at(0);
   CHECK(placed(0, 0u, 3u, 0u, 0));
   CHECK(place_r.target[0] == 1 && place_r.target[1] == 1);
   CHECK(!place_host.make && !place_host.moving);
   /* The same choice made mid-game moves RetroArch too */
   place_reset(1, 2);
   place_game(2, false);
   place_at(0);
   place_in.shown = 2;
   place_at(VIDEO_WINDOWS_MOVE_USEC);
   CHECK(!place_r.move);
   place_in.over  = 0x1u;
   place_in.base  = 1u;
   place_at(VIDEO_WINDOWS_MOVE_USEC + 100000);
   CHECK(placed(2, 0u, 3u, 0u, 2));
}

/* The Thor as Android 12 and later types it, with its display ids */
static void blank_thor(video_window_display_t *d, unsigned own)
{
   test_thor(d, own);
   d[0].type = VIDEO_WINDOW_TYPE_INTERNAL;
   d[1].type = VIDEO_WINDOW_TYPE_INTERNAL;
   d[2].type = VIDEO_WINDOW_TYPE_EXTERNAL;
   d[0].is_default = true;
}

static void test_blank_wanted(void)
{
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_OFF, false, false));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_OFF, false, true));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_OFF, true,  false));
   CHECK( video_windows_blank_wanted(VIDEO_BLANK_UNUSED_OFF, true,  true));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_GAMES, false, false));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_GAMES, false, true));
   CHECK( video_windows_blank_wanted(VIDEO_BLANK_UNUSED_GAMES, true,  false));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_GAMES, true,  true));
   CHECK( video_windows_blank_wanted(VIDEO_BLANK_UNUSED_ALWAYS, false, false));
   CHECK( video_windows_blank_wanted(VIDEO_BLANK_UNUSED_ALWAYS, false, true));
   CHECK( video_windows_blank_wanted(VIDEO_BLANK_UNUSED_ALWAYS, true,  false));
   CHECK(!video_windows_blank_wanted(VIDEO_BLANK_UNUSED_ALWAYS, true,  true));
   /* Any other mode is OFF */
   CHECK(!video_windows_blank_wanted(3, false, false));
   CHECK(!video_windows_blank_wanted(3, false, true));
   CHECK(!video_windows_blank_wanted(3, true,  false));
   CHECK( video_windows_blank_wanted(3, true,  true));
}

static void test_blank_ids(void)
{
   video_window_display_t d[VIDEO_WINDOW_DISPLAYS_MAX + 1];
   int ids[VIDEO_WINDOW_DISPLAYS_MAX];
   unsigned i;
   /* RetroArch on the top panel: the bottom one, never the monitor */
   blank_thor(d, 1);
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 1 && ids[0] == 4);
   /* The Presentation on the bottom panel, then on the monitor */
   CHECK(video_windows_blank_ids(d, 3, 2, ids) == 0);
   CHECK(video_windows_blank_ids(d, 3, 3, ids) == 1 && ids[0] == 4);
   /* Shown naming RetroArch's own display, or one not listed */
   CHECK(video_windows_blank_ids(d, 3, 1, ids) == 1 && ids[0] == 4);
   CHECK(video_windows_blank_ids(d, 3, 7, ids) == 1 && ids[0] == 4);
   /* RetroArch on the bottom panel: none, Android keeps Presentations
    * off its default display */
   blank_thor(d, 2);
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   CHECK(video_windows_blank_ids(d, 3, 3, ids) == 0);
   /* The bottom panel untyped (Android 11 and older) */
   blank_thor(d, 1);
   d[1].type = VIDEO_WINDOW_TYPE_UNKNOWN;
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   /* Typed internal but not physical: a cast, the emulator's */
   blank_thor(d, 1);
   d[1].physical = false;
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   blank_thor(d, 1);
   d[1].on = false;
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   blank_thor(d, 1);
   d[1].valid = false;
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   blank_thor(d, 1);
   d[1].is_private = true;
   CHECK(video_windows_blank_ids(d, 3, 0, ids) == 0);
   blank_thor(d, 1);
   d[1].ordinal = 0;
   CHECK(video_windows_blank_ids(d, 3, 3, ids) == 0);
   /* Four panels, RetroArch on the first and the Presentation on the
    * third: the second and the fourth, in list order */
   for (i = 0; i < 4; i++)
   {
      test_display(&d[i], i + 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, i == 0);
      d[i].id   = 10 + (int)i;
      d[i].type = VIDEO_WINDOW_TYPE_INTERNAL;
   }
   CHECK(video_windows_blank_ids(d, 4, 3, ids) == 2
         && ids[0] == 11 && ids[1] == 13);
   /* Eight: all but RetroArch's; one past the list's limit is not read */
   for (i = 0; i < VIDEO_WINDOW_DISPLAYS_MAX + 1; i++)
   {
      test_display(&d[i], i + 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, i == 0);
      d[i].id   = 10 + (int)i;
      d[i].type = VIDEO_WINDOW_TYPE_INTERNAL;
   }
   CHECK(video_windows_blank_ids(d, VIDEO_WINDOW_DISPLAYS_MAX, 0, ids) == 7
         && ids[6] == 17);
   CHECK(video_windows_blank_ids(d, VIDEO_WINDOW_DISPLAYS_MAX + 1, 0, ids)
         == 7);
}

/* Frame to frame: Java hears of a set only when it changes */
static void test_blank_state(void)
{
   video_window_display_t d[4];
   video_windows_blank_t b;
   unsigned i;
   memset(&b, 0, sizeof(b));
   blank_thor(d, 1);
   CHECK(video_windows_blank_ids(d, 3, 0, NULL) == 1);
   /* Off with nothing covered: the frame does not look */
   CHECK(!video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_OFF));
   CHECK(!video_windows_blank_active(&b, 3));
   CHECK(video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_GAMES));
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_GAMES, true,
            false, d, 3) && b.count == 1 && b.ids[0] == 4);
   CHECK(!video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_GAMES, true,
            false, d, 3));
   /* A new controller gets the same set */
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_GAMES, true,
            true, d, 3) && b.count == 1 && b.ids[0] == 4);
   /* The Presentation placed on the bottom panel: from that frame */
   b.placed = 2;
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_GAMES, true,
            false, d, 3) && b.count == 0);
   b.placed = 0;
   /* Turned off with a panel covered: looked at until it is uncovered */
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_GAMES, true,
            false, d, 3) && b.count == 1);
   CHECK(video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_OFF));
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_OFF, true,
            false, d, 3) && b.count == 0);
   CHECK(!video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_OFF));

   /* The hotkey covers for the content with the setting off */
   CHECK(video_windows_blank_flip(&b, VIDEO_BLANK_UNUSED_OFF));
   CHECK(video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_OFF));
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_OFF, true,
            false, d, 3) && b.count == 1);
   /* Not without content */
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_OFF, false,
            false, d, 3) && b.count == 0);
   /* The setting changed: the flip goes, and is not back with it */
   CHECK(video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_ALWAYS));
   CHECK(!(b.flags & VIDEO_WINDOWS_BLANK_FLIPPED));
   CHECK(!video_windows_blank_active(&b, VIDEO_BLANK_UNUSED_OFF));
   /* Flipped twice, as it was */
   CHECK(!video_windows_blank_flip(&b, VIDEO_BLANK_UNUSED_GAMES));
   CHECK(video_windows_blank_flip(&b, VIDEO_BLANK_UNUSED_GAMES));

   /* Rewritten in place as the set grows and shrinks */
   memset(&b, 0, sizeof(b));
   for (i = 0; i < 4; i++)
   {
      test_display(&d[i], i + 1, VIDEO_WINDOW_CONNECTION_UNKNOWN, i == 0);
      d[i].id   = 10 + (int)i;
      d[i].type = VIDEO_WINDOW_TYPE_INTERNAL;
   }
   b.placed = 3;
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_ALWAYS, false,
            false, d, 4) && b.count == 2 && b.ids[0] == 11 && b.ids[1] == 13);
   b.placed = 0;
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_ALWAYS, false,
            false, d, 4) && b.count == 3
         && b.ids[0] == 11 && b.ids[1] == 12 && b.ids[2] == 13);
   b.placed = 2;
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_ALWAYS, false,
            false, d, 4) && b.count == 2 && b.ids[0] == 12 && b.ids[1] == 13);
   /* Another display swapped in at the same place */
   d[3].id = 20;
   CHECK(video_windows_blank_update(&b, VIDEO_BLANK_UNUSED_ALWAYS, false,
            false, d, 4) && b.count == 2 && b.ids[1] == 20);
}

static void test_selected_layout(void)
{
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t layout;
   video_views_rect_t custom;
   uint32_t point;
   mono_map(&map, 3);
   /* Screen 1's right eye precedes its left in the packed source. */
   map.views[3] = map.views[1];
   map.views[3].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
   map.views[3].x = 100;
   map.views[1].eye = RETRO_VIDEO_VIEW_EYE_RIGHT;
   map.num_views = 4;
   memset(&p, 0, sizeof(p));
   p.map = &map;
   p.dims = VIDEO_SCALE_PACK(650, 450);
   p.exclude_screens = 5u;
   p.scale_integer = true;
   map.integer = 0x2u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 3);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(400, 400));
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(125, 25));
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(200, 300),
            325, 225, false, &point));
   CHECK(VIDEO_POS_X(point) > 16500 && VIDEO_POS_X(point) < 16700);
   CHECK(VIDEO_POS_Y(point) > 0 && VIDEO_POS_Y(point) < 200);
   p.scale_integer = false;
   map.integer = 0;
   p.stretch = true;
   video_views_layout(&p, &layout);
   CHECK(layout.placements[0].dst.dims == p.dims);
   p.stretch = false;
   p.single_aspect = 2.0f;
   video_views_layout(&p, &layout);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(650, 325));
   custom.pos = VIDEO_POS_PACK(-20, 30);
   custom.dims = VIDEO_SCALE_PACK(300, 200);
   p.custom_vp = &custom;
   video_views_layout(&p, &layout);
   CHECK(layout.placements[0].dst.pos == custom.pos);
   CHECK(layout.placements[0].dst.dims == custom.dims);
   p.custom_vp = NULL;
   p.single_aspect = 0.0f;
   p.stereo_mode = VIDEO_STEREO_MODE_SBS_FULL;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 3 && layout.placements[1].view == 1);
   p.swap_eyes = true;
   video_views_layout(&p, &layout);
   CHECK(layout.placements[0].view == 1 && layout.placements[1].view == 3);
   p.exclude_screens = 7u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 0 && layout.num_areas == 0 && layout.canvas_dims == 0);
   p.stereo_mode = VIDEO_STEREO_MODE_2D;
   p.exclude_screens = 2u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 0 && layout.placements[1].view == 2);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(225, 225));
   CHECK(layout.placements[1].dst.pos == VIDEO_POS_PACK(213, 225));
}

static void stacked_map(video_views_map_t *map, unsigned count)
{
   unsigned i;
   memset(map, 0, sizeof(*map));
   for (i = 0; i < count; i++)
   {
      map->views[i].screen = i;
      map->views[i].y      = i * 192;
      map->views[i].width  = 256;
      map->views[i].height = 192;
   }
   map->num_views = map->num_screens = count;
}

/* A touch on a second display, through the layout its output draws
 * there, lands in the touched screen's part of the packed frame */
static void test_second_output_touch(void)
{
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   video_views_map_t map;
   video_views_layout_params_t p;
   video_views_layout_t layout;
   uint32_t point = 0;

   /* Two screens, the lower on a 1240x1080 lower panel */
   stacked_map(&map, 2);
   memset(&p, 0, sizeof(p));
   p.map             = &map;
   p.dims            = VIDEO_SCALE_PACK(1240, 1080);
   p.exclude_screens = ~2u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 1);
   CHECK(layout.placements[0].dst.dims == VIDEO_SCALE_PACK(1240, 930));
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(0, 75));
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 384),
            620, 540, true, &point));
   CHECK(VIDEO_POS_X(point) > -300 && VIDEO_POS_X(point) < 300);
   CHECK(VIDEO_POS_Y(point) > 16000 && VIDEO_POS_Y(point) < 16800);
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 384),
            0, 75, true, &point));
   CHECK(VIDEO_POS_X(point) < -32500);
   CHECK(VIDEO_POS_Y(point) > -200 && VIDEO_POS_Y(point) < 200);
   /* The letterbox: off-screen, or held to the screen */
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 384),
            620, 10, true, &point));
   CHECK(point == oob);
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 384),
            620, 10, false, &point));
   CHECK(VIDEO_POS_Y(point) > -200 && VIDEO_POS_Y(point) < 200);

   /* Screens 1 and 2 share the display, one above the other */
   stacked_map(&map, 3);
   p.exclude_screens = ~6u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 2);
   CHECK(layout.placements[0].view == 1 && layout.placements[1].view == 2);
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(260, 0));
   CHECK(layout.placements[1].dst.pos == VIDEO_POS_PACK(260, 540));
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 576),
            620, 270, true, &point));
   CHECK(VIDEO_POS_Y(point) > -300 && VIDEO_POS_Y(point) < 300);
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 576),
            620, 810, true, &point));
   CHECK(VIDEO_POS_Y(point) > 21500 && VIDEO_POS_Y(point) < 22200);
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 576),
            100, 540, true, &point));
   CHECK(point == oob);
   /* held to the nearer screen */
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 576),
            100, 810, false, &point));
   CHECK(VIDEO_POS_X(point) < -32500);
   CHECK(VIDEO_POS_Y(point) > 21500 && VIDEO_POS_Y(point) < 22200);

   /* Screen 0 on an external monitor */
   stacked_map(&map, 2);
   p.dims            = VIDEO_SCALE_PACK(1920, 1080);
   p.exclude_screens = ~1u;
   video_views_layout(&p, &layout);
   CHECK(layout.num_placements == 1 && layout.placements[0].view == 0);
   CHECK(layout.placements[0].dst.pos == VIDEO_POS_PACK(240, 0));
   CHECK(video_views_map_point(&layout, &map, VIDEO_SCALE_PACK(256, 384),
            960, 540, true, &point));
   CHECK(VIDEO_POS_Y(point) > -16800 && VIDEO_POS_Y(point) < -16000);
}

/* Native layers' bookkeeping: two windows of one owner, one of another */
static video_window_common_t test_windows[RETRO_VIDEO_VIEWS_MAX];
static video_window_native_t test_natives[RETRO_VIDEO_VIEWS_MAX];
static unsigned test_destroyed;

static video_window_common_t *test_window_at(unsigned screen)
{
   return test_windows[screen].native ? &test_windows[screen] : NULL;
}

static void test_window_destroy(void *owner, video_window_native_t *window)
{
   test_destroyed |= 1u << (unsigned)(window - test_natives);
   test_windows[window - test_natives].native = NULL;
}

static void test_window_events(void)
{
   video_window_event_t events[8];
   unsigned i, n, seen;
   int a = 0, b = 0;
   memset(test_windows, 0, sizeof(test_windows));
   memset(test_natives, 0, sizeof(test_natives));
   for (i = 1; i <= 3; i++)
   {
      test_windows[i].owner              = i == 3 ? (void*)&b : (void*)&a;
      test_windows[i].native             = &test_natives[i];
      test_windows[i].request.screen     = i;
      test_windows[i].request.generation = 10 + i;
      test_windows[i].pos                = VIDEO_POS_PACK(i, -1);
      test_natives[i].dims               = VIDEO_SCALE_PACK(100 * i, 50);
      test_natives[i].focused            = true;
      test_natives[i].presentable        = true;
   }

   /* A close takes a waiting gain and resume with it, and the focus */
   test_windows[1].pending = VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)
      | VIDEO_WINDOW_EVENT_BIT(RESUME) | VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
   video_window_mark_closed(&test_windows[1]);
   CHECK(test_windows[1].closed);
   CHECK(test_windows[1].pending == (VIDEO_WINDOW_EVENT_BIT(CLOSE)
            | VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS)
            | VIDEO_WINDOW_EVENT_BIT(GEOMETRY)));
   CHECK(!test_natives[1].focused && !test_natives[1].presentable);
   test_windows[1].pending = 0;
   video_window_mark_closed(&test_windows[1]);
   CHECK(test_windows[1].pending == 0);
   test_natives[2].focused = false;
   video_window_mark_closed(&test_windows[2]);
   CHECK(test_windows[2].pending == VIDEO_WINDOW_EVENT_BIT(CLOSE));

   /* Drained in order, tagged, and what has no room waits */
   test_windows[1].pending = VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)
      | VIDEO_WINDOW_EVENT_BIT(RESUME) | VIDEO_WINDOW_EVENT_BIT(SUSPEND)
      | VIDEO_WINDOW_EVENT_BIT(GEOMETRY) | VIDEO_WINDOW_EVENT_BIT(CLOSE)
      | VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS);
   test_windows[3].pending = VIDEO_WINDOW_EVENT_BIT(CLOSE);
   CHECK(video_windows_drain(&a, test_window_at, NULL, 4) == 0);
   CHECK(video_windows_drain(&a, test_window_at, events, 0) == 0);
   n = video_windows_drain(&a, test_window_at, events, 4);
   CHECK(n == 4);
   CHECK(events[0].kind == VIDEO_WINDOW_EVENT_FOCUS_LOSS);
   CHECK(events[1].kind == VIDEO_WINDOW_EVENT_CLOSE && !events[1].user);
   CHECK(events[2].kind == VIDEO_WINDOW_EVENT_GEOMETRY);
   CHECK(events[3].kind == VIDEO_WINDOW_EVENT_SUSPEND);
   CHECK(events[0].screen == 1 && events[0].generation == 11);
   CHECK(events[2].pos == VIDEO_POS_PACK(1, -1));
   CHECK(events[2].dims == VIDEO_SCALE_PACK(100, 50));
   for (i = 0, seen = 0; i < 4; i++)
   {
      if (!(n = video_windows_drain(&a, test_window_at, events, 1)))
         break;
      seen |= 1u << events[0].kind;
      CHECK(events[0].screen != 3);
   }
   CHECK(seen == (VIDEO_WINDOW_EVENT_BIT(RESUME)
            | VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)
            | VIDEO_WINDOW_EVENT_BIT(CLOSE)));
   CHECK(test_windows[3].pending == VIDEO_WINDOW_EVENT_BIT(CLOSE));

   /* A title-bar close is the user's; a failure before it stays one */
   video_window_mark_closed_by_user(&test_windows[2]);
   CHECK(!test_windows[2].user_closed && !test_windows[2].pending);
   test_windows[1].closed      = false;
   test_windows[1].pending     = 0;
   test_natives[1].focused     = true;
   test_natives[1].presentable = true;
   video_window_mark_closed_by_user(&test_windows[1]);
   CHECK(test_windows[1].closed && test_windows[1].user_closed);
   CHECK(test_windows[1].pending == (VIDEO_WINDOW_EVENT_BIT(CLOSE)
            | VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS)));
   CHECK(!test_natives[1].focused && !test_natives[1].presentable);
   n = video_windows_drain(&a, test_window_at, events, 4);
   CHECK(n == 2);
   CHECK(events[0].kind == VIDEO_WINDOW_EVENT_FOCUS_LOSS && !events[0].user);
   CHECK(events[1].kind == VIDEO_WINDOW_EVENT_CLOSE && events[1].user);
   CHECK(events[1].screen == 1 && events[1].generation == 11);

   /* Only the owner's windows go */
   test_destroyed = 0;
   video_windows_sweep(&a, test_window_at, test_window_destroy);
   CHECK(test_destroyed == 6u);
   CHECK(test_window_at(3) != NULL);
}

static video_window_common_t *moved_at_window;
static video_window_common_t *moved_at(unsigned screen)
{
   return screen == 1 ? moved_at_window : NULL;
}

static void test_window_moved(void)
{
   video_window_common_t w;
   video_window_native_t native;
   video_window_event_t ev[4];
   retro_time_t t = 1000;
   retro_time_t s = 1000 + VIDEO_WINDOW_SETTLE_USEC;
   unsigned a     = VIDEO_SCALE_PACK(640, 480);
   memset(&w, 0, sizeof(w));
   memset(&native, 0, sizeof(native));
   w.native              = &native;
   w.owner               = &w;
   w.request.screen      = 1;
   w.request.generation  = 7;
   moved_at_window       = &w;
   /* Not placed yet */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(5, 5), true, a, true, s));
   video_window_placed(&w, VIDEO_POS_PACK(100, 100), a, t);
   /* Where it was put */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(100, 100), true, a, true, s));
   /* The window manager's placing, before it settles, and where it
    * left it */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(120, 90), true, a, true, s - 1));
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(120, 90), true, a, true, s));
   CHECK(!(w.pending & VIDEO_WINDOW_EVENT_BIT(GEOMETRY)));
   /* Maximised, fullscreen or minimised */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(0, 0), true,
         VIDEO_SCALE_PACK(1920, 1050), false, s));
   CHECK(w.save_dims == 0u);
   /* Restored to where it was */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(120, 90), true, a, true, s));
   /* A drag */
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(300, 200), true, a, true, s));
   CHECK(w.save_moved && w.save_pos == VIDEO_POS_PACK(300, 200));
   CHECK(w.save_dims == a);
   CHECK(w.request.settings.pos == VIDEO_POS_PACK(300, 200));
   CHECK(w.request.settings.pos_set && w.request.settings.dims == a);
   CHECK(w.pending & VIDEO_WINDOW_EVENT_BIT(GEOMETRY));
   /* A resize in place before poll keeps the move */
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(300, 200), true,
         VIDEO_SCALE_PACK(700, 500), true, s));
   CHECK(w.save_moved && w.save_dims == VIDEO_SCALE_PACK(700, 500));
   /* poll() hands it over once */
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(ev[0].kind == VIDEO_WINDOW_EVENT_GEOMETRY && ev[0].save_moved);
   CHECK(ev[0].save_pos == VIDEO_POS_PACK(300, 200));
   CHECK(ev[0].save_dims == VIDEO_SCALE_PACK(700, 500));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 0);
   /* A resize alone: no position */
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(300, 200), true,
         VIDEO_SCALE_PACK(800, 600), true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(!ev[0].save_moved && ev[0].save_dims == VIDEO_SCALE_PACK(800, 600));
   /* The rect just saved again: nothing new */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(300, 200), true,
         VIDEO_SCALE_PACK(800, 600), true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 0);
   /* Back where it first was */
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(120, 90), true, a, true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(ev[0].save_moved && ev[0].save_pos == VIDEO_POS_PACK(120, 90));
   CHECK(ev[0].save_dims == a);
   /* Where the compositor places: size only, pos_set left alone */
   w.request.settings.pos_set = false;
   CHECK(video_window_moved(&w, 0, false, VIDEO_SCALE_PACK(900, 600), true, s));
   CHECK(!w.save_moved && !w.request.settings.pos_set);
   video_windows_drain(&w, moved_at, ev, 4);
   /* Another kind carries no bounds */
   w.pending = VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
   ev[0].save_dims = ev[0].save_pos = 1;
   ev[0].save_moved = true;
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(!ev[0].save_moved && !ev[0].save_dims && !ev[0].save_pos);
   /* RetroArch's own move */
   video_window_placed(&w, VIDEO_POS_PACK(40, 40), a, s);
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(40, 40), true, a, true,
         s + VIDEO_WINDOW_SETTLE_USEC));
   /* An older event's time leaves it unsettled as long */
   video_window_unsettled(&w, t);
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(60, 60), true, a, true, s + 1));
   /* Its monitors changed: the OS's move is not saved, nor where it
    * left it */
   video_window_unsettled(&w, s);
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(10, 10), true, a, true, s + 1));
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(10, 10), true, a, true,
         s + VIDEO_WINDOW_SETTLE_USEC));
   /* A closed window saves nothing */
   w.closed = true;
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(20, 20), true, a, true,
         s + VIDEO_WINDOW_SETTLE_USEC));
   CHECK(!(w.pending & VIDEO_WINDOW_EVENT_BIT(GEOMETRY)));
}

static void test_window_moved_back(void)
{
   video_window_common_t w;
   video_window_native_t native;
   video_window_event_t ev[4];
   retro_time_t t = 1000;
   retro_time_t s = 1000 + VIDEO_WINDOW_SETTLE_USEC;
   unsigned a     = VIDEO_SCALE_PACK(640, 480);
   unsigned b     = VIDEO_SCALE_PACK(700, 500);
   memset(&w, 0, sizeof(w));
   memset(&native, 0, sizeof(native));
   w.native              = &native;
   w.owner               = &w;
   w.request.screen      = 1;
   moved_at_window       = &w;
   /* The window manager moves it on while it settles, then back to
    * where RetroArch put it */
   video_window_placed(&w, VIDEO_POS_PACK(100, 100), a, t);
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(120, 90), true, a, true, s - 1));
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(100, 100), true, a, true, s));
   CHECK(!(w.pending & VIDEO_WINDOW_EVENT_BIT(GEOMETRY)));
   /* A move first seen while not normal is a move when it is saved */
   CHECK(!video_window_moved(&w, VIDEO_POS_PACK(500, 400), true, a, false, s));
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(500, 400), true, b, true, s));
   CHECK(w.save_moved && w.save_pos == VIDEO_POS_PACK(500, 400));
   CHECK(w.save_dims == b);
   video_windows_drain(&w, moved_at, ev, 4);
   /* After a save, the user's drag back to where RetroArch put it */
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(100, 100), true, a, true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(ev[0].save_moved && ev[0].save_pos == VIDEO_POS_PACK(100, 100));
   CHECK(ev[0].save_dims == a);

   /* After a resize is saved, a resize back to the first size */
   video_window_placed(&w, VIDEO_POS_PACK(100, 100), a, t);
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(100, 100), true, b, true, s));
   video_windows_drain(&w, moved_at, ev, 4);
   CHECK(video_window_moved(&w, VIDEO_POS_PACK(100, 100), true, a, true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(!ev[0].save_moved && ev[0].save_dims == a);
   /* The same where the compositor places */
   video_window_placed(&w, 0, a, t);
   CHECK(video_window_moved(&w, 0, false, b, true, s));
   video_windows_drain(&w, moved_at, ev, 4);
   CHECK(video_window_moved(&w, 0, false, a, true, s));
   CHECK(video_windows_drain(&w, moved_at, ev, 4) == 1);
   CHECK(!ev[0].save_moved && ev[0].save_dims == a);
}

static void test_window_rect_lost(void)
{
   video_window_rect_t r = { 2000, 100, 300, 200 };
   video_window_rect_t m[2];
   m[0].x = 0;    m[0].y = 0; m[0].w = 1920; m[0].h = 1080;
   m[1].x = 1920; m[1].y = 0; m[1].w = 1920; m[1].h = 1080;
   CHECK(!video_window_rect_lost(&r, m, 2));
   CHECK(video_window_rect_lost(&r, m, 1));
   CHECK(!video_window_rect_lost(&r, m, 0));
}

static bool test_place(int x, int y, int w, int h, bool automatic,
      int ax, int ay, int aw, int ah, int wx, int wy, int ww, int wh)
{
   video_window_rect_t rect, area;
   rect.x = x;
   rect.y = y;
   rect.w = w;
   rect.h = h;
   area.x = ax;
   area.y = ay;
   area.w = aw;
   area.h = ah;
   video_window_place_rect(&rect, &area, automatic);
   if (rect.x == wx && rect.y == wy && rect.w == ww && rect.h == wh)
      return true;
   printf("placed %d,%d %dx%d, wanted %d,%d %dx%d\n",
         rect.x, rect.y, rect.w, rect.h, wx, wy, ww, wh);
   return false;
}

/* Saved bounds on the monitors there are now */
static void test_window_place(void)
{
   video_window_rect_t a, b;
   /* On it: kept */
   CHECK(test_place(100, 100, 320, 240, false, 0, 0, 1280, 720,
            100, 100, 320, 240));
   /* Automatic: centred, whatever the position */
   CHECK(test_place(100, 100, 320, 240, true, 0, 0, 1280, 720,
            480, 240, 320, 240));
   CHECK(test_place(100, 100, 320, 240, true, 1280, 0, 1280, 720,
            1760, 240, 320, 240));
   /* Partly off: moved onto it, each edge */
   CHECK(test_place(-200, -200, 320, 240, false, 0, 0, 1280, 720,
            0, 0, 320, 240));
   CHECK(test_place(1100, 600, 320, 240, false, 0, 0, 1280, 720,
            960, 480, 320, 240));
   /* Not on it at all, or only touching it: centred */
   CHECK(test_place(-30000, -30000, 320, 240, false, 0, 0, 1280, 720,
            480, 240, 320, 240));
   CHECK(test_place(1280, 0, 320, 240, false, 0, 0, 1280, 720,
            480, 240, 320, 240));
   /* An area that does not start at 0, as a work area */
   CHECK(test_place(0, 0, 320, 240, false, 1280, 30, 1280, 690,
            1760, 255, 320, 240));
   CHECK(test_place(2500, 700, 320, 240, false, 1280, 30, 1280, 690,
            2240, 480, 320, 240));
   /* Larger than it: clamped to it */
   CHECK(test_place(100, 100, 2000, 1000, false, 0, 0, 1280, 720,
            0, 0, 1280, 720));
   /* Partly on it as saved, though not once clamped: moved, not
    * centred */
   CHECK(test_place(-1500, 100, 2000, 200, false, 0, 0, 1280, 720,
            0, 100, 1280, 200));

   a.x = 0;
   a.y = 0;
   a.w = 100;
   a.h = 50;
   b   = a;
   CHECK(video_window_rect_overlap(&a, &b) == 5000);
   b.x = 90;
   b.y = -10;
   CHECK(video_window_rect_overlap(&a, &b) == 400);
   b.x = 100;
   CHECK(video_window_rect_overlap(&a, &b) == 0);
   b.x = -30000;
   b.y = -30000;
   CHECK(video_window_rect_overlap(&a, &b) == 0);
}

/* Window @w's screens, in a frame without a swap */
static void frame_screens(video_windows_frame_t *f, unsigned w,
      unsigned screens)
{
   f->window_screens[w] = screens;
   f->window_places[w]  = screens;
}

/* A renderer's windows across frames */
static void test_windows_steps(void)
{
   video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire, create;
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));

   /* Screen 1 on display 2, its window id 1: made */
   frame.display           = 2;
   frame.restore           = 5;
   frame_screens(&frame, 1, 1u << 1);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 2u);
   held.live       = 2u;
   held.display[1] = 2;
   /* Kept while nothing changes */
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   /* Screens 0 and 1 share it: still kept */
   frame_screens(&frame, 1, 3u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   /* Another display: let go of and made again */
   frame.display = 3;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 2u);
   held.display[1] = 3;
   /* No screens: let go of */
   frame_screens(&frame, 1, 0);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 0);
   /* Windows off: every live one let go of */
   held.live = 6u;
   video_windows_steps(&held, NULL, &retire, &create);
   CHECK(retire == 6u && create == 0);
   held.live = 0;

   /* A failure stays out until the retry count moves */
   frame_screens(&frame, 1, 2u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u);
   held.failed |= 2u;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   frame.retry = 6;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u && held.failed == 0);
   /* A close stays out over a retry, until the restore count moves */
   held.closed |= 2u;
   frame.retry = 7;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0 && held.closed == 2u);
   frame.restore = 6;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u && held.closed == 0);
   /* ... or its screen's edit count moves, with no frame between that
    * did not want it; another screen's edit leaves it closed */
   held.closed         = 2u;
   held.closed_edit[1] = frame.settings[1].edit;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0 && held.closed == 2u);
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u && held.closed == 0);
   /* A close in a frame that carries the edit stays */
   held.closed         = 2u;
   held.closed_edit[1] = frame.settings[1].edit;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 0 && held.closed == 2u);
   /* ... or the id has no screens */
   held.failed = 2u;
   held.closed = 2u;
   frame_screens(&frame, 1, 0);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(held.failed == 0 && held.closed == 0 && create == 0);
   /* ... or windows go off */
   held.failed = 2u;
   held.closed = 2u;
   video_windows_steps(&held, NULL, &retire, &create);
   CHECK(held.failed == 0 && held.closed == 0);

   /* A window a screen, as on a desktop: ids 1 and 2 */
   frame.display           = 0;
   frame_screens(&frame, 1, 1u << 1);
   frame_screens(&frame, 2, 1u << 2);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 6u);
   held.live       = 2u;
   held.display[1] = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 4u);
}

/* Desktop: a live window whose monitor, size or screens changed is made
 * again, the others are left */
static void test_windows_steps_follow(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire;
   unsigned create;
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors            = true;
   frame_screens(&frame, 1, 2u);
   frame_screens(&frame, 2, 4u);
   frame.settings[1].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[2].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[1].monitor = 2;
   frame.settings[2].monitor = 2;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 6u);
   held.live = create;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   frame.monitors_present = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(2);
   /* Its target moved with no edit: it stays (Auto does not hop) */
   frame.settings[1].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* The same, with an edit: made again there */
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 2u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* Saved bounds with no edit: left alone */
   frame.settings[2].dims    = VIDEO_SCALE_PACK(640, 480);
   frame.settings[2].pos     = VIDEO_POS_PACK(10, 20);
   frame.settings[2].pos_set = true;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* An edit that changes them: updated in place */
   frame.settings[2].fullscreen = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   /* An edit that changes nothing: recorded, not made again */
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   frame.settings[2].fullscreen = false;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u);
   /* Its monitor went away */
   frame.settings[2].monitor = 2;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1);
   frame.settings[2].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   /* Its named monitor came back as ordinal 3 */
   frame.monitors_present |= VIDEO_WINDOWS_ORDINAL_BIT(3);
   frame.settings[2].monitor = 3;
   frame.window_named        = 4u;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   frame.window_named = 0u;
   /* An id that now shows another screen, as Game Screen 1's spare id
    * can */
   frame_screens(&frame, 2, 1u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   /* A kept window is left */
   frame.window_keep         = 4u;
   frame.settings[2].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u);
   frame.window_keep         = 0u;
   /* Android (no monitors): a changed window is left as it is */
   frame.monitors            = false;
   frame_screens(&frame, 2, 4u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* One taken over from another driver is kept as it is first seen */
   memset(&held, 0, sizeof(held));
   held.live      = 6u;
   frame.monitors = true;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   frame.settings[1].monitor = 2;
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 2u);
}

/* Desktop: an edit that changes only a window's placement goes to
 * update(), for that frame alone */
static void test_windows_steps_update(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire;
   unsigned create;
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors            = true;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(2);
   frame_screens(&frame, 2, 4u);
   frame.settings[2].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[2].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 4u && held.update == 0u);
   held.live = create;
   /* Fullscreen */
   frame.settings[2].fullscreen = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   CHECK(held.made[2].fullscreen);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   /* X/Y */
   frame.settings[2].pos     = VIDEO_POS_PACK(10, 20);
   frame.settings[2].pos_set = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   CHECK(held.made[2].pos == VIDEO_POS_PACK(10, 20));
   /* Size */
   frame.settings[2].dims = VIDEO_SCALE_PACK(640, 480);
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   /* An edit that changes nothing: recorded, neither */
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   CHECK(held.made[2].edit == frame.settings[2].edit);
   /* Monitor: made again */
   frame.settings[2].monitor = 2;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   /* Monitor and fullscreen together: made again */
   frame.settings[2].monitor    = 1;
   frame.settings[2].fullscreen = false;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   /* Mode, or other screens, with a placement edit: made again */
   frame.settings[2].mode       = VIDEO_WINDOW_ATTACHED;
   frame.settings[2].fullscreen = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   frame.settings[2].mode       = VIDEO_WINDOW_SEPARATE;
   video_windows_steps(&held, &frame, &retire, &create);
   frame_screens(&frame, 2, 5u);
   frame.settings[2].fullscreen = false;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   frame_screens(&frame, 2, 4u);
   video_windows_steps(&held, &frame, &retire, &create);
   /* Named or not, changed with a placement edit: made again; alone,
    * recorded */
   frame.settings[2].fullscreen = true;
   frame.window_named           = 4u;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   frame.window_named           = 0u;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   CHECK(!(held.made_named & 4u));
   frame.settings[2].fullscreen = false;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(held.update == 4u);
   /* Saved bounds without an edit: neither */
   video_windows_held_saved(&held, 2, VIDEO_POS_PACK(30, 40),
         VIDEO_SCALE_PACK(320, 240), true);
   frame.settings[2].pos     = VIDEO_POS_PACK(30, 40);
   frame.settings[2].dims    = VIDEO_SCALE_PACK(320, 240);
   frame.settings[2].pos_set = true;
   frame.settings[2].monitor = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   /* A kept window is left */
   frame.window_keep            = 4u;
   frame.settings[2].fullscreen = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && held.update == 0u);
   frame.window_keep            = 0u;
   /* Android (no monitors): neither */
   frame.monitors = false;
   frame.settings[2].pos = VIDEO_POS_PACK(50, 60);
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   frame.monitors = true;
   /* Set for one frame even when the next has no windows */
   frame.settings[2].pos = VIDEO_POS_PACK(70, 80);
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(held.update == 4u);
   video_windows_steps(&held, NULL, &retire, &create);
   CHECK(retire == 4u && held.update == 0u);
}

/* An Auto window's first X or Y row gives it saved bounds, which target
 * no monitor: in place, where it stays a window on no named monitor. To
 * a monitor from none is a new placement. */
static void test_windows_steps_auto_flip(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire;
   unsigned create;
   video_window_settings_t *s = &frame.settings[2];
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors          = true;
   frame.monitors_present  = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(2);
   frame_screens(&frame, 2, 4u);
   s->mode                 = VIDEO_WINDOW_SEPARATE;
   s->monitor              = 2;
   s->dims                 = VIDEO_SCALE_PACK(640, 480);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 4u);
   held.live = create;

   /* The flip: updated, once, and on no monitor from there */
   s->pos     = VIDEO_POS_PACK(10, 0);
   s->pos_set = true;
   s->monitor = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   CHECK(held.made[2].monitor == 0 && held.made[2].pos_set);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   s->pos = VIDEO_POS_PACK(20, 0);
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);

   /* The reverse, Start on X or Y: made again */
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);

   /* And Size to Auto */
   s->pos_set = true;
   s->monitor = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   s->dims    = 0;
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);

   /* The flip going fullscreen, or already fullscreen: made again */
   s->dims = VIDEO_SCALE_PACK(640, 480);
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   s->pos_set    = true;
   s->monitor    = 0;
   s->fullscreen = true;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   s->pos_set = true;
   s->monitor = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);

   /* Leaving fullscreen with it: not yet a window, so made again */
   s->pos_set    = false;
   s->monitor    = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   s->pos_set    = true;
   s->monitor    = 0;
   s->fullscreen = false;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);

   /* Bounds that are not saved ones: made again */
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   s->monitor = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   s->dims    = 0;
   s->pos_set = true;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 4u);
   s->monitor = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);

   /* Made on a named monitor, or named now: made again */
   s->dims            = VIDEO_SCALE_PACK(640, 480);
   s->pos_set         = false;
   s->monitor         = 2;
   frame.window_named = 4u;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   CHECK(held.made_named == 4u);
   frame.window_named = 0u;
   s->pos_set         = true;
   s->monitor         = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   CHECK(held.made_named == 0u);
   frame.window_named = 4u;
   s->pos_set         = true;
   s->monitor         = 0;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u && held.update == 0u);
   frame.window_named = 0u;

   /* The flip with no edit stays sticky, and with nothing else changed
    * it is recorded */
   s->pos_set = false;
   s->monitor = 2;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 4u && create == 4u);
   s->pos_set = true;
   s->monitor = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   CHECK(held.made[2].monitor == 2);
   held.made[2].pos_set = true;
   s->edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   CHECK(held.made[2].monitor == 0);
}

/* A placement edit of a screen with no window reaches its make, with
 * what the edit asked: update() is for a live window only */
static void test_windows_steps_update_not_live(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire;
   unsigned create;
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors            = true;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1);
   frame_screens(&frame, 2, 4u);
   frame.settings[2].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[2].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   held.live = create;
   /* Closed by the user, with the frames still wanting it: as the
    * renderer's attach leaves it, made_known and all */
   held.live           = 0u;
   held.closed         = 4u;
   held.closed_edit[2] = frame.settings[2].edit;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.closed == 4u);
   frame.settings[2].fullscreen = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 4u && held.update == 0u);
   CHECK(held.closed == 0u);
   CHECK(held.made[2].fullscreen);
   CHECK(held.made[2].edit == frame.settings[2].edit);
   held.live = create;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   /* Closed, its screens back in the main window until the edit */
   held.live           = 0u;
   held.closed         = 4u;
   held.closed_edit[2] = frame.settings[2].edit;
   frame_screens(&frame, 2, 0u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.closed == 0u);
   frame_screens(&frame, 2, 4u);
   frame.settings[2].pos     = VIDEO_POS_PACK(10, 20);
   frame.settings[2].pos_set = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 4u && held.update == 0u);
   CHECK(held.made[2].pos == VIDEO_POS_PACK(10, 20));
   held.live = create;
   /* Failed: an edit is a retry, and its make takes the edit */
   held.live   = 0u;
   held.failed = 4u;
   frame.settings[2].dims = VIDEO_SCALE_PACK(640, 480);
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0u);
   CHECK(held.failed == 4u);
   frame.retry++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 4u && held.update == 0u);
   CHECK(held.failed == 0u);
   CHECK(held.made[2].dims == VIDEO_SCALE_PACK(640, 480));
   CHECK(held.made[2].edit == frame.settings[2].edit);
}

/* Desktop: a window's saved bounds come back in the frames as what it
 * was made for, not as an edit */
static void test_windows_held_saved(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire;
   unsigned create;
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors            = true;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(2);
   frame_screens(&frame, 1, 2u);
   frame_screens(&frame, 2, 4u);
   frame.window_named        = 4u;
   frame.settings[1].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[2].mode    = VIDEO_WINDOW_SEPARATE;
   /* Window 1 Auto, on the monitor RetroArch is not on; 2 named */
   frame.settings[1].monitor = 2;
   frame.settings[2].monitor = 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 6u);
   held.live = create;
   /* Window 1 moved; a frame laid out before the take still left */
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(300, 200),
         VIDEO_SCALE_PACK(500, 400), true);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* Then the saved bounds, which target 0 */
   frame.settings[1].pos     = VIDEO_POS_PACK(300, 200);
   frame.settings[1].dims    = VIDEO_SCALE_PACK(500, 400);
   frame.settings[1].pos_set = true;
   frame.settings[1].monitor = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   CHECK(held.made[1].monitor == 0);
   /* An edit that changes nothing still makes nothing again */
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* One that changes something updates it */
   frame.settings[1].fullscreen = true;
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 2u);
   /* Named: moved, and kept on its monitor */
   video_windows_held_saved(&held, 2, VIDEO_POS_PACK(40, 50),
         VIDEO_SCALE_PACK(320, 240), true);
   CHECK(held.made[2].monitor == 1);
   frame.settings[2].pos     = VIDEO_POS_PACK(40, 50);
   frame.settings[2].dims    = VIDEO_SCALE_PACK(320, 240);
   frame.settings[2].pos_set = true;
   frame.settings[2].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* A size alone, with no position set: Auto keeps its monitor */
   memset(&frame.settings[1], 0, sizeof(frame.settings[1]));
   frame.settings[1].mode    = VIDEO_WINDOW_SEPARATE;
   frame.settings[1].monitor = 2;
   frame.settings[1].edit    = held.made[1].edit + 1;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 2u);
   video_windows_held_saved(&held, 1, VIDEO_POS_PACK(7, 7),
         VIDEO_SCALE_PACK(640, 480), false);
   CHECK(held.made[1].monitor == 2);
   CHECK(held.made[1].pos == 0 && !held.made[1].pos_set);
   frame.settings[1].dims = VIDEO_SCALE_PACK(640, 480);
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u);
   /* A size with a position set before: saved bounds, target 0 */
   frame.settings[1].dims    = 0;
   frame.settings[1].pos_set = true;
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 2u);
   video_windows_held_saved(&held, 1, 0, VIDEO_SCALE_PACK(640, 480),
         false);
   CHECK(held.made[1].monitor == 0);
   /* Only for a window made for a known frame */
   video_windows_held_saved(&held, 3, VIDEO_POS_PACK(1, 1),
         VIDEO_SCALE_PACK(10, 10), true);
   CHECK(held.made[3].dims == 0 && !held.made[3].pos_set);
   video_windows_held_saved(&held, 0, VIDEO_POS_PACK(1, 1),
         VIDEO_SCALE_PACK(10, 10), true);
   video_windows_held_saved(&held, RETRO_VIDEO_VIEWS_MAX,
         VIDEO_POS_PACK(1, 1), VIDEO_SCALE_PACK(10, 10), true);
   CHECK(held.made[0].dims == 0);
}

/* A window lives while it shows screens or a UI layer, or is kept */
static void test_windows_steps_ui(void)
{
   video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire, create;
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));
   frame.display = 2;
   frame.window_ui[VIDEO_WINDOWS_PRESENTATION] =
      VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 2u);
   held.live       = 2u;
   held.display[1] = 2;
   frame.window_ui[VIDEO_WINDOWS_PRESENTATION] = 0;
   frame.window_keep = 1u << VIDEO_WINDOWS_PRESENTATION;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   frame.window_keep = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 0);
   /* A keep never makes a window: not one that is down, nor one up
    * on another display */
   held.live         = 0;
   frame.window_keep = 1u << VIDEO_WINDOWS_PRESENTATION;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   held.live       = 2u;
   held.display[1] = 3;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 0);

   /* Taken from the last driver: held while kept, let go when the keep
    * ends, held for screens on its display, made again on another */
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));
   held.live         = 2u;
   held.display[1]   = 2;
   frame.display     = 2;
   frame.restore     = 5;
   frame.window_keep = 1u << VIDEO_WINDOWS_PRESENTATION;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   frame.display     = 0;
   frame.window_keep = 0;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u);
   memset(&held, 0, sizeof(held));
   held.live         = 2u;
   held.display[1]   = 2;
   frame.display     = 2;
   frame_screens(&frame, VIDEO_WINDOWS_PRESENTATION, 2u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   frame.display     = 3;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 2u && create == 2u);
}

static unsigned widgets_asked;
static bool widgets_visible(bool visible)
{
   widgets_asked++;
   return visible;
}

static void test_window_ui_drawn(void)
{
   const unsigned menu  = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   const unsigned notes = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS);
   const char *none     = NULL;
   const char *empty    = "";
   const char *text     = "Saved state";
   /* Nothing away, nothing drawn away */
   CHECK(VIDEO_WINDOW_UI_DRAWN(0u, true, false, text, true, true) == 0);
   /* A closed menu has nothing to draw; a message is not the menu's */
   CHECK(VIDEO_WINDOW_UI_DRAWN(menu, false, false, text, true, true) == 0);
   CHECK(VIDEO_WINDOW_UI_DRAWN(menu, true, false, none, false, false) == menu);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, true, false, none, false, false) == 0);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, empty, false, false) == 0);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, text, false, false) == notes);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, none, true, false) == notes);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, none, false, true) == notes);
   CHECK(VIDEO_WINDOW_UI_DRAWN(menu | notes, true, false, none, false, false)
         == menu);
   CHECK(VIDEO_WINDOW_UI_DRAWN(menu | notes, false, false, none, false, true)
         == notes);
   /* The widgets are asked only when nothing else answered */
   widgets_asked = 0;
   CHECK(VIDEO_WINDOW_UI_DRAWN(menu, true, false, none, false,
            widgets_visible(true)) == menu);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, text, false,
            widgets_visible(true)) == notes);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, none, true,
            widgets_visible(true)) == notes);
   CHECK(widgets_asked == 0);
   CHECK(VIDEO_WINDOW_UI_DRAWN(notes, false, false, none, false,
            widgets_visible(false)) == 0);
   CHECK(widgets_asked == 1);
   /* The overlay while shown, with or beside the others */
   {
      const unsigned ovl = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
      CHECK(VIDEO_WINDOW_UI_DRAWN(ovl, true, false, text, true, true) == 0);
      CHECK(VIDEO_WINDOW_UI_DRAWN(ovl, false, true, none, false, false)
            == ovl);
      CHECK(VIDEO_WINDOW_UI_DRAWN(menu, false, true, none, false, false)
            == 0);
      CHECK(VIDEO_WINDOW_UI_DRAWN(menu | ovl | notes, true, true, text,
               false, false) == (menu | ovl | notes));
   }
}

/* Both: a screen on another display and in the main window too, on the
 * 3DS (RetroArch fixed on its top screen), the Thor and the desktop */
static void test_place_both(void)
{
   video_views_map_t map;
   video_windows_plan_t plan;
   video_window_settings_t ws[RETRO_VIDEO_VIEWS_MAX];
   static char keys[RETRO_VIDEO_VIEWS_MAX][VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   video_window_display_t d[3];
   video_windows_route_t r;
   memset(ws, 0, sizeof(ws));

   /* The 3DS: Game Screen 1 on the bottom screen and the top one */
   place_reset(1, 2);
   place_in.fixed = true;
   place_d[0].refused = false;
   strcpy(place_screen[0], VIDEO_WINDOW_DISPLAY_BOTH);
   place_game(1, false);
   place_at(0);
   CHECK(place_r.both == 1u && place_r.target[0] == 2);
   CHECK(placed(2, 1u, 1u, 0u, 0) && !place_r.logo);
   /* the menu with it stays on the top screen */
   CHECK(place_r.menu == 1);
   mono_map(&map, 1);
   video_windows_plan(&map, ws, true, true, 0, &place_r, &plan);
   CHECK(plan.separate_mask == 1u && plan.main_mask == 1u);
   /* forced back: the main window only */
   video_windows_plan(&map, ws, true, true, 1u, &place_r, &plan);
   CHECK(plan.separate_mask == 0u && plan.main_mask == 1u);
   /* Game Screen 2 Both, the bottom screen off: the main window only */
   place_reset(1, 2);
   place_in.fixed = true;
   place_d[0].refused = false;
   strcpy(place_screen[1], VIDEO_WINDOW_DISPLAY_BOTH);
   place_d[1].on = false;
   place_game(2, false);
   place_at(0);
   CHECK(place_r.target[1] == 1 && placed(0, 0u, 3u, 0u, 0));
   /* and on: there and in the main window */
   place_d[1].on = true;
   place_at(100000);
   CHECK(placed(2, 2u, 3u, 0u, 0));
   mono_map(&map, 2);
   video_windows_plan(&map, ws, true, true, 0, &place_r, &plan);
   CHECK(plan.separate_mask == 2u && plan.main_mask == 3u);

   /* The Thor, RetroArch free to move: Both never takes it there */
   place_reset(1, 3);
   strcpy(place_screen[0], VIDEO_WINDOW_DISPLAY_BOTH);
   place_game(1, false);
   place_at(0);
   place_in.shown = 2;
   place_at(100000);
   CHECK(!place_r.move && !place_host.moving && place_r.own == 1);
   CHECK(place_r.display == 2 && place_r.screens == 1u
      && place_r.main_screens == 1u);
   /* refused there: the main window shows it, RetroArch stays */
   place_d[1].refused = true;
   place_at(200000);
   CHECK(!place_r.move && (place_r.main_screens & 1u));
   /* on the bottom panel with the menu: Both never takes it to the top
    * one */
   place_reset(2, 3);
   strcpy(place_screen[0], VIDEO_WINDOW_DISPLAY_BOTH);
   place_in.menu_follows = VIDEO_MENU_FOLLOWS_SEPARATE;
   strcpy(place_menu, "Screen-2");
   place_game(1, false);
   place_at(0);
   CHECK(!place_r.move && !place_host.moving && place_r.own == 2);
   CHECK(place_r.target[0] == 1 && place_r.main_screens == 1u);

   /* The desktop: a window on Auto's monitor and the main window */
#define BOTH_KEYS ((const char (*)[VIDEO_WINDOW_DISPLAY_NAME_SIZE])keys)
   memset(keys, 0, sizeof(keys));
   monitor_display(&d[0], 1, "DP-1", true);
   monitor_display(&d[1], 2, "HDMI-A-1", false);
   strcpy(keys[0], VIDEO_WINDOW_DISPLAY_BOTH);
   strcpy(keys[1], VIDEO_WINDOW_DISPLAY_MAIN);
   video_windows_resolve(d, 2, BOTH_KEYS, ws, &r);
   CHECK(r.both == 1u && (r.screens & 1u) && r.main_screens == 3u
      && r.target[0] == 2);
   video_windows_plan(&map, ws, true, true, 0, &r, &plan);
   CHECK(plan.separate_mask == 1u && plan.main_mask == 3u);
   CHECK(video_windows_display_own(d, 2, VIDEO_WINDOW_DISPLAY_BOTH, 0));
   /* No list: the settings say Both */
   ws[1].mode = VIDEO_WINDOW_SEPARATE;
   ws[1].both = true;
   video_windows_plan(&map, ws, true, true, 0, NULL, &plan);
   CHECK(plan.separate_mask == 2u && plan.main_mask == 3u);
#undef BOTH_KEYS
}

/* A screen without views goes in no window, whatever its mode. */
static void test_plan_viewless(void)
{
   struct retro_video_view v[2];
   struct retro_video_screen scr[3];
   struct retro_video_views in;
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   unsigned mode;
   memset(v, 0, sizeof(v));
   memset(scr, 0, sizeof(scr));
   memset(&in, 0, sizeof(in));
   memset(screens, 0, sizeof(screens));
   /* Views on screens 0 and 2; screen 1 ABSENT with none */
   v[0].width     = v[0].height = 100;
   v[1]           = v[0];
   v[1].y         = 100;
   v[1].screen    = 2;
   scr[1].state   = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   in.views       = v;
   in.num_views   = 2;
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens     = scr;
   in.num_screens = 3;
   CHECK(video_views_validate_map(&in, &map, NULL));
   CHECK(map.num_screens == 3 && map.viewless == 0x2u);
   for (mode = VIDEO_WINDOW_ATTACHED; mode <= VIDEO_WINDOW_HIDDEN; mode++)
   {
      screens[1].mode = mode;
      video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
      CHECK(!((plan.main_mask | plan.separate_mask | plan.hidden_mask) & 0x2u));
      CHECK(plan.main_mask == 5u);
   }
}

/* A left-out screen is hidden, screen 0 too. */
static void test_plan_left_out(void)
{
   struct retro_video_view v[2];
   struct retro_video_views in;
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   memset(v, 0, sizeof(v));
   memset(&in, 0, sizeof(in));
   memset(screens, 0, sizeof(screens));
   v[0].width      = v[0].height = 100;
   v[1]            = v[0];
   v[1].y          = 100;
   v[1].screen     = 1;
   in.views        = v;
   in.num_views    = 2;
   CHECK(video_views_validate_map(&in, &map, NULL));
   CHECK(map.num_screens == 2);
   screens[1].mode = VIDEO_WINDOW_SEPARATE;
   map.left_out    = 0x3u;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.hidden_mask == 0x3u);
   CHECK(plan.main_mask == 0u && plan.separate_mask == 0u);
   map.left_out    = 0x2u;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0x1u && plan.hidden_mask == 0x2u);
   CHECK(plan.separate_mask == 0u);
}

/* @num_screens screens of a view each, screen 1 Separate */
static void plan_inset_map(video_views_map_t *map,
      video_window_settings_t *screens, unsigned num_screens)
{
   struct retro_video_view v[3];
   struct retro_video_views in;
   unsigned i;
   memset(v, 0, sizeof(v));
   memset(&in, 0, sizeof(in));
   memset(screens, 0, RETRO_VIDEO_VIEWS_MAX * sizeof(*screens));
   for (i = 0; i < num_screens; i++)
   {
      v[i].y      = i * 100;
      v[i].width  = v[i].height = 100;
      v[i].screen = i;
   }
   in.views     = v;
   in.num_views = num_screens;
   CHECK(video_views_validate_map(&in, map, NULL));
   CHECK(map->num_screens == num_screens);
   screens[1].mode = VIDEO_WINDOW_SEPARATE;
}

/* An inset goes in no mask, and screen 0 stays in the main window only
 * while it is a root */
static void test_plan_inset(void)
{
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   plan_inset_map(&map, screens, 2);
   map.over = 0x2u;
   map.base = 0u;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.separate_mask == 0u && plan.main_mask == 0x1u);
   CHECK(plan.hidden_mask == 0u);
   map.over = 0x1u;
   map.base = 1u;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.separate_mask == 0x2u && plan.main_mask == 0u);
   CHECK(plan.hidden_mask == 0u);
}

/* A window forced back to the main window takes its base's inset in
 * with it, and out again */
static void test_plan_inset_forced_attached(void)
{
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   plan_inset_map(&map, screens, 3);
   /* As routed: with its base's value */
   screens[2].mode = VIDEO_WINDOW_SEPARATE;
   map.over        = 0x4u;
   map.base        = 1u << 8;
   video_windows_plan(&map, screens, true, true, 0x2u, NULL, &plan);
   CHECK(plan.main_mask == 0x3u && plan.separate_mask == 0u);
   CHECK(video_views_with_insets(&map, plan.main_mask) == 0x7u);
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0x1u && plan.separate_mask == 0x2u);
   CHECK(video_views_with_insets(&map, plan.main_mask) == 0x1u);
   CHECK(video_views_with_insets(&map, plan.separate_mask) == 0x6u);
}

/* An inset joining a window keeps it: it was made for its roots */
static void test_windows_steps_inset(void)
{
   video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire, create;
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));
   frame.monitors          = true;
   frame.core.num_screens  = 3;
   frame.core.over         = 0x4u;
   frame.core.base         = 1u << 8;
   frame_screens(&frame, 1, 0x6u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0x2u);
   CHECK(held.made_screens[1] == 0x2u);
   held.live               = 0x2u;
   /* ... and leaving it */
   frame.core.over         = 0;
   frame_screens(&frame, 1, 0x2u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0 && create == 0);
   /* Another root is another window */
   frame_screens(&frame, 1, 0x6u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0x2u);
}

/* An image screen gets a window like one with views, and goes with its
 * base as an inset */
static void test_plan_image_screen(void)
{
   static uint32_t pixels[48 * 32];
   struct retro_video_view v[2];
   struct retro_video_screen scr[3];
   struct retro_video_screen_image image;
   struct retro_video_views in;
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   memset(v, 0, sizeof(v));
   memset(scr, 0, sizeof(scr));
   memset(&image, 0, sizeof(image));
   memset(&in, 0, sizeof(in));
   memset(screens, 0, sizeof(screens));
   /* "dsi": two stacked screens and a 48x32 picture as screen 2 */
   v[0].width      = 256;
   v[0].height     = 192;
   v[1]            = v[0];
   v[1].y          = 192;
   v[1].screen     = 1;
   image.data      = pixels;
   image.width     = 48;
   image.height    = 32;
   image.pitch     = 48 * sizeof(uint32_t);
   image.format    = RETRO_PIXEL_FORMAT_XRGB8888;
   image.serial    = 1;
   scr[2].image    = &image;
   in.views        = v;
   in.num_views    = 2;
   in.flags        = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens      = scr;
   in.num_screens  = 3;
   CHECK(video_views_validate_map(&in, &map, NULL));
   CHECK(map.num_screens == 3 && map.image == 0x4u);
   screens[2].mode = VIDEO_WINDOW_SEPARATE;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.separate_mask == 0x4u && plan.main_mask == 0x3u);
   CHECK(video_views_with_insets(&map, plan.separate_mask) == 0x4u);
   map.left_out    = 0x4u;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.hidden_mask & 0x4u);
   CHECK(!((plan.main_mask | plan.separate_mask) & 0x4u));
   map.left_out    = 0;
   map.over        = 0x4u;
   map.base        = 0;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(!((plan.main_mask | plan.separate_mask | plan.hidden_mask) & 0x4u));
   CHECK(video_views_with_insets(&map, plan.main_mask) == 0x7u);
}

/* A map with only image screens is planned too */
static void test_plan_image_alone(void)
{
   video_views_map_t map;
   video_window_settings_t screens[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   memset(&map, 0, sizeof(map));
   memset(screens, 0, sizeof(screens));
   map.num_screens = 2;
   map.image       = 0x3u;
   screens[1].mode = VIDEO_WINDOW_SEPARATE;
   video_windows_plan(&map, screens, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0x1u && plan.separate_mask == 0x2u);
   CHECK(plan.hidden_mask == 0u);
}

/* A stack routes by its root alone: no independent layer windows, no
 * duplicate main-window art, stack aspect and pointer hits across
 * resize, retained bezel rect update, root hide, and close/reopen. */
static void test_stack_window_route(void)
{
   static uint32_t art[4];
   const uint32_t oob = VIDEO_POS_PACK(-0x8000, -0x8000);
   struct retro_video_view v[3];
   struct retro_video_screen scr[6];
   struct retro_video_screen_image img[3];
   struct retro_video_views in;
   video_views_map_t map;
   video_views_screens_t vscr;
   video_window_settings_t ws[RETRO_VIDEO_VIEWS_MAX];
   video_windows_plan_t plan;
   video_views_layout_params_t lp;
   video_views_layout_t main_l, win_l, win_l2, win_l3;
   video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire, create, i, root_idx;
   uint32_t pt = 0;

   memset(v, 0, sizeof(v));
   memset(scr, 0, sizeof(scr));
   memset(img, 0, sizeof(img));
   memset(&in, 0, sizeof(in));
   memset(ws, 0, sizeof(ws));
   /* Screen 0: main root; Screen 1: separate stack root; Screen 2:
    * independent separate root; Screens 3-5: layers of Screen 1
    * (left/right bezels extending [-0.25, 1.25], plus an absent layer). */
   for (i = 0; i < 3; i++)
   {
      v[i].y      = i * 192;
      v[i].width  = 256;
      v[i].height = 192;
      v[i].screen = i;
   }
   for (i = 0; i < 3; i++)
   {
      img[i].data   = art;
      img[i].width  = 2;
      img[i].height = 2;
      img[i].pitch  = 8;
      img[i].format = RETRO_PIXEL_FORMAT_XRGB8888;
      img[i].serial = 1;
   }
   scr[3].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[3].base   = 1;
   scr[3].blend  = RETRO_VIDEO_SCREEN_BLEND_NONE;
   scr[3].z      = 0;
   scr[3].x      = -0.25f;
   scr[3].y      = 0.0f;
   scr[3].width  = 0.25f;
   scr[3].height = 1.0f;
   scr[3].image  = &img[0];

   scr[4].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[4].base   = 1;
   scr[4].blend  = RETRO_VIDEO_SCREEN_BLEND_NONE;
   scr[4].z      = 1;
   scr[4].x      = 1.0f;
   scr[4].y      = 0.0f;
   scr[4].width  = 0.25f;
   scr[4].height = 1.0f;
   scr[4].image  = &img[1];

   scr[5].show   = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr[5].base   = 1;
   scr[5].blend  = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   scr[5].state  = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   scr[5].z      = 2;
   scr[5].x      = 0.0f;
   scr[5].y      = 0.0f;
   scr[5].width  = 0.0f;
   scr[5].height = 0.0f;

   in.views       = v;
   in.num_views   = 3;
   in.flags       = RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in.screens     = scr;
   in.num_screens = 6;
   CHECK(video_views_validate_map(&in, &map, &vscr));
   video_views_stack_resolve(&map, &vscr, VIDEO_VIEWS_CAP_BLENDS);

   /* Default desktop-like modes: screens >= 1 separate. Layers must never
    * get independent windows or appear in main/hidden masks; unrelated
    * root 2 keeps its own routing. */
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      ws[i].mode = VIDEO_WINDOW_SEPARATE;
   video_windows_plan(&map, ws, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0x1u);
   CHECK(plan.separate_mask == 0x6u);
   CHECK(plan.hidden_mask == 0u);
   /* Drawn member expansion pulls layers in for their root only. */
   CHECK(video_views_stack_members(&map, 0x2u) == 0x1au);
   CHECK(video_views_stack_members(&map, 0x1u) == 0x1u);
   CHECK(video_views_stack_members(&map, 0x8u) == 0u);

   /* Main window shows only root 0, never root 1's art. */
   memset(&lp, 0, sizeof(lp));
   lp.map             = &map;
   lp.dims            = VIDEO_SCALE_PACK(1600, 960);
   lp.exclude_screens = (plan.separate_mask & ~plan.main_mask)
      | plan.hidden_mask;
   video_views_layout(&lp, &main_l);
   CHECK(main_l.num_placements == 1);
   CHECK(main_l.placements[0].view == 0);
   CHECK(!(main_l.placements[0].flags & VIDEO_VIEWS_PLACEMENT_LAYER));

   /* Screen 1's window at 1600x960: 2:1 stack fills 1600x800 at y=80..880,
    * root at x=267..1333, bezels at x=0..267 and x=1333..1600. */
   lp.exclude_screens = ~0x2u;
   video_views_layout(&lp, &win_l);
   CHECK(win_l.num_placements == 3);
   root_idx = 0;
   CHECK(win_l.placements[root_idx].view == 1);
   CHECK((win_l.placements[root_idx].flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT) != 0);
   CHECK(VIDEO_POS_Y(win_l.placements[root_idx].dst.pos) == 80);
   CHECK(VIDEO_SCALE_H(win_l.placements[root_idx].dst.dims) == 800);
   CHECK(VIDEO_POS_X(win_l.placements[root_idx].dst.pos) >= 266
         && VIDEO_POS_X(win_l.placements[root_idx].dst.pos) <= 268);
   CHECK(VIDEO_SCALE_W(win_l.placements[root_idx].dst.dims) >= 1066
         && VIDEO_SCALE_W(win_l.placements[root_idx].dst.dims) <= 1068);
   /* Pointer inside game hits Screen 1's packed band (y=192..384 of 576);
    * pointer on left bezel or letterbox is off-screen. */
   CHECK(video_views_map_point(&win_l, &map, VIDEO_SCALE_PACK(256, 576),
            800, 480, true, &pt));
   CHECK(VIDEO_POS_X(pt) > -300 && VIDEO_POS_X(pt) < 300);
   CHECK(VIDEO_POS_Y(pt) > -300 && VIDEO_POS_Y(pt) < 300);
   CHECK(video_views_map_point(&win_l, &map, VIDEO_SCALE_PACK(256, 576),
            130, 480, true, &pt));
   CHECK(pt == oob);
   CHECK(video_views_map_point(&win_l, &map, VIDEO_SCALE_PACK(256, 576),
            800, 20, true, &pt));
   CHECK(pt == oob);

   /* Resize window to 1200x400: 2:1 stack pillarboxed at x=200..1000,
    * root at x=333..867, y=0..400. */
   lp.dims = VIDEO_SCALE_PACK(1200, 400);
   video_views_layout(&lp, &win_l2);
   CHECK(win_l2.num_placements == 3);
   CHECK(VIDEO_POS_Y(win_l2.placements[0].dst.pos) == 0);
   CHECK(VIDEO_SCALE_H(win_l2.placements[0].dst.dims) == 400);
   CHECK(VIDEO_POS_X(win_l2.placements[0].dst.pos) >= 332
         && VIDEO_POS_X(win_l2.placements[0].dst.pos) <= 334);
   CHECK(video_views_map_point(&win_l2, &map, VIDEO_SCALE_PACK(256, 576),
            600, 200, true, &pt));
   CHECK(VIDEO_POS_X(pt) > -300 && VIDEO_POS_X(pt) < 300);
   CHECK(VIDEO_POS_Y(pt) > -300 && VIDEO_POS_Y(pt) < 300);
   CHECK(video_views_map_point(&win_l2, &map, VIDEO_SCALE_PACK(256, 576),
            260, 200, true, &pt));
   CHECK(pt == oob);

   /* Change only retained right bezel rect (x=1, w=1.0 -> total width 2.25,
    * aspect 3:1): at 1200x400 it fills full width, shifting root left. */
   map.stack.layers[4].width = 1.0f;
   video_views_layout(&lp, &win_l3);
   CHECK(!video_views_layout_same(&win_l2, &win_l3));
   CHECK(VIDEO_POS_X(win_l3.placements[0].dst.pos)
         < VIDEO_POS_X(win_l2.placements[0].dst.pos));
   /* Old right-bezel/root center x=600 is now right of center in root. */
   CHECK(video_views_map_point(&win_l3, &map, VIDEO_SCALE_PACK(256, 576),
            400, 200, true, &pt));
   CHECK(VIDEO_POS_X(pt) > -500 && VIDEO_POS_X(pt) < 500);
   CHECK(video_views_map_point(&win_l3, &map, VIDEO_SCALE_PACK(256, 576),
            800, 200, true, &pt));
   CHECK(pt == oob);

   /* Hide root 1: no window for root 1 or any of its layers. */
   ws[1].mode = VIDEO_WINDOW_HIDDEN;
   video_windows_plan(&map, ws, true, true, 0, NULL, &plan);
   CHECK(plan.main_mask == 0x1u && plan.separate_mask == 0x4u
         && plan.hidden_mask == 0x2u);
   ws[1].mode = VIDEO_WINDOW_SEPARATE;

   /* Close window 1 (forced_attached): root 1 and its stack return to main;
    * reopen restores separate routing without remaking unrelated window 2. */
   video_windows_plan(&map, ws, true, true, 0x2u, NULL, &plan);
   CHECK(plan.main_mask == 0x3u && plan.separate_mask == 0x4u);
   memset(&frame, 0, sizeof(frame));
   memset(&held, 0, sizeof(held));
   frame.monitors          = true;
   frame.core              = map;
   frame_screens(&frame, 1, 0x2u);
   frame_screens(&frame, 2, 0x4u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0x6u);
   held.live               = 0x6u;
   /* Closing window 1 retires only window 1; reopening creates only 1. */
   frame_screens(&frame, 1, 0u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0x2u && create == 0u);
   held.live              &= ~retire;
   frame_screens(&frame, 1, 0x2u);
   frame.restore++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0x2u);
}

/* @f with @count screens, each but 0 in a window on a monitor of its
 * own */
static void swap_init(video_windows_frame_t *f, unsigned count)
{
   unsigned s;
   memset(f, 0, sizeof(*f));
   mono_map(&f->core, count);
   f->monitors = true;
   for (s = 0; s < count; s++)
   {
      f->settings[s].mode    = s ? VIDEO_WINDOW_SEPARATE
         : VIDEO_WINDOW_ATTACHED;
      f->settings[s].monitor = s ? s + 1 : 0;
      f->monitors_present   |= VIDEO_WINDOWS_ORDINAL_BIT(s + 1);
   }
}

/* @f's windows from its map and settings as the frontend fills them,
 * all in one on a display's Presentation, then @swap */
static void swap_frame(video_windows_frame_t *f,
      const video_views_screens_t *screens, bool swap)
{
   unsigned w;
   video_views_places(&f->core, screens, VIDEO_SCREEN_LAYOUT_VERTICAL,
         swap, 0);
   video_windows_plan(&f->core, f->settings, true, true, 0, NULL,
         &f->plan);
   memset(f->window_screens, 0, sizeof(f->window_screens));
   if (f->display)
      f->window_screens[VIDEO_WINDOWS_PRESENTATION] =
         video_views_with_insets(&f->core, f->plan.separate_mask);
   else
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (f->plan.separate_mask & (1u << w))
            f->window_screens[w] =
               video_views_with_insets(&f->core, 1u << w);
   video_windows_swap(f);
}

/* video_windows_steps(), and its windows made and let go of */
static void swap_steps(video_windows_held_t *held,
      const video_windows_frame_t *f, unsigned *retire, unsigned *create)
{
   unsigned w;
   video_windows_steps(held, f, retire, create);
   held->live = (held->live & ~*retire) | *create;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (*create & (1u << w))
         held->display[w] = f->display;
}

/* Whether @f's windows, made before a swap and then during one, stay
 * as it comes and goes. Leaves @f swapped. */
static bool swap_keeps(video_windows_frame_t *f,
      const video_views_screens_t *screens)
{
   unsigned i, retire, create;
   video_windows_held_t held;
   bool keeps = true;
   memset(&held, 0, sizeof(held));
   for (i = 0; i < 6; i++)
   {
      /* Off, on, off; then on, off, on */
      if (i == 3)
         memset(&held, 0, sizeof(held));
      swap_frame(f, screens, (i & 1) != 0);
      swap_steps(&held, f, &retire, &create);
      if (     retire || held.update
            || create != ((i % 3) ? 0u : video_windows_wanted(f)))
         keeps = false;
   }
   return keeps;
}

#define CHECK_PLAN(main_m, separate_m, hidden_m) \
   CHECK(   frame.plan.main_mask     == (main_m) \
         && frame.plan.separate_mask == (separate_m) \
         && frame.plan.hidden_mask   == (hidden_m))
#define CHECK_WINDOW(w, shown, places) \
   CHECK(   frame.window_screens[w] == (shown) \
         && frame.window_places[w]  == (places))

/* A swap trades what the windows show and nothing else */
static void test_swap_plan(void)
{
   static video_windows_frame_t frame;
   static video_views_screens_t screens;
   video_windows_held_t held;
   unsigned retire, create;

   /* Screen 0 in the main window, 1 in window 1 */
   swap_init(&frame, 2);
   swap_frame(&frame, NULL, false);
   CHECK_PLAN(0x1u, 0x2u, 0u);
   CHECK_WINDOW(1, 0x2u, 0x2u);
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0x1u, 0u);
   CHECK_WINDOW(1, 0x1u, 0x2u);

   /* Screen 1 on Both: the main window shows the two either way */
   frame.settings[1].both = true;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x3u, 0x1u, 0u);
   CHECK_WINDOW(1, 0x1u, 0x2u);

   /* Screen 1 Hidden: its partner is instead */
   swap_init(&frame, 2);
   frame.settings[1].mode = VIDEO_WINDOW_HIDDEN;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0u, 0x1u);
   CHECK_WINDOW(1, 0u, 0u);

   /* An inset over screen 1 goes to the main window with it */
   swap_init(&frame, 3);
   frame.core.over = 0x4u;
   frame.core.base = 1u << 8;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0x1u, 0u);
   CHECK_WINDOW(1, 0x1u, 0x6u);
   CHECK(video_views_with_insets(&frame.core, frame.plan.main_mask) == 0x6u);
   /* ... and one over screen 0 comes to window 1 */
   frame.core.base = 0u;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0x1u, 0u);
   CHECK_WINDOW(1, 0x5u, 0x2u);
   /* ... and one over a screen not traded stays */
   swap_init(&frame, 4);
   frame.core.over = 0x8u;
   frame.core.base = 2u << 12;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0x5u, 0u);
   CHECK_WINDOW(1, 0x1u, 0x2u);
   CHECK_WINDOW(2, 0xcu, 0xcu);

   /* Screens 1 and 2 on a display's one window */
   swap_init(&frame, 3);
   frame.monitors = false;
   frame.display  = 2;
   CHECK(swap_keeps(&frame, NULL));
   CHECK_PLAN(0x2u, 0x5u, 0u);
   CHECK_WINDOW(1, 0x5u, 0x6u);

   /* A core's pair of screens 1 and 2, both there: the same two */
   screens.count                = 3;
   screens.screens[1].swap_with = 3;
   CHECK(swap_keeps(&frame, &screens));
   CHECK_PLAN(0x1u, 0x6u, 0u);
   CHECK_WINDOW(1, 0x6u, 0x6u);
   /* ... with a window each */
   swap_init(&frame, 3);
   CHECK(swap_keeps(&frame, &screens));
   CHECK_PLAN(0x1u, 0x6u, 0u);
   CHECK_WINDOW(1, 0x4u, 0x2u);
   CHECK_WINDOW(2, 0x2u, 0x4u);
   /* ... with screen 2 Hidden: window 1 shows it, and 1 is hidden */
   frame.settings[2].mode = VIDEO_WINDOW_HIDDEN;
   CHECK(swap_keeps(&frame, &screens));
   CHECK_PLAN(0x1u, 0x4u, 0x2u);
   CHECK_WINDOW(1, 0x4u, 0x2u);
   CHECK_WINDOW(2, 0u, 0u);
   /* ... and with screen 1 on Both, 2 in the main window */
   frame.settings[2].mode = VIDEO_WINDOW_ATTACHED;
   frame.settings[1].both = true;
   CHECK(swap_keeps(&frame, &screens));
   CHECK_PLAN(0x7u, 0x4u, 0u);
   CHECK_WINDOW(1, 0x4u, 0x2u);

   /* A Display setting changed in the swap's frame: its own window
    * follows it, the partner's stays */
   memset(&held, 0, sizeof(held));
   swap_init(&frame, 3);
   swap_frame(&frame, &screens, false);
   swap_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0x6u);
   frame.settings[1].monitor = 1;
   frame.settings[1].edit++;
   swap_frame(&frame, &screens, true);
   swap_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0x2u && create == 0x2u && !held.update);
   frame.settings[1].mode = VIDEO_WINDOW_ATTACHED;
   frame.settings[1].edit++;
   swap_frame(&frame, &screens, false);
   swap_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0x2u && create == 0u && !held.update);
   frame.settings[1].mode = VIDEO_WINDOW_SEPARATE;
   frame.settings[1].edit++;
   swap_frame(&frame, &screens, true);
   CHECK_WINDOW(1, 0x4u, 0x2u);
   swap_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0x2u && !held.update);
   /* A size: updated in place */
   frame.settings[2].dims = VIDEO_SCALE_PACK(640, 480);
   frame.settings[2].edit++;
   swap_frame(&frame, &screens, false);
   swap_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == 0u && held.update == 0x4u);
}

/* Mapping-suppressed redraw (frame == NULL): retires live windows,
 * returns the screens of generation-valid user closes, and blocks an
 * in-flight reopen until an applicable screen edit or restore. */
static void test_windows_close_held(void)
{
   static video_windows_frame_t frame;
   video_windows_held_t held;
   unsigned retire, create, screens;

   /* Taken window with no applied frame yet: retires with no close */
   memset(&held, 0, sizeof(held));
   held.live = 2u;
   screens   = video_windows_close_held(&held, 2u, true, &retire);
   CHECK(screens == 0u && retire == 2u && held.closed_screens == 0u);

   /* Desktop secondary on window 1 and spare window 2 for screen 0 */
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.monitors         = true;
   frame.restore          = 4;
   frame.settings[0].mode = VIDEO_WINDOW_SEPARATE;
   frame.settings[0].edit = 8;
   frame.settings[1].mode = VIDEO_WINDOW_SEPARATE;
   frame.settings[1].edit = 3;
   frame.settings[2]      = frame.settings[0];
   frame_screens(&frame, 1, 1u << 1);
   frame_screens(&frame, 2, 1u << 0);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 6u);
   held.live = create;

   /* User closes window 1 during f == NULL; window 2 only retires, and a
    * consecutive suppressed NULL pass keeps closed_screens latched */
   screens = video_windows_close_held(&held, 1u << 1, true, &retire);
   CHECK(screens == (1u << 1) && retire == 6u);
   CHECK(held.restore == 4 && held.edit[0] == 8
         && held.closed_screen_edit[1] == 3);
   held.live = 0u;
   CHECK(video_windows_close_held(&held, 0u, true, &retire) == 0u);
   CHECK(held.closed_screens == (1u << 1));

   /* In-flight frame on new mapping reopens window 2, not closed window 1 */
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && create == (1u << 2));
   held.live = create;

   /* Editing screen 0 does not reopen screen 1; editing screen 1 does */
   frame.settings[0].edit++;
   frame.settings[2] = frame.settings[0];
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 0u);
   frame.settings[1].edit++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == (1u << 1));
   held.live |= create;

   /* Spare window 2 closed during f == NULL reports screen 0, and blocks
    * a pre-fold frame that assigns screen 0 to spare window 3 */
   screens = video_windows_close_held(&held, 1u << 2, true, &retire);
   CHECK(screens == (1u << 0) && retire == 6u);
   held.live = 0u;
   frame_screens(&frame, 2, 0);
   frame.settings[3] = frame.settings[0];
   frame_screens(&frame, 3, 1u << 0);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == (1u << 1));
   frame.restore++;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == ((1u << 1) | (1u << 3)));

   /* Editing a closed screen while temporarily absent from window_places
    * (with UI keeping the window wanted) clears its held close so returning
    * to window_places needs no second edit; an unedited intermediate UI
    * frame preserves the frozen close-time edit snapshot. */
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.display          = 2;
   frame.restore          = 1;
   frame.settings[1].edit = 3;
   frame_screens(&frame, 1, 1u << 1);
   video_windows_steps(&held, &frame, &retire, &create);
   held.live = create;
   screens   = video_windows_close_held(&held, 1u << 1, true, &retire);
   CHECK(screens == (1u << 1) && retire == 2u);
   held.live = 0u;
   frame_screens(&frame, 1, 0);
   frame.window_ui[1] = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u);
   held.live       = create;
   held.display[1] = 2;
   frame.settings[1].edit = 4;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u);
   frame.window_ui[1] = 0;
   frame_screens(&frame, 1, 1u << 1);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(retire == 0u && (held.live & 2u));

   /* Multi-screen Presentation: editing either placed screen or routing
    * a different screen clears the held close; windows-off NULL step clears */
   memset(&held, 0, sizeof(held));
   memset(&frame, 0, sizeof(frame));
   frame.display          = 2;
   frame.restore          = 2;
   frame.settings[0].edit = 5;
   frame.settings[2].edit = 6;
   frame_screens(&frame, 1, (1u << 0) | (1u << 2));
   video_windows_steps(&held, &frame, &retire, &create);
   held.live = create;
   screens   = video_windows_close_held(&held, 1u << 1, true, &retire);
   CHECK(screens == ((1u << 0) | (1u << 2)) && retire == 2u);
   held.live = 0u;
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 0u);
   frame_screens(&frame, 1, 1u << 1);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u);
   held.live = create;
   screens   = video_windows_close_held(&held, 1u << 1, true, &retire);
   CHECK(screens == (1u << 1)
         && held.closed_screens == ((1u << 0) | (1u << 1) | (1u << 2)));
   held.live = 0u;
   CHECK(video_windows_close_held(&held, 0u, false, &retire) == 0u);
   CHECK(held.closed_screens == 0u);
   video_windows_steps(&held, &frame, &retire, &create);
   CHECK(create == 2u);
}

int main(void)
{
   test_windows_policy();
   test_windows_attached();
   test_resolve();
   test_spare_window();
   test_title_screen();
   test_title();
   test_display_own();
   test_display_key();
   test_display_key_unnamed();
   test_display_key_named();
   test_key_slot();
   test_display_record();
   test_overlay_window();
   test_display_default();
   test_place_where();
   test_place_both();
   test_place_external();
   test_place_moves();
   test_place_overlay();
   test_place_kept();
   test_place_no_ordinal();
   test_place_reason();
   test_place_default_refused();
   test_place_monitor_two_screen();
   test_place_monitor_swap();
   test_place_monitor_old_android();
   test_place_monitor_one_screen();
   test_place_monitor_plug_two_screen();
   test_place_monitor_plug_one_screen();
   test_place_monitor_plug_menu();
   test_place_monitor_unplug_own();
   test_place_monitor_unplug_two_screen();
   test_place_list_held();
   test_place_inset();
   test_blank_wanted();
   test_blank_ids();
   test_blank_state();
   test_selected_layout();
   test_second_output_touch();
   test_window_events();
   test_window_moved();
   test_window_moved_back();
   test_window_rect_lost();
   test_window_place();
   test_windows_steps();
   test_windows_steps_follow();
   test_windows_steps_update();
   test_windows_steps_auto_flip();
   test_windows_steps_update_not_live();
   test_windows_held_saved();
   test_windows_steps_ui();
   test_window_ui_drawn();
   test_plan_viewless();
   test_plan_left_out();
   test_plan_inset();
   test_plan_inset_forced_attached();
   test_windows_steps_inset();
   test_plan_image_screen();
   test_plan_image_alone();
   test_stack_window_route();
   test_swap_plan();
   test_windows_close_held();
   if (failures)
      return 1;
   puts("video_windows: ok");
   return 0;
}
