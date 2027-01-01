#include <stdlib.h>
#include <string.h>
#include <string/stdstring.h>
#include "gfx_media_subtitle.h"
#include "../tasks/task_subtitle.h"

struct gfx_media_subtitle
{
   task_subtitle_request_t *request;
   rsubtitle_srt_t *track;
   task_subtitle_catalog_t *catalog;
   const void *identity;
   char *path, *sidecar;
   const char *selected; /* Borrowed from sidecar or the completed catalog. */
   unsigned pending_cycles, pending_choice;
   /* Half-open interval in delay-adjusted playback time. */
   int64_t valid_from, valid_until;
   enum task_subtitle_source selected_source;
   int selected_track;
   bool off, rebind, clock_only;
   gfx_media_subtitle_view_t view;
};

static void media_subtitle_reset(gfx_media_subtitle_t *subtitle)
{
   task_subtitle_release(subtitle->request);
   rsubtitle_srt_free(subtitle->track);
   free(subtitle->path);
   free(subtitle->sidecar);
   task_subtitle_catalog_release(subtitle->catalog);
   subtitle->request = NULL;
   subtitle->track = NULL;
   subtitle->path = NULL;
   subtitle->identity = NULL;
   subtitle->valid_until = 0;
   subtitle->sidecar = NULL;
   subtitle->selected = NULL;
   subtitle->selected_source = TASK_SUBTITLE_SIDECAR;
   subtitle->selected_track = -1;
   subtitle->catalog = NULL;
   subtitle->pending_cycles = subtitle->pending_choice = 0;
   subtitle->off = subtitle->rebind = false;
}

gfx_media_subtitle_t *gfx_media_subtitle_new(void)
{
   return (gfx_media_subtitle_t*)calloc(1, sizeof(gfx_media_subtitle_t));
}

void gfx_media_subtitle_free(gfx_media_subtitle_t *subtitle)
{
   if (!subtitle)
      return;
   media_subtitle_reset(subtitle);
   free(subtitle);
}

static bool media_subtitle_open(gfx_media_subtitle_t *subtitle,
      const void *identity, const char *path)
{
   size_t length = strlen(path), end = length;
   char *sidecar;
   if (length > 32768)
      return false;
   subtitle->path = (char*)malloc(length + 1);
   if (!subtitle->path)
      return false;
   memcpy(subtitle->path, path, length + 1);
   subtitle->identity = identity;
   while (end && path[end - 1] != '/' && path[end - 1] != '\\')
   {
      if (path[end - 1] == '.')
      {
         end--;
         break;
      }
      end--;
   }
   if (!end || path[end] != '.')
      end = length;
   sidecar = (char*)malloc(end + sizeof(".srt"));
   if (!sidecar)
      return false;
   memcpy(sidecar, path, end);
   memcpy(sidecar + end, ".srt", sizeof(".srt"));
   subtitle->request = task_subtitle_load(sidecar);
   subtitle->selected = subtitle->sidecar = sidecar;
   subtitle->selected_source = TASK_SUBTITLE_SIDECAR;
   subtitle->selected_track = -1;
   return subtitle->request != NULL;
}

int gfx_media_subtitle_status(const gfx_media_subtitle_t *subtitle)
{
   return subtitle ? task_subtitle_catalog_status(subtitle->catalog) : -1;
}

int gfx_media_subtitle_discover(gfx_media_subtitle_t *subtitle)
{
   if (!subtitle || !subtitle->path)
      return -1;
   if (gfx_media_subtitle_status(subtitle) < 0)
   {
      task_subtitle_catalog_release(subtitle->catalog);
      subtitle->catalog = task_subtitle_discover(subtitle->path);
      subtitle->valid_until = 0;
   }
   return gfx_media_subtitle_status(subtitle);
}

void gfx_media_subtitle_next(gfx_media_subtitle_t *subtitle)
{
   if (gfx_media_subtitle_discover(subtitle) >= 0
         && subtitle->pending_cycles < (unsigned)-1)
      subtitle->pending_cycles++;
}

void gfx_media_subtitle_suspend(gfx_media_subtitle_t *subtitle)
{
   if (subtitle)
      subtitle->rebind = true;
}

unsigned gfx_media_subtitle_count(const gfx_media_subtitle_t *subtitle)
{
   return subtitle ? (unsigned)task_subtitle_catalog_count(subtitle->catalog) : 0;
}

/* Remember the cursor even after a load failure so cycling can advance
 * past an unreadable sidecar. Only highlight a live or pending track. */
