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

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include "video_defines.h"
#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_DISPLAY)
#include "gfx_media_display.h"
#endif
#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_PLAYER)
#include "gfx_anim_preview.h"
#include "gfx_media_player.h"
#endif
#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CONTROLS)
#include "gfx_anim_preview.h"
#include "gfx_media_controls.h"
#ifdef HAVE_MENU_DVD
#include "gfx_dvd_player.h"
#endif
#endif
#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CPU)
#include <formats/image_yuv_blit.h>
#include "gfx_media_cpu.h"
#endif
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER) \
      && (!defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CONTROLS) \
         || defined(GFX_MEDIA_WITH_CPU))
#include "gfx_music_player.h"
#endif

/* Every piece builds by default. The tests build the pieces they need:
 * define GFX_MEDIA_ONLY and a GFX_MEDIA_WITH_<piece> per piece wanted,
 * of DISPLAY, PLAYER, CONTROLS, CPU. */

#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CPU)
struct gfx_media_cpu
{
   gfx_anim_preview_t *session;
   video_player_t *player;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   gfx_music_player_t *music;
#endif
   gfx_media_cpu_present_t present;
   void *user;
   uint32_t *slots[2];
   unsigned num_slots;
   /* gfx_media_cpu_set_cap: the box the frames are wanted within, 0
    * none.  A larger 8-bit 4:2:0 frame comes as its planes into the
    * slots (downscale_src_dims its size) and is made into downscale_out_pixels (downscale_out_dims) as
    * it is presented, through downscale_out_planes. */
   unsigned downscale_box_dims;
   unsigned downscale_src_dims;
   unsigned downscale_out_dims;
   uint32_t *downscale_out_pixels;
   uint8_t  *downscale_out_planes;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   size_t music_capacity;
   unsigned music_dims;
#endif
   bool ended, completed_pending;
   struct gfx_media_cpu *retired_next;
};

static gfx_media_cpu_t *gfx_media_cpu_retired;
#endif

#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_DISPLAY)
bool gfx_media_display_source(const gfx_media_playback_state_t *state,
      unsigned *dims, float *hz)
{
   double rate;
   if (dims) *dims = 0;
   if (hz) *hz = 0.0f;
   if (!state || !state->cadence_num || !state->cadence_den
         || !VIDEO_SCALE_W(state->dims) || VIDEO_SCALE_H(state->dims) <= 4
         || state->seeking || state->seek_failed || state->cadence_unstable)
      return false;
   rate = (double)state->cadence_num / state->cadence_den;
   if (!(rate >= 5.0 && rate <= 240.0)) return false;
   if (dims) *dims = state->dims;
   if (hz) *hz = (float)rate;
   return true;
}

float gfx_media_display_rate(const video_display_config_t *modes,
      unsigned count, unsigned dims, unsigned bpp,
      unsigned cadence_num, unsigned cadence_den, float current_hz)
{
   double fps, best_error = 1.0, best_distance = 1.0e30;
   float best = 0.0f;
   unsigned i;
   if (!modes || !dims || !cadence_num || !cadence_den)
      return 0.0f;
   fps = (double)cadence_num / cadence_den;
   if (!(fps >= 5.0 && fps <= 240.0))
      return 0.0f;
   for (i = 0; i < count; i++)
   {
      double hz, error, distance;
      unsigned multiple;
      if (modes[i].dims != dims || modes[i].interlaced || modes[i].dblscan
            || (bpp && modes[i].bpp && modes[i].bpp != bpp))
         continue;
      hz = modes[i].refreshrate_float > 0.0f
         ? modes[i].refreshrate_float : modes[i].refreshrate;
      if (!(hz >= 20.0 && hz <= 1000.0))
         continue;
      multiple = (unsigned)(hz / fps + 0.5);
      if (!multiple)
         continue;
      error = fabs(hz - fps * multiple) / hz;
      if (error > 0.0015)
         continue;
      distance = current_hz > 0.0f ? fabs(hz - current_hz) : hz;
      if (error + 0.000001 < best_error
            || (fabs(error - best_error) <= 0.000001
               && (distance < best_distance
                  || (distance == best_distance && hz < best))))
      {
         best = (float)hz;
         best_error = error;
         best_distance = distance;
      }
   }
   return best;
}

void gfx_media_display_owner_reset(gfx_media_display_owner_t *owner)
{
   if (owner->lease && owner->server && owner->server->end_media_refresh)
      owner->server->end_media_refresh(owner->data, owner->lease);
   memset(owner, 0, sizeof(*owner));
}

void gfx_media_display_owner_update(gfx_media_display_owner_t *owner,
      const video_display_server_t *server, void *data,
      unsigned num, unsigned den, bool output_changed)
{
   if (!num || !den || !server || !data)
   {
      gfx_media_display_owner_reset(owner);
      return;
   }
   if (owner->server == server && owner->data == data)
   {
      if (!output_changed && owner->num == num && owner->den == den)
         return;
      if (owner->lease && server->media_refresh_current
            && server->media_refresh_current(data, owner->lease, num, den))
      {
         owner->num = num;
         owner->den = den;
         return;
      }
   }
   gfx_media_display_owner_reset(owner);
   owner->server = server;
   owner->data = data;
   owner->num = num;
   owner->den = den;
   if (server->begin_media_refresh && server->end_media_refresh)
      owner->lease = server->begin_media_refresh(data, num, den);
}
#endif

#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_PLAYER)
bool gfx_media_player_set_repeat(gfx_anim_preview_t *session,
      video_player_t *player, bool repeat)
{
   if (!session || !player) return false;
   if (session->loop_count == (repeat ? 0 : 1)) return true;
   if (!video_player_set_repeat(player, repeat)) return false;
   gfx_anim_preview_set_repeat(session, repeat);
   return true;
}

bool gfx_media_player_set_paused(gfx_anim_preview_t *session,
      video_player_t *player, bool paused, bool audio_ready, int64_t wall_us)
{
   int64_t now = wall_us;
   if (!player || (session && session->seek_failed && !paused)) return false;
   if (session)
   {
      now = gfx_anim_preview_clock(session, now);
      gfx_anim_preview_set_paused(session, paused);
      if (!paused && session->playback_started && audio_ready)
         gfx_anim_preview_audio_begin(session);
   }
   video_player_set_paused(player, paused, now);
   return true;
}

bool gfx_media_player_state(gfx_anim_preview_t *session,
      video_player_t *player, int64_t wall_us, gfx_media_playback_state_t *state)
{
   int64_t now, elapsed = 0, duration;
   uint64_t delta;
   const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
   if (!state) return false;
   memset(state, 0, sizeof(*state));
   if (!session || (!image_type_is_movie(session->type)))
      return false;
   now = gfx_anim_preview_clock(session, wall_us);
   duration = image_transfer_anim_stream_duration_ns(session->stream, session->type);
   state->duration_us = duration > 0 ? duration / 1000 : 0;
   state->duration_us = state->duration_us > session->timeline_start_us
      ? state->duration_us - session->timeline_start_us : 0;
   if (session->media_clock_valid && now > session->media_clock_us)
   {
      delta = (uint64_t)now - (uint64_t)session->media_clock_us;
      elapsed = delta > (uint64_t)maximum ? maximum : (int64_t)delta;
   }
   state->position_us = session->seeking ? session->media_requested_us
      : session->media_origin_us > maximum - elapsed ? maximum
      : session->media_origin_us + elapsed;
   if (!session->seeking && (image_type_is_movie(session->type))
         && !session->loop_count && state->duration_us
         && state->position_us > state->duration_us)
      state->position_us %= state->duration_us;
   if (state->duration_us && state->position_us > state->duration_us)
      state->position_us = state->duration_us;
   video_player_cadence(player, &state->cadence_num, &state->cadence_den);
   state->cadence_unstable = video_player_cadence_unstable(player);
   state->dims = session->dims;
   state->paused = session->paused;
   state->seeking = session->seeking;
   state->seekable = session->seekable;
   state->seek_failed = session->seek_failed;
   state->seek_target_us = session->media_requested_us;
   return true;
}

