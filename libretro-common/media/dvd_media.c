/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <media/dvd_media.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <streams/rdvd_disc.h>
#include <formats/rdvd_decoder.h>
#include <formats/rdvd_nav.h>
#include <formats/rdvd_overlay.h>
#include <formats/image_yuv_blit.h>

#define DVD_VIDEO_SLOTS 16
#define DVD_AUDIO_SLOTS 64
#define DVD_PIXELS (720 * 576)
#define DVD_COMMAND_SLOTS 32
#define DVD_PCI_SLOTS 8
#define DVD_NAV_VIDEO_SLOTS 2
#ifdef HAVE_RDTS_DECODER
#define DVD_AUDIO_FRAMES 4096
#else
#define DVD_AUDIO_FRAMES 1536
#endif
#define DVD_CMD_POINTER (1u << 16)
#define DVD_CMD_SEEK (1u << 17)
#define DVD_CMD_SELECT (1u << 18)
#define DVD_CHAPTER_UOPS ((1u << 1) | (1u << 5))
#define DVD_PTS_MASK (((uint64_t)1 << 33) - 1)

typedef struct dvd_navigation_worker dvd_navigation_worker_t;
typedef struct dvd_command
{
   uint64_t target;
   unsigned epoch, route, buttons, x, y;
   enum dvd_media_choice choice;
} dvd_command_t;
typedef struct dvd_pci_slot
{
   uint8_t bytes[RDVD_PCI_BYTES - 1];
   uint64_t pts;
   uint64_t position, duration;
} dvd_pci_slot_t;
/* The worker owns the IFO and VM. Publish a small, pointer-free snapshot
 * in the video ring so the frontend sees only the presented route. */
typedef struct dvd_track
{
   uint8_t stream, format;
   char language[3];
} dvd_track_t;
typedef struct dvd_choices
{
   dvd_track_t audio[8], sub[32];
   unsigned audio_count, sub_count, chapters;
   unsigned audio_index, sub_index;
} dvd_choices_t;
typedef struct dvd_video_slot
{
   uint32_t *pixels;
   uint64_t pts;
   uint64_t position, duration;
   unsigned width, height, aspect;
   unsigned rate_num, rate_den;
   unsigned epoch;
   unsigned chapter;
   unsigned title, domain, route;
   uint32_t prohibited;
   dvd_choices_t choices;
} dvd_video_slot_t;
typedef struct dvd_audio_slot
{
   int16_t pcm[DVD_AUDIO_FRAMES * 2];
   uint64_t pts;
   size_t frames;
   unsigned epoch, rate;
   unsigned chapter;
   unsigned title, domain, route;
   unsigned audio_generation;
} dvd_audio_slot_t;
typedef struct dvd_media
{
   dvd_video_slot_t video[DVD_VIDEO_SLOTS];
   uint32_t *video_storage, *held_pixels;
   retro_video_refresh_t last_video;
   dvd_audio_slot_t audio[DVD_AUDIO_SLOTS];
   uint8_t bytes[65536];
   char path[1024];
   retro_atomic_int_t refs, stop, result;
   retro_atomic_int_t titles, chapters, chapter;
   retro_atomic_size_t vr, vw, ar, aw;
   retro_atomic_size_t cr, cw, ticks, media_ticks;
   retro_atomic_int_t navigation, generation, still, media_epoch, media_valid,
       media_sequence;
   retro_atomic_int_t audio_generation;
   retro_atomic_int_t seek_complete;
   dvd_command_t commands[DVD_COMMAND_SLOTS];
   dvd_navigation_worker_t *navigation_worker;
   retro_eventcount_t wake;
   retro_environment_t environment;
   /* Everything below is owned by the frontend. */
   uint64_t clock, audio_ticks;
   uint64_t presented_position, presented_duration, presented_pts;
   size_t audio_offset;
   unsigned width, height, aspect, buttons;
   unsigned presented_rate_num, presented_rate_den;
   unsigned requested_title, requested_chapter;
   unsigned epoch, sample_rate;
   unsigned presented_chapter;
   unsigned presented_domain, presented_title, presented_route, presented_epoch;
   uint32_t presented_uops;
   dvd_choices_t choices;
   unsigned choice_revision;
   int pointer_x, pointer_y;
   unsigned pointer_buttons;
   uint64_t session_ticks;
   uint64_t seek_target;
   unsigned seek_start_epoch;
   bool seeking, seek_failed;
   bool clock_valid, audio_seen, paused, reported;
   bool av_published;
} dvd_media_t;
struct dvd_navigation_worker
{
   dvd_media_t *p;
   rdvd_disc_t *disc;
   rdvd_decoder_t *decoder;
   rdvd_nav_session_t *nav;
   rdvd_overlay_t *overlay;
   uint32_t base[DVD_PIXELS];
   dvd_pci_slot_t pci[DVD_PCI_SLOTS];
   rdvd_nav_action_t action;
   uint64_t now, media_now, overlay_now, last_video, duration, remainder;
   uint64_t timeline_position, timeline_duration, timeline_pts;
   size_t vw, aw, pr, pw;
   unsigned tick_low, media_low, epoch, width, height, aspect;
   unsigned rate_num, rate_den;
   unsigned audio_kind, audio_index, subpicture_index;
   unsigned overlay_revision;
   unsigned audio_generation;
   bool subpicture_available, subtitle_enabled;
   bool have_video, have_media, have_base, dirty, route_active, ended;
   bool transfer, failed, stopped;
   int result;
};
static dvd_media_t *dvd_current;
static bool dvd_navigation_pump(dvd_navigation_worker_t *worker);

static bool dvd_video_allocate(dvd_media_t *p)
{
   unsigned i;
   /* Sixteen producer slots plus the frame lent to the frontend. Swap
    * buffer ownership on presentation: repeats/pauses retain stable
    * pixels without copying an image or blocking the producer. */
   p->video_storage = (uint32_t *)calloc(
         (DVD_VIDEO_SLOTS + 1) * DVD_PIXELS, sizeof(uint32_t));
   if (!p->video_storage)
      return false;
   for (i = 0; i < DVD_VIDEO_SLOTS; i++)
      p->video[i].pixels = p->video_storage + i * DVD_PIXELS;
   p->held_pixels = p->video_storage + DVD_VIDEO_SLOTS * DVD_PIXELS;
   return true;
}

