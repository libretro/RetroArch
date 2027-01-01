/* Main-thread choice lists. Keep decoder-owned pointers out of the mailbox. */
#ifdef HAVE_MENU_DVD
#include <media/dvd_media.h>
static enum dvd_media_choice media_pick_kind(enum gfx_media_picker kind)
{
   return kind == GFX_PICK_AUDIO ? DVD_MEDIA_AUDIO :
      kind == GFX_PICK_SUBTITLE ? DVD_MEDIA_SUBTITLE : DVD_MEDIA_CHAPTER;
}
#endif

static const gfx_anim_preview_audio_track_t *media_pick_audio(
      const gfx_media_target_t *t, unsigned row)
{
   unsigned i;
   for (i = 0; i < t->audio_track_count; i++)
      if (t->audio_tracks[i].supported && !row--)
         return &t->audio_tracks[i];
   return NULL;
}

static void media_pick_close(menu_media_controls_t *m)
{
   unsigned slot;
   if (!m->picker) return;
   slot = gfx_media_write_slot(&m->pick_slots);
   m->pick_views[slot].rows = 0;
   gfx_media_publish_slot(&m->pick_slots, slot);
   m->picker = GFX_PICK_NONE;
   m->pick_panel.w = 0;
   m->pick_dirty = true;
}

static bool media_pick_open(void *user, enum gfx_media_picker kind)
{
   menu_media_controls_t *m = (menu_media_controls_t*)user;
   const gfx_media_target_t *t = &m->controls.target;
   unsigned i;
   m->pick_identity = t->identity;
   m->picker = kind;
   m->pick_selected = (unsigned)-1;
   m->pick_count = 0;
   m->pick_pressed = -1;
   m->pick_wait = false;
   m->pick_dirty = true;
   m->pick_panel.w = 0;
   if (kind == GFX_PICK_DVD)
      m->pick_count = t->subtitle_tracks ? 4 : 3;
#ifdef HAVE_MENU_DVD
   else if (t->dvd_command)
   {
      m->pick_revision = dvd_media_choice_revision();
      m->pick_count = dvd_media_choices(media_pick_kind(kind), &m->pick_selected);
   }
#endif
   else if (kind == GFX_PICK_SUBTITLE)
   {
      int status = gfx_media_subtitle_discover(m->subtitle);
      m->pick_wait = !status;
      if (status > 0)
      {
         m->pick_count = gfx_media_subtitle_count(m->subtitle) + 1;
         m->pick_selected = gfx_media_subtitle_selected(m->subtitle);
      }
   }
   else if (kind == GFX_PICK_AUDIO && t->audio_tracks)
      for (i = 0; i < t->audio_track_count; i++)
         if (t->audio_tracks[i].supported)
         {
            if (t->audio_tracks[i].info.index == t->audio_track_index ||
                  (t->audio_track_index < 0 && !m->pick_count))
               m->pick_selected = m->pick_count;
            m->pick_count++;
         }
   m->pick_focus = m->pick_selected < m->pick_count ? m->pick_selected : 0;
   return true;
}

static void media_pick_caption(menu_media_controls_t *m, unsigned i,
      char *out, size_t size)
{
   const gfx_media_target_t *t = &m->controls.target;
   if (!m->pick_count)
      strlcpy(out, msg_hash_to_str(m->pick_wait ? MSG_LOADING :
               MENU_ENUM_LABEL_VALUE_NO_ENTRIES_TO_DISPLAY), size);
   else if (m->picker == GFX_PICK_DVD)
      strlcpy(out, msg_hash_to_str(i == 0 ? MENU_ENUM_LABEL_VALUE_MEDIA_DISC_MENU :
               i == 1 ? MENU_ENUM_LABEL_VALUE_MEDIA_CHAPTERS :
               i == 2 ? MENU_ENUM_LABEL_VALUE_MEDIA_AUDIO_TRACKS :
               MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES), size);
   else if (m->picker == GFX_PICK_SUBTITLE && !i)
      strlcpy(out, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), size);
#ifdef HAVE_MENU_DVD
   else if (t->dvd_command)
   {
      if (!dvd_media_choice_label(media_pick_kind(m->picker), i, out, size))
         snprintf(out, size, "%u", i + 1);
   }
