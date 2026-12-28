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

#include <retro_miscellaneous.h>

#include "video_defines.h"
#include "video_windows.h"

void video_windows_plan(const video_views_map_t *map,
      const video_window_settings_t *settings, bool enabled,
      bool supported, unsigned forced_attached,
      const video_windows_route_t *route, video_windows_plan_t *out)
{
   unsigned s;
   memset(out, 0, sizeof(*out));
   if (!map || !(map->num_views || map->image))
      return;
   for (s = 0; s < map->num_screens && s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      unsigned bit  = 1u << s;
      unsigned mode = settings ? settings[s].mode : VIDEO_WINDOW_ATTACHED;
      bool separate = route ? (route->screens & bit) != 0
         : mode == VIDEO_WINDOW_SEPARATE;
      if ((map->viewless | map->layer) & bit)
         continue;
      if (map->left_out & bit)
         out->hidden_mask |= bit;
      /* An inset goes with its base */
      else if (map->over & bit)
         continue;
      else if (!enabled || (!route && !s))
         out->main_mask |= bit;
      else if (mode == VIDEO_WINDOW_HIDDEN)
         out->hidden_mask |= bit;
      else if (separate && supported && !(forced_attached & bit))
      {
         out->separate_mask |= bit;
         /* Both: in the main window too */
         if (route ? (route->main_screens & bit) != 0
               : (settings && settings[s].both))
            out->main_mask |= bit;
      }
      else
         out->main_mask |= bit;
   }
}

void video_windows_swap(video_windows_frame_t *f)
{
   unsigned w;
   memcpy(f->window_places, f->window_screens, sizeof(f->window_places));
   if (!f->core.swap)
      return;
   f->plan.main_mask     = video_views_swapped(&f->core, f->plan.main_mask);
   f->plan.separate_mask = video_views_swapped(&f->core,
         f->plan.separate_mask);
   f->plan.hidden_mask   = video_views_swapped(&f->core,
         f->plan.hidden_mask);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      f->window_screens[w] = video_views_with_insets(&f->core,
            video_views_swapped(&f->core,
               f->window_places[w] & ~f->core.over));
}

/* @d's name, lent; for one without, "Monitor N" by its ordinal, built
 * in @buf, which holds VIDEO_WINDOW_DISPLAY_NAME_SIZE. A lent name may
 * fill its array: read it no further than
 * VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1. */
static const char *video_windows_display_name(
      const video_window_display_t *d, char *buf)
{
   static const char prefix[] = "Monitor ";
   char digits[11];
   size_t len = sizeof(prefix) - 1;
   size_t n   = 0;
   unsigned v = d->ordinal;
   if (d->name[0])
      return d->name;
   memcpy(buf, prefix, len);
   do
   {
      digits[n++] = (char)('0' + v % 10);
      v          /= 10;
   } while (v);
   while (n)
      buf[len++] = digits[--n];
   buf[len] = '\0';
   return buf;
}

/* @name's length, no further than a display name's */
static size_t video_windows_display_name_len(const char *name)
{
   const char *end = (const char*)memchr(name, '\0',
         VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1);
   return end ? (size_t)(end - name) : VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1;
}

/* Of the displays up to and with @index, those named @name: its key's
 * number. @buf holds VIDEO_WINDOW_DISPLAY_NAME_SIZE. */
static unsigned video_windows_display_number(
      const video_window_display_t *displays, unsigned index,
      const char *name, char *buf)
{
   unsigned j;
   unsigned n = 1;
   for (j = 0; j < index; j++)
      if (!strncmp(video_windows_display_name(&displays[j], buf), name,
               VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1))
         n++;
   return n;
}

/* How much of a name of @len a key of @size keeps, numbered @n */
static size_t video_windows_display_key_len(size_t len, unsigned n,
      size_t size)
{
   if (n > 1 && size > 3 && len > size - 3)
      return size - 3;
   if (len > size - 1)
      return size - 1;
   return len;
}