static void dvd_release(dvd_media_t *p)
{
   if (retro_atomic_fetch_sub_int(&p->refs, 1) == 1)
   {
      retro_eventcount_free(&p->wake);
      free(p->video_storage);
      free(p);
   }
}
static bool dvd_wait(dvd_media_t *p, retro_atomic_size_t *read, size_t write,
                     size_t capacity)
{
   while (!retro_atomic_load_acquire_int(&p->stop))
   {
      int key;
      if (p->navigation_worker && !dvd_navigation_pump(p->navigation_worker))
         return false;
      if (write - retro_atomic_load_acquire_size(read) < capacity)
         return true;
      key = retro_eventcount_prepare_wait(&p->wake);
      if (retro_atomic_load_acquire_int(&p->stop) ||
          write - retro_atomic_load_acquire_size(read) < capacity)
         retro_eventcount_cancel_wait(&p->wake);
      else
         retro_eventcount_commit_wait(&p->wake, key);
   }
   return false;
}
static int16_t dvd_sample(float value)
{
   if (value != value)
      return 0;
   if (value >= 1)
      return 32767;
   if (value <= -1)
      return -32768;
   return (int16_t)(value * 32768);
}
static bool dvd_audio(dvd_media_t *p, const rdvd_decoded_t *out, size_t *write,
                      unsigned epoch, unsigned chapter)
{
   dvd_audio_slot_t *slot;
   size_t i;
   unsigned generation =
       p->navigation_worker ? p->navigation_worker->audio_generation : 0;
   if ((out->sample_rate != 48000 && out->sample_rate != 96000) ||
       out->frames > DVD_AUDIO_FRAMES || !out->channels || out->channels > 8)
      return false;
   if (!dvd_wait(p, &p->ar, *write, DVD_AUDIO_SLOTS))
      return false;
   if (p->navigation_worker &&
       generation != p->navigation_worker->audio_generation)
      return true;
   slot = &p->audio[*write % DVD_AUDIO_SLOTS];
   slot->pts = out->pts;
   slot->frames = out->frames;
   slot->epoch = epoch;
   slot->rate = out->sample_rate;
   slot->chapter = chapter;
   if (p->navigation_worker)
   {
      const rdvd_nav_location_t *location =
          &rdvd_nav_view(p->navigation_worker->nav)->location;
      slot->title = location->title;
      slot->domain = location->domain;
      slot->route = location->route_id;
      slot->audio_generation = p->navigation_worker->audio_generation;
   }
   for (i = 0; i < slot->frames; i++)
   {
      const float *pcm = out->pcm + i * out->channels;
      float left = 0, right = 0;
      unsigned bit, channel = 0;
      for (bit = 1; bit <= 0x400 && channel < out->channels; bit <<= 1)
      {
         float value;
         if (!(out->layout & bit))
            continue;
         value = pcm[channel++];
         if (out->channels == 1)
         {
            left = right = value;
         }
         else if (bit == 1)
            left += value;
         else if (bit == 2)
            right += value;
         else if (bit == 0x10 || bit == 0x40 || bit == 0x200)
            left += value * 0.70710678f;
         else if (bit == 0x20 || bit == 0x80 || bit == 0x400)
            right += value * 0.70710678f;
         else if (bit != 8)
         {
            left += value * 0.70710678f;
            right += value * 0.70710678f;
         }
      }
      slot->pcm[2 * i] = dvd_sample(left);
      slot->pcm[2 * i + 1] = dvd_sample(right);
   }
   retro_atomic_store_release_size(&p->aw, ++*write);
   return true;
}
static bool dvd_select_audio(rdvd_decoder_t *decoder, rdvd_disc_t *disc)
{
   const rdvd_disc_info_t *info = rdvd_disc_info(disc);
   if (!info->audio_known)
      return true;
   if (info->audio_kind == RDVD_DISC_AUDIO_UNSUPPORTED)
      return false;
   return rdvd_decoder_select_audio(
       decoder, (enum rdvd_packet_kind)info->audio_kind, info->audio_index);
}
static bool dvd_command_push(dvd_media_t *p, const dvd_command_t *command)
{
   size_t write = retro_atomic_load_relaxed_size(&p->cw);
   if (write - retro_atomic_load_acquire_size(&p->cr) == DVD_COMMAND_SLOTS)
      return false;
   p->commands[write % DVD_COMMAND_SLOTS] = *command;
   retro_atomic_store_release_size(&p->cw, write + 1);
   retro_eventcount_notify(&p->wake);
   return true;
}

static bool dvd_navigation_cancel(void *opaque)
{
   return retro_atomic_load_acquire_int(&((dvd_media_t *)opaque)->stop) != 0;
}

static uint64_t dvd_pts_near(uint64_t reference, uint64_t pts, unsigned bits)
{
   uint64_t mask = ((uint64_t)1 << bits) - 1;
   uint64_t delta = (pts - reference) & mask;
   if (delta < ((uint64_t)1 << (bits - 1)))
      return reference + delta;
   delta = (0 - delta) & mask;
   return reference > delta ? reference - delta : 0;
}

static void dvd_navigation_park(dvd_navigation_worker_t *w)
{
   dvd_media_t *p = w->p;
   size_t ar = retro_atomic_load_acquire_size(&p->ar);
   size_t vr = retro_atomic_load_acquire_size(&p->vr);
   int key = retro_eventcount_prepare_wait(&p->wake);
   if (retro_atomic_load_acquire_int(&p->stop) ||
       (unsigned)retro_atomic_load_acquire_size(&p->ticks) != w->tick_low ||
       retro_atomic_load_acquire_size(&p->cr) !=
           retro_atomic_load_acquire_size(&p->cw) ||
       ar != retro_atomic_load_acquire_size(&p->ar) ||
       vr != retro_atomic_load_acquire_size(&p->vr))
      retro_eventcount_cancel_wait(&p->wake);
   else
      retro_eventcount_commit_wait(&p->wake, key);
}

static bool dvd_navigation_streams(dvd_navigation_worker_t *w)
{
   const rdvd_nav_view_t *view = rdvd_nav_view(w->nav);
   unsigned kind = view->audio_enabled ? view->audio_kind : RDVD_PACKET_NONE;
   if (kind == RDVD_NAV_AUDIO_UNSUPPORTED)
   {
      w->result = -3;
      return false;
   }
   if (kind != w->audio_kind || view->audio_index != w->audio_index)
   {
      if (!rdvd_decoder_audio_stream(w->decoder, (enum rdvd_packet_kind)kind,
                                     view->audio_index))
         return false;
      if (w->audio_kind != (unsigned)-1)
         retro_atomic_store_release_int(&w->p->audio_generation,
                                        ++w->audio_generation);
      w->audio_kind = kind;
      w->audio_index = view->audio_index;
   }
   if (view->subpicture_index != w->subpicture_index ||
       view->subpicture_available != w->subpicture_available)
   {
      rdvd_overlay_stream_reset(w->overlay);
      if (!rdvd_decoder_select_subpicture(w->decoder, view->subpicture_index,
                                          view->subpicture_available))
         return false;
      w->subpicture_index = view->subpicture_index;
      w->subpicture_available = view->subpicture_available;
   }
   rdvd_overlay_subtitles(w->overlay, view->subpicture_enabled);
   w->subtitle_enabled = view->subpicture_enabled;
   return true;
}

static bool dvd_navigation_overlay_command(dvd_navigation_worker_t *w)
{
   uint8_t command[8];
   enum rdvd_nav_action_kind action;
   unsigned selected;
   if (!rdvd_overlay_command(w->overlay, command))
      return true;
   if (rdvd_nav_view(w->nav)->prohibited & (1u << 17))
      return true;
   selected = rdvd_overlay_selected(w->overlay);
   if (selected)
      rdvd_nav_control(w->nav, RDVD_NAV_SELECT_BUTTON, selected, w->now);
   if (!rdvd_nav_button_command(w->nav, command, w->now))
   {
      w->failed = true;
      return false;
   }
   action = rdvd_nav_service(w->nav, w->now, &w->action);
   if (action == RDVD_NAV_ROUTE)
   {
      w->transfer = true;
      return false;
   }
   if (action == RDVD_NAV_STOP || action == RDVD_NAV_ERROR)
   {
      w->stopped = action == RDVD_NAV_STOP;
      w->failed = action == RDVD_NAV_ERROR;
      if (w->stopped)
         w->result = 1;
      return false;
   }
   return true;
}