static bool gfx_media_player_seek_internal(gfx_anim_preview_t *session,
      video_player_t *player, int64_t target_us, unsigned mix_rate,
      bool s16, int64_t wall_us, bool preserve_position)
{
   int64_t duration;
   if (!session || !player || !session->seekable) return false;
   if (mix_rate > 0x3fffffffU) mix_rate = 0;
   if (target_us < 0) target_us = 0;
   duration = image_transfer_anim_stream_duration_ns(session->stream, session->type);
   duration = duration > 0 ? duration / 1000 : 0;
   duration = duration > session->timeline_start_us ? duration - session->timeline_start_us : 0;
   if (duration && target_us > duration) target_us = duration;
   if (!video_player_seek(player, target_us)) return false;
   session->media_requested_us = target_us;
   gfx_anim_preview_clock(session, wall_us);
   return gfx_anim_preview_seek_request(session, mix_rate, s16, preserve_position);
}

bool gfx_media_player_seek(gfx_anim_preview_t *session,
      video_player_t *player, int64_t target_us, unsigned mix_rate,
      bool s16, int64_t wall_us)
{
   return gfx_media_player_seek_internal(session, player, target_us, mix_rate,
         s16, wall_us, false);
}

bool gfx_media_player_select_audio(gfx_anim_preview_t *session,
      video_player_t *player, int index, unsigned mix_rate, bool s16, int64_t wall_us)
{
   gfx_media_playback_state_t state;
   unsigned i;
   int previous;
   if (!session || !mix_rate || mix_rate > 0x3fffffffU) return false;
   for (i = 0; i < session->audio_track_count; i++)
      if (session->audio_tracks[i].info.index == index
            && session->audio_tracks[i].supported) break;
   if (i == session->audio_track_count
         || !gfx_media_player_state(session, player, wall_us, &state)) return false;
   previous = retro_atomic_load_acquire_int(&session->requested_audio_track);
   if (!gfx_anim_preview_audio_set_track(session, index)) return false;
   if (gfx_media_player_seek_internal(session, player, state.position_us, mix_rate,
            s16, wall_us, true))
      return true;
   retro_atomic_store_release_int(&session->requested_audio_track, previous);
   return false;
}

enum video_player_state gfx_media_player_poll(gfx_anim_preview_t *session,
      video_player_t *player, int64_t wall_us)
{
   int64_t now = session ? gfx_anim_preview_clock(session, wall_us) : wall_us;
   enum video_player_state result = video_player_poll(player, now);
   if (result == VIDEO_PLAYER_SEEK_FAILED)
   {
      if (session && session->seeking)
      {
         gfx_anim_preview_seek_cancel(session);
         video_player_set_paused(player, true, now);
      }
      return VIDEO_PLAYER_PLAYING;
   }
   if (result != VIDEO_PLAYER_ENDED && session && video_player_started(player))
   {
      int64_t position_us;
      if (session->seeking && video_player_seek_position(player, &position_us))
         gfx_anim_preview_seek_commit(session, position_us);
      if (!session->playback_started)
      {
         session->media_clock_us = now;
         session->media_clock_valid = true;
         session->playback_started = true;
         gfx_anim_preview_audio_begin(session);
      }
   }
   return result;
}
#endif

#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CONTROLS)
static bool gfx_media_inside(const gfx_media_rect_t *r, int x, int y)
{
   return r->w > 0 && r->h > 0 && x >= r->x && y >= r->y
      && x - r->x < r->w && y - r->y < r->h;
}

static unsigned gfx_media_audio_count(const gfx_media_target_t *target)
{
   unsigned i, count = 0;
   if (!target->select_audio || !target->audio_tracks) return 0;
   for (i = 0; i < target->audio_track_count; i++)
      if (target->audio_tracks[i].supported) count++;
   return count;
}

static unsigned gfx_media_audio_current(const gfx_media_target_t *target)
{
   unsigned i;
   for (i = 0; i < target->audio_track_count; i++)
      if (target->audio_tracks[i].supported
            && (target->audio_track_index < 0
               || target->audio_tracks[i].info.index == target->audio_track_index)) return i;
   return target->audio_track_count;
}

/* Losing a pointer gesture must not turn gamepad navigation into seeks. */
void gfx_media_controls_cancel_pointer(gfx_media_controls_t *c)
{
   if (!c) return;
   c->pan_capture = c->pan_moved = false;
   c->held = c->dragging = false;
   c->hover = c->press_target = -1;
   c->release_inhibit = true;
}

void gfx_media_controls_cancel(gfx_media_controls_t *c)
{
   if (!c) return;
   gfx_media_controls_cancel_pointer(c);
   c->row_focus = false;
}

void gfx_media_controls_reset(gfx_media_controls_t *c)
{
   if (!c) return;
   memset(c, 0, sizeof(*c));
   c->last_x = c->last_y = c->hover = c->press_target = -1;
}

void gfx_media_controls_configure(gfx_media_controls_t *c,
      unsigned seek_seconds, unsigned hide_seconds)
{
   if (!c) return;
   c->seek_seconds = seek_seconds && seek_seconds <= 600 ? seek_seconds : 5;
   c->hide_seconds = hide_seconds <= 60 ? hide_seconds : 3;
   c->configured = true;
}

static int64_t gfx_media_drag_position(const gfx_media_controls_t *c, int x)
{
   int offset = x - c->layout.timeline.x;
   int width = c->layout.timeline.w;
   int64_t duration = c->playback.duration_us;
   if (width <= 0 || duration <= 0 || offset <= 0) return 0;
   if (offset >= width) return duration;
   return (duration / width) * offset + (duration % width) * offset / width;
}

static bool gfx_media_refresh_playback(gfx_media_controls_t *c,
      const gfx_media_target_t *target, int64_t now)
{
   int64_t previous_duration = c->playback.duration_us;
   if (!target->state(target->user, now, &c->playback))
   {
      gfx_media_controls_reset(c);
      return false;
   }
   /* A drag cannot span a gap in the seekable timeline. */
   if (c->dragging && (!c->playback.seekable || c->playback.duration_us <= 0))
      gfx_media_controls_cancel_pointer(c);
   else if (c->dragging && c->playback.duration_us != previous_duration)
      c->drag_us = gfx_media_drag_position(c, c->last_x);
   return true;
}

/* Split the space between buttons at its midpoint. Hover, press and
 * release must agree, including beside the wider Shaders button. */
static int gfx_media_button_at(const gfx_media_controls_t *c, int x, int y)
{
   const gfx_media_rect_t *buttons = c->layout.buttons;
   const gfx_media_rect_t *panel = &c->layout.panel;
   int count = (int)GFX_MEDIA_COUNT(c->layout);
   int i, bottom;
   if (c->layout.custom)
   {
      for (i = count - 1; i >= 0; i--)
         if (gfx_media_inside(GFX_MEDIA_BUTTON(c->layout, i), x, y))
            return i;
      return -1;
   }
   if (!count || x < buttons[0].x ||
         x >= buttons[count-1].x + buttons[count-1].w)
      return -1;
   bottom = buttons[0].y + buttons[0].h;
   /* Use half the empty padding, leaving the panel edge and any
    * separate caption row outside the button targets. */
   if (y >= bottom && ((!c->target.image && c->target.subtitle_tracks &&
         !c->target.compact_captions) || y >= (bottom + panel->y + panel->h) / 2))
      return -1;
   /* Share the vertical gap with the timeline. A near miss just
    * above Play should not jump to a different playback position. */
   if (y < buttons[0].y)
   {
      int top = c->target.image ?
            buttons[0].y - (buttons[0].y - panel->y) / 2 :
            (c->layout.timeline.y + c->layout.timeline.h + buttons[0].y) / 2;
      if (y < top)
         return -1;
   }
   for (i = 0; i + 1 < count; i++)
      if (x < (buttons[i].x + buttons[i].w + buttons[i+1].x) / 2)
         break;
   return i;
}

static void gfx_media_update_hover(gfx_media_controls_t *c, int x, int y)
{
   if (c->suppress_hover)
      return;
   c->hover = gfx_media_button_at(c, x, y);
   if (c->hover < 0 && (gfx_media_inside(&c->layout.panel, x, y) ||
         (c->layout.custom && gfx_media_inside(&c->layout.timeline, x, y))))
      c->hover = (int)GFX_MEDIA_COUNT(c->layout);
}

static unsigned gfx_media_base_buttons(const gfx_media_target_t *target)
{
   return target->image ? 0 : target->settings ? 7 : target->step ? 6 : 4;
}

/* Input can refresh seekability between layout updates. Dispatch and
 * draw the audio selector only in a slot reserved by the current layout. */