#endif
   else if (m->picker == GFX_PICK_SUBTITLE)
   {
      if (!gfx_media_subtitle_label(m->subtitle, i, out, size))
         snprintf(out, size, "%u", i);
   }
   else
   {
      static const char *const codecs[] = {
         "", "AAC", "Opus", "Vorbis", "FLAC", "AC-3", "MPEG", "PCM", "WMA", "QDM2"
      };
      const gfx_anim_preview_audio_track_t *a = media_pick_audio(t, i);
      unsigned codec = a ? (unsigned)a->info.codec : 0;
      snprintf(out, size, "%u   %s   %s", i + 1, a ? a->language : "",
            codec < ARRAY_SIZE(codecs) ? codecs[codec] : "");
   }
}

static void media_pick_apply(menu_media_controls_t *m, int64_t now)
{
   gfx_media_target_t *t = &m->controls.target;
   unsigned i = m->pick_focus;
   if (i >= m->pick_count)
   {
      if (!m->pick_wait) media_pick_close(m);
      return;
   }
   if (m->picker == GFX_PICK_DVD)
   {
      if (i)
      {
         media_pick_open(m, i == 1 ? GFX_PICK_CHAPTER :
               i == 2 ? GFX_PICK_AUDIO : GFX_PICK_SUBTITLE);
         return;
      }
      t->dvd_command(t->user, 1u << RETRO_DEVICE_ID_JOYPAD_Y);
   }
#ifdef HAVE_MENU_DVD
   else if (t->dvd_command)
   {
      if (m->pick_revision == dvd_media_choice_revision() &&
            !dvd_media_select(media_pick_kind(m->picker), i)) return;
   }
#endif
   else if (m->picker == GFX_PICK_SUBTITLE)
   {
      if (!gfx_media_subtitle_select(m->subtitle, i)) return;
   }
   else
   {
      const gfx_anim_preview_audio_track_t *a = media_pick_audio(t, i);
      if (!a || !t->select_audio || !t->select_audio(t->user, a->info.index, now))
         return;
   }
   media_pick_close(m);
}

static void media_pick_action(menu_media_controls_t *m, enum menu_action action, int64_t now)
{
   unsigned last = m->pick_count ? m->pick_count - 1 : 0;
   unsigned old = m->pick_focus;
   m->controls.last_activity = now;
   switch (action)
   {
      case MENU_ACTION_CANCEL: media_pick_close(m); break;
      case MENU_ACTION_OK: media_pick_apply(m, now); break;
      case MENU_ACTION_UP: m->pick_focus = old ? old - 1 : last; break;
      case MENU_ACTION_DOWN: m->pick_focus = old < last ? old + 1 : 0; break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_SCROLL_UP:
         m->pick_focus = old >= MEDIA_PICK_ROWS ? old - MEDIA_PICK_ROWS : 0;
         break;
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_SCROLL_DOWN:
         m->pick_focus = MIN(last, old + MEDIA_PICK_ROWS);
         break;
      default: break;
   }
   if (old != m->pick_focus) m->pick_dirty = true;
}

static int media_pick_hit(menu_media_controls_t *m, int x, int y)
{
   const gfx_media_rect_t *r = &m->pick_panel;
   int rows = MIN(MEDIA_PICK_ROWS, MAX(1u, m->pick_count) - m->pick_first);
   if (!r->w || x < r->x || x >= r->x + r->w || y < r->y || y >= r->y + r->h)
      return -2;
   y = (y - r->y) * (rows + 1) / r->h;
   if (!y) return x < r->x + r->w / 2 ? -3 : -4;
   return (int)m->pick_first + y - 1;
}

static void media_pick_release(menu_media_controls_t *m, int x, int y, int64_t now)
{
   int hit = media_pick_hit(m, x, y);
   int down = m->pick_pressed;
   m->pick_pressed = -1;
   if (!m->pick_panel.w || (down != -1 && hit != down)) return;
   if (hit == -2) media_pick_close(m);
   else if (hit < 0)
      media_pick_action(m, hit == -3 ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT, now);
   else
   {
      m->pick_focus = (unsigned)hit;
      media_pick_apply(m, now);
   }
}