static bool dvd_navigation_command(dvd_navigation_worker_t *w,
                                   const dvd_command_t *command)
{
   const rdvd_nav_view_t *view = rdvd_nav_view(w->nav);
   unsigned buttons = command->buttons;
   unsigned selected = rdvd_overlay_selected(w->overlay);
   if (command->epoch != view->location.epoch ||
       command->route != view->location.route_id)
   {
      if (buttons & DVD_CMD_SEEK)
         retro_atomic_store_release_int(&w->p->seek_complete, -1);
      return true;
   }
   if (buttons & DVD_CMD_SEEK)
   {
      unsigned cell;
      bool success = false;
      uint64_t start, total, length;
      uint32_t sector;
      rdvd_cell_t entry;
      for (cell = 1; cell <= view->pgc.cells; cell++)
      {
         if (!rdvd_pgc_timing(&view->pgc, cell, &start, &total) ||
             !rdvd_time_read(view->pgc.data + view->pgc.offsets[2] +
                (cell - 1) * 24 + 4, &length)) break;
         if (command->target < start || command->target >= start + length)
            continue;
         if (view->location.domain == RDVD_NAV_TITLE &&
             !(view->prohibited & (1u << 5)) &&
             rdvd_pgc_cell_read(&view->pgc, cell, &entry) &&
             rdvd_disc_time_target(w->disc, &entry, command->target - start, &sector))
            success = rdvd_nav_seek(w->nav, cell, sector);
         break;
      }
      retro_atomic_store_release_int(&w->p->seek_complete, success ?
            (int)rdvd_nav_view(w->nav)->location.epoch : -1);
      return true;
   }
   if (buttons & DVD_CMD_SELECT)
   {
      unsigned value = (unsigned)command->target;
      if (view->location.domain != RDVD_NAV_TITLE)
         return true;
      if (command->choice == DVD_MEDIA_CHAPTER)
         rdvd_nav_control(w->nav, RDVD_NAV_SELECT_CHAPTER, value, w->now);
      else if (command->choice == DVD_MEDIA_AUDIO)
         rdvd_nav_control(w->nav, RDVD_NAV_AUDIO, value, w->now);
      else if (command->choice == DVD_MEDIA_SUBTITLE)
      {
         if (!value)
            value = rdvd_nav_registers(w->nav)->sprm[2] & 63;
         rdvd_nav_control(w->nav, RDVD_NAV_SUBPICTURE, value, w->now);
      }
      return true;
   }
   if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT))
      rdvd_nav_control(w->nav, RDVD_NAV_TITLE_MENU, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_Y))
      rdvd_nav_control(w->nav, RDVD_NAV_ROOT_MENU, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_X))
      rdvd_nav_control(w->nav, RDVD_NAV_RESUME, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_A))
      rdvd_nav_control(w->nav, RDVD_NAV_STILL_OFF, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_L))
      rdvd_nav_control(w->nav, RDVD_NAV_PREV_CHAPTER, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_R))
      rdvd_nav_control(w->nav, RDVD_NAV_NEXT_CHAPTER, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_L2))
      rdvd_nav_control(w->nav, RDVD_NAV_PREV_TITLE, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_R2))
      rdvd_nav_control(w->nav, RDVD_NAV_NEXT_TITLE, 0, w->now);
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_L3))
   {
      unsigned base = view->location.domain == RDVD_NAV_TITLE ? 0x200 : 0x100;
      unsigned count = view->ifo.data[base + 3], step;
      unsigned current = rdvd_nav_registers(w->nav)->sprm[1];
      for (step = 1; step <= count; step++)
      {
         unsigned next = (current + step) % count;
         unsigned format = view->ifo.data[base + 4 + 8 * next] >> 5;
         if ((view->pgc.data[12 + 2 * next] & 128) &&
             (format == 0 || format == 4
#ifdef HAVE_RDTS_DECODER
              || format == 6
#endif
              ))
         {
            rdvd_nav_control(w->nav, RDVD_NAV_AUDIO, next, w->now);
            break;
         }
      }
   }
   else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_R3))
      rdvd_nav_control(w->nav, RDVD_NAV_SUBPICTURE,
                       rdvd_nav_registers(w->nav)->sprm[2] ^ 64, w->now);
   else if (!(view->prohibited & (1u << 17)))
   {
      if (buttons & DVD_CMD_POINTER)
         rdvd_overlay_point(w->overlay, command->x, command->y);
      else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_UP))
         rdvd_overlay_move(w->overlay, RDVD_BUTTON_UP);
      else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_DOWN))
         rdvd_overlay_move(w->overlay, RDVD_BUTTON_DOWN);
      else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_LEFT))
         rdvd_overlay_move(w->overlay, RDVD_BUTTON_LEFT);
      else if (buttons & (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT))
         rdvd_overlay_move(w->overlay, RDVD_BUTTON_RIGHT);
      selected = rdvd_overlay_selected(w->overlay);
      if (selected)
         rdvd_nav_control(w->nav, RDVD_NAV_SELECT_BUTTON, selected, w->now);
      if (!dvd_navigation_overlay_command(w))
         return false;
      if (buttons & ((1u << RETRO_DEVICE_ID_JOYPAD_B) | DVD_CMD_POINTER))
         rdvd_overlay_activate(w->overlay);
   }
   return true;
}

static bool dvd_navigation_pump(dvd_navigation_worker_t *w)
{
   dvd_media_t *p = w->p;
   unsigned low = (unsigned)retro_atomic_load_acquire_size(&p->ticks);
   size_t read = retro_atomic_load_relaxed_size(&p->cr);
   const rdvd_nav_view_t *view;
   enum rdvd_nav_action_kind action;
   if (retro_atomic_load_acquire_int(&p->stop) || w->failed || w->stopped ||
       w->transfer)
      return false;
   w->now += (uint32_t)(low - w->tick_low);
   w->tick_low = low;
   {
      int sequence = retro_atomic_load_acquire_int(&p->media_sequence);
      int valid = retro_atomic_load_relaxed_int(&p->media_valid);
      unsigned epoch = (unsigned)retro_atomic_load_relaxed_int(&p->media_epoch);
      unsigned media_low =
          (unsigned)retro_atomic_load_relaxed_size(&p->media_ticks);
      retro_atomic_thread_fence_acquire();
      if (!(sequence & 1) &&
          sequence == retro_atomic_load_acquire_int(&p->media_sequence) &&
          valid && epoch == w->epoch)
      {
         low = media_low;
         if (!w->have_media)
         {
            w->media_now = dvd_pts_near(w->overlay_now, low, 32);
            w->media_low = low;
            w->have_media = true;
         }
         else
         {
            uint32_t delta = (uint32_t)(low - w->media_low);
            if (delta < 0x80000000u)
            {
               w->media_now += delta;
               w->media_low = low;
            }
         }
         if (w->media_now > w->overlay_now)
            w->overlay_now = w->media_now;
      }
   }
   while (w->pr != w->pw && w->pci[w->pr % DVD_PCI_SLOTS].pts <= w->overlay_now)
   {
      dvd_pci_slot_t *slot = &w->pci[w->pr % DVD_PCI_SLOTS];
      rdvd_packet_t packet;
      rdvd_nav_t nav_packet;
      memset(&packet, 0, sizeof(packet));
      packet.kind = RDVD_PACKET_PCI;
      packet.data = slot->bytes;
      packet.size = sizeof(slot->bytes);
      if (!rdvd_nav_read(&packet, &nav_packet) ||
          !rdvd_overlay_pci(w->overlay, &packet, w->overlay_now, w->epoch))
         goto failure;
      if (!dvd_navigation_overlay_command(w))
         return false;
      rdvd_nav_vobu_uops(w->nav, ((uint32_t)slot->bytes[8] << 24) |
                                     ((uint32_t)slot->bytes[9] << 16) |
                                     ((uint32_t)slot->bytes[10] << 8) |
                                     slot->bytes[11]);
      rdvd_nav_position(w->nav, nav_packet.sector);
      w->timeline_position = slot->position;
      w->timeline_duration = slot->duration;
      w->timeline_pts = slot->pts;
      w->dirty = true;
      view = rdvd_nav_view(w->nav);
      if (view->button && view->button != rdvd_overlay_selected(w->overlay))
         rdvd_overlay_select(w->overlay, view->button);
      if (!dvd_navigation_overlay_command(w))
         return false;
      w->pr++;
   }
   if (!rdvd_overlay_tick(w->overlay, w->overlay_now, w->epoch))
      goto failure;
   if (!dvd_navigation_overlay_command(w))
      return false;
   while (read != retro_atomic_load_acquire_size(&p->cw))
   {
      dvd_command_t input = p->commands[read % DVD_COMMAND_SLOTS];
      retro_atomic_store_release_size(&p->cr, ++read);
      if (!dvd_navigation_command(w, &input) ||
          !dvd_navigation_overlay_command(w))
         return false;
   }
   if (!dvd_navigation_streams(w))
      goto failure;
   if (rdvd_overlay_revision(w->overlay) != w->overlay_revision)
   {
      w->overlay_revision = rdvd_overlay_revision(w->overlay);
      w->dirty = true;
   }
   action = rdvd_nav_service(w->nav, w->now, &w->action);
   retro_atomic_store_release_int(&p->still, action == RDVD_NAV_STILL);
   if (action == RDVD_NAV_ROUTE)
   {
      w->transfer = true;
      return false;
   }
   if (action == RDVD_NAV_ERROR)
      goto failure;
   if (action == RDVD_NAV_STOP)
   {
      w->stopped = true;
      w->result = 1;
      return false;
   }
   return true;
failure:
   w->failed = true;
   return false;
}