void video_windows_display_key(const video_window_display_t *displays,
      unsigned index, char *out, size_t size)
{
   size_t len;
   unsigned n;
   const char *name;
   char buf[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char other[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   if (!size)
      return;
   name = video_windows_display_name(&displays[index], buf);
   n    = video_windows_display_number(displays, index, name, other);
   len  = video_windows_display_key_len(
         video_windows_display_name_len(name), n, size);
   memcpy(out, name, len);
   if (n > 1 && n < 10 && len + 2 < size)
   {
      out[len++] = ' ';
      out[len++] = (char)('0' + n);
   }
   out[len] = '\0';
}

/* Whether display @index's key is @key, read where its name is, no key
 * built */
static bool video_windows_display_key_is(
      const video_window_display_t *displays, unsigned index,
      const char *key)
{
   size_t len;
   unsigned n;
   const char *name;
   char buf[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   char other[VIDEO_WINDOW_DISPLAY_NAME_SIZE];
   name = video_windows_display_name(&displays[index], buf);
   n    = video_windows_display_number(displays, index, name, other);
   len  = video_windows_display_key_len(
         video_windows_display_name_len(name), n,
         VIDEO_WINDOW_DISPLAY_NAME_SIZE);
   if (strncmp(key, name, len))
      return false;
   key += len;
   if (n > 1 && n < 10 && len + 2 < VIDEO_WINDOW_DISPLAY_NAME_SIZE)
      return key[0] == ' ' && key[1] == (char)('0' + n) && !key[2];
   return !key[0];
}

int video_windows_key_slot(const char *names, size_t stride,
      unsigned slots_max, const char *key,
      const video_window_display_t *displays, unsigned count, bool create)
{
   unsigned i, j;
   if (!key || !*key)
      return -1;
   for (i = 0; i < slots_max; i++)
      if (!strcmp(names + i * stride, key))
         return (int)i;
   if (!create)
      return -1;
   for (i = 0; i < slots_max; i++)
      if (!names[i * stride])
         return (int)i;
   if (count > VIDEO_WINDOW_DISPLAYS_MAX)
      count = VIDEO_WINDOW_DISPLAYS_MAX;
   for (i = 0; i < slots_max; i++)
   {
      for (j = 0; j < count; j++)
         if (video_windows_display_key_is(displays, j, names + i * stride))
            break;
      if (j == count)
         return (int)i;
   }
   return -1;
}

/* The display @name names, if a window may go there; 0 for none */
static unsigned video_windows_named(const video_window_display_t *displays,
      unsigned count, const char *name)
{
   unsigned i;
   for (i = 0; i < count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      /* Every key starts with this much of its display's name: only
       * those that do are compared, each in O(count) */
      size_t len = video_windows_display_name_len(displays[i].name);
      if (strncmp(name, displays[i].name,
               MIN(len, VIDEO_WINDOW_DISPLAY_NAME_SIZE - 3)))
         continue;
      if (video_windows_display_key_is(displays, i, name))
         return (displays[i].valid && !displays[i].is_private)
            ? displays[i].ordinal : 0;
   }
   return 0;
}

static bool video_windows_refused(const video_window_display_t *displays,
      unsigned count, unsigned ordinal)
{
   unsigned i;
   for (i = 0; i < count; i++)
      if (displays[i].ordinal == ordinal)
         return displays[i].refused;
   return false;
}

/* Count, ids, names and on/valid flags, so a list that only moved
 * RetroArch or marked a refusal is the same list */
static unsigned video_windows_names_hash(
      const video_window_display_t *displays, unsigned count)
{
   unsigned i;
   uint32_t h = 2166136261u;
   for (i = 0; i < count; i++)
   {
      const unsigned char *c = (const unsigned char*)displays[i].name;
      for (; *c; c++)
         h = (h ^ *c) * 16777619u;
      h = (h ^ (unsigned)displays[i].id) * 16777619u;
      /* Above any byte, so it ends the name too */
      h = (h ^ (0x100u | (displays[i].on ? 1u : 0u)
            | (displays[i].valid ? 2u : 0u))) * 16777619u;
   }
   h ^= count;
   return h ? (unsigned)h : 1u;
}

void video_windows_host_reset(video_windows_host_t *host)
{
   unsigned move_seq = host->move_seq;
   memset(host, 0, sizeof(*host));
   host->menu_id     = -1;
   /* A failure still on its way names a move from before */
   host->move_seq    = move_seq;
}

/* A display Auto may pick */
static bool video_windows_place_eligible(const video_window_display_t *d)
{
   return d->ordinal && d->valid && d->on && !d->is_private;
}

/* A monitor: as the platform's type says; untyped, a direct or
 * transitive connection, or an unknown one with a product name off the
 * default display (handhelds list their panels with no name) */
static bool video_windows_place_external(const video_window_display_t *d)
{
   if (!d->physical || d->type == VIDEO_WINDOW_TYPE_INTERNAL)
      return false;
   if (d->type == VIDEO_WINDOW_TYPE_EXTERNAL)
      return true;
   return d->connection == VIDEO_WINDOW_CONNECTION_DIRECT
      || d->connection == VIDEO_WINDOW_CONNECTION_TRANSITIVE
      || (   d->connection == VIDEO_WINDOW_CONNECTION_UNKNOWN
          && !d->is_default && d->model[0]);
}

/* Screen @s's Auto display, whatever RetroArch's own: for the first an
 * external monitor, for the second the built-in second panel unless a
 * monitor took the first (@first), else the default display, or @own
 * where none is listed */
static unsigned video_windows_place_auto(const video_windows_place_in_t *in,
      unsigned own, unsigned first, unsigned s)
{
   unsigned i;
   unsigned external   = 0;
   unsigned def        = 0;
   unsigned panel      = 0;
   bool first_external = false;
   for (i = 0; i < in->count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      const video_window_display_t *d = &in->displays[i];
      bool ext = video_windows_place_external(d);
      if (first && d->ordinal == first)
         first_external = ext;
      if (!video_windows_place_eligible(d))
         continue;
      if (ext && (!external || d->ordinal < external))
         external = d->ordinal;
      if (d->is_default && (!def || d->ordinal < def))
         def = d->ordinal;
      if (     d->physical && !d->is_default && !ext
            && (!panel || d->ordinal < panel))
         panel = d->ordinal;
   }
   if (!s && external)
      return external;
   if (s == 1 && !first_external && panel)
      return panel;
   return def ? def : own;
}

/* Screen @s's display when Both: Auto's unless that is RetroArch's own
 * (@own), else the first other one it may go on, a built-in panel before
 * a monitor; @own where there is none */
static unsigned video_windows_place_both(const video_windows_place_in_t *in,
      unsigned own, unsigned first, unsigned s)
{
   unsigned i;
   unsigned panel = 0;
   unsigned other = 0;
   unsigned d     = video_windows_place_auto(in, own, first, s);
   if (d != own)
      return d;
   for (i = 0; i < in->count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      const video_window_display_t *e = &in->displays[i];
      if (!video_windows_place_eligible(e) || e->ordinal == own)
         continue;
      if (     !panel && e->physical
            && e->type == VIDEO_WINDOW_TYPE_INTERNAL)
         panel = e->ordinal;
      if (!other)
         other = e->ordinal;
   }
   return panel ? panel : other ? other : own;
}

/* Screen @s's display by its setting, 0 when Off */
static unsigned video_windows_place_screen(
      const video_windows_place_in_t *in, unsigned own, unsigned first,
      unsigned s)
{
   const char *key = in->screen_display ? in->screen_display[s] : "";
   unsigned d      = 0;
   if (!strcmp(key, VIDEO_WINDOW_DISPLAY_OFF))
      return 0;
   if (!strcmp(key, VIDEO_WINDOW_DISPLAY_BOTH))
      return video_windows_place_both(in, own, first, s);
   if (*key)
      d = video_windows_named(in->displays, in->count, key);
   return d ? d : video_windows_place_auto(in, own, first, s);
}

/* Auto's monitor past Game Screen 1: the first RetroArch is not on,
 * else its own; 0 with none listed */
static unsigned video_windows_resolve_auto(
      const video_window_display_t *displays, unsigned count)
{
   unsigned i;
   unsigned own   = 0;
   unsigned other = 0;
   for (i = 0; i < count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      const video_window_display_t *d = &displays[i];
      if (!d->ordinal || !d->valid || d->is_private)
         continue;
      if (d->own)
      {
         if (!own)
            own = d->ordinal;
      }
      else if (!other || d->ordinal < other)
         other = d->ordinal;
   }
   return other ? other : own;
}

void video_windows_resolve(const video_window_display_t *displays,
      unsigned count,
      const char (*screen_display)[VIDEO_WINDOW_DISPLAY_NAME_SIZE],
      const video_window_settings_t *settings,
      video_windows_route_t *out)
{
   unsigned i, s;
   unsigned automatic = 0;
   if (!displays)
      count = 0;
   if (count)
      automatic = video_windows_resolve_auto(displays, count);
   memset(out, 0, sizeof(*out));
   out->monitors = true;
   for (i = 0; i < count; i++)
      out->present |= VIDEO_WINDOWS_ORDINAL_BIT(displays[i].ordinal);
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      const char *key = screen_display ? screen_display[s] : "";
      unsigned bit    = 1u << s;
      unsigned named  = 0;
      if (!strcmp(key, VIDEO_WINDOW_DISPLAY_OFF))
         continue;
      if (!strcmp(key, VIDEO_WINDOW_DISPLAY_MAIN))
      {
         out->main_screens |= bit;
         continue;
      }
      /* Both: a window of its own on Auto's monitor, and the main
       * window */
      if (!strcmp(key, VIDEO_WINDOW_DISPLAY_BOTH))
      {
         bool saved     = settings && settings[s].dims
            && settings[s].pos_set;
         out->screens      |= bit;
         out->main_screens |= bit;
         out->both         |= bit;
         out->target[s]     = saved ? 0 : automatic;
         continue;
      }
      if (*key && count)
         named = video_windows_named(displays, count, key);
      if (named)
      {
         out->screens  |= bit;
         out->named    |= bit;
         out->target[s] = named;
      }
      else if (!s)
         out->main_screens |= bit;
      else
      {
         /* Saved bounds: a size, and a position that was set */
         bool saved     = settings && settings[s].dims
            && settings[s].pos_set;
         out->screens  |= bit;
         out->target[s] = saved ? 0 : automatic;
      }
   }
}

unsigned video_windows_spare_window(unsigned separate_mask,
      unsigned num_screens)
{
   unsigned w;
   for (w = num_screens > 1 ? num_screens : 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (!(separate_mask & (1u << w)))
         return w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (!(separate_mask & (1u << w)))
         return w;
   return 0;
}

/* The monitor screen @s's own window is on, as routed in @r: its
 * Display's or Auto's, else the one its saved bounds' centre is on; 0
 * where none is known */
static unsigned video_windows_monitor_of(
      const video_window_display_t *displays, unsigned count,
      const video_window_settings_t *settings,
      const video_windows_route_t *r, unsigned s)
{
   unsigned i;
   int cx, cy;
   if (r->target[s])
      return r->target[s];
   if (!settings || !settings[s].pos_set || !settings[s].dims)
      return 0;
   cx = VIDEO_POS_X(settings[s].pos)
      + (int)VIDEO_SCALE_W(settings[s].dims) / 2;
   cy = VIDEO_POS_Y(settings[s].pos)
      + (int)VIDEO_SCALE_H(settings[s].dims) / 2;
   for (i = 0; i < count; i++)
   {
      int x = VIDEO_POS_X(displays[i].pos);
      int y = VIDEO_POS_Y(displays[i].pos);
      if (     displays[i].dims
            && cx >= x && cx < x + (int)VIDEO_SCALE_W(displays[i].dims)
            && cy >= y && cy < y + (int)VIDEO_SCALE_H(displays[i].dims))
         return displays[i].ordinal;
   }
   return 0;
}

unsigned video_windows_overlay_window(const video_window_display_t *displays,
      unsigned count, const video_window_settings_t *settings,
      const video_windows_route_t *r, unsigned num_screens, bool any_display)
{
   unsigned i, s;
   unsigned own = 0;
   if (!displays || !r->monitors)
      return 0;
   for (i = 0; i < count; i++)
      if (displays[i].own)
         own = displays[i].ordinal;
   for (s = 1; s < num_screens && s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      unsigned m;
      if (!(r->screens & (1u << s)))
         continue;
      m = video_windows_monitor_of(displays, count, settings, r, s);
      if (!m || m == own)
         continue;
      for (i = 0; i < count; i++)
         if (displays[i].ordinal == m && (any_display || displays[i].touch))
            return s;
   }
   return 0;
}

bool video_windows_offer_main(const video_window_display_t *displays,
      unsigned count)
{
#ifdef VIDEO_WINDOWS_PLACED
   return false;
#else
   return !count || !displays || displays[0].monitor;
#endif
}

bool video_windows_display_own(const video_window_display_t *displays,
      unsigned count, const char *key, unsigned screen)
{
   if (     !strcmp(key, VIDEO_WINDOW_DISPLAY_OFF)
         || !strcmp(key, VIDEO_WINDOW_DISPLAY_MAIN))
      return false;
   if (screen || !strcmp(key, VIDEO_WINDOW_DISPLAY_BOTH))
      return true;
   /* Game Screen 1 on a monitor not listed stays in the main window */
   return key[0] && displays
      && video_windows_named(displays, count, key) != 0;
}

/* Each screen's display and the menu's; false without an own display */
static bool video_windows_place_targets(const video_windows_place_in_t *in,
      video_windows_route_t *r)
{
   unsigned i, s;
   unsigned want[RETRO_VIDEO_VIEWS_MAX];
   unsigned screens = MIN(in->num_screens, RETRO_VIDEO_VIEWS_MAX);
   memset(r, 0, sizeof(*r));
   if (!in->displays)
      return false;
   for (i = 0; i < in->count && !r->own; i++)
      if (in->displays[i].own)
         r->own = in->displays[i].ordinal;
   if (!r->own)
      return false;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      want[s] = video_windows_place_screen(in, r->own, s ? want[0] : 0, s);
      if (     in->screen_display
            && !strcmp(in->screen_display[s], VIDEO_WINDOW_DISPLAY_BOTH))
         r->both |= 1u << s;
   }
   /* An inset goes on its base's display, not on Auto's by its number */
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      unsigned b = VIDEO_VIEWS_NIBBLE(in->base, s);
      if (want[s] && (in->over & (1u << s)) && b < RETRO_VIDEO_VIEWS_MAX)
         want[s] = want[b];
   }
   for (s = 0; s < screens; s++)
      r->target[s] = want[s];
   /* A game without a map is shown even when its screen is Off */
   if (in->mapless && screens && !r->target[0])
      r->target[0] = video_windows_place_auto(in, r->own, 0, 0);
   if (in->menu_follows < VIDEO_MENU_FOLLOWS_SEPARATE)
   {
      s       = in->menu_follows;
      /* A Both screen's menu stays with the main window's display */
      r->menu = (want[s] && !(r->both & (1u << s))) ? want[s]
         : video_windows_place_auto(in, r->own, s ? want[0] : 0, s);
   }
   else
   {
      const char *key = in->menu_display ? in->menu_display : "";
      if (*key && strcmp(key, VIDEO_WINDOW_DISPLAY_OFF))
         r->menu = video_windows_named(in->displays, in->count, key);
      if (!r->menu)
         r->menu = video_windows_place_auto(in, r->own, 0, 0);
   }
   return true;
}

/* The id of the display at @ordinal, else @id */
static int video_windows_place_menu_id(const video_windows_place_in_t *in,
      unsigned ordinal, int id)
{
   unsigned i;
   for (i = 0; i < in->count; i++)
      if (in->displays[i].ordinal == ordinal)
         return in->displays[i].id;
   return id;
}

/* A list change moves no menu: it stays on display *@id, else goes with
 * RetroArch, so a display plugged back in does not take it. While *@id
 * is off the menu goes with RetroArch and *@id is kept: it goes back
 * once that display is on. */
static void video_windows_place_hold_menu(const video_windows_place_in_t *in,
      int *id, video_windows_route_t *r)
{
   unsigned i;
   for (i = 0; i < in->count; i++)
      if (     in->displays[i].id == *id
            && in->displays[i].valid && !in->displays[i].is_private)
      {
         r->menu = in->displays[i].on ? in->displays[i].ordinal : r->own;
         return;
      }
   r->menu = r->own;
   *id     = video_windows_place_menu_id(in, r->own, *id);
}

/* A display the Presentation may go on, the main window being on @host */
static bool video_windows_place_free(const video_windows_place_in_t *in,
      unsigned unable, unsigned host, unsigned d)
{
   return d && d != host && !(unable & VIDEO_WINDOWS_ORDINAL_BIT(d))
      && !video_windows_refused(in->displays, in->count, d);
}

/* Display @d is a built-in touch panel the Presentation may go on:
 * never a monitor, a cast or Android's default display */
static bool video_windows_touch_panel(const video_windows_place_in_t *in,
      unsigned d)
{
   unsigned i;
   for (i = 0; i < in->count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
      if (in->displays[i].ordinal == d)
         return in->displays[i].physical
            && in->displays[i].type == VIDEO_WINDOW_TYPE_INTERNAL
            && video_windows_place_eligible(&in->displays[i])
            && !in->displays[i].is_default;
   return false;
}

/* The Presentation's display: the lowest screen's, else the menu's when
 * @menu is in use, else for the overlay (in->overlay) the first free
 * built-in touch panel */
static unsigned video_windows_place_pick(const video_windows_place_in_t *in,
      const video_windows_route_t *r, unsigned unable, unsigned host,
      bool menu)
{
   unsigned s, i;
   /* A game without a map draws in the main window only */
   if (!in->mapless)
      for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
         if (video_windows_place_free(in, unable, host, r->target[s]))
            return r->target[s];
   if (menu && video_windows_place_free(in, unable, host, r->menu))
      return r->menu;
   if (in->overlay)
      for (i = 0; i < in->count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
      {
         unsigned d = in->displays[i].ordinal;
         if (     video_windows_place_free(in, unable, host, d)
               && (in->overlay_any_display || video_windows_touch_panel(in, d)))
            return d;
      }
   return 0;
}

/* The Presentation, what each window shows and the logo, with the main
 * window on @host */
static void video_windows_place_route(const video_windows_place_in_t *in,
      unsigned unable, unsigned host, video_windows_route_t *r)
{
   unsigned s;
   unsigned lowest = RETRO_VIDEO_VIEWS_MAX;
   bool no_game    = !in->num_screens;
   bool menu_main;
   r->display      = video_windows_place_pick(in, r, unable, host,
         in->menu_open || no_game);
   r->screens      = 0;
   r->main_screens = 0;
   r->ui           = 0;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      if (!r->target[s])
         continue;
      if (lowest == RETRO_VIDEO_VIEWS_MAX)
         lowest = s;
      if (!in->mapless && r->display && r->target[s] == r->display)
      {
         r->screens      |= 1u << s;
         /* Both: in the main window too */
         if (r->both & (1u << s))
            r->main_screens |= 1u << s;
      }
      else
         r->main_screens |= 1u << s;
   }
   /* Counted as open, so the menu keeps its window while closed */
   if (video_windows_place_pick(in, r, unable, host, true) == r->menu)
      r->ui |= VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   menu_main = !(r->ui & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   /* Notifications go with the menu while it is open or RetroArch has
    * a window on its display, else with the game's lowest screen, kept
    * in the main window while that shows it too (Both) */
   if (     no_game
         || (   in->notifications == VIDEO_NOTIFICATIONS_WITH_MENU
             && (   in->menu_open
                 || r->menu == host
                 || r->menu == r->display)))
   {
      if (!menu_main)
         r->ui |= VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS);
   }
   else if (lowest < RETRO_VIDEO_VIEWS_MAX
         && (r->screens & ~r->main_screens & (1u << lowest)))
      r->ui |= VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS);
   /* The overlay goes with the Presentation on a touch panel */
   if (     in->overlay && r->display
         && (in->overlay_any_display || video_windows_touch_panel(in, r->display)))
      r->ui |= VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
   r->logo = !no_game && !in->mapless && !r->main_screens
      && !(in->menu_open && menu_main);
}

/* The screens' and the menu's display settings and the insets;
 * Notifications moves nothing */
static unsigned video_windows_settings_hash(
      const video_windows_place_in_t *in)
{
   unsigned s;
   uint32_t h = 2166136261u;
   for (s = 0; s <= RETRO_VIDEO_VIEWS_MAX; s++)
   {
      const unsigned char *c = (const unsigned char*)(
            s < RETRO_VIDEO_VIEWS_MAX
            ? (in->screen_display ? in->screen_display[s] : "")
            : (in->menu_display   ? in->menu_display      : ""));
      for (; *c; c++)
         h = (h ^ *c) * 16777619u;
      /* Above any byte, so it ends the key too */
      h = (h ^ 0x100u) * 16777619u;
   }
   h = (h ^ in->menu_follows) * 16777619u;
   /* An inset goes where its base does */
   h = (h ^ in->over) * 16777619u;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (in->over & (1u << s))
         h = (h ^ VIDEO_VIEWS_NIBBLE(in->base, s)) * 16777619u;
   return h ? (unsigned)h : 1u;
}

static unsigned video_windows_refusals(const video_windows_place_in_t *in)
{
   unsigned i;
   unsigned bits = 0;
   for (i = 0; i < in->count; i++)
      if (in->displays[i].refused)
         bits |= VIDEO_WINDOWS_ORDINAL_BIT(in->displays[i].ordinal);
   return bits;
}

/* The main window's display: a game without a map's own; else a
 * refusing display this game may use, the lowest screen's before the
 * menu's; else the lowest shown screen's; else the menu's */
static unsigned video_windows_place_decide(
      const video_windows_place_in_t *in, const video_windows_route_t *r,
      unsigned refused, uint8_t *reason)
{
   unsigned s;
   if (in->num_screens && in->mapless)
   {
      *reason = VIDEO_WINDOWS_REASON_MAPLESS;
      return (r->both & 1u)
         ? video_windows_place_auto(in, r->own, 0, 0) : r->target[0];
   }
   /* A Both screen's target is the Presentation's; the main window
    * shows it wherever it is */
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (     !(r->both & (1u << s))
            && (refused & VIDEO_WINDOWS_ORDINAL_BIT(r->target[s])))
      {
         *reason = VIDEO_WINDOWS_REASON_SCREEN_REFUSED;
         return r->target[s];
      }
   if (refused & VIDEO_WINDOWS_ORDINAL_BIT(r->menu))
   {
      *reason = VIDEO_WINDOWS_REASON_MENU_REFUSED;
      return r->menu;
   }
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (r->target[s] && !(r->both & (1u << s)))
      {
         *reason = VIDEO_WINDOWS_REASON_SCREEN;
         return r->target[s];
      }
   *reason = VIDEO_WINDOWS_REASON_MENU;
   return r->menu;
}

/* Whether @in is what the last settled route was placed from */
static bool video_windows_placed_same(const video_windows_host_t *host,
      const video_windows_place_in_t *in)
{
   unsigned s;
   if (     !host->placed.valid
         || in->failed_move
         || in->count         != host->placed.count
         || in->num_screens   != host->placed.num_screens
         || in->shown         != host->placed.shown
         || in->menu_follows  != host->placed.menu_follows
         || in->notifications != host->placed.notifications
         || in->mapless       != host->placed.mapless
         || in->menu_open     != host->placed.menu_open
         || in->overlay_any_display != host->placed.overlay_any_display
         || in->overlay       != host->placed.overlay
         || in->fixed         != host->placed.fixed
         || in->switching     != host->placed.switching
         || in->over          != host->placed.over
         || in->base          != host->placed.base
         || !in->displays
         || in->count > VIDEO_WINDOW_DISPLAYS_MAX
         || memcmp(in->displays, host->placed.displays,
               in->count * sizeof(*in->displays)))
      return false;
   if (strcmp(in->menu_display ? in->menu_display : "",
            host->placed.menu_display))
      return false;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (strcmp(in->screen_display ? in->screen_display[s] : "",
               host->placed.screen_display[s]))
         return false;
   return true;
}

/* @src into @dst of VIDEO_WINDOW_DISPLAY_NAME_SIZE, cut to fit; pure
 * string.h, as the rest of this file */
static void video_windows_name_copy(char *dst, const char *src)
{
   size_t len = src ? strlen(src) : 0;
   if (len > VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1)
      len = VIDEO_WINDOW_DISPLAY_NAME_SIZE - 1;
   memcpy(dst, src ? src : "", len);
   dst[len] = '\0';
}

/* Keeps @in as what a settled route was placed from */
static void video_windows_placed_keep(video_windows_host_t *host,
      const video_windows_place_in_t *in)
{
   unsigned s;
   host->placed.valid = false;
   if (!in->displays || in->count > VIDEO_WINDOW_DISPLAYS_MAX)
      return;
   memcpy(host->placed.displays, in->displays,
         in->count * sizeof(*in->displays));
   video_windows_name_copy(host->placed.menu_display, in->menu_display);
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      video_windows_name_copy(host->placed.screen_display[s],
            in->screen_display ? in->screen_display[s] : NULL);
   host->placed.count         = in->count;
   host->placed.num_screens   = in->num_screens;
   host->placed.shown         = in->shown;
   host->placed.menu_follows  = in->menu_follows;
   host->placed.notifications = in->notifications;
   host->placed.mapless       = in->mapless;
   host->placed.menu_open     = in->menu_open;
   host->placed.overlay       = in->overlay;
   host->placed.overlay_any_display = in->overlay_any_display;
   host->placed.fixed         = in->fixed;
   host->placed.switching     = in->switching;
   host->placed.over          = in->over;
   host->placed.base          = in->base;
   host->placed.valid         = true;
}

bool video_windows_place(video_windows_host_t *host,
      const video_windows_place_in_t *in, video_windows_route_t *out)
{
   unsigned names, settings, refused;
   unsigned move = 0;
   bool event    = false;
   if (video_windows_placed_same(host, in))
      return false;
   host->placed.valid = false;
   if (!video_windows_place_targets(in, out))
      return true;
   names    = video_windows_names_hash(in->displays, in->count);
   settings = video_windows_settings_hash(in);
   refused  = video_windows_refusals(in);
   if (names != host->names)
   {
      /* The first list is the app's start; a fixed host cannot move,
       * so nothing is held */
      if (host->names && !in->fixed)
         host->listed   = true;
      host->names       = names;
      host->unable      = 0;
      host->refused     = 0;
      host->moving      = 0;
      host->keep        = 0;
      event             = true;
   }
   if (settings != host->settings)
   {
      host->settings    = settings;
      host->listed      = false;
      event             = true;
   }
   if (     in->num_screens != host->num_screens
         || in->mapless     != host->mapless
         || in->switching   != host->switching)
   {
      /* Content start and close are events, and so is any map change
       * soon after a start; later ones move nothing and cancel a move
       * the start was still preparing. Content replaced is a close and
       * a start once the new one is up, never sooner. */
      if (!in->switching)
      {
         if (host->switching || !in->num_screens || !host->num_screens)
         {
            host->start_ends = in->num_screens
               ? in->now + VIDEO_WINDOWS_MOVE_USEC : 0;
            host->listed     = false;
            event            = true;
         }
         else if (in->now < host->start_ends)
            event            = true;
         else if (host->asked < host->start_ends)
            host->make       = 0;
      }
      host->num_screens = in->num_screens;
      host->mapless     = in->mapless;
      host->switching   = in->switching;
   }
   if (host->listed)
      video_windows_place_hold_menu(in, &host->menu_id, out);
   else
      host->menu_id = video_windows_place_menu_id(in, out->menu,
            host->menu_id);
   if (refused & ~host->refused)
      event             = true;
   host->refused       |= refused;
   if (host->moving)
   {
      /* Decided again when it ends: an event meanwhile was deferred */
      if (out->own == host->moving)
      {
         host->moving   = 0;
         event          = true;
      }
      else if (   in->failed_move == host->move_seq
               || in->now - host->asked >= VIDEO_WINDOWS_MOVE_USEC)
      {
         host->unable  |= VIDEO_WINDOWS_ORDINAL_BIT(host->moving);
         host->moving   = 0;
         host->keep     = 0;
         event          = true;
      }
   }
   /* A display RetroArch is on took it, even after the move was given
    * up */
   host->unable        &= ~VIDEO_WINDOWS_ORDINAL_BIT(out->own);
   /* A move under way finishes first */
   if (event && !host->moving)
   {
      unsigned d = video_windows_place_decide(in, out, host->refused,
            &host->reason);
      if (     (in->fixed || (host->unable & VIDEO_WINDOWS_ORDINAL_BIT(d)))
            && d != out->own)
      {
         d            = out->own;
         host->reason = VIDEO_WINDOWS_REASON_UNABLE;
      }
      else if (host->listed && d != out->own)
      {
         d            = out->own;
         host->reason = VIDEO_WINDOWS_REASON_LISTED;
      }
      host->host = d;
      host->make = 0;
      if (d != out->own)
      {
         /* Onto the Presentation's display: under it, which stays */
         if (in->shown == d)
         {
            host->keep        = d;
            host->keep_frames = VIDEO_WINDOWS_HOLD_FRAMES;
            move              = d;
         }
         else
         {
            /* A display RetroArch leaves that stays in use gets its
             * Presentation first */
            video_windows_place_route(in, host->unable, d, out);
            if (out->display == out->own)
            {
               host->make  = out->own;
               host->asked = in->now;
            }
            else
               move        = d;
         }
      }
   }
   if (host->make)
   {
      if (out->own != host->make)
         host->make = 0;
      else if (in->shown == host->make
            || in->now - host->asked >= VIDEO_WINDOWS_MOVE_USEC)
      {
         host->make = 0;
         move       = host->host;
      }
   }
   if (move)
   {
      host->moving   = move;
      host->asked    = in->now;
      host->move_seq = host->move_seq % 0x7fffffffu + 1;
   }
   if (host->keep && !host->moving)
   {
      if (out->own != host->keep || !host->keep_frames)
         host->keep = 0;
      else
         host->keep_frames--;
   }
   /* While a move is pending the main window shows what it will */
   video_windows_place_route(in, host->unable,
         (host->moving || host->make) ? host->host : out->own, out);
   if (host->keep)
   {
      /* Not drawn: every shown screen stays in the main window */
      out->keep          = host->keep;
      out->display       = host->keep;
      out->main_screens |= out->screens;
      out->screens       = 0;
      out->ui            = 0;
      out->logo          = in->num_screens && !in->mapless
         && !out->main_screens && !in->menu_open;
   }
   out->move     = move;
   out->move_seq = move ? host->move_seq : 0;
   out->reason   = host->reason;
   /* Settled: the same inputs place the same route */
   if (!move && !host->moving && !host->make && !host->keep)
      video_windows_placed_keep(host, in);
   return true;
}

unsigned video_window_title_screen(const video_window_request_t *request)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_VIEWS_MAX; s++)
      if (request->screens & (1u << s))
         return s;
   return request->screen;
}