static bool gfx_media_has_audio_button(const gfx_media_controls_t *c)
{
   return !c->target.image && c->layout.button_count > gfx_media_base_buttons(&c->target)
      + (c->target.subtitle_tracks ? 1u : 0u) + (c->target.shaders ? 1u : 0u);
}

/* Audio, Subtitles and Shaders are appended in that order. Keep the
 * selected action when an earlier button appears or disappears. */
static unsigned gfx_media_remap_focus(const gfx_media_controls_t *c,
      const gfx_media_target_t *target, unsigned count, unsigned old_end)
{
   unsigned end     = count;
   if (c->focus >= old_end || target->image || c->target.image)
      return 0;
   if (c->target.shaders)
   {
      old_end--;
      if (c->focus == old_end)
         return target->shaders ? end - 1 : 0;
   }
   if (target->shaders)
      end--;
   if (c->target.subtitle_tracks && c->focus == old_end - 1)
      return target->subtitle_tracks ? end - 1 : 0;
   if (target->subtitle_tracks)
      end--;
   if (c->focus >= gfx_media_base_buttons(&c->target))
      return end > gfx_media_base_buttons(target) ? end - 1 : 0;
   return c->focus < gfx_media_base_buttons(target) ? c->focus : 0;
}

/* Both the player and editor write geometry directly into their own layout.
 * Return whether the previous pointer targets need to be invalidated. */
static bool gfx_media_build_layout(gfx_media_layout_t *layout,
      unsigned width, unsigned height, unsigned scale, int count,
      bool dock, bool image, bool captions, bool shaders, bool top)
{
   int unit, gap, outer, bw, i, left, extra = 0;
   bool layout_changed;
   unit = (int)height / 24;
   /* Scale the automatic size before fitting the row. This is the single
    * geometry source for drawing, subtitle clearance and pointer input. */
   if (unit < 16) unit = 16;
   if (unit > 72) unit = 72;
   if (scale >= 75 && scale <= 200 && scale != 100)
      unit = (unit * (int)scale + 50) / 100;
   /* In portrait, height alone can make the gaps wider than the
    * toolbar. Budget for each button plus the gaps and outer margins. */
   if (unit > (int)width / (count + 3))
      unit = (int)width / (count + 3);
   if (unit < 16) unit = 16;
   if (unit > (int)height / 6)
      unit = (int)height / 6;
   gap = unit / 3;
   /* Even at the minimum unit, leave most of the width for buttons. */
   if (gap > (int)width / (4 * (count + 3)))
      gap = (int)width / (4 * (count + 3));
   outer = dock ? 0 : gap;
   /* A resize can move the timeline or put a new button under a
    * held pointer. Cancel before replacing the original hit boxes. */
   layout_changed = layout->unit != unit
         || layout->panel.x != outer
         || layout->panel.w != (int)width - 2 * outer
         || layout->top != top
         || (top ? layout->panel.y != MAX(18, (int)height / 12)
                 : layout->panel.y + layout->panel.h != (int)height - outer)
         || layout->button_count != (unsigned)count;
   layout->unit = unit;
   layout->panel.x = outer;
   layout->panel.w = (int)width - 2 * outer;
   layout->panel.h = image ? unit + 2 * gap
      : (captions ? 4 : 3) * unit + 3 * gap;
   /* Leave room for the menu header above a top-aligned toolbar. */
   layout->top = top;
   layout->panel.y = top ? MAX(18, (int)height / 12)
         : (int)height - layout->panel.h - outer;
   layout->timeline.x = 2 * gap;
   layout->timeline.y = layout->panel.y + unit + gap;
   layout->timeline.w = (int)width - 4 * gap;
   layout->timeline.h = unit / 2;
   layout->shortcut_count = 0;
   layout->extra = NULL;
   layout->custom = false;
   layout->style = 0;
   layout->timeline_style = 0;
   memset(layout->button_style, 0, sizeof(layout->button_style));
   layout->clock = layout->timeline;
   layout->clock.y = layout->panel.y;
   layout->clock.h = unit;
   layout->track = layout->clock;
   layout->track.w /= 4;
   layout->button_count = (unsigned)count;
   bw = (layout->panel.w - (count + 1) * gap) / count;
   if (bw > 3 * unit) bw = 3 * unit;
   /* The final Shaders label needs more space than transport symbols.
    * Keep at least a square target for each neighbour when borrowing. */
   if (shaders && bw >= unit)
   {
      int available = layout->panel.w - (count + 1) * gap;
      int remaining = (available - 4 * unit) / (count > 1 ? count - 1 : 1);
      if (count > 1 && remaining < bw)
         bw = remaining > unit ? remaining : unit;
      extra = available - count * bw;
      if (extra > 4 * unit - bw)
         extra = 4 * unit - bw;
   }
   left = ((int)width - (count * bw + extra + (count - 1) * gap)) / 2;
   for (i = 0; i < count; i++)
   {
      layout->buttons[i].x = left + i * (bw + gap);
      layout->buttons[i].y = layout->panel.y
         + (image ? gap : 2 * unit + gap);
      layout->buttons[i].w = bw + (i == count - 1 ? extra : 0);
      layout->buttons[i].h = unit;
   }
   return layout_changed;
}

/* Position is a fraction of available travel. Width and height are
 * multiples of 5% of the automatic size. Zero preserves automatic layout. */
void gfx_media_place(gfx_media_rect_t *r, unsigned value, int w, int h)
{
   int sx = (value >> 18) & 63, sy = (value >> 24) & 63;
   if (value & MEDIA_SLOT_HIDDEN)
      r->w = r->h = 0;
   else if (sx && sy)
   {
      r->w = MIN(w, MAX(6, (r->w * sx + 10) / 20));
      r->h = MIN(h, MAX(6, (r->h * sy + 10) / 20));
      r->x = ((w - r->w) * (int)(value & 511) + 255) / 511;
      r->y = ((h - r->h) * (int)((value >> 9) & 511) + 255) / 511;
   }
}

void gfx_media_place_button(gfx_media_rect_t *r, unsigned value,
      int w, int h, unsigned appearance)
{
   gfx_media_place(r, value, w, h);
   if (MEDIA_SHAPE(appearance) && r->w && r->h)
   {
      int side = MIN(r->w, r->h);
      if (((value >> 18) & 63) && ((value >> 24) & 63))
      {
         /* A dragged button uses all available travel at its new size. */
         r->x = ((w - side) * (int)(value & 511) + 255) / 511;
         r->y = ((h - side) * (int)((value >> 9) & 511) + 255) / 511;
      }
      else
      {
         r->x += (r->w - side) / 2;
         r->y += (r->h - side) / 2;
      }
      r->w = r->h = side;
   }
}

/* Each local nibble is zero for inheritance, otherwise value + 1.
 * Keep independent fields so a color override still follows global opacity. */
unsigned gfx_media_button_style(unsigned shared, unsigned local)
{
   unsigned shape = MEDIA_SHAPE(local);
   unsigned icon = local & 0xc000;
   unsigned shift;
   for (shift = 0; shift < 12 && local; shift += 4, local >>= 4)
   {
      unsigned field = local & 15;
      if (field && field <= (shift ? 11u : 8u))
         shared = (shared & ~(15u << shift)) | ((field-1) << shift);
   }
   if (shape)
   {
      unsigned radius = shape == MEDIA_SHAPE_CIRCLE ? 10 :
            shape == MEDIA_SHAPE_ROUNDED ? 5 : 0;
      return icon | (shape << 12) | (radius << 8) | (shared & 255);
   }
   return icon | (shared & 0xfff);
}

static gfx_media_extra_button_t *gfx_media_reserve(gfx_media_extra_buffer_t *buffer,
      unsigned count)
{
   if (!buffer || !count || count > MEDIA_SLOT_LIMIT - MEDIA_SLOT_COUNT)
      return NULL;
   if (count > buffer->capacity)
   {
      gfx_media_extra_button_t *data = (gfx_media_extra_button_t*)
            realloc(buffer->data, count * sizeof(*data));
      if (!data)
         return NULL;
      buffer->data = data;
      buffer->capacity = count;
   }
   return buffer->data;
}