static unsigned media_subtitle_cursor(const gfx_media_subtitle_t *subtitle)
{
   unsigned index, count = gfx_media_subtitle_count(subtitle);
   const task_subtitle_entry_t *entry;
   if (!count)
      return 0;
   if (!subtitle->off && subtitle->selected)
      for (index = 0; index < count; index++)
      {
         entry = task_subtitle_catalog_entry(subtitle->catalog, index);
         if (entry && entry->source == subtitle->selected_source
               && entry->track == subtitle->selected_track
#if defined(_WIN32)
               && string_is_equal_noncase(subtitle->selected, entry->path))
#else
               && !strcmp(subtitle->selected, entry->path))
#endif
            return index + 1;
      }
   return 0;
}

unsigned gfx_media_subtitle_selected(const gfx_media_subtitle_t *subtitle)
{
   return subtitle && (subtitle->track || subtitle->request)
      ? media_subtitle_cursor(subtitle) : 0;
}

bool gfx_media_subtitle_select(gfx_media_subtitle_t *subtitle, unsigned index)
{
   if (gfx_media_subtitle_status(subtitle) != 1
         || index > gfx_media_subtitle_count(subtitle))
      return false;
   /* Keep the current view and ASS loan intact until the owner updates. */
   subtitle->pending_choice = index + 1;
   subtitle->pending_cycles = 0;
   return true;
}

static void media_subtitle_select(gfx_media_subtitle_t *subtitle)
{
   unsigned count, index, next;
   const task_subtitle_entry_t *entry;
   if ((!subtitle->pending_cycles && !subtitle->pending_choice)
         || !gfx_media_subtitle_status(subtitle))
      return;
   if (gfx_media_subtitle_status(subtitle) < 0)
   {
      subtitle->pending_cycles = subtitle->pending_choice = 0;
      return;
   }
   count = gfx_media_subtitle_count(subtitle);
   index = media_subtitle_cursor(subtitle);
   next = subtitle->pending_choice ? subtitle->pending_choice - 1 : index;
   next = (next + subtitle->pending_cycles % (count + 1)) % (count + 1);
   subtitle->pending_cycles = subtitle->pending_choice = 0;
   if (index == next && (next ? (subtitle->track || subtitle->request) : subtitle->off))
      return;
   entry = next ? task_subtitle_catalog_entry(subtitle->catalog, next - 1) : NULL;
   task_subtitle_release(subtitle->request);
   rsubtitle_srt_free(subtitle->track);
   free(subtitle->sidecar);
   subtitle->sidecar = NULL;
   subtitle->valid_until = 0;
   subtitle->selected = entry ? entry->path : NULL;
   subtitle->off = !entry;
   subtitle->track = NULL;
   subtitle->selected_source = entry ? entry->source : TASK_SUBTITLE_SIDECAR;
   subtitle->selected_track = entry ? entry->track : -1;
   subtitle->request = task_subtitle_load_entry(entry);
}

static bool media_subtitle_label(const char *name, int track, char *out, size_t size)
{
   const char *p;
   char digits[12];
   size_t count = 0, used = 0, limit;
   if (!out || !size)
      return false;
   *out = 0;
   limit = size - 1;
   if (track >= 0)
   {
      unsigned number = (unsigned)track + 1;
      do
      {
         digits[count++] = (char)('0' + number % 10);
         number /= 10;
      } while (number && count < sizeof(digits));
      if (limit < count + 3)
         return false;
      limit -= count + 3;
   }
   for (p = name; *p; p++)
      if (*p == '/' || *p == '\\')
         name = p + 1;
   while (*name)
   {
      unsigned lead = (unsigned char)*name;
      size_t length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
      size_t i;
      if (used + length > limit)
         break;
      for (i = 0; i < length; i++)
         if (!name[i])
         {
            out[used] = 0;
            return false;
         }
      memcpy(out + used, name, length);
      used += length;
      name += length;
   }
   if (count)
   {
      out[used++] = ' ';
      out[used++] = '[';
      while (count) out[used++] = digits[--count];
      out[used++] = ']';
   }
   out[used] = 0;
   return used != 0;
}

bool gfx_media_subtitle_label(const gfx_media_subtitle_t *subtitle,
      unsigned index, char *out, size_t size)
{
   const task_subtitle_entry_t *entry = subtitle && index
      ? task_subtitle_catalog_entry(subtitle->catalog, index - 1) : NULL;
   return entry && media_subtitle_label(*entry->language ? entry->language : entry->path,
         entry->track, out, size);
}