size_t video_window_title(const video_window_request_t *request, char *s,
      size_t len)
{
   if (*request->name)
      return (size_t)snprintf(s, len, "RetroArch - %s", request->name);
   return (size_t)snprintf(s, len, "RetroArch - Screen %u",
         video_window_title_screen(request) + 1);
}

bool video_windows_blank_wanted(unsigned mode, bool game, bool flipped)
{
   if (!game)
      return mode == VIDEO_BLANK_UNUSED_ALWAYS;
   return (   mode == VIDEO_BLANK_UNUSED_GAMES
           || mode == VIDEO_BLANK_UNUSED_ALWAYS) != flipped;
}

/* Built-in panels only: never a monitor, cast or virtual display.
 * Android refuses a Presentation on its default display. */
static bool video_windows_blank_covers(const video_window_display_t *d,
      unsigned placed)
{
   return d->physical
      && d->type == VIDEO_WINDOW_TYPE_INTERNAL
      && video_windows_place_eligible(d)
      && !d->own
      && !d->is_default
      && d->ordinal != placed;
}

unsigned video_windows_blank_ids(const video_window_display_t *displays,
      unsigned count, unsigned placed, int *ids)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
   {
      if (!video_windows_blank_covers(&displays[i], placed))
         continue;
      if (ids)
         ids[n] = displays[i].id;
      n++;
   }
   return n;
}