static void gfx_media_customize(gfx_media_layout_t *l,
      const gfx_media_target_t *t, int w, int h)
{
   unsigned i, base = gfx_media_base_buttons(t);
   unsigned end = l->button_count - !!t->shaders;
   unsigned char native[MEDIA_SLOT_TIMELINE];
   if (t->image)
      return;
   memset(native, 0xff, sizeof(native));
   l->style = t->style;
   l->timeline_style = (unsigned short)t->appearance[MEDIA_SLOT_TIMELINE];
   for (i = 0; i < l->button_count; i++)
   {
      unsigned slot = i < base ? i : i == end ? MEDIA_SLOT_SHADER :
            t->subtitle_tracks && i + 1 == end ? MEDIA_SLOT_CC : MEDIA_SLOT_AUDIO;
      native[slot] = (unsigned char)i;
      l->button_style[i] = (unsigned short)gfx_media_button_style(t->style, t->appearance[slot]);
      if (t->placement[slot])
         l->custom = true;
      gfx_media_place_button(&l->buttons[i], t->placement[slot], w, h,
            t->appearance[slot]);
   }
   if (t->extra)
      l->extra = gfx_media_reserve(t->extra_buffer, t->extra_count);
   for (i = 0; i < MEDIA_SHORTCUTS + (l->extra ? t->extra_count : 0); i++)
   {
      unsigned index = l->button_count + i;
      const gfx_media_shortcut_t *item = i < MEDIA_SHORTCUTS ? NULL : &t->extra[i-MEDIA_SHORTCUTS];
      unsigned value = item ? item->placement : t->placement[MEDIA_SLOT_SHORTCUT+i];
      unsigned binding = item ? item->binding : t->shortcut[i];
      unsigned action = binding & 15;
      unsigned seconds = binding >> 4;
      unsigned style;
      gfx_media_rect_t *r = GFX_MEDIA_BUTTON(*l, index);
      if (item)
         memset(&GFX_MEDIA_AT(*l, index), 0, sizeof(*l->extra));
      else
      {
         memset(r, 0, sizeof(*r));
         l->binding[i] = 0;
         l->interval[i] = 0;
      }
      if (!value || (value & MEDIA_SLOT_HIDDEN) || action >= MEDIA_SLOT_TIMELINE ||
            native[action] == 0xff)
         continue;
      /* A duplicate remains usable even if the original is hidden. */
      r->w = MIN(3*l->unit, (w - l->unit) / 7);
      r->h = l->unit;
      r->x = (w-r->w) / 2;
      r->y = (h-r->h) / 2;
      style = gfx_media_button_style(t->style,
            item ? item->appearance : t->appearance[MEDIA_SLOT_SHORTCUT+i]);
      gfx_media_place_button(r, value, w, h, style);
      if (seconds > 600)
         seconds = 0;
      if (item)
      {
         GFX_MEDIA_AT(*l, index).style = style;
         GFX_MEDIA_AT(*l, index).binding = native[action];
         GFX_MEDIA_AT(*l, index).interval = seconds;
      }
      else
      {
         l->button_style[index] = (unsigned short)style;
         l->binding[i] = native[action];
         l->interval[i] = (unsigned short)seconds;
      }
      l->shortcut_count = i+1;
      l->custom = true;
   }
   if (t->placement[MEDIA_SLOT_TIMELINE])
   {
      l->custom = true;
      gfx_media_place(&l->timeline, t->placement[MEDIA_SLOT_TIMELINE], w, h);
   }
   gfx_media_place(&l->clock, t->placement[MEDIA_SLOT_CLOCK], w, h);
   if (t->placement[MEDIA_SLOT_TRACK])
      gfx_media_place(&l->track, t->placement[MEDIA_SLOT_TRACK], w, h);
   else
      l->track.w = 0;
}

bool gfx_media_preview_layout(gfx_media_layout_t *layout, unsigned width,
      unsigned height, unsigned scale, bool top)
{
   if (!layout || width < 96 || height < 96 || width > 65535 || height > 65535)
      return false;
   memset(layout, 0, sizeof(*layout));
   gfx_media_build_layout(layout, width, height, scale, 7, false, false, false, false, top);
   return true;
}

void gfx_media_controls_visibility(gfx_media_controls_t *c, int64_t now)
{
   if (!c->hide_seconds) c->visible = true;
   if (c->hide_seconds && !c->playback.paused && !c->playback.seeking && !c->row_focus
         && !c->dragging && c->hover < 0 && now > c->last_activity
         && (uint64_t)now - (uint64_t)c->last_activity > (uint64_t)c->hide_seconds * 1000000)
      c->visible = false;
   if (c->playback.paused || c->playback.seeking || c->row_focus || c->dragging)
      c->visible = true;
}

bool gfx_media_controls_update(gfx_media_controls_t *c, const gfx_media_target_t *target,
      unsigned width, unsigned height, int64_t now)
{
   int count;
   unsigned old_count;
   bool bars_hidden, layout_changed;
   if (!c) return false;
   bars_hidden = c->statusbars_hidden;
   if (!target || !target->user || !target->state || (!target->image && (!target->pause || (!target->seek && !target->dvd_command)))
         || width < 96 || height < 96 || width > 65535 || height > 65535)
   {
      gfx_media_controls_reset(c);
      return false;
   }
   if (c->target.user != target->user || c->target.identity != target->identity
         || c->target.state != target->state)
   {
      unsigned seek_seconds = c->configured ? c->seek_seconds : 5;
      unsigned hide_seconds = c->configured ? c->hide_seconds : 3;
      unsigned scale_percent = c->scale_percent;
      gfx_media_controls_reset(c);
      c->scale_percent = scale_percent;
      c->statusbars_hidden = bars_hidden;
      gfx_media_controls_configure(c, seek_seconds, hide_seconds);
      c->target = *target;
      c->release_inhibit = true;
      c->last_activity = now;
      c->visible = true;
   }
   if (!gfx_media_refresh_playback(c, target, now))
      return false;
   count = gfx_media_base_buttons(target)
      + (target->subtitle_tracks ? 1 : 0)
      + (c->playback.seekable && gfx_media_audio_count(target) > 1 ? 1 : 0);
   if (target->shaders) count++;
   if (target->image) count = 2 + (target->spread ? 1 : 0) + (target->document_page ? 2 : 0) + (target->chapter ? 2 : 0) + (target->shaders ? 1 : 0);
   if (!count) { gfx_media_controls_reset(c); return false; }
   old_count = c->layout.button_count;
   layout_changed = gfx_media_build_layout(&c->layout, width, height, c->scale_percent,
         count, bars_hidden || target->docked, target->image,
         target->subtitle_tracks && !target->compact_captions, !!target->shaders,
         target->controls_top && !target->image)
         || c->target.subtitle_tracks != target->subtitle_tracks
         || c->target.compact_captions != target->compact_captions
         || !!c->target.shaders != !!target->shaders
         || gfx_media_base_buttons(&c->target) != gfx_media_base_buttons(target);
   gfx_media_customize(&c->layout, target, width, height);
   if (memcmp(c->target.placement, target->placement, sizeof(target->placement)) ||
         memcmp(c->target.shortcut, target->shortcut, sizeof(target->shortcut)))
      layout_changed = true;
   if (layout_changed)
   {
      if (c->focus >= old_count && old_count)
         c->focus = count + (c->focus - old_count);
      else
         c->focus = gfx_media_remap_focus(c, target, (unsigned)count, old_count);
   }
   if (target->extra_count != c->target.extra_count)
      layout_changed = true;
   c->target = *target;
   /* The configuration may be replaced while controls are hidden. */
   c->target.extra = NULL;
   if (layout_changed && c->held)
      gfx_media_controls_cancel_pointer(c);
   c->pan_width = width;
   c->pan_height = height;
   if (c->focus >= GFX_MEDIA_COUNT(c->layout)) c->focus = 0;
   if (!GFX_MEDIA_BUTTON(c->layout, c->focus)->w)
      c->row_focus = false;
   /* A visible toolbar can move under a stationary pointer before
    * auto-hide runs. Ignore coordinates from a cancelled gesture. */
   if (layout_changed && c->visible && !c->release_inhibit)
      gfx_media_update_hover(c, c->last_x, c->last_y);
   gfx_media_controls_visibility(c, now);
   return true;
}

static bool gfx_media_button_seek(gfx_media_controls_t *c,
      int64_t position, int64_t now)
{
   if (!c->target.seek(c->target.user, position, now))
      return false;
   /* Releasing a pending drag must not undo the newer seek. */
   if (c->dragging)
      gfx_media_controls_cancel_pointer(c);
   return true;
}