static void media_subtitle_track_view(gfx_media_subtitle_t *subtitle,
      gfx_media_subtitle_view_t *view)
{
   view->off = subtitle->off;
   view->discovering = !gfx_media_subtitle_status(subtitle);
   view->track_count = gfx_media_subtitle_count(subtitle);
   if (subtitle->selected && (subtitle->track || subtitle->request))
      media_subtitle_label(subtitle->selected, subtitle->selected_track,
            view->track, sizeof(view->track));
}

static void media_subtitle_text(gfx_media_subtitle_t *subtitle,
      gfx_media_subtitle_view_t *view, int64_t position_us)
{
   size_t index = rsubtitle_srt_find(subtitle->track, position_us);
   size_t count = rsubtitle_srt_count(subtitle->track), used = 0;
   size_t first = 0, last = count;
   unsigned cues = 0;
   const rsubtitle_ass_style_t *style = rsubtitle_ass_style(subtitle->track, index);
   rsubtitle_ass_event_t event;
   subtitle->valid_from = position_us;
   subtitle->valid_until = (int64_t)(((uint64_t)-1) >> 1);
   if (rsubtitle_ass_event(subtitle->track, index, &event))
   {
      view->ass = subtitle->track;
      view->ass_time = position_us;
   }
   while (index < count && cues++ < 8)
   {
      const rsubtitle_srt_cue_t *cue = rsubtitle_srt_cue(subtitle->track, index);
      size_t i = 0;
      if (cue->end_us < subtitle->valid_until)
         subtitle->valid_until = cue->end_us;
      first = index + 1;
      if (used)
      {
         if (used + 1 >= sizeof(view->text))
         {
            view->truncated = true;
            break;
         }
         view->text[used++] = '\n';
      }
      while (i < cue->length)
      {
         unsigned lead = (unsigned char)cue->text[i];
         size_t length = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
         if (used + length >= sizeof(view->text))
         {
            view->truncated = true;
            break;
         }
         memcpy(view->text + used, cue->text + i, length);
         used += length;
         i += length;
      }
      if (view->truncated)
         break;
      index = rsubtitle_srt_find_from(subtitle->track, position_us, index + 1);
   }
   /* A combined block has no single speaker's style. */
   if (style && cues == 1 && index == count)
   {
      view->alignment = style->alignment;
      view->argb = style->argb;
   }
   if (index < count)
      view->truncated = true;
   view->text[used] = '\0';
   /* Do not assume that successive cues are disjoint. A long cue can
    * span thousands of expired cues. Bound the search even in gaps. */
   if (view->truncated)
   {
      subtitle->valid_until = 0;
      return;
   }
   while (first < last)
   {
      size_t mid = first + (last - first) / 2;
      if (rsubtitle_srt_cue(subtitle->track, mid)->start_us <= position_us)
         first = mid + 1;
      else
         last = mid;
   }
   if (first < count)
   {
      int64_t start = rsubtitle_srt_cue(subtitle->track, first)->start_us;
      if (start < subtitle->valid_until)
         subtitle->valid_until = start;
   }
}

/* Keep the snapshot scratch space off the steady-state update path. */
static bool media_subtitle_refresh(gfx_media_subtitle_t *subtitle,
      int64_t position_us, bool active)
{
   gfx_media_subtitle_view_t next;
   bool changed;
   memset(&next, 0, sizeof(next));
   subtitle->valid_until = 0;
   if (active)
   {
      media_subtitle_track_view(subtitle, &next);
      if (subtitle->track && position_us >= 0)
         media_subtitle_text(subtitle, &next, position_us);
      else if (!subtitle->track && !subtitle->request)
      {
         /* Off or no sidecar. Selection and source changes invalidate
          * this interval before the next lookup. */
         subtitle->valid_from = 0;
         subtitle->valid_until = (int64_t)(((uint64_t)-1) >> 1);
      }
   }
   /* The render thread borrows the ASS track and clock separately.
    * Keep fallback text available without copying it on every tick. */
   changed = subtitle->view.ass_time != next.ass_time;
   subtitle->view.ass_time = next.ass_time;
   subtitle->clock_only = false;
   if (memcmp(&next, &subtitle->view, sizeof(next)) != 0)
   {
      subtitle->view = next;
      return true;
   }
   subtitle->clock_only = changed && next.ass;
   return changed;
}