bool video_windows_blank_active(video_windows_blank_t *blank, unsigned mode)
{
   if (mode != blank->flip_mode)
      blank->flags &= ~VIDEO_WINDOWS_BLANK_FLIPPED;
   return mode == VIDEO_BLANK_UNUSED_GAMES
      || mode == VIDEO_BLANK_UNUSED_ALWAYS
      || (blank->flags & VIDEO_WINDOWS_BLANK_FLIPPED)
      || blank->count;
}

bool video_windows_blank_flip(video_windows_blank_t *blank, unsigned mode)
{
   video_windows_blank_active(blank, mode);
   blank->flags    ^= VIDEO_WINDOWS_BLANK_FLIPPED;
   blank->flip_mode = mode;
   return video_windows_blank_wanted(mode, true,
         (blank->flags & VIDEO_WINDOWS_BLANK_FLIPPED) != 0);
}

bool video_windows_blank_update(video_windows_blank_t *blank,
      unsigned mode, bool game, bool resend,
      const video_window_display_t *displays, unsigned count)
{
   unsigned i;
   unsigned n   = 0;
   bool changed = resend;
   if (video_windows_blank_wanted(mode, game,
            (blank->flags & VIDEO_WINDOWS_BLANK_FLIPPED) != 0))
   {
      for (i = 0; i < count && i < VIDEO_WINDOW_DISPLAYS_MAX; i++)
      {
         if (!video_windows_blank_covers(&displays[i], blank->placed))
            continue;
         if (n >= blank->count || blank->ids[n] != displays[i].id)
         {
            blank->ids[n] = displays[i].id;
            changed       = true;
         }
         n++;
      }
   }
   if (n != blank->count)
   {
      blank->count = n;
      changed      = true;
   }
   return changed;
}