static bool gfx_media_dispatch(gfx_media_controls_t *c, unsigned button, unsigned seconds, int64_t now)
{
   int64_t position = c->playback.seek_failed ? c->playback.seek_target_us
      : c->playback.position_us;
   const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
   int64_t step = (int64_t)(seconds ? seconds : 5) * 1000000;
   if (c->target.image && button < 2)
   {
      gfx_media_image_zoom_step(c, button != 0);
      return true;
   }
   if (c->target.document_page && (button == 2 || button == 3))
      return (c->target.directions & (button == 2 ? 1u : 2u)) &&
            c->target.document_page(c->target.user, button == 3);
   if (c->target.chapter && (button == 4 || button == 5))
      return c->target.chapter(c->target.user, button == 5);
   if (c->target.spread && button + 1 + (c->target.shaders ? 1u : 0u) == c->layout.button_count)
   {
      bool changed=c->target.spread(c->target.user,c->target.source_path);
      if (changed) c->row_focus=false;
      return changed;
   }
   if (c->target.shaders && button + 1 == c->layout.button_count)
      return c->target.shaders && c->target.shaders(c->target.settings_user);
   if (c->target.image) return false;
   if (button == 0)
   {
      if (c->playback.paused && c->playback.seekable && c->playback.duration_us > 0
            && c->playback.position_us >= c->playback.duration_us
            && !gfx_media_button_seek(c, 0, now)) return false;
      return c->target.pause(c->target.user, !c->playback.paused, now);
   }
   if (button == 3 && c->target.dvd_command)
      return c->target.dvd_command(c->target.user,
            1u << RETRO_DEVICE_ID_JOYPAD_Y);
   if (button == gfx_media_base_buttons(&c->target) && gfx_media_has_audio_button(c))
   {
      unsigned i, current;
      if (!c->playback.seekable || gfx_media_audio_count(&c->target) < 2)
         return false;
      if (c->target.open_picker)
         return c->target.open_picker(c->target.settings_user, GFX_PICK_AUDIO);
      current = gfx_media_audio_current(&c->target);
      for (i = 0; i < c->target.audio_track_count; i++)
      {
         current = current + 1 < c->target.audio_track_count ? current + 1 : 0;
         if (c->target.audio_tracks[current].supported)
         {
            int index = c->target.audio_tracks[current].info.index;
            if (!c->target.select_audio(c->target.user, index, now)) return false;
            c->target.audio_track_index = index;
            return true;
         }
      }
      return false;
   }
   if (c->target.subtitle_tracks && button + 1 + (c->target.shaders ? 1 : 0) == c->layout.button_count)
   {
      if (c->target.open_picker)
         return c->target.open_picker(c->target.settings_user, GFX_PICK_SUBTITLE);
      c->subtitle_requested = true;
      return true;
   }
   if (button == 6)
      return c->target.settings && c->target.settings(c->target.settings_user);
   if (button >= 4)
   {
      unsigned mask = button == 4 ? 1 : 2;
      if (button >= 6 || !c->target.step || !(c->target.directions & mask)
            || !c->target.step(c->target.navigation_user, button == 4 ? -1 : 1))
         return false;
      /* The old target may still receive a release before the next frame. */
      if (c->held)
         gfx_media_controls_cancel_pointer(c);
      return true;
   }
   if (!c->playback.seekable) return false;
   if (button == 3)
   {
      if (!c->target.pause(c->target.user, true, now)) return false;
      return gfx_media_button_seek(c, 0, now);
   }
   position = button == 1 ? (position > step ? position - step : 0)
      : position > maximum - step ? maximum : position + step;
   return gfx_media_button_seek(c, position, now);
}

static bool gfx_media_button(gfx_media_controls_t *c, unsigned button, int64_t now)
{
   return gfx_media_dispatch(c, button, c->seek_seconds, now);
}

static bool gfx_media_activate_slot(gfx_media_controls_t *c, unsigned index, int64_t now)
{
   unsigned interval = GFX_MEDIA_INTERVAL(c->layout, index);
   if (GFX_MEDIA_BINDING(c->layout, index) == 3 && c->target.dvd_command && c->target.open_picker)
      return c->target.open_picker(c->target.settings_user, GFX_PICK_DVD);
   return gfx_media_dispatch(c, GFX_MEDIA_BINDING(c->layout, index),
         interval ? interval : c->seek_seconds, now);
}

unsigned gfx_media_page_directions(unsigned page, unsigned count, bool spread)
{
   if (page >= count) return 0;
   return (page ? 1u : 0u) | (count - page > (spread ? 2u : 1u) ? 2u : 0u);
}

/* Appended controls such as CC
 * can occupy the same indices as file navigation in smaller layouts. */
static bool gfx_media_can_focus(const gfx_media_controls_t *c, unsigned index)
{
   if (!GFX_MEDIA_BUTTON(c->layout, index)->w)
      return false;
   index = GFX_MEDIA_BINDING(c->layout, index);
   if (c->target.document_page && (index == 2 || index == 3))
      return (c->target.directions & (index == 2 ? 1u : 2u)) != 0;
   if (!index || index >= gfx_media_base_buttons(&c->target))
      return true;
   if (index <= 3)
      return c->playback.seekable || (index == 3 && c->target.dvd_command);
   if (index <= 5)
      return c->target.step && (c->target.directions & (index == 4 ? 1u : 2u));
   return true;
}

bool gfx_media_controls_action(gfx_media_controls_t *c,
      enum gfx_media_action action, int64_t now)
{
   if (!c || !c->target.user) return false;
   if (!gfx_media_refresh_playback(c, &c->target, now))
      return false;
   c->visible = true;
   c->last_activity = now;
   if (c->target.image && action != GFX_MEDIA_FOCUS
         && action != GFX_MEDIA_UNFOCUS && action != GFX_MEDIA_ACTIVATE
         && action != GFX_MEDIA_PREVIOUS && action != GFX_MEDIA_NEXT)
      return false;
   /* A parked pointer must not compete with directional focus or
    * keep the toolbar visible after leaving the button row. */
   if (!c->held && (action == GFX_MEDIA_FOCUS || action == GFX_MEDIA_UNFOCUS ||
         action == GFX_MEDIA_PREVIOUS || action == GFX_MEDIA_NEXT))
   {
      c->suppress_hover = true;
      c->hover = -1;
      c->mouse_tip = false;
   }
   switch (action)
   {
      case GFX_MEDIA_FOCUS:
         if (!gfx_media_can_focus(c, c->focus))
         {
            unsigned i;
            for (i = 0; i < GFX_MEDIA_COUNT(c->layout); i++)
               if (gfx_media_can_focus(c, i))
                  break;
            if (i == GFX_MEDIA_COUNT(c->layout))
               return false;
            c->focus = i;
         }
         c->row_focus = true;
         return true;
      case GFX_MEDIA_UNFOCUS: c->row_focus = false; return true;
      case GFX_MEDIA_PREVIOUS:
      case GFX_MEDIA_NEXT:
         if (c->row_focus)
         {
            unsigned count = GFX_MEDIA_COUNT(c->layout);
            unsigned step = action == GFX_MEDIA_PREVIOUS ? count - 1 : 1;
            unsigned remaining = count;
            while (remaining--)
            {
               c->focus = (c->focus + step) % count;
               if (gfx_media_can_focus(c, c->focus))
                  break;
            }
            return true;
         }
         return gfx_media_button(c, action == GFX_MEDIA_PREVIOUS ? 1 : 2, now);
      case GFX_MEDIA_ACTIVATE:
         /* Confirm plays or pauses a movie; an image has nothing to
          * play, so only its focused toolbar (Shaders) acts */
         if (c->target.image && !c->row_focus)
            return false;
         return c->row_focus ? gfx_media_activate_slot(c, c->focus, now) : gfx_media_button(c, 0, now);
      case GFX_MEDIA_PLAY:
         return !c->playback.paused || gfx_media_button(c, 0, now);
      case GFX_MEDIA_PAUSE:
         return c->playback.paused || c->target.pause(c->target.user, true, now);
      case GFX_MEDIA_PREVIOUS_FILE:
         return c->target.step && gfx_media_button(c, 4, now);
      case GFX_MEDIA_NEXT_FILE:
         return c->target.step && gfx_media_button(c, 5, now);
      case GFX_MEDIA_SETTINGS:
         return c->target.settings && gfx_media_button(c, 6, now);
      case GFX_MEDIA_STOP: return gfx_media_button(c, 3, now);
      case GFX_MEDIA_SEEK_BACK: return gfx_media_button(c, 1, now);
      case GFX_MEDIA_SEEK_FORWARD: return gfx_media_button(c, 2, now);
   }
   return false;
}