static bool media_pick_update(menu_media_controls_t *m, int w, int h,
      const menu_input_pointer_t *pointer, int64_t now)
{
   gfx_media_rect_t *r = &m->pick_panel;
   unsigned slot, first, rows, i;
   int line, width;
   menu_media_pick_view_t *v;
   const char *title;
   if (m->picker && (!m->controls.target.user ||
         m->pick_identity != m->controls.target.identity))
      media_pick_close(m);
#ifdef HAVE_MENU_DVD
   if (m->picker && m->picker != GFX_PICK_DVD && m->controls.target.dvd_command)
   {
      unsigned selected;
      if (m->pick_revision != dvd_media_choice_revision())
         media_pick_close(m);
      else if (m->picker == GFX_PICK_CHAPTER)
      {
         dvd_media_choices(DVD_MEDIA_CHAPTER, &selected);
         if (selected != m->pick_selected)
         {
            m->pick_selected = selected;
            m->pick_dirty = true;
         }
      }
   }
#endif
   if (!m->picker)
   {
      bool dirty = m->pick_dirty;
      m->pick_dirty = false;
      return dirty;
   }
   m->controls.last_activity = now;
   if (m->pick_wait && gfx_media_subtitle_status(m->subtitle))
   {
      m->pick_wait = false;
      m->pick_dirty = true;
      if (gfx_media_subtitle_status(m->subtitle) > 0)
         media_pick_open(m, GFX_PICK_SUBTITLE);
   }
   if (w < 16 || h < 16) return false;
   line = MAX(1, MIN(h / 10, MAX(16, h / 14)));
   width = MIN(w - 8, line * 12);
   if (pointer && pointer->type == MENU_POINTER_MOUSE && r->w &&
         !(pointer->flags & (MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_RESET)) &&
         pointer->pos != m->pick_pos)
   {
      int hit = media_pick_hit(m, VIDEO_POS_X(pointer->pos), VIDEO_POS_Y(pointer->pos));
      if (hit >= 0 && (unsigned)hit != m->pick_focus)
      {
         m->pick_focus = hit;
         m->pick_dirty = true;
      }
   }
   if (pointer) m->pick_pos = pointer->pos;
   first = m->pick_focus / MEDIA_PICK_ROWS * MEDIA_PICK_ROWS;
   rows = MIN(MEDIA_PICK_ROWS, MAX(1u, m->pick_count) - first);
   if (!m->pick_dirty && r->w == width && r->h == (int)(rows + 1) * line &&
         r->x == (w - width) / 2 && r->y == (h - r->h) / 2) return false;
   m->pick_dirty = false;
   m->pick_first = first;
   r->w = width;
   r->h = (rows + 1) * line;
   r->x = (w - r->w) / 2;
   r->y = (h - r->h) / 2;
   slot = gfx_media_write_slot(&m->pick_slots);
   v = &m->pick_views[slot];
   v->panel = *r;
   v->rows = rows;
   v->focus = m->pick_focus - first;
   title = msg_hash_to_str(m->picker == GFX_PICK_DVD ? MENU_ENUM_LABEL_VALUE_MEDIA_TIP_DVD :
         m->picker == GFX_PICK_AUDIO ? MENU_ENUM_LABEL_VALUE_MEDIA_AUDIO_TRACKS :
         m->picker == GFX_PICK_CHAPTER ? MENU_ENUM_LABEL_VALUE_MEDIA_CHAPTERS :
         MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES);
   if (m->pick_count > MEDIA_PICK_ROWS)
      snprintf(v->label[0], sizeof(v->label[0]), "<    %s    %u/%u    >", title,
            first / MEDIA_PICK_ROWS + 1, (m->pick_count - 1) / MEDIA_PICK_ROWS + 1);
   else
      strlcpy(v->label[0], title, sizeof(v->label[0]));
   for (i = 0; i < rows; i++)
   {
      char *s = v->label[i + 1];
      s[0] = first + i == m->pick_selected ? '*' : ' ';
      s[1] = ' ';
      media_pick_caption(m, first + i, s + 2, sizeof(v->label[0]) - 2);
   }
   gfx_media_publish_slot(&m->pick_slots, slot);
   return true;
}