void video_window_mark_closed(video_window_common_t *window)
{
   video_window_native_t *native = window->native;
   if (window->closed)
      return;
   window->closed       = true;
   window->pending     &= ~(VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)
                          | VIDEO_WINDOW_EVENT_BIT(RESUME));
   window->pending     |= VIDEO_WINDOW_EVENT_BIT(CLOSE);
   if (native->focused)
      window->pending  |= VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS);
   native->focused     = false;
   native->presentable = false;
}

void video_window_mark_closed_by_user(video_window_common_t *window)
{
   /* A failure first stays one */
   if (window->closed)
      return;
   window->user_closed = true;
   video_window_mark_closed(window);
}

void video_window_hold(video_window_common_t *window,
      video_window_native_t *native)
{
   window->kept       = *native;
   window->kept_focus = native->focused;
   window->owner      = NULL;
   window->native     = &window->kept;
   memset(native, 0, sizeof(*native));
}

void video_window_adopt(video_window_common_t *window, void *owner,
      video_window_native_t *native)
{
   *native          = window->kept;
   native->focused  = window->kept_focus && window->kept.focused;
   window->pending &= ~(VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN)
         | VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS));
   window->owner    = owner;
   window->native   = native;
}

void video_window_placed(video_window_common_t *window, unsigned pos,
      unsigned dims, retro_time_t now)
{
   window->asked_pos   = pos;
   window->asked_dims  = dims;
   window->placed_pos  = pos;
   window->placed_dims = dims;
   video_window_unsettled(window, now);
}