static void dvd_linear_worker(void *arg)
{
   dvd_media_t *p = (dvd_media_t *)arg;
   rdvd_disc_t *disc =
       rdvd_disc_open(p->path, p->requested_title, p->requested_chapter);
   rdvd_decoder_t *decoder = rdvd_decoder_new(0, 0);
   size_t vw = 0, aw = 0;
   uint64_t last = 0, remainder = 0;
   bool have_video = false;
   unsigned epoch = 0;
   int result = -1;
   if (!disc || !decoder)
      goto done;
   if (!dvd_select_audio(decoder, disc))
   {
      result = -3;
      goto done;
   }
   retro_atomic_store_release_int(&p->chapters, rdvd_disc_info(disc)->chapters);
   retro_atomic_store_release_int(&p->chapter, rdvd_disc_info(disc)->chapter);
   retro_atomic_store_release_int(&p->titles, rdvd_disc_info(disc)->titles);
   while (!retro_atomic_load_acquire_int(&p->stop))
   {
      rdvd_decoded_t out;
      enum rdvd_decode_result event = rdvd_decoder_next(decoder, &out);
      if (event == RDVD_DECODE_MORE)
      {
         int64_t n = rdvd_disc_read(disc, p->bytes, sizeof(p->bytes));
         if (n >= 0)
            retro_atomic_store_release_int(&p->chapter,
                                           rdvd_disc_info(disc)->chapter);
         if (n == -2)
         {
            rdvd_decoder_reset(decoder);
            if (!dvd_select_audio(decoder, disc))
            {
               result = -3;
               goto done;
            }
            have_video = false;
            remainder = 0;
            epoch++;
            continue;
         }
         if (n < 0)
            goto done;
         if (!n)
            rdvd_decoder_flush(decoder);
         else if (!rdvd_decoder_feed(decoder, p->bytes, (size_t)n))
            goto done;
      }
      else if (event == RDVD_DECODE_VIDEO)
      {
         dvd_video_slot_t *slot;
         uint64_t pts = out.pts;
         uint64_t duration;
         if (!out.video.width || !out.video.height || out.video.width > 720 ||
             out.video.height > 576 || !out.rate_num)
            goto done;
         duration = remainder + (uint64_t)90000 * out.rate_den;
         remainder = duration % out.rate_num;
         duration /= out.rate_num;
         if (pts == RMPEG1_PS_NO_PTS)
            pts = have_video ? last + duration : 0;
         else if (have_video)
         {
            uint64_t delta = (pts - last) & (((uint64_t)1 << 33) - 1);
            pts = delta && delta < ((uint64_t)1 << 32) ? last + delta
                                                       : last + duration;
         }
         if (!dvd_wait(p, &p->vr, vw, DVD_VIDEO_SLOTS))
            goto done;
         slot = &p->video[vw % DVD_VIDEO_SLOTS];
         slot->pts = pts;
         slot->width = out.video.width;
         slot->height = out.video.height;
         slot->aspect = out.aspect_code;
         slot->rate_num = out.rate_num;
         slot->rate_den = out.rate_den;
         slot->epoch = epoch;
         slot->chapter = rdvd_disc_info(disc)->chapter;
         image_yuv_420_to_rgb32(
             slot->pixels, slot->width, out.video.y, out.video.y_stride,
             out.video.cb, out.video.c_stride, out.video.cr, out.video.c_stride,
             1, slot->width, slot->height, 0);
         last = pts;
         have_video = true;
         retro_atomic_store_release_size(&p->vw, ++vw);
      }
      else if (event == RDVD_DECODE_AUDIO)
      {
         if (!dvd_audio(p, &out, &aw, epoch, rdvd_disc_info(disc)->chapter))
            goto done;
      }
      else if (event == RDVD_DECODE_END)
      {
         result = 1;
         goto done;
      }
      else if (event == RDVD_DECODE_ENCRYPTED)
      {
         result = -2;
         goto done;
      }
      else if (event == RDVD_DECODE_ERROR)
         goto done;
      else if (event == RDVD_DECODE_UNSUPPORTED)
      {
         result = -3;
         goto done;
      }
   }
done:
   rdvd_disc_close(disc);
   rdvd_decoder_free(decoder);
   retro_atomic_store_release_int(&p->result, result);
   dvd_release(p);
}
static bool dvd_navigation_cell_supported(const rdvd_nav_view_t *view)
{
   rdvd_cell_t cell;
   /* Interleaved angles require DSI/ILVU hopping. Feeding their whole
    * sector range would decode pictures from the other angles too. */
   return rdvd_pgc_cell_read(&view->pgc, view->location.cell, &cell) &&
          !cell.interleaved;
}
static bool dvd_navigation_route(dvd_navigation_worker_t *w)
{
   const rdvd_nav_view_t *view = rdvd_nav_view(w->nav);
   if (!dvd_navigation_cell_supported(view))
   {
      w->result = -4;
      return false;
   }
   if (!rdvd_disc_route(w->disc, &w->action.location))
      return false;
   if (w->action.location.discontinuity)
   {
      rdvd_decoder_reset(w->decoder);
      rdvd_overlay_reset(w->overlay, view->location.epoch);
      rdvd_overlay_palette(w->overlay, view->palette);
      w->epoch = view->location.epoch;
      w->have_video = w->have_media = w->have_base = false;
      w->overlay_now = w->media_now = w->remainder = 0;
      w->pr = w->pw = 0;
      w->audio_kind = w->audio_index = w->subpicture_index = (unsigned)-1;
      w->subpicture_available = false;
      w->timeline_position = w->timeline_duration = w->timeline_pts = 0;
      retro_atomic_store_release_int(&w->p->generation, w->epoch);
   }
   w->transfer = false;
   w->route_active = true;
   w->ended = false;
   w->dirty = true;
   if (!dvd_navigation_streams(w))
      return false;
   retro_atomic_store_release_int(&w->p->titles,
                                  rdvd_disc_info(w->disc)->titles);
   retro_atomic_store_release_int(&w->p->chapters,
                                  rdvd_disc_info(w->disc)->chapters);
   retro_atomic_store_release_int(&w->p->chapter, view->location.chapter);
   return true;
}

static void dvd_track_language(dvd_track_t *track, const uint8_t *code)
{
   if (code[0] >= 'a' && code[0] <= 'z' && code[1] >= 'a' && code[1] <= 'z')
   {
      track->language[0] = (char)code[0];
      track->language[1] = (char)code[1];
   }
}

static void dvd_navigation_choices(const rdvd_nav_view_t *view,
      const rdvd_vm_t *vm, dvd_choices_t *out)
{
   const uint8_t *ifo = view->ifo.data;
   unsigned i, sub = vm->sprm[2] & 63;
   memset(out, 0, sizeof(*out));
   if (view->location.domain != RDVD_NAV_TITLE || view->ifo.size < 0x256)
      return;
   if (!(view->prohibited & DVD_CHAPTER_UOPS))
      out->chapters = view->chapter_count;
   out->audio_index = (unsigned)-1;
   if (!(view->prohibited & (1u << 20)))
      for (i = 0; i < ifo[0x203] && i < 8; i++)
      {
         const uint8_t *attr = ifo + 0x204 + i * 8;
         unsigned format = attr[0] >> 5;
         dvd_track_t *track;
         if (!(view->pgc.data[12 + 2 * i] & 128) ||
               (format != 0 && format != 4
#ifdef HAVE_RDTS_DECODER
                && format != 6
#endif
               ))
            continue;
         if (i == vm->sprm[1])
            out->audio_index = out->audio_count;
         track = &out->audio[out->audio_count++];
         track->stream = (uint8_t)i;
         track->format = (uint8_t)format;
         dvd_track_language(track, attr + 2);
      }
   if (!(view->prohibited & (1u << 21)))
      for (i = 0; i < ifo[0x255] && i < 32; i++)
      {
         dvd_track_t *track;
         if (!(view->pgc.data[28 + 4 * i] & 128))
            continue;
         track = &out->sub[out->sub_count++];
         track->stream = (uint8_t)i;
         if (view->ifo.size >= 0x256 + 6 * (i + 1))
            dvd_track_language(track, ifo + 0x258 + 6 * i);
         if (view->subpicture_enabled && (i == sub || (sub == 63 && out->sub_count == 1)))
            out->sub_index = out->sub_count;
      }
}