/* Use the padding around the painted timeline for seeking. The
 * transport buttons begin one layout unit below the track's top. */
static bool gfx_media_timeline_hit(const gfx_media_controls_t *c, int x, int y)
{
   gfx_media_rect_t hit = c->layout.timeline;
   int above = hit.h / 2;
   if (c->layout.custom)
      return gfx_media_inside(&hit, x, y) && gfx_media_button_at(c, x, y) < 0;
   hit.y -= above;
   hit.h = c->layout.unit + above;
   return !c->target.image && gfx_media_inside(&hit, x, y) &&
         gfx_media_button_at(c, x, y) < 0;
}

static float gfx_media_pan_axis(float pos, int delta, float travel)
{
   if (travel <= 0) return 0;
   pos += 2.0f * delta / travel;
   return pos < -1 ? -1 : pos > 1 ? 1 : pos;
}

static void gfx_media_pan_move(gfx_media_controls_t *c, int x, int y)
{
   float w = VIDEO_SCALE_W(c->target.image_dims);
   float h = VIDEO_SCALE_H(c->target.image_dims);
   float fit, scale;
   if (!w || !h || (x == c->last_x && y == c->last_y)) return;
   if (c->target.spread_active && c->target.scroll_spread && c->pan_height>0 && y!=c->last_y)
   {
      c->target.scroll_spread(c->target.user,(float)(c->last_y-y)/c->pan_height);
      c->pan_moved=true;
      if (!c->image_zoom) return;
   }
   fit = c->pan_width / w;
   if (fit * h > c->pan_height) fit = c->pan_height / h;
   scale = fit * (1.0f + 0.5f * c->image_zoom);
   c->pan_x = gfx_media_pan_axis(c->pan_x, x-c->last_x, w*scale-c->pan_width);
   c->pan_y = gfx_media_pan_axis(c->pan_y, y-c->last_y, h*scale-c->pan_height);
   c->pan_moved = true;
}

void gfx_media_controls_pointer(gfx_media_controls_t *c, int x, int y,
      bool pressed, bool valid, int64_t now)
{
   bool lost_release;
   if (!c || !c->target.user) return;
   if (!valid)
   {
      gfx_media_controls_cancel_pointer(c);
      return;
   }
   if (x != c->last_x || y != c->last_y || pressed)
   {
      c->suppress_hover = false;
      c->visible = true;
      c->last_activity = now;
   }
   gfx_media_update_hover(c, x, y);
   /* Hover takes over playback navigation. Keep the pad's target
    * through taps, captured gestures and picture navigation. */
   if (c->row_focus && !c->target.image && !pressed && !c->held &&
         !c->release_inhibit && c->last_x >= 0 &&
         (x != c->last_x || y != c->last_y) &&
         c->hover >= 0 && (unsigned)c->hover < GFX_MEDIA_COUNT(c->layout))
      c->row_focus = false;
   if (pressed && !c->release_inhibit && !c->held)
   {
      c->pan_capture = c->target.image && (c->image_zoom || c->target.spread_active) &&
            (c->statusbars_hidden || !gfx_media_inside(&c->layout.panel, x, y));
      c->pan_moved = false;
   }
   if (pressed && c->held && c->pan_capture)
      gfx_media_pan_move(c, x, y);
   c->last_x = x; c->last_y = y;
   /* A cancelled press may still be down. Recapturing it would
    * treat the next up sample as a lost release and block a new tap. */
   if (pressed && c->release_inhibit)
      return;
   if (pressed && !c->held)
      c->press_target = c->hover >= 0 && c->hover < (int)GFX_MEDIA_COUNT(c->layout) ? c->hover : -1;
   if (pressed && !c->held && c->playback.seekable && c->playback.duration_us > 0
         && gfx_media_timeline_hit(c, x, y))
      c->dragging = true;
   if (pressed && c->dragging) c->drag_us = gfx_media_drag_position(c, x);
   /* Release commands come from the menu's pointer-up edge. A reset or
    * lost release cancels, rather than committing a stale drag later. */
   lost_release = !pressed && c->held;
   if (lost_release)
   {
      bool moved = c->pan_moved;
      gfx_media_controls_cancel_pointer(c);
      c->pan_moved = moved; /* The menu may deliver pointer-up after polling. */
   }
   c->held = pressed;
   if (!pressed && !lost_release) c->release_inhibit = false;
}

void gfx_media_controls_release(gfx_media_controls_t *c, int x, int y,
      int64_t now)
{
   int i;
   if (!c || !c->target.user) return;
   if (c->pan_capture || c->pan_moved)
   {
      /* Only held samples describe motion. A tap release can report the
       * press origin, and a lifted touchscreen can report (0, 0). */
      gfx_media_controls_cancel_pointer(c);
      return;
   }
   if (c->release_inhibit) return;
   if (!gfx_media_refresh_playback(c, &c->target, now) || c->release_inhibit)
      return;
   c->visible = true; c->last_activity = now;
   if (c->dragging || (!c->held && gfx_media_timeline_hit(c, x, y)))
   {
      if (c->playback.seekable && c->playback.duration_us > 0)
         c->target.seek(c->target.user, gfx_media_drag_position(c, x), now);
   }
   else
   {
      i = gfx_media_button_at(c, x, y);
      if (i >= 0 && (!c->held || c->press_target == i))
         gfx_media_activate_slot(c, (unsigned)i, now);
   }
   c->held = c->dragging = false;
   c->press_target = -1;
}

static bool gfx_media_thumbnail_state(void *user, int64_t now,
      gfx_media_playback_state_t *out)
{ return gfx_thumbnail_get_playback_state((gfx_thumbnail_t*)user, now, out); }
static bool gfx_media_thumbnail_pause(void *user, bool paused, int64_t now)
{ return gfx_thumbnail_set_paused((gfx_thumbnail_t*)user, paused, now); }
static bool gfx_media_thumbnail_seek(void *user, int64_t target, int64_t now)
{ return gfx_thumbnail_seek((gfx_thumbnail_t*)user, target, now); }

static bool gfx_media_thumbnail_audio(void *user, int index, int64_t now)
{ return gfx_thumbnail_select_audio((gfx_thumbnail_t*)user, index, now); }

static bool gfx_media_thumbnail_request_audio(void *user, int index)
{ return gfx_thumbnail_request_audio((gfx_thumbnail_t*)user, index); }

void gfx_media_controls_audio_target(gfx_media_target_t *target,
      const gfx_anim_preview_t *session,
      bool (*select_audio)(void *user, int index, int64_t now),
      bool (*request_audio)(void *user, int index))
{
   if (!target) return;
   target->audio_tracks = session ? session->audio_tracks : NULL;
   target->audio_track_count = session ? session->audio_track_count : 0;
   target->audio_track_index = session
      ? retro_atomic_load_acquire_int(&session->requested_audio_track) - 1 : -1;
   target->select_audio = session ? select_audio : NULL;
   target->request_audio = session ? request_audio : NULL;
}

void gfx_media_controls_thumbnail_target(gfx_thumbnail_t *thumbnail, gfx_media_target_t *out)
{
   if (!out) return;
   memset(out, 0, sizeof(*out));
   if (!thumbnail) return;
#ifdef HAVE_MENU_DVD
   if (thumbnail->dvd_player)
   {
      gfx_dvd_player_target(thumbnail, out);
      return;
   }
#endif
   out->user = thumbnail;
   out->identity = GFX_WEB_MOVIE(thumbnail) ? (void*)GFX_WEB_MOVIE(thumbnail) : thumbnail->anim_sess;
   out->source_path = thumbnail->anim_sess
      ? ((const gfx_anim_preview_t*)thumbnail->anim_sess)->path : NULL;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (thumbnail->music_player)
   {
      out->identity = thumbnail->music_player;
      out->source_path = gfx_music_player_path((const gfx_music_player_t*)thumbnail->music_player);
   }
#endif
   out->state = gfx_media_thumbnail_state;
   out->pause = gfx_media_thumbnail_pause;
   out->seek = gfx_media_thumbnail_seek;
   gfx_media_controls_audio_target(out, (const gfx_anim_preview_t*)thumbnail->anim_sess,
         gfx_media_thumbnail_audio, gfx_media_thumbnail_request_audio);
}