void video_window_unsettled(video_window_common_t *window, retro_time_t now)
{
   /* Never shorter: an event's time can be older than the last one's */
   retro_time_t settle = now + VIDEO_WINDOW_SETTLE_USEC;
   if (settle > window->settle)
      window->settle = settle;
}

bool video_window_moved(video_window_common_t *window, unsigned pos,
      bool has_pos, unsigned dims, bool normal, retro_time_t now)
{
   video_window_settings_t *asked = &window->request.settings;
   bool moved                     = has_pos && pos != window->asked_pos;
   if (!normal || !dims || window->closed || !window->settle)
      return false;
   if (     now < window->settle
         || (     dims == window->asked_dims
               && (!has_pos || pos == window->asked_pos))
         || (     dims == window->placed_dims
               && (!has_pos || pos == window->placed_pos)))
   {
      /* Where the window manager or the OS left it is no move later */
      if (has_pos)
         window->asked_pos = pos;
      window->asked_dims = dims;
      return false;
   }
   if (moved)
   {
      window->save_pos   = pos;
      window->save_moved = true;
      asked->pos         = pos;
      asked->pos_set     = true;
   }
   if (has_pos)
      window->asked_pos = pos;
   window->asked_dims  = dims;
   window->placed_dims = 0;
   window->save_dims   = dims;
   asked->dims         = dims;
   window->pending    |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
   return true;
}