static bool dvd_navigation_picture(dvd_navigation_worker_t *w, uint64_t pts)
{
   const rdvd_nav_location_t *location = &rdvd_nav_view(w->nav)->location;
   dvd_video_slot_t *slot;
   if (!w->have_base)
      return true;
   if (!dvd_wait(w->p, &w->p->vr, w->vw, DVD_NAV_VIDEO_SLOTS))
      return false;
   slot = &w->p->video[w->vw % DVD_VIDEO_SLOTS];
   slot->pts = pts;
   slot->position = w->timeline_position;
   slot->duration = w->timeline_duration;
   if (pts >= w->timeline_pts && pts - w->timeline_pts < 90000)
      slot->position += pts - w->timeline_pts;
   if (slot->position > slot->duration) slot->position = slot->duration;
   slot->width = w->width;
   slot->height = w->height;
   slot->aspect = w->aspect;
   slot->rate_num = w->rate_num;
   slot->rate_den = w->rate_den;
   slot->epoch = w->epoch;
   slot->domain = location->domain;
   slot->title = location->title;
   slot->chapter = location->chapter;
   slot->route = location->route_id;
   slot->prohibited = rdvd_nav_view(w->nav)->prohibited;
   dvd_navigation_choices(rdvd_nav_view(w->nav), rdvd_nav_registers(w->nav),
         &slot->choices);
   /* The decoder reuses its planes and still menus need an immutable base;
    * the retained base is composited directly into the consumer's slot. */
   if (!rdvd_overlay_render(w->overlay, w->base, w->width, slot->pixels,
                            w->width, w->width, w->height))
      return false;
   w->dirty = false;
   retro_atomic_store_release_size(&w->p->vw, ++w->vw);
   return true;
}

static bool dvd_navigation_pci(dvd_navigation_worker_t *w,
                               const rdvd_packet_t *packet)
{
   rdvd_nav_t nav_packet;
   dvd_pci_slot_t *slot;
   if (packet->kind != RDVD_PACKET_PCI)
      return true;
   if (!rdvd_nav_read(packet, &nav_packet))
      return false;
   while (w->pw - w->pr == DVD_PCI_SLOTS)
   {
      if (!w->have_base && w->aw == retro_atomic_load_acquire_size(&w->p->ar))
         return false;
      if (!dvd_navigation_pump(w))
         return false;
      if (w->pw - w->pr == DVD_PCI_SLOTS)
         dvd_navigation_park(w);
   }
   slot = &w->pci[w->pw % DVD_PCI_SLOTS];
   slot->pts = dvd_pts_near(w->have_video ? w->last_video : w->overlay_now,
                            nav_packet.start_pts, 32);
   {
      const rdvd_nav_view_t *view = rdvd_nav_view(w->nav);
      uint64_t offset, total, elapsed;
      slot->position = slot->duration = 0;
      if (rdvd_pgc_timing(&view->pgc, view->location.cell, &offset, &total)
            && rdvd_time_read(packet->data + 24, &elapsed)
            && elapsed <= total && offset <= total - elapsed)
      {
         slot->position = offset + elapsed;
         slot->duration = total;
      }
   }
   /* PES storage expires at the next decoder poll; retain only pending
    * PCI records until their presentation time makes them interactive. */
   memcpy(slot->bytes, packet->data, sizeof(slot->bytes));
   if (!w->have_video && w->pw == w->pr)
      w->overlay_now = slot->pts;
   w->pw++;
   return true;
}

static bool dvd_navigation_spu(dvd_navigation_worker_t *w,
                               const rdvd_decoded_t *out)
{
   size_t offset = 0;
   unsigned selected = w->subpicture_index;
   uint64_t pts = out->pts == RMPEG1_PS_NO_PTS
                      ? RDVD_SPU_NO_PTS
                      : dvd_pts_near(w->overlay_now, out->pts, 33);
   while (offset < out->subpicture.size)
   {
      size_t consumed = 0;
      enum rdvd_overlay_result result = rdvd_overlay_feed(
          w->overlay, out->subpicture.data + offset,
          out->subpicture.size - offset, pts, w->epoch, &consumed);
      if (result == RDVD_OVERLAY_ERROR)
         return false;
      offset += consumed;
      if (!dvd_navigation_pump(w))
         return false;
      if (selected != w->subpicture_index)
         return true;
      if (result == RDVD_OVERLAY_BUSY)
      {
         if (!w->have_base &&
             w->aw == retro_atomic_load_acquire_size(&w->p->ar))
            return false;
         dvd_navigation_park(w);
      }
      else if (!consumed)
         return false;
   }
   return true;
}

static unsigned dvd_software_region(unsigned prohibited)
{
   unsigned bit;
   for (bit = 1; bit <= 128; bit <<= 1)
      if (!(prohibited & bit))
         return bit;
   return 0;
}

static rdvd_nav_session_t *dvd_navigation_new(rdvd_disc_t *disc)
{
   rdvd_ifo_t vmg;
   rdvd_nav_config_t config;
   if (!rdvd_disc_ifo_view(disc, 0, &vmg))
      return NULL;
   memset(&config, 0, sizeof(config));
   config.menu_language = 0x656e;
   config.audio_language = config.subpicture_language = 0xffff;
   config.parental_level = 15;
   config.audio_capabilities = 0x4080;
   /* VMG category byte 1 is the prohibited-region mask. A single allowed
    * software-player region avoids advertising an impossible SPRM20 value. */
   config.region_mask = dvd_software_region(vmg.data[0x23]);
   if (!config.region_mask)
      return NULL;
   return rdvd_nav_new(rdvd_disc_ifo_view, disc, &config);
}

static void dvd_worker(void *arg)
{
   dvd_media_t *p = (dvd_media_t *)arg;
   rdvd_disc_t *disc = rdvd_disc_open_navigation(p->path);
   dvd_navigation_worker_t *w;
   if (disc && rdvd_disc_info(disc)->raw)
   {
      rdvd_disc_close(disc);
      dvd_linear_worker(arg);
      return;
   }
   w = (dvd_navigation_worker_t *)calloc(1, sizeof(*w));
   if (!w)
   {
      rdvd_disc_close(disc);
      retro_atomic_store_release_int(&p->result, -1);
      dvd_release(p);
      return;
   }
   w->p = p;
   w->disc = disc;
   w->result = -1;
   w->decoder = rdvd_decoder_new(0, 0);
   w->overlay = rdvd_overlay_new();
   w->nav = disc ? dvd_navigation_new(disc) : NULL;
   if (!disc || !w->decoder || !w->overlay || !w->nav)
      goto done;
   rdvd_disc_set_cancel(disc, dvd_navigation_cancel, p);
   p->navigation_worker = w;
   retro_atomic_store_release_int(&p->navigation, 1);
   if (!rdvd_nav_start(w->nav, 0))
      goto done;
   while (!retro_atomic_load_acquire_int(&p->stop))
   {
      rdvd_decoded_t out;
      enum rdvd_decode_result event;
      bool want_video;
      if (!dvd_navigation_pump(w))
      {
         if (!w->transfer)
            break;
      }
      if (w->transfer)
      {
         if (!dvd_navigation_route(w))
            goto done;
         continue;
      }
      if (w->dirty && w->have_base &&
          !dvd_navigation_picture(w, w->overlay_now))
      {
         if (w->transfer)
            continue;
         goto done;
      }
      if (w->ended)
      {
         if (retro_atomic_load_acquire_size(&p->ar) == w->aw &&
             retro_atomic_load_acquire_size(&p->vr) == w->vw)
         {
            if (!rdvd_nav_cell_end(w->nav, w->now))
               goto done;
            w->ended = false;
            w->route_active = false;
            continue;
         }
         dvd_navigation_park(w);
         continue;
      }
      if (!w->route_active)
      {
         dvd_navigation_park(w);
         continue;
      }
      want_video =
          !w->have_video ||
          (w->have_media && w->last_video + w->duration <= w->media_now);
      event = rdvd_decoder_poll(w->decoder, &out, want_video);
      if (event == RDVD_DECODE_NEED_VIDEO)
      {
         if (!want_video)
         {
            dvd_navigation_park(w);
            continue;
         }
         event = rdvd_decoder_poll(w->decoder, &out, true);
      }
      if (event == RDVD_DECODE_MORE)
      {
         int64_t n = rdvd_disc_read(disc, p->bytes, sizeof(p->bytes));
         if (n < 0)
            goto done;
         if (!n)
         {
            if (rdvd_nav_continue(w->nav, &w->action))
               w->transfer = true;
            else
               rdvd_decoder_flush(w->decoder);
         }
         else if (!rdvd_decoder_feed(w->decoder, p->bytes, (size_t)n))
            goto done;
      }
      else if (event == RDVD_DECODE_VIDEO)
      {
         uint64_t pts = out.pts;
         uint64_t duration;
         bool interrupted = false;
         if (!out.video.width || !out.video.height || out.video.width > 720 ||
             out.video.height > 576 || !out.rate_num)
            goto done;
         duration = w->remainder + (uint64_t)90000 * out.rate_den;
         w->remainder = duration % out.rate_num;
         w->duration = duration / out.rate_num;
         if (pts == RMPEG1_PS_NO_PTS)
            pts = w->have_video ? w->last_video + w->duration : w->overlay_now;
         else if (w->have_video)
         {
            uint64_t delta = (pts - w->last_video) & DVD_PTS_MASK;
            pts = delta && delta < ((uint64_t)1 << 32)
                      ? w->last_video + delta
                      : w->last_video + w->duration;
         }
         while (w->have_media && pts > w->media_now)
         {
            if (!dvd_navigation_pump(w))
            {
               interrupted = true;
               break;
            }
            if (pts > w->media_now)
               dvd_navigation_park(w);
         }
         if (interrupted)
         {
            if (w->transfer)
               continue;
            goto done;
         }
         if (pts > w->overlay_now)
            w->overlay_now = pts;
         if (!rdvd_overlay_tick(w->overlay, w->overlay_now, w->epoch))
            goto done;
         if (!dvd_navigation_overlay_command(w))
         {
            if (w->transfer)
               continue;
            goto done;
         }
         w->width = out.video.width;
         w->height = out.video.height;
         w->aspect = out.aspect_code;
         w->rate_num = out.rate_num;
         w->rate_den = out.rate_den;
         image_yuv_420_to_rgb32(w->base, w->width, out.video.y,
                                out.video.y_stride, out.video.cb,
                                out.video.c_stride, out.video.cr,
                                out.video.c_stride, 1, w->width, w->height, 0);
         w->have_base = w->have_video = true;
         w->last_video = pts;
         if (!dvd_navigation_picture(w, pts))
         {
            if (w->transfer)
               continue;
            goto done;
         }
      }
      else if (event == RDVD_DECODE_AUDIO)
      {
         if (!dvd_audio(p, &out, &w->aw, w->epoch,
                        rdvd_nav_view(w->nav)->location.chapter))
         {
            if (w->transfer)
               continue;
            goto done;
         }
      }
      else if (event == RDVD_DECODE_NAV)
      {
         if (!dvd_navigation_pci(w, &out.nav))
         {
            if (w->transfer)
               continue;
            goto done;
         }
      }
      else if (event == RDVD_DECODE_SUBPICTURE)
      {
         if (!dvd_navigation_spu(w, &out))
         {
            if (w->transfer)
               continue;
            goto done;
         }
      }
      else if (event == RDVD_DECODE_END)
         w->ended = true;
      else
      {
         w->result = event == RDVD_DECODE_ENCRYPTED     ? -2
                     : event == RDVD_DECODE_UNSUPPORTED ? -3
                                                        : -1;
         goto done;
      }
   }
done:
   if (disc && rdvd_disc_error(disc) == RDVD_DISC_ERROR_CSS)
      w->result = -2;
   rdvd_disc_close(disc);
   rdvd_nav_free(w->nav);
   rdvd_overlay_free(w->overlay);
   rdvd_decoder_free(w->decoder);
   p->navigation_worker = NULL;
   retro_atomic_store_release_int(&p->result, w->result);
   free(w);
   dvd_release(p);
}