void gfx_media_controls_publish(const gfx_media_controls_t *c, gfx_media_mailbox_t *m)
{
   unsigned slot;
   gfx_media_view_t *v;
   if (!m) return;
   slot = gfx_media_write_slot(&m->slots);
   v = &m->views[slot];
   memset(v, 0, sizeof(*v));
   v->timeline_hover_x = -1;
   if (c)
   {
      v->settings_preview = c->settings_preview;
      v->statusbars_hidden = c->statusbars_hidden;
      v->external_image = c->external_image;
   }
   if (c && c->target.user)
   {
      unsigned count = c->layout.shortcut_count > MEDIA_SHORTCUTS ?
            c->layout.shortcut_count - MEDIA_SHORTCUTS : 0;
      /* The reader owns its slot until the next receive. */
      v->layout = c->layout;
      v->layout.extra = gfx_media_reserve(&m->extra[slot], count);
      if (count && !v->layout.extra)
      {
         memset(v, 0, sizeof(*v));
         v->timeline_hover_x = -1;
         gfx_media_publish_slot(&m->slots, slot);
         return;
      }
      if (count)
         memcpy(v->layout.extra, c->layout.extra, count * sizeof(*v->layout.extra));
      v->playback = c->playback;
      v->drag_us = c->drag_us;
      if (c->visible && !c->held && !c->dragging &&
            c->hover == (int)GFX_MEDIA_COUNT(c->layout) &&
            c->playback.seekable && c->playback.duration_us > 0 &&
            gfx_media_timeline_hit(c,c->last_x,c->last_y))
      {
         v->timeline_hover_x = c->last_x;
         v->hover_us = gfx_media_drag_position(c,c->last_x);
      }
      v->queue_position = c->target.queue_position;
      v->queue_count = c->target.queue_count;
      v->focus = c->focus;
      v->seek_seconds = c->seek_seconds ? c->seek_seconds : 5;
      v->directions = c->target.directions;
      v->subtitle_tracks = c->target.subtitle_tracks;
      v->subtitle_active = c->subtitle_active;
      v->mouse_tip = c->mouse_tip;
      v->compact_captions = c->target.compact_captions;
      v->shaders = c->target.shaders != NULL;
      v->image = c->target.image;
      v->pages = c->target.document_page != NULL;
      v->chapters = c->target.chapter != NULL;
      v->spread = c->target.spread != NULL;
   v->spread_active = c->target.spread_active;
   v->image_zoom = c->image_zoom;
      v->pan_x = c->pan_x;
      v->pan_y = c->pan_y;
      v->dvd = c->target.dvd_command != NULL;
      v->audio_tracks = gfx_media_has_audio_button(c);
      if (c->target.select_audio && c->target.audio_tracks && c->target.audio_track_count)
      {
         unsigned current = gfx_media_audio_current(&c->target);
         if (current < c->target.audio_track_count)
         {
            v->audio_track_number = current + 1;
            memcpy(v->audio_language, c->target.audio_tracks[current].language,
                  sizeof(v->audio_language));
            v->audio_language[sizeof(v->audio_language) - 1] = '\0';
         }
      }
      v->hover = c->hover;
      v->button_pressed = c->held && !c->dragging &&
            c->press_target >= 0 && c->press_target == c->hover;
      v->visible = c->visible;
      v->row_focus = c->row_focus;
      v->dragging = c->dragging;
   }
   gfx_media_publish_slot(&m->slots, slot);
}

bool gfx_media_controls_consume(gfx_media_mailbox_t *m, gfx_media_view_t *out)
{
   if (!m || !out || !gfx_media_receive_slot(&m->slots))
      return false;
   *out = m->views[gfx_media_read_slot(&m->slots)];
   return true;
}
#endif

#if !defined(GFX_MEDIA_ONLY) || defined(GFX_MEDIA_WITH_CPU)

static int gfx_media_cpu_start(void *user, unsigned width,
      unsigned height, unsigned num_slots)
{
   gfx_media_cpu_t *p = (gfx_media_cpu_t*)user;
   uint64_t pixels = (uint64_t)width * height;
   unsigned i;
   unsigned cw = VIDEO_SCALE_W(p->downscale_box_dims), chh = VIDEO_SCALE_H(p->downscale_box_dims);
   if (!width || !height || !num_slots || num_slots > 2
         || pixels > (size_t)-1 / sizeof(uint32_t)
         || !gfx_anim_preview_mem_ok(p->session, pixels))
      return -1;
   /* Wanted within a box smaller than the frame, from a source that
    * gives its planes: those, read where the decoder keeps them or
    * packed into the slots, made into pixels at the box's size when
    * presented - the decode converts no pixel the caller does not
    * keep */
   if (     cw && chh && (width > cw || height > chh)
         && image_transfer_anim_stream_can_planar(p->session->stream,
               p->session->type))
   {
      size_t   sz = IMAGE_PIXFMT_FRAME_SIZE(IMAGE_PIXFMT_I420, width,
            height);
      unsigned dw = cw, dh = chh;
      if ((uint64_t)width * chh >= (uint64_t)height * cw)
         dh = (unsigned)(((uint64_t)height * cw + width / 2) / width);
      else
         dw = (unsigned)(((uint64_t)width * chh + height / 2) / height);
      if (!dw)
         dw = 1;
      if (!dh)
         dh = 1;
      for (i = 0; i < 2; i++)
      {
         free(p->slots[i]);
         p->slots[i] = NULL;
      }
      for (i = 0; i < num_slots; i++)
         if (!(p->slots[i] = (uint32_t*)malloc(sz)))
            return -1;
      free(p->downscale_out_pixels);
      free(p->downscale_out_planes);
      if (     !(p->downscale_out_pixels = (uint32_t*)malloc((size_t)dw * dh
                  * sizeof(uint32_t)))
            || !(p->downscale_out_planes = (uint8_t*)malloc(
                  IMAGE_YUV_SCALE_SCRATCH(dw, dh))))
         return -1;
      p->downscale_src_dims = VIDEO_SCALE_PACK(width, height);
      p->downscale_out_dims = VIDEO_SCALE_PACK(dw, dh);
      p->num_slots  = num_slots;
      return VIDEO_PLAYER_I420 | VIDEO_PLAYER_BORROW_PLANES
           | VIDEO_PLAYER_BORROW_STRIDED;
   }
   p->downscale_src_dims = 0;
   for (i = 0; i < num_slots; i++)
      if (!p->slots[i] && !(p->slots[i] = (uint32_t*)malloc(
                  (size_t)pixels * sizeof(uint32_t))))
         return -1;
   p->num_slots = num_slots;
   return 0;
}

static uint32_t *gfx_media_cpu_slot(void *user, unsigned slot)
{
   gfx_media_cpu_t *p = (gfx_media_cpu_t*)user;
   return slot < p->num_slots ? p->slots[slot] : NULL;
}

static enum video_player_present gfx_media_cpu_present(void *user,
      const video_player_frame_t *frame)
{
   gfx_media_cpu_t *p = (gfx_media_cpu_t*)user;
   video_player_frame_t view = *frame;
   if (view.hw || view.slot >= p->num_slots)
      return VIDEO_PLAYER_PRESENT_FAILED;
   if (p->downscale_src_dims)
   {
      /* the frame's planes made into the box's pixels: what the
       * caller is handed, ARGB words */
      unsigned sw = VIDEO_SCALE_W(p->downscale_src_dims);
      unsigned sh = VIDEO_SCALE_H(p->downscale_src_dims);
      unsigned dw = VIDEO_SCALE_W(p->downscale_out_dims);
      unsigned dh = VIDEO_SCALE_H(p->downscale_out_dims);
      if (view.planar)
         image_yuv_420_scale_rgb32(p->downscale_out_pixels, dw, dw, dh,
               view.planar->planes[0], view.planar->strides[0],
               view.planar->planes[1], view.planar->strides[1],
               view.planar->planes[2], view.planar->strides[2],
               view.planar->chroma_step, sw, sh, view.yuv,
               p->downscale_out_planes);
      else
      {
         const uint8_t *y  = (const uint8_t*)p->slots[view.slot];
         unsigned       cw = (sw + 1) >> 1;
         const uint8_t *cb = y + (size_t)sw * sh;
         const uint8_t *cr = cb + (size_t)cw * ((sh + 1) >> 1);
         image_yuv_420_scale_rgb32(p->downscale_out_pixels, dw, dw, dh, y, sw, cb, cw,
               cr, cw, 1, sw, sh, view.yuv, p->downscale_out_planes);
      }
      view.pixels = p->downscale_out_pixels;
      view.width  = dw;
      view.height = dh;
      view.native = true;
      view.planar = NULL;
      view.yuv    = 0;
   }
   else if (!view.pixels) view.pixels = p->slots[view.slot];
   return view.pixels && p->present && p->present(p->user, &view)
      ? VIDEO_PLAYER_PRESENT_DONE : VIDEO_PLAYER_PRESENT_FAILED;
}