unsigned video_windows_drain(void *owner, video_window_at_t at,
      video_window_event_t *events, unsigned capacity)
{
   static const unsigned char order[] = {
      VIDEO_WINDOW_EVENT_FOCUS_LOSS, VIDEO_WINDOW_EVENT_CLOSE,
      VIDEO_WINDOW_EVENT_GEOMETRY,   VIDEO_WINDOW_EVENT_SUSPEND,
      VIDEO_WINDOW_EVENT_RESUME,     VIDEO_WINDOW_EVENT_FOCUS_GAIN
   };
   unsigned i, j;
   unsigned count = 0;

   if (!events)
      return 0;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX && count < capacity; i++)
   {
      video_window_common_t *window = at(i);
      if (!window || window->owner != owner)
         continue;
      for (j = 0; j < sizeof(order) / sizeof(order[0]) && count < capacity;
            j++)
      {
         unsigned bit = 1u << order[j];
         if (window->pending & bit)
         {
            video_window_event_t *event = &events[count++];
            event->screen     = window->request.screen;
            event->generation = window->request.generation;
            event->kind       = order[j];
            event->pos        = window->pos;
            event->dims       = window->native->dims;
            event->save_pos   = 0;
            event->save_dims  = 0;
            event->save_moved = false;
            event->user       = order[j] == VIDEO_WINDOW_EVENT_CLOSE
               && window->user_closed;
            if (order[j] == VIDEO_WINDOW_EVENT_GEOMETRY)
            {
               event->save_pos    = window->save_pos;
               event->save_dims   = window->save_dims;
               event->save_moved  = window->save_moved;
               window->save_dims  = 0;
               window->save_moved = false;
            }
            window->pending  &= ~bit;
         }
      }
   }
   return count;
}

bool video_windows_usable(const gfx_ctx_window_driver_t *windows)
{
   return windows && (!windows->usable || windows->usable());
}

void video_windows_sweep(void *owner, video_window_at_t at,
      void (*destroy)(void *owner, video_window_native_t *window))
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      video_window_common_t *window = at(i);
      if (window && window->owner == owner)
         destroy(owner, window->native);
   }
}

unsigned video_window_rect_overlap(const video_window_rect_t *a,
      const video_window_rect_t *b)
{
   int w = MIN(a->x + a->w, b->x + b->w) - MAX(a->x, b->x);
   int h = MIN(a->y + a->h, b->y + b->h) - MAX(a->y, b->y);
   if (w <= 0 || h <= 0)
      return 0;
   return (unsigned)w * (unsigned)h;
}

bool video_window_rect_lost(const video_window_rect_t *rect,
      const video_window_rect_t *areas, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
      if (video_window_rect_overlap(rect, &areas[i]))
         return false;
   return count > 0;
}

void video_window_place_rect(video_window_rect_t *rect,
      const video_window_rect_t *area, bool automatic)
{
   /* Partly on it as saved, before the size is clamped */
   bool on = !automatic && video_window_rect_overlap(rect, area);
   rect->w = MIN(rect->w, area->w);
   rect->h = MIN(rect->h, area->h);
   if (!on)
   {
      rect->x = area->x + (area->w - rect->w) / 2;
      rect->y = area->y + (area->h - rect->h) / 2;
      return;
   }
   if (rect->x < area->x)
      rect->x = area->x;
   if (rect->y < area->y)
      rect->y = area->y;
   if (rect->x + rect->w > area->x + area->w)
      rect->x = area->x + area->w - rect->w;
   if (rect->y + rect->h > area->y + area->h)
      rect->y = area->y + area->h - rect->h;
}

unsigned video_windows_wanted(const video_windows_frame_t *frame)
{
   unsigned w;
   unsigned wanted = 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     frame->window_places[w] || frame->window_ui[w]
            || (frame->window_keep & (1u << w)))
         wanted |= 1u << w;
   return wanted;
}