bool dvd_media_probe(const char *path)
{
   rdvd_disc_t *disc = rdvd_disc_open_navigation(path);
   bool dvd;
   if (!disc)
      return false;
   dvd = rdvd_disc_info(disc)->navavailable && !rdvd_disc_info(disc)->game_content;
   rdvd_disc_close(disc);
   return dvd;
}

bool dvd_media_active(void)
{
   return dvd_current != NULL;
}
void dvd_media_unload(void)
{
   dvd_media_t *p = dvd_current;
   if (!p)
      return;
   dvd_current = NULL;
   /* Retire the frontend's cached CPU view before storage can go away.
    * Zero pitch here denotes invalidation, not an ordinary repeat. */
   if (p->last_video)
      p->last_video(NULL, p->width, p->height, 0);
   retro_atomic_store_release_int(&p->stop, 1);
   retro_eventcount_notify(&p->wake);
   dvd_release(p);
}
static sthread_t *dvd_join_thread;
static dvd_media_t *dvd_join_owner;

void dvd_media_shutdown(void)
{
   dvd_media_unload();
   if (dvd_join_thread)
   {
      sthread_join(dvd_join_thread);
      dvd_join_thread = NULL;
      dvd_release(dvd_join_owner);
      dvd_join_owner = NULL;
   }
}

static bool dvd_media_open_title(const char *path,
                                 retro_environment_t environment,
                                 unsigned title, unsigned chapter, bool joinable)
{
   dvd_media_t *p;
   sthread_t *thread;
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
   if (!path || strlen(path) >= 1024 ||
       !environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format))
      return false;
   p = (dvd_media_t *)calloc(1, sizeof(*p));
   if (!p)
      return false;
   if (!dvd_video_allocate(p))
   {
      free(p);
      return false;
   }
   if (!retro_eventcount_init_lock_free(&p->wake))
   {
      free(p->video_storage);
      free(p);
      return false;
   }
   strcpy(p->path, path);
   p->environment = environment;
   p->requested_title = title;
   p->requested_chapter = chapter;
   p->presented_chapter = chapter;
   p->width = 720;
   p->sample_rate = 48000;
   p->height = 576;
   p->aspect = 2;
   /* A joinable core retains an extra lifetime reference until the worker
    * has returned completely, so dlclose cannot retire executing code. */
   retro_atomic_store_relaxed_int(&p->refs, joinable ? 3 : 2);
   thread = sthread_create(dvd_worker, p);
   if (!thread)
   {
      retro_eventcount_free(&p->wake);
      free(p->video_storage);
      free(p);
      return false;
   }
   if (joinable)
   {
      dvd_join_thread = thread;
      dvd_join_owner = p;
   }
   else
      sthread_detach(thread);
   dvd_current = p;
   return true;
}
bool dvd_media_load(const char *path, retro_environment_t environment)
{
   if (dvd_join_thread)
      return false;
   if (dvd_current)
      dvd_media_unload();
   return dvd_media_open_title(path, environment, 1, 1, false);
}
bool dvd_media_load_joinable(const char *path, retro_environment_t environment)
{
   dvd_media_shutdown();
   return dvd_media_open_title(path, environment, 1, 1, true);
}
static void dvd_media_reload(unsigned title, unsigned chapter, unsigned buttons)
{
   char path[1024];
   dvd_media_t *old = dvd_current;
   retro_environment_t environment = old->environment;
   if (dvd_join_thread)
      return;
   strcpy(path, dvd_current->path);
   if (dvd_media_open_title(path, environment, title, chapter, false))
   {
      dvd_media_t *replacement = dvd_current;
      dvd_current = old;
      dvd_media_unload();
      dvd_current = replacement;
      dvd_current->buttons = buttons;
   }
}
void dvd_media_reset(void)
{
   if (!dvd_current)
      return;
   dvd_media_reload(dvd_current->requested_title, 1, 0);
}
void dvd_media_av_info(struct retro_system_av_info *info)
{
   dvd_media_t *p = dvd_current;
   memset(info, 0, sizeof(*info));
   info->timing.fps = 60;
   info->timing.sample_rate = p->sample_rate;
   info->geometry.base_width = p->width;
   info->geometry.base_height = p->height;
   info->geometry.max_width = 720;
   info->geometry.max_height = 576;
   info->geometry.aspect_ratio = p->aspect == 3 ? 16.0f / 9.0f : 4.0f / 3.0f;
}

static void dvd_frontend_clock(dvd_media_t *p)
{
   if (!p->paused)
      p->session_ticks += 1500;
   retro_atomic_fetch_add_int(&p->media_sequence, 1);
   retro_atomic_store_relaxed_size(&p->media_ticks, (uint32_t)p->clock);
   retro_atomic_store_relaxed_int(&p->media_epoch, p->epoch);
   retro_atomic_store_relaxed_int(&p->media_valid, p->clock_valid);
   retro_atomic_fetch_add_int(&p->media_sequence, 1);
   retro_atomic_store_release_size(&p->ticks, (uint32_t)p->session_ticks);
   retro_eventcount_notify(&p->wake);
}