bool gfx_media_subtitle_update(gfx_media_subtitle_t *subtitle,
      const void *identity, const char *path, int64_t position_us,
      int64_t delay_us, bool enabled)
{
   if (!subtitle)
      return false;
   if (!enabled || ((!identity || !path || !*path) && !subtitle->rebind))
      media_subtitle_reset(subtitle);
   else if (identity && path && *path)
   {
      if (subtitle->rebind && subtitle->path && !strcmp(subtitle->path, path))
         subtitle->identity = identity;
      subtitle->rebind = false;
      if (subtitle->identity != identity || !subtitle->path
            || strcmp(subtitle->path, path))
      {
         media_subtitle_reset(subtitle);
         media_subtitle_open(subtitle, identity, path);
      }
      media_subtitle_select(subtitle);
      if (subtitle->request && task_subtitle_status(subtitle->request))
      {
         subtitle->track = task_subtitle_take(subtitle->request);
         task_subtitle_release(subtitle->request);
         subtitle->request = NULL;
      }
      if (delay_us > 0 && position_us < delay_us)
         position_us = -1;
      else if (delay_us < 0 && position_us > (int64_t)(((uint64_t)-1) >> 1) + delay_us)
         position_us = (int64_t)(((uint64_t)-1) >> 1);
      else
         position_us -= delay_us;
      if (position_us >= 0 && position_us >= subtitle->valid_from
            && position_us < subtitle->valid_until
            && !subtitle->pending_cycles && !subtitle->view.discovering)
      {
         subtitle->clock_only = subtitle->view.ass && subtitle->view.ass_time != position_us;
         if (subtitle->clock_only)
            subtitle->view.ass_time = position_us;
         return subtitle->clock_only;
      }
      return media_subtitle_refresh(subtitle, position_us, true);
   }
   return media_subtitle_refresh(subtitle, 0, false);
}

bool gfx_media_subtitle_active(const gfx_media_subtitle_t *subtitle)
{
   return subtitle && subtitle->track && !subtitle->off;
}

const gfx_media_subtitle_view_t *gfx_media_subtitle_view(
      const gfx_media_subtitle_t *subtitle)
{
   return subtitle ? &subtitle->view : NULL;
}

/* Only the pointer/time pair is locked. Neither rendering nor track
 * destruction runs under the lock. Publishing NULL retires the loan. */
rsubtitle_srt_t *gfx_media_subtitle_acquire(gfx_media_subtitle_mailbox_t *mailbox,
      int64_t *time_us)
{
   rsubtitle_srt_t *track;
   if (!retro_atomic_cas_int(&mailbox->ass_lock, 0, 1)) return NULL;
   track = rsubtitle_ass_retain(mailbox->ass);
   *time_us = mailbox->ass_time;
   retro_atomic_store_release_int(&mailbox->ass_lock, 0);
   return track;
}

void gfx_media_subtitle_publish(gfx_media_subtitle_mailbox_t *mailbox,
      const gfx_media_subtitle_view_t *view)
{
   unsigned slot;
   rsubtitle_srt_t *old;
   if (!mailbox)
      return;
   while (!retro_atomic_cas_int(&mailbox->ass_lock, 0, 1)) {}
   old = mailbox->ass;
   mailbox->ass = view ? rsubtitle_ass_retain(view->ass) : NULL;
   mailbox->ass_time = view ? view->ass_time : 0;
   retro_atomic_store_release_int(&mailbox->ass_lock, 0);
   rsubtitle_srt_free(old);
   slot = gfx_media_write_slot(&mailbox->slots);
   if (view)
      mailbox->views[slot] = *view;
   else
      memset(&mailbox->views[slot], 0, sizeof(mailbox->views[slot]));
   mailbox->views[slot].ass = NULL;
   gfx_media_publish_slot(&mailbox->slots, slot);
}

void gfx_media_subtitle_publish_current(gfx_media_subtitle_mailbox_t *mailbox,
      const gfx_media_subtitle_t *subtitle)
{
   if (subtitle && subtitle->clock_only)
   {
      /* A seek or context reset can retire the loan between updates.
       * Republish the complete view in that case. */
      while (!retro_atomic_cas_int(&mailbox->ass_lock, 0, 1)) {}
      if (mailbox->ass == subtitle->view.ass)
      {
         mailbox->ass_time = subtitle->view.ass_time;
         retro_atomic_store_release_int(&mailbox->ass_lock, 0);
         return;
      }
      retro_atomic_store_release_int(&mailbox->ass_lock, 0);
   }
   gfx_media_subtitle_publish(mailbox, gfx_media_subtitle_view(subtitle));
}

bool gfx_media_subtitle_consume(gfx_media_subtitle_mailbox_t *mailbox,
      gfx_media_subtitle_view_t *view)
{
   if (!mailbox || !view || !gfx_media_receive_slot(&mailbox->slots))
      return false;
   *view = *gfx_media_subtitle_current(mailbox);
   return true;
}