static void video_windows_held_made(video_windows_held_t *held,
      const video_windows_frame_t *frame, unsigned w)
{
   unsigned bit           = 1u << w;
   held->made[w]          = frame->settings[w];
   held->made_screens[w]  = frame->window_places[w]
      & ~(frame->core.over | frame->core.layer);
   held->made_known      |= bit;
   held->made_named       = (held->made_named & ~bit)
      | (frame->window_named & bit);
}

enum video_windows_change
{
   VIDEO_WINDOWS_SAME = 0,
   VIDEO_WINDOWS_UPDATE,
   VIDEO_WINDOWS_REMAKE
};

static enum video_windows_change video_windows_made_change(
      const video_windows_held_t *held,
      const video_windows_frame_t *frame, unsigned w)
{
   const video_window_settings_t *a = &held->made[w];
   const video_window_settings_t *b = &frame->settings[w];
   if (     a->mode != b->mode
         ||    held->made_screens[w]
            != (frame->window_places[w]
               & ~(frame->core.over | frame->core.layer)))
      return VIDEO_WINDOWS_REMAKE;
   if (a->edit != b->edit)
   {
      /* An Auto window given saved bounds, which target no monitor, moves
       * as a window; any other new monitor is a new placement */
      if (     a->monitor != b->monitor
            && (   b->monitor || !b->dims || !b->pos_set
                || a->fullscreen || b->fullscreen
                || ((held->made_named | frame->window_named) & (1u << w))))
         return VIDEO_WINDOWS_REMAKE;
      if (     a->fullscreen == b->fullscreen
            && a->dims       == b->dims
            && a->pos        == b->pos
            && a->pos_set    == b->pos_set)
         return VIDEO_WINDOWS_SAME;
      return ((held->made_named ^ frame->window_named) & (1u << w))
         ? VIDEO_WINDOWS_REMAKE : VIDEO_WINDOWS_UPDATE;
   }
   /* Sticky: only a monitor that went, or a named one back */
   if (     a->monitor != b->monitor
         && (   (frame->window_named & (1u << w))
             || (a->monitor && !(frame->monitors_present
                   & VIDEO_WINDOWS_ORDINAL_BIT(a->monitor)))))
      return VIDEO_WINDOWS_REMAKE;
   return VIDEO_WINDOWS_SAME;
}

static unsigned video_windows_screen_edit(
      const video_windows_frame_t *frame, unsigned s)
{
   return frame->screen_edits
      ? frame->screen_edit[s] : frame->settings[s].edit;
}

void video_windows_steps(video_windows_held_t *held,
      const video_windows_frame_t *frame, unsigned *retire,
      unsigned *create)
{
   unsigned w;
   unsigned wanted         = 0;
   unsigned kept           = 0;
   unsigned closed_windows = 0;
   *retire                 = 0;
   held->update            = 0;
   if (frame)
   {
      unsigned s;
      if (frame->retry != held->retry)
         held->failed = 0;
      if (frame->restore != held->restore)
      {
         held->closed         = 0;
         held->closed_screens = 0;
      }
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (held->closed_edit[w] != frame->settings[w].edit)
            held->closed &= ~(1u << w);
      for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      {
         unsigned screen_edit = video_windows_screen_edit(frame, s);
         if (     (held->closed_screens & (1u << s))
               && screen_edit != held->closed_screen_edit[s])
            held->closed_screens &= (uint8_t)~(1u << s);
         held->edit[s] = screen_edit;
      }
      held->retry   = frame->retry;
      held->restore = frame->restore;
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      {
         unsigned places = frame->window_places[w]
            & ~(frame->core.over | frame->core.layer);
         if (!places)
            places = frame->window_places[w];
         if (places && !(places & ~(unsigned)held->closed_screens))
            closed_windows |= 1u << w;
      }
      wanted = video_windows_wanted(frame) & ~closed_windows;
      kept   = frame->window_keep & ~closed_windows;
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      {
         unsigned bit = 1u << w;
         if (!(held->live & wanted & bit))
            continue;
         if (held->display[w] != frame->display)
            *retire |= bit;
         /* A window taken from another driver is kept as first seen */
         else if (frame->monitors && !(kept & bit))
         {
            enum video_windows_change change = VIDEO_WINDOWS_SAME;
            if (held->made_known & bit)
               change = video_windows_made_change(held, frame, w);
            if (change == VIDEO_WINDOWS_REMAKE)
               *retire |= bit;
            else
            {
               if (change == VIDEO_WINDOWS_UPDATE)
                  held->update |= bit;
               if (     !(held->made_known & bit)
                     || held->made[w].edit != frame->settings[w].edit)
                  video_windows_held_made(held, frame, w);
            }
         }
      }
   }
   else
      held->closed_screens = 0;
   held->failed &= wanted;
   held->closed &= wanted;
   *retire      |= held->live & ~wanted;
   /* A keep only holds a window that is up: one made for it is never
    * drawn */
   *create       = wanted & ~kept & ~(held->live & ~*retire)
      & ~held->failed & ~held->closed;
   held->made_known &= ~*retire;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned bit = 1u << w;
      held->places[w] = (frame && (((held->live & ~*retire) | *create) & bit))
         ? (uint8_t)frame->window_places[w] : 0;
   }
   if (frame && frame->monitors)
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (*create & (1u << w))
            video_windows_held_made(held, frame, w);
}

unsigned video_windows_close_held(video_windows_held_t *held,
      unsigned user_closed, bool keep_closed, unsigned *retire)
{
   unsigned w, s, create;
   unsigned screens        = 0;
   uint8_t  closed_screens = keep_closed ? held->closed_screens : 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if ((user_closed & held->live & (1u << w)) && held->places[w])
         screens |= held->places[w];
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      if (screens & (1u << s))
         held->closed_screen_edit[s] = held->edit[s];
   if (keep_closed)
      closed_screens |= (uint8_t)screens;
   video_windows_steps(held, NULL, retire, &create);
   held->closed_screens = closed_screens;
   return screens;
}

void video_windows_held_saved(video_windows_held_t *held, unsigned w,
      unsigned pos, unsigned dims, bool moved)
{
   video_window_settings_t *made;
   if (     !w || w >= RETRO_VIDEO_VIEWS_MAX
         || !(held->made_known & (1u << w)))
      return;
   made       = &held->made[w];
   made->dims = dims;
   if (moved)
   {
      made->pos     = pos;
      made->pos_set = true;
   }
   /* As video_windows_resolve() targets saved bounds */
   if (     !(held->made_named & (1u << w))
         && made->dims && made->pos_set)
      made->monitor = 0;
}