bool dvd_media_command(unsigned buttons)
{
   dvd_command_t command;
   dvd_media_t *p = dvd_current;
   if (!p || !retro_atomic_load_acquire_int(&p->navigation)) return false;
   memset(&command, 0, sizeof(command));
   command.epoch = p->presented_epoch;
   command.route = p->presented_route;
   command.buttons = buttons & 0xffffu;
   return command.buttons && dvd_command_push(p, &command);
}

unsigned dvd_media_choice_revision(void)
{
   return dvd_current ? dvd_current->choice_revision : 0;
}

unsigned dvd_media_choices(enum dvd_media_choice kind, unsigned *selected)
{
   const dvd_media_t *p = dvd_current;
   unsigned index = (unsigned)-1, count = 0;
   if (p && p->presented_domain == RDVD_NAV_TITLE &&
         retro_atomic_load_acquire_int(&p->navigation))
   {
      if (kind == DVD_MEDIA_AUDIO)
      {
         count = p->choices.audio_count;
         index = p->choices.audio_index;
      }
      else if (kind == DVD_MEDIA_SUBTITLE && p->choices.sub_count)
      {
         count = p->choices.sub_count + 1;
         index = p->choices.sub_index;
      }
      else if (kind == DVD_MEDIA_CHAPTER)
      {
         count = p->choices.chapters;
         index = p->presented_chapter - 1;
      }
   }
   if (selected) *selected = index < count ? index : (unsigned)-1;
   return count;
}

bool dvd_media_choice_label(enum dvd_media_choice kind, unsigned index,
      char *label, size_t size)
{
   const dvd_track_t *track;
   const char *format = "";
   if (!label || !size || index >= dvd_media_choices(kind, NULL))
      return false;
   if (kind == DVD_MEDIA_CHAPTER)
      snprintf(label, size, "%u", index + 1);
   else if (kind == DVD_MEDIA_SUBTITLE && !index)
      snprintf(label, size, "Off");
   else
   {
      if (kind == DVD_MEDIA_AUDIO)
      {
         track = &dvd_current->choices.audio[index];
         format = track->format == 0 ? " AC-3" :
            track->format == 4 ? " LPCM" : " DTS";
      }
      else
         track = &dvd_current->choices.sub[index - 1];
      snprintf(label, size, "%u%s%s%s", track->stream + 1u,
            track->language[0] ? " " : "", track->language, format);
   }
   return true;
}

bool dvd_media_select(enum dvd_media_choice kind, unsigned index)
{
   dvd_media_t *p = dvd_current;
   dvd_command_t command;
   if (!p || p->seeking || index >= dvd_media_choices(kind, NULL))
      return false;
   memset(&command, 0, sizeof(command));
   command.epoch = p->presented_epoch;
   command.route = p->presented_route;
   command.buttons = DVD_CMD_SELECT;
   command.choice = kind;
   if (kind == DVD_MEDIA_CHAPTER)
      command.target = index + 1;
   else if (kind == DVD_MEDIA_AUDIO)
      command.target = p->choices.audio[index].stream;
   else if (index)
      command.target = 64u | p->choices.sub[index - 1].stream;
   return dvd_command_push(p, &command);
}

bool dvd_media_pause(bool paused)
{
   if (!dvd_current || (paused && (dvd_current->presented_uops & (1u << 19))))
      return false;
   dvd_current->paused = paused;
   return true;
}

bool dvd_media_seek(uint64_t ticks)
{
   dvd_command_t command;
   dvd_media_t *p = dvd_current;
   if (!p || p->seeking || p->presented_domain != RDVD_NAV_TITLE ||
       !p->presented_duration || (p->presented_uops & (1u << 5)) ||
       !retro_atomic_load_acquire_int(&p->navigation)) return false;
   memset(&command, 0, sizeof(command));
   command.epoch = p->presented_epoch;
   command.route = p->presented_route;
   command.buttons = DVD_CMD_SEEK;
   command.target = ticks < p->presented_duration ? ticks : p->presented_duration - 1;
   retro_atomic_store_relaxed_int(&p->seek_complete, 0);
   if (!dvd_command_push(p, &command)) return false;
   p->seek_target = command.target;
   p->seek_start_epoch = p->epoch;
   p->seeking = true;
   p->seek_failed = false;
   return true;
}

bool dvd_media_state(dvd_media_state_t *state)
{
   dvd_media_t *p = dvd_current;
   if (!p || !state) return false;
   if (p->seeking)
   {
      int completed = retro_atomic_load_acquire_int(&p->seek_complete);
      if (completed < 0 || (completed > 0 &&
            p->presented_epoch != p->seek_start_epoch &&
            p->presented_epoch == p->epoch))
      {
         p->seeking = false;
         p->seek_failed = completed < 0;
      }
   }
   state->position_ticks = p->presented_position;
   state->duration_ticks = p->presented_duration;
   state->seek_target_ticks = p->seek_target;
   state->seeking = p->seeking;
   state->seek_failed = p->seek_failed;
   state->seekable = p->presented_domain == RDVD_NAV_TITLE &&
      p->presented_duration && !(p->presented_uops & (1u << 5));
   if (p->clock_valid && p->clock >= p->presented_pts
         && p->clock - p->presented_pts < 90000)
      state->position_ticks += p->clock - p->presented_pts;
   if (state->position_ticks > state->duration_ticks)
      state->position_ticks = state->duration_ticks;
   state->width = p->width;
   state->height = p->height;
   state->sample_rate = p->sample_rate;
   state->rate_num = p->presented_rate_num;
   state->rate_den = p->presented_rate_den;
   state->title = p->presented_title;
   state->chapter = p->presented_chapter;
   state->domain = p->presented_domain;
   state->paused = p->paused;
   state->result = retro_atomic_load_acquire_int(&p->result);
   return true;
}