static bool gfx_media_cpu_feed(void *user)
{
   return gfx_anim_preview_feed(((gfx_media_cpu_t*)user)->session);
}

gfx_media_cpu_t *gfx_media_cpu_new(gfx_anim_preview_t *session,
      gfx_media_cpu_present_t present, void *user, unsigned flags)
{
   gfx_media_cpu_t *p;
   video_player_sink_t sink;
   if (!session || !session->stream || !present
         || (flags & ~VIDEO_PLAYER_INLINE)) return NULL;
   if (!(p = (gfx_media_cpu_t*)calloc(1, sizeof(*p)))) return NULL;
   p->session = session;
   p->present = present;
   p->user = user;
   memset(&sink, 0, sizeof(sink));
   sink.user = p;
   sink.start = gfx_media_cpu_start;
   sink.slot_begin = gfx_media_cpu_slot;
   sink.present = gfx_media_cpu_present;
   sink.feed = gfx_media_cpu_feed;
   p->player = video_player_new(session->stream, session->type,
         session->loop_count, &sink, flags);
   if (!p->player)
   {
      free(p);
      return NULL;
   }
   video_player_set_seek_handler(p->player, gfx_anim_preview_seek_step, session);
   return p;
}

#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
gfx_media_cpu_t *gfx_media_cpu_new_music(const char *path,
      gfx_media_cpu_present_t present, void *user, unsigned dims)
{
   gfx_media_cpu_t *p;
   if (!present || !(p = (gfx_media_cpu_t*)calloc(1, sizeof(*p)))) return NULL;
   p->present = present;
   p->user = user;
   p->music_dims = dims;
   if (!(p->music = gfx_music_player_new(path)))
   {
      free(p);
      return NULL;
   }
   p->num_slots = 1;
   return p;
}

struct gfx_music_player *gfx_media_cpu_music(gfx_media_cpu_t *p)
{
   return p ? p->music : NULL;
}

void gfx_media_cpu_set_music_dims(gfx_media_cpu_t *p, unsigned dims)
{
   if (p && p->music) p->music_dims = dims;
}
#endif

enum video_player_state gfx_media_cpu_poll(gfx_media_cpu_t *p, int64_t wall_us)
{
   enum video_player_state result;
   if (!p || p->ended) return VIDEO_PLAYER_ENDED;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (p->music)
   {
      unsigned width = VIDEO_SCALE_W(p->music_dims), height = VIDEO_SCALE_H(p->music_dims);
      size_t bytes = (size_t)width * height * sizeof(uint32_t);
      if (gfx_music_player_take_completed(p->music))
      {
         p->ended = p->completed_pending = true;
         return VIDEO_PLAYER_ENDED;
      }
      if (bytes > p->music_capacity)
      {
         free(p->slots[0]);
         if (!(p->slots[0] = (uint32_t*)malloc(bytes)))
         {
            p->music_capacity = 0;
            return VIDEO_PLAYER_PLAYING;
         }
         p->music_capacity = bytes;
      }
      if (gfx_music_player_render(p->music, p->slots[0],
               width * sizeof(uint32_t), p->music_dims, false, wall_us))
      {
         video_player_frame_t frame;
         memset(&frame, 0, sizeof(frame));
         frame.pixels = p->slots[0];
         frame.width = width;
         frame.height = height;
         frame.native = true;
         frame.how = VIDEO_PLAYER_DIRECT;
         if (!p->present(p->user, &frame)) gfx_music_player_invalidate(p->music);
      }
      return VIDEO_PLAYER_PLAYING;
   }
#endif
   gfx_anim_preview_audio_feed(p->session);
   result = gfx_media_player_poll(p->session, p->player, wall_us);
   if (result == VIDEO_PLAYER_ENDED && video_player_completed(p->player))
   {
      p->ended = p->completed_pending = true;
      gfx_media_player_set_paused(p->session, p->player, true, false, wall_us);
   }
   return result;
}

bool gfx_media_cpu_set_repeat(gfx_media_cpu_t *p, bool repeat)
{
   return p && gfx_media_player_set_repeat(p->session, p->player, repeat);
}

bool gfx_media_cpu_completed(gfx_media_cpu_t *p)
{
   return p && p->ended;
}

bool gfx_media_cpu_take_completed(gfx_media_cpu_t *p)
{
   if (!p || !p->completed_pending) return false;
   p->completed_pending = false;
   return true;
}

bool gfx_media_cpu_pause(gfx_media_cpu_t *p, bool paused, int64_t wall_us)
{
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (p && p->music)
   {
      if (!gfx_music_player_pause(p->music, paused)) return false;
      if (!paused) p->ended = p->completed_pending = false;
      return true;
   }
#endif
   return p && gfx_media_player_set_paused(p->session, p->player,
         paused, true, wall_us);
}

bool gfx_media_cpu_seek(gfx_media_cpu_t *p, int64_t target_us,
      unsigned mix_rate, bool s16, int64_t wall_us)
{
   bool result;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (p && p->music)
   {
      if (!gfx_music_player_seek(p->music, target_us)) return false;
      p->ended = p->completed_pending = false;
      return true;
   }
#endif
   result = p && gfx_media_player_seek(p->session, p->player, target_us,
         mix_rate, s16, wall_us);
   if (result) p->ended = p->completed_pending = false;
   return result;
}

const gfx_anim_preview_t *gfx_media_cpu_session(const gfx_media_cpu_t *p)
{
   return p ? p->session : NULL;
}

bool gfx_media_cpu_request_audio(gfx_media_cpu_t *p, int index)
{
   return p && gfx_anim_preview_audio_set_track(p->session, index);
}

bool gfx_media_cpu_select_audio(gfx_media_cpu_t *p, int index,
      unsigned mix_rate, bool s16, int64_t wall_us)
{
   bool result = p && gfx_media_player_select_audio(p->session, p->player,
         index, mix_rate, s16, wall_us);
   if (result) p->ended = p->completed_pending = false;
   return result;
}

bool gfx_media_cpu_state(gfx_media_cpu_t *p, int64_t wall_us,
      gfx_media_playback_state_t *state)
{
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (p && p->music) return gfx_music_player_state(p->music, state);
#endif
   return gfx_media_player_state(p ? p->session : NULL,
         p ? p->player : NULL, wall_us, state);
}

bool gfx_media_cpu_free(gfx_media_cpu_t *p)
{
   unsigned i;
   if (!p) return true;
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
   if (p->music)
   {
      gfx_music_player_close(p->music);
      free(p->slots[0]);
      free(p);
      return true;
   }
#endif
   gfx_anim_preview_audio_stop(p->session);
   if (!video_player_stop(p->player)) return false;
   video_player_free(p->player);
   gfx_anim_preview_close(p->session);
   for (i = 0; i < 2; i++) free(p->slots[i]);
   free(p->downscale_out_pixels);
   free(p->downscale_out_planes);
   free(p);
   return true;
}

void gfx_media_cpu_set_cap(gfx_media_cpu_t *p, unsigned dims)
{
   if (p)
      p->downscale_box_dims = dims;
}

void gfx_media_cpu_reap(void)
{
   gfx_media_cpu_t **link = &gfx_media_cpu_retired;
   while (*link)
   {
      gfx_media_cpu_t *p = *link;
      gfx_media_cpu_t *next = p->retired_next;
      if (gfx_media_cpu_free(p)) *link = next;
      else link = &p->retired_next;
   }
}

void gfx_media_cpu_retire(gfx_media_cpu_t *p)
{
   if (!p) return;
   p->present = NULL;
   p->user = NULL;
   if (!gfx_media_cpu_free(p))
   {
      p->retired_next = gfx_media_cpu_retired;
      gfx_media_cpu_retired = p;
   }
}
#endif
