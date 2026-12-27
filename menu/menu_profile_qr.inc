/* One QR holds a complete snapshot of an existing local settings table.
 * Never accept a file name, command, option name or arbitrary config value
 * from a scan. The table fingerprint detects incompatible versions, not
 * trust: validate every index and float independently before writing. */
#include "../core_option_manager.h"
#include "menu_shader.h"

static struct
{
   unsigned kind, port;
   bool open, sharing, down, undo;
   char text[2954], review[768];
} profile_qr;

static void profile_qr_notice(enum msg_hash_enums id)
{
   const char *msg = msg_hash_to_str(id);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static uint32_t profile_qr_tag(uint32_t tag, const char *s)
{
   do
      tag = (tag ^ (unsigned char)*s) * 16777619u;
   while (*s++);
   return tag;
}

static const char profile_qr_digits[] = "0123456789ABCDEF";

/* A dot denotes the local default, otherwise two hex digits for a
 * choice or eight for a shader parameter's IEEE 754 representation. */
static bool profile_qr_number(char **cursor, char *end, bool writing,
      unsigned width, uint32_t initial, uint32_t *value)
{
   unsigned k;
   char *p = *cursor;
   if (p >= end)
      return false;
   if (writing ? *value == initial : *p == '.')
   {
      if (writing)
         *p = '.';
      *value = initial;
      *cursor = p + 1;
      return true;
   }
   if ((size_t)(end - p) < width)
      return false;
   if (!writing)
      *value = 0;
   for (k = 0; k < width; k++)
   {
      if (writing)
         p[k] = profile_qr_digits[(*value >> (4 * (width - k - 1))) & 15];
      else
      {
         const char *digit = strchr(profile_qr_digits, p[k]);
         if (!p[k] || !digit)
            return false;
         *value = (*value << 4) | (unsigned)(digit - profile_qr_digits);
      }
   }
   *cursor += width;
   return true;
}

static const char *profile_qr_button(unsigned id)
{
   static const char *const names[] = {
      "B", "Y", "Select", "Start", "Up", "Down", "Left", "Right",
      "A", "X", "L", "R", "L2", "R2", "L3", "R3",
      "LX+", "LX-", "LY+", "LY-", "RX+", "RX-", "RY+", "RY-" };
   return id < ARRAY_SIZE(names) ? names[id] : "-";
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#define PROFILE_QR_SHADERS
#endif

static bool profile_qr_process(char *payload, bool writing, bool apply, unsigned *changes)
{
   runloop_state_t *run = runloop_state_get_ptr();
   core_option_manager_t *opts = run->core_options;
   const char *core = run->system.info.library_name;
   settings_t *settings = config_get_ptr();
   char header[16], details[512] = {0};
   char *p = payload + 13;
   char *end = payload + (writing ? sizeof(profile_qr.text)-1 : strlen(payload));
   uint32_t tag = 2166136261u;
   uint32_t *values;
   unsigned i, count, changed = 0;
   char kind;
#ifdef PROFILE_QR_SHADERS
   video_shader_ctx_t live = {0};
   struct video_shader *shader = NULL;
#endif
   if (profile_qr.kind == MSG_PROFILE_QR_OPTIONS)
   {
      if (!opts || !opts->size || opts->size > 2940 || !core || !*core)
         return false;
      kind = 'C';
      count = (unsigned)opts->size;
      tag = profile_qr_tag(tag, core);
   }
   else if (profile_qr.kind == MSG_PROFILE_QR_PAD)
   {
      kind = 'P';
      count = RARCH_ANALOG_BIND_LIST_END;
   }
#ifdef PROFILE_QR_SHADERS
   else if (profile_qr.kind == MSG_PROFILE_QR_PARAMS)
   {
      shader = menu_shader_get();
      video_shader_driver_get_current_shader(&live);
      if (!shader || !live.data || !live.data->num_parameters ||
            live.data->num_parameters != shader->num_parameters)
         return false;
      kind = 'S';
      count = live.data->num_parameters;
      for (i = 0; i < live.data->passes; i++)
         tag = profile_qr_tag(tag, path_basename(live.data->pass[i].source.path));
   }
#endif
   else
      return false;
   if (end < p || !(values = (uint32_t*)calloc(count, sizeof(*values))))
      return false;

   for (i = 0; i < count; i++)
   {
      char line[128] = {0};
      uint32_t value, current, initial;
      if (kind == 'C')
      {
         const struct core_option *o = &opts->opts[i];
         unsigned j;
         if (!o->num_values || o->num_values > 256 || o->index >= o->num_values ||
               o->default_index >= o->num_values)
            goto fail;
         tag = profile_qr_tag(tag, o->key);
         for (j = 0; j < o->num_values; j++)
            tag = profile_qr_tag(tag, o->vals[j].value);
         initial = (uint32_t)o->default_index;
         tag = (tag ^ initial) * 16777619u;
         current = value = (uint32_t)o->index;
         if (!profile_qr_number(&p, end, writing, 2, initial, &value) || value >= o->num_values)
            goto fail;
         if (current != value && changed < 4)
            snprintf(line, sizeof(line), "\n%.44s: %.32s", o->desc, o->vals[value].value);
      }
      else if (kind == 'P')
      {
         current = settings->uints.input_remap_ids[profile_qr.port][i];
         value = current == RARCH_UNMAPPED ? 255 : current;
         if (!profile_qr_number(&p, end, writing, 2, i, &value))
            goto fail;
         if (value == 255)
            value = RARCH_UNMAPPED;
         else if (value >= count)
            goto fail;
         if (value != current && changed < 4)
            snprintf(line, sizeof(line), "\n%s -> %s", profile_qr_button(i), profile_qr_button(value));
      }
#ifdef PROFILE_QR_SHADERS
      else
      {
         const struct video_shader_parameter *param = &live.data->parameters[i];
         float v = video_shader_param_get(param);
         if (strcmp(param->id, shader->parameters[i].id))
            goto fail;
         tag = profile_qr_tag(tag, param->id);
         memcpy(&initial, &param->initial, sizeof(initial));
         tag = (tag ^ initial) * 16777619u;
         memcpy(&current, &v, sizeof(current));
         value = current;
         if (!profile_qr_number(&p, end, writing, 8, initial, &value)
               || (value & 0x7f800000u) == 0x7f800000u)
            goto fail;
         memcpy(&v, &value, sizeof(v));
         if (!(v >= param->minimum && v <= param->maximum))
            goto fail;
         if (current != value && changed < 4)
            snprintf(line, sizeof(line), "\n%.44s: %.6g", param->desc, (double)v);
      }
#else
      else
         goto fail;
#endif
      values[i] = value;
      if (current != value)
      {
         changed++;
         strlcat(details, line, sizeof(details));
      }
   }
   snprintf(header, sizeof(header), "RA1%c%08X:", kind, (unsigned)tag);
   if (writing)
   {
      memcpy(payload, header, 13);
      *p = 0;
   }
   else if (p != end || memcmp(payload, header, 13))
      goto fail;
   else if (!apply)
   {
      char target[128];
      const char *name = msg_hash_to_str((enum msg_hash_enums)profile_qr.kind);
      *changes = changed;
      if (kind == 'P')
      {
         snprintf(target, sizeof(target), name, profile_qr.port + 1);
         name = target;
      }
      snprintf(profile_qr.review, sizeof(profile_qr.review),
            msg_hash_to_str(MSG_PROFILE_QR_CONFIRM), changed, name);
      strlcat(profile_qr.review, details, sizeof(profile_qr.review));
      if (changed > 4)
      {
         char more[80];
         snprintf(more, sizeof(more), msg_hash_to_str(MSG_PROFILE_QR_MORE), changed - 4);
         strlcat(profile_qr.review, "\n", sizeof(profile_qr.review));
         strlcat(profile_qr.review, more, sizeof(profile_qr.review));
      }
   }
   else
   {
      for (i = 0; i < count; i++)
      {
         if (kind == 'C')
         {
            if (opts->opts[i].index != values[i])
               core_option_manager_set_val(opts, i, values[i], true);
         }
         else if (kind == 'P')
            input_config_set_remap_id(profile_qr.port, i, values[i]);
#ifdef PROFILE_QR_SHADERS
         else
         {
            float v;
            memcpy(&v, values+i, sizeof(v));
            video_shader_driver_set_parameter(live.data, i, v);
            video_shader_param_set(&shader->parameters[i], v);
            shader->flags |= SHDR_FLAG_MODIFIED;
         }
#endif
      }
   }
   free(values);
   return true;
fail:
   free(values);
   return false;
}

static bool profile_qr_table(bool writing, bool apply, unsigned *changes)
{
   return profile_qr_process(profile_qr.text, writing, apply, changes);
}

/* Retain a single reversible import for this menu session. Compare
 * against the actual resulting state, including core callbacks. */
struct profile_qr_history
{
   unsigned profile;
   char before[sizeof(profile_qr.text)], after[sizeof(profile_qr.text)];
};

static struct profile_qr_history *profile_history;

static void profile_qr_forget(void)
{
   free(profile_history);
   profile_history = NULL;
}

bool menu_profile_qr_has_undo(unsigned profile)
{
   return profile_history && profile_history->profile == profile;
}

static bool profile_qr_unchanged(void)
{
   unsigned changes;
   return profile_history &&
         profile_qr_process(profile_history->after, false, false, &changes) && !changes;
}

static size_t profile_qr_write(char *out, size_t size, void *ctx)
{
   (void)ctx;
   return strlcpy(out, profile_qr.text, size);
}

static void profile_qr_read(char *text, void *ctx)
{
   (void)ctx;
   strlcpy(profile_qr.text, text ? text : "", sizeof(profile_qr.text));
}

static void profile_qr_close(void)
{
   if (profile_qr.open)
      menu_qr_close();
   profile_qr.open = false;
}

#ifdef HAVE_NETWORKING
/* Match a public lobby listing, never a connection string supplied by
 * a scan. Duplicate listings are ambiguous. Leave joining to normal OK. */
static void profile_qr_invite(const struct netplay_room *room, char *out, size_t size)
{
   uint32_t tag = profile_qr_tag(2166136261u, room->nickname);
   tag = profile_qr_tag(tag, room->corename);
   tag = profile_qr_tag(tag, room->gamename);
   snprintf(out, size, "RA1N%08X:%08X", (unsigned)tag, (unsigned)room->gamecrc);
}

static bool profile_qr_find_room(struct menu_state *st)
{
   net_driver_state_t *net = networking_state_get_ptr();
   const menu_rows_t *list = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   size_t i, match;
   if (!list || !net->room_list || net->room_count <= 0 ||
         (st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH))
      return false;
   match = list->size;
   for (i = 0; i < list->size; i++)
   {
      unsigned index = list->list[i].type - MENU_SETTINGS_NETPLAY_ROOMS_START;
      char code[32];
      if (index >= (unsigned)net->room_count || net->room_list[index].lan)
         continue;
      profile_qr_invite(&net->room_list[index], code, sizeof(code));
      if (strcmp(code, profile_qr.text))
         continue;
      if (match != list->size)
         return false;
      match = i;
   }
   if (match == list->size)
      return false;
   st->selection_ptr = match;
   if (st->driver_ctx && st->driver_ctx->navigation_set)
      st->driver_ctx->navigation_set(st->userdata, true);
   return true;
}
#endif

bool menu_profile_qr_open(unsigned type, unsigned profile)
{
   bool share = type == MENU_SETTING_QR_SHARE;
   if (profile_qr.open || menu_qr_active())
      goto error;
   /* Port rows carry their zero-based destination as entry_idx. The
    * wire format is independent of the source player's port. */
   profile_qr.port = profile < MAX_USERS ? profile : 0;
   profile_qr.kind = profile < MAX_USERS ? MSG_PROFILE_QR_PAD : profile;
   profile_qr.text[0] = 0;
   profile_qr.undo = type == MENU_SETTING_QR_UNDO;
   if (profile_qr.undo)
   {
      unsigned changes;
      if (!menu_profile_qr_has_undo(profile) || !profile_qr_unchanged())
      {
         profile_qr_notice(MSG_PROFILE_QR_CHANGED);
         return false;
      }
      strlcpy(profile_qr.text, profile_history->before, sizeof(profile_qr.text));
      if (!profile_qr_table(false, false, &changes))
         goto error;
      return menu_profile_qr_confirm(profile_qr.review) == 0;
   }
   if (share && profile == MSG_PROFILE_QR_DIAG)
   {
      const settings_t *s = config_get_ptr();
      const struct retro_system_info *sys = &runloop_state_get_ptr()->system.info;
      snprintf(profile_qr.text, sizeof(profile_qr.text),
            "RetroArch %s\nCore: %.80s %.64s\nVideo: %s\nMenu: %s\nAudio: %s\n"
            "Refresh: %.3f Hz\nVSync: %u\nAudio sync: %u\nAudio latency: %u ms",
            PACKAGE_VERSION, sys->library_name ? sys->library_name : "-",
            sys->library_version ? sys->library_version : "", s->arrays.video_driver,
            s->arrays.menu_driver, s->arrays.audio_driver, (double)s->floats.video_refresh_rate,
            (unsigned)s->bools.video_vsync, (unsigned)s->bools.audio_sync, s->uints.audio_latency);
   }
#ifdef HAVE_NETWORKING
   else if (share && profile == MSG_PROFILE_QR_INVITE)
   {
      const struct netplay_room *host = &networking_state_get_ptr()->host_room;
      if (host->id <= 0 || !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_SERVER, NULL))
         goto error;
      profile_qr_invite(host, profile_qr.text, sizeof(profile_qr.text));
   }
#endif
   else if (share && !profile_qr_table(true, false, NULL))
      goto error;
   if (!menu_qr_open(share ? profile_qr_write : NULL, NULL))
      goto error;
   profile_qr.open = profile_qr.down = true;
   profile_qr.sharing = share;
   if (!share)
      menu_qr_request_paste(type == MENU_SETTING_QR_SCAN);
   profile_qr_notice(share ? MSG_PROFILE_QR_HELP : MSG_PROFILE_QR_WAIT);
   return true;
error:
   profile_qr_notice(MSG_PROFILE_QR_ERROR);
   return false;
}

static void profile_qr_apply(struct menu_state *st)
{
   bool ok;
   struct profile_qr_history *next = NULL;
   if (profile_qr.undo)
   {
      if (!profile_qr_unchanged())
      {
         profile_qr_notice(MSG_PROFILE_QR_CHANGED);
         return;
      }
   }
   else
   {
      next = (struct profile_qr_history*)calloc(1, sizeof(*next));
      if (!next || !profile_qr_process(next->before, true, false, NULL))
      {
         free(next);
         profile_qr_notice(MSG_PROFILE_QR_ERROR);
         return;
      }
      next->profile = profile_qr.kind == MSG_PROFILE_QR_PAD ? profile_qr.port : profile_qr.kind;
   }
   ok = profile_qr_table(false, true, NULL);
   if (ok)
   {
      profile_qr_forget();
      if (next && profile_qr_process(next->after, true, false, NULL))
         profile_history = next;
      else
         free(next);
      st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
   else
      free(next);
   profile_qr_notice(ok ? MSG_PROFILE_QR_APPLIED : MSG_PROFILE_QR_INVALID);
}

static void profile_qr_input(struct menu_state *st, enum menu_action action)
{
   unsigned flags = st->input_pointer_hw_state.flags;
   bool down = (flags & MENU_INP_PTR_FLG_PRESS_SELECT) != 0;
   bool tap = down && !profile_qr.down;
   profile_qr.down = down;
   if (action == MENU_ACTION_CANCEL || (flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
         || !menu_qr_active())
      profile_qr_close();
   else if (profile_qr.sharing)
   {
      if (tap)
         profile_qr_close();
      else if (action == MENU_ACTION_OK)
         menu_qr_request_copy_image();
   }
   else if (menu_qr_consume(profile_qr_read, NULL))
   {
      unsigned changes = 0;
      profile_qr_close();
#ifdef HAVE_NETWORKING
      if (profile_qr.kind == MSG_PROFILE_QR_INVITE)
      {
         profile_qr_notice(profile_qr_find_room(st) ? MSG_PROFILE_QR_FOUND : MSG_PROFILE_QR_MISSING);
         return;
      }
#endif
      if (!profile_qr_table(false, false, &changes))
         profile_qr_notice(MSG_PROFILE_QR_INVALID);
      else if (!changes)
         profile_qr_notice(MSG_PROFILE_QR_SAME);
      else
         menu_profile_qr_confirm(profile_qr.review);
   }
   else if (tap || !menu_qr_scan_pending())
      profile_qr_close();
}