static void dvd_frontend_commands(dvd_media_t *p, retro_input_state_t input)
{
   dvd_command_t command;
   unsigned buttons = 0, pressed, id, pointer, mouse;
   unsigned start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
   int x, y;
   for (id = 0; id < 16; id++)
      if (input(0, RETRO_DEVICE_JOYPAD, 0, id))
         buttons |= 1u << id;
   pressed = buttons & ~p->buttons;
   if ((pressed & start) && !(p->presented_uops & (1u << 19)))
      p->paused = !p->paused;
   p->buttons = buttons;
   memset(&command, 0, sizeof(command));
   command.epoch = p->presented_epoch;
   command.route = p->presented_route;
   command.buttons = pressed & ~start;
   pointer = input(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED)
                 ? 1
                 : 0;
   mouse = input(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) ? 2 : 0;
   p->pointer_x += input(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
   p->pointer_y += input(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
   if (p->pointer_x < 0)
      p->pointer_x = 0;
   if (p->pointer_y < 0)
      p->pointer_y = 0;
   if ((unsigned)p->pointer_x >= p->width)
      p->pointer_x = (int)p->width - 1;
   if ((unsigned)p->pointer_y >= p->height)
      p->pointer_y = (int)p->height - 1;
   if (pointer && !(p->pointer_buttons & 1))
   {
      x = input(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X);
      y = input(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y);
      if (x >= -32767 && y >= -32767)
      {
         command.x =
             (unsigned)(((int32_t)x + 32767) * (int32_t)p->width / 65535);
         command.y =
             (unsigned)(((int32_t)y + 32767) * (int32_t)p->height / 65535);
         command.buttons |= DVD_CMD_POINTER;
      }
   }
   else if (mouse && !(p->pointer_buttons & 2))
   {
      command.x = (unsigned)p->pointer_x;
      command.y = (unsigned)p->pointer_y;
      command.buttons |= DVD_CMD_POINTER;
   }
   p->pointer_buttons = pointer | mouse;
   if (command.buttons && !dvd_command_push(p, &command))
      p->buttons &= ~command.buttons;
}

void dvd_media_run(retro_environment_t environment, retro_video_refresh_t video,
                   retro_audio_sample_batch_t audio, retro_input_poll_t poll,
                   retro_input_state_t input)
{
   dvd_media_t *p = dvd_current;
   size_t ar = retro_atomic_load_relaxed_size(&p->ar);
   size_t vr = retro_atomic_load_relaxed_size(&p->vr);
   size_t budget;
   size_t aw = retro_atomic_load_acquire_size(&p->aw);
   size_t vw = retro_atomic_load_acquire_size(&p->vw);
   unsigned ae = ar != aw ? p->audio[ar % DVD_AUDIO_SLOTS].epoch : (unsigned)-1;
   unsigned ve = vr != vw ? p->video[vr % DVD_VIDEO_SLOTS].epoch : (unsigned)-1;
   unsigned buttons;
   unsigned pressed, title, chapter;
   bool shown = false;
   bool navigation = retro_atomic_load_acquire_int(&p->navigation) != 0;
   int result;
   p->last_video = video;
   if (navigation)
   {
      unsigned generation =
          (unsigned)retro_atomic_load_acquire_int(&p->generation);
      if (generation != p->epoch)
      {
         p->epoch = generation;
         p->audio_offset = 0;
         p->clock_valid = p->audio_seen = false;
         p->audio_ticks = 0;
      }
      while (ar != aw && (p->audio[ar % DVD_AUDIO_SLOTS].epoch != p->epoch ||
                          p->audio[ar % DVD_AUDIO_SLOTS].audio_generation !=
                              (unsigned)retro_atomic_load_acquire_int(
                                  &p->audio_generation)))
      {
         retro_atomic_store_release_size(&p->ar, ++ar);
         p->audio_offset = 0;
      }
      while (vr != vw && p->video[vr % DVD_VIDEO_SLOTS].epoch != p->epoch)
         retro_atomic_store_release_size(&p->vr, ++vr);
      ae = ar != aw ? p->audio[ar % DVD_AUDIO_SLOTS].epoch : (unsigned)-1;
      ve = vr != vw ? p->video[vr % DVD_VIDEO_SLOTS].epoch : (unsigned)-1;
   }
   else if (ae != p->epoch && ve != p->epoch)
   {
      unsigned next = ae < ve ? ae : ve;
      if (next != (unsigned)-1)
      {
         p->epoch = next;
         p->clock_valid = p->audio_seen = false;
         p->audio_ticks = 0;
      }
   }
   if (!p->av_published ||
       (ar != aw && ae == p->epoch &&
        p->sample_rate != p->audio[ar % DVD_AUDIO_SLOTS].rate))
   {
      struct retro_system_av_info info;
      if (ar != aw && ae == p->epoch)
         p->sample_rate = p->audio[ar % DVD_AUDIO_SLOTS].rate;
      dvd_media_av_info(&info);
      environment(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      p->av_published = true;
   }
   budget = p->sample_rate / 60;
   poll();
   if (navigation)
      dvd_frontend_commands(p, input);
   else
   {
      buttons = input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START)
                    ? 1
                    : 0;
      if (input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L))
         buttons |= 2;
      if (input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R))
         buttons |= 4;
      if (input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT))
         buttons |= 8;
      if (input(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT))
         buttons |= 16;
      pressed = buttons & ~p->buttons;
      if (pressed & 1)
         p->paused = !p->paused;
      p->buttons = buttons;
      title = p->requested_title;
      chapter = p->presented_chapter;
      if (chapter)
      {
         if ((pressed & 2) && title > 1)
         {
            title--;
            chapter = 1;
         }
         else if ((pressed & 4) &&
                  title < (unsigned)retro_atomic_load_acquire_int(&p->titles))
         {
            title++;
            chapter = 1;
         }
         else if ((pressed & 8) && chapter > 1)
            chapter--;
         else if ((pressed & 16) &&
                  chapter <
                      (unsigned)retro_atomic_load_acquire_int(&p->chapters))
            chapter++;
         else
            chapter = 0;
         if (chapter)
         {
            dvd_media_reload(title, chapter, buttons);
            video(NULL, 720, 576, 0);
            return;
         }
      }
   }
   if (!p->paused || p->seeking)
   {
      while (!p->paused && (!p->seeking || p->epoch != p->seek_start_epoch) &&
             budget && ar != retro_atomic_load_acquire_size(&p->aw))
      {
         dvd_audio_slot_t *slot = &p->audio[ar % DVD_AUDIO_SLOTS];
         size_t n = slot->frames - p->audio_offset;
         size_t accepted;
         if (navigation && (unsigned)retro_atomic_load_acquire_int(
                               &p->generation) != p->epoch)
            break;
         if (slot->epoch != p->epoch || slot->rate != p->sample_rate)
            break;
         if (n > budget)
            n = budget;
         accepted = audio(slot->pcm + 2 * p->audio_offset, n);
         if (accepted > n)
            accepted = n;
         if (accepted)
         {
            if (!p->audio_offset && slot->pts != RMPEG1_PS_NO_PTS)
            {
               p->clock = slot->pts;
               p->audio_ticks = 0;
            }
            p->clock_valid = p->audio_seen = true;
            if (!navigation)
               p->presented_chapter = slot->chapter;
         }
         p->audio_offset += accepted;
         budget -= accepted;
         p->audio_ticks += (uint64_t)accepted * 90000;
         p->clock += p->audio_ticks / p->sample_rate;
         p->audio_ticks %= p->sample_rate;
         if (p->audio_offset == slot->frames)
         {
            p->audio_offset = 0;
            retro_atomic_store_release_size(&p->ar, ++ar);
            retro_eventcount_notify(&p->wake);
         }
         if (!accepted)
            break;
      }
      /* Silent titles, gaps and video after audio EOF retain the fixed
       * frontend cadence. Available audio still advances only on acceptance. */
      if (p->clock_valid && (ar == retro_atomic_load_acquire_size(&p->aw) ||
                             p->audio[ar % DVD_AUDIO_SLOTS].epoch != p->epoch))
         p->clock += (uint64_t)budget * 90000 / p->sample_rate;
      if (vr != retro_atomic_load_acquire_size(&p->vw))
      {
         dvd_video_slot_t *slot = &p->video[vr % DVD_VIDEO_SLOTS];
         if (!p->clock_valid && slot->epoch == p->epoch)
         {
            p->clock = slot->pts;
            p->clock_valid = true;
         }
         if (slot->epoch == p->epoch &&
             (!navigation || (unsigned)retro_atomic_load_acquire_int(
                                 &p->generation) == p->epoch) &&
             (((slot->pts - p->clock) & (((uint64_t)1 << 33) - 1)) <= 750 ||
              ((slot->pts - p->clock) & (((uint64_t)1 << 33) - 1)) >=
                  ((uint64_t)1 << 32)))
         {
            if (slot->width != p->width || slot->height != p->height ||
                slot->aspect != p->aspect)
            {
               struct retro_system_av_info info;
               p->width = slot->width;
               p->height = slot->height;
               p->aspect = slot->aspect;
               dvd_media_av_info(&info);
               environment(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);
            }
            video(slot->pixels, slot->width, slot->height,
                  slot->width * sizeof(uint32_t));
            /* The callback replaced the previous borrow. Hand that old
             * buffer back to this slot before publishing it reusable. */
            {
               uint32_t *presented = slot->pixels;
               slot->pixels = p->held_pixels;
               p->held_pixels = presented;
            }
            shown = true;
            if (p->presented_title != slot->title || p->presented_domain != slot->domain ||
                  memcmp(&p->choices, &slot->choices, sizeof(p->choices)))
            {
               p->choice_revision++;
               p->choices = slot->choices;
            }
            p->presented_chapter = slot->chapter;
            p->presented_domain = slot->domain;
            p->presented_title = slot->title;
            p->presented_route = slot->route;
            p->presented_epoch = slot->epoch;
            p->presented_position = slot->position;
            p->presented_duration = slot->duration;
            p->presented_pts = slot->pts;
            p->presented_rate_num = slot->rate_num;
            p->presented_rate_den = slot->rate_den;
            p->presented_uops = slot->prohibited;
            retro_atomic_store_release_size(&p->vr, ++vr);
            retro_eventcount_notify(&p->wake);
         }
      }
   }
   if (!shown)
      video(NULL, p->width, p->height, p->width * sizeof(uint32_t));
   dvd_frontend_clock(p);
   result = retro_atomic_load_acquire_int(&p->result);
   if (result < 0 && !p->reported)
   {
      struct retro_message message;
      message.msg =
          result == -2 ? "DVD CSS key could not be established for this title."
          : result == -3 ? "DVD audio format is unsupported; native playback "
                           "accepts AC-3, LPCM"
#ifdef HAVE_RDTS_DECODER
                           " or DTS core."
#else
                           "."
#endif
          : result == -4 ? "DVD interleaved-angle playback is unsupported."
                         : "DVD playback failed: unsupported or damaged title.";
      message.frames = 600;
      environment(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
      p->reported = true;
   }
}
