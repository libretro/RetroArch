/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RAO1: one normalized descriptor per line followed by tab-separated
 * fields. The letter tags are stable wire IDs. Never read arbitrary
 * config keys, paths or directives from a scanned symbol. */
#define EDITOR_QR_TAG "RAO1\n"
#define EDITOR_QR_MAX 32
#define EDITOR_QR_PAGE_TAG "RAP1|"
#define EDITOR_QR_PAGE_MAX 64
static const char *const editor_qr_fields[] = {
   "", "_overlay", "_group", "_visual_scale_x", "_visual_scale_y",
   "_reach_x", "_reach_y", "_reach_left", "_reach_right", "_reach_up",
   "_reach_down", "_anim_trigger", "_anim_ms", "_anim_scale", "_anim_opacity",
   "_range_mod", "_range_mod_exclusive", "_exclusive", "_movable",
   "_saturate_pct", "_led", "_alpha_mod", "_next_target", "_axis", "_rotation_range", "_press_depth", "_travel_threshold",
   "_digital_threshold", "_effect_speed", "_fader", "_hold_position", "_detents", "_track_light", "_toggle",
   "_stick_deadzone", "_stick_sensitivity", "_stick_travel", "_stick_floating", "_stick_gate",
   "_stick_spring", "_stick_damping", "_stick_reactive", "_stick_haptics", "_grip_button"
};

static bool editor_qr_number(const char *s, double max, bool positive)
{
   char *end;
   double v;
   if (!*s || strlen(s) > 32 || s[strspn(s, "0123456789.")])
      return false;
   v = rstrtod(s, &end);
   return !*end && v <= max && (positive ? v > 0 : v >= 0);
}

static bool editor_qr_binding(const char *s, size_t len)
{
   static const char *const names[] = {
      "nul", "a", "b", "x", "y", "up", "down", "left", "right",
      "l", "r", "l2", "r2", "l3", "r3", "start", "select",
      "dpad_area", "abxy_area", "analog_left", "analog_right", "analog_l2", "analog_r2",
      "menu_toggle", "toggle_fast_forward", "overlay_next"
   };
   const char *end = s + len;
   if (!len || len > OVERLAY_QR_BINDING_MAX || end[-1] == '|')
      return false;
   while (s < end)
   {
      unsigned i;
      const char *sep = (const char*)memchr(s, '|', end - s);
      size_t n = (sep ? sep : end) - s;
      for (i = 0; i < ARRAY_SIZE(names); i++)
         if (strlen(names[i]) == n && !memcmp(s, names[i], n))
            break;
      if (i == ARRAY_SIZE(names))
         /* Additional editor actions are allowed only as complete bindings. */
         return n == len && editor_binding_index(s, len) < ARRAY_SIZE(editor_bindings);
      if (!sep)
         break;
      s = sep + 1;
   }
   return true;
}

static bool editor_qr_valid(unsigned id, const char *s, bool page)
{
   if (!*s || strpbrk(s, "\t\r\n\""))
      return false;
   switch (id)
   {
      case 0:
      {
         unsigned i;
         const char *p = strchr(s, ',');
         if (!p || !editor_qr_binding(s, p - s))
            return false;
         for (i = 1; i <= 5; i++)
         {
            char part[32];
            size_t n = strcspn(++p, ",");
            if (!n || n >= sizeof(part) || (i == 5) != (p[n] == 0))
               return false;
            memcpy(part, p, n);
            part[n] = 0;
            if (i == 3 ? (strcmp(part, "rect") && strcmp(part, "radial"))
                  : !editor_qr_number(part, page && i < 3 ? 9 : 1, i > 3))
               return false;
            p += n;
         }
         return true;
      }
      case 1:
      {
         uint32_t *tile;
         bool valid;
         if (strncmp(s, "@shape/", 7))
            return false;
         tile = (uint32_t*)malloc(32 * 32 * sizeof(*tile));
         if (!tile)
            return false;
         valid = input_overlay_v2_render_tile(tile, s);
         free(tile);
         return valid;
      }
      case 2:
         return strlen(s) <= 63 &&
               !s[strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
      case 19:
         /* The built-in analog ring deliberately uses a very high threshold. */
         return editor_qr_number(s, 1000000, false);
      case 39:
      case 40:
         return !s[strspn(s, "0123456789")] && editor_qr_number(s, 100, false);
      case 43:
         return s[0] >= '0' && s[0] <= '2' && !s[1];
      case 38:
         return s[0] >= '0' && s[0] <= '4' && !s[1];
      case 34:
      case 35:
      case 36:
         return !s[strspn(s, "0123456789")] &&
               editor_qr_number(s, id == 34 ? 50 : id == 35 ? 200 : 100, false) &&
               (id == 34 || atoi(s) >= 25);
      case 33:
         return !strcmp(s, "switch") || !strcmp(s, "button");
      case 31:
         return !s[strspn(s, "0123456789")] && editor_qr_number(s, 24, false)
               && !(atoi(s) & 1);
      case 28:
         return !s[strspn(s, "0123456789")] && editor_qr_number(s, 200, true)
               && atoi(s) >= 25;
      case 25:
      case 26:
      case 27:
         return !s[strspn(s, "0123456789")] &&
               editor_qr_number(s, id == 25 ? 30 : id == 26 ? 90 : 100, false)
               && (id == 25 || !strcmp(s, "0") || atoi(s) >= 20);
      case 24:
         return !s[strspn(s, "0123456789")] && editor_qr_number(s, 360, false);
      case 23:
         return !strcmp(s, "horizontal") || !strcmp(s, "horizontal_invert")
               || !strcmp(s, "vertical") || !strcmp(s, "vertical_invert");
      case 22:
         /* The loader stores page names in a 64-byte buffer. */
         return strlen(s) <= 63 && !strchr(s, '\\');
      case 11:
         return !strcmp(s, "press") || !strcmp(s, "loop") || !strcmp(s, "pulse") || !strcmp(s, "rainbow") || !strcmp(s, "off");
      case 12:
      case 20:
         return !s[strspn(s, "0123456789")]
               && editor_qr_number(s, id == 12 ? 60000 : MAX_LEDS, true);
      case 16:
      case 17:
      case 18:
      case 29:
      case 30:
      case 32:
      case 37: case 41: case 42:
         return !strcmp(s, "true") || !strcmp(s, "false")
               || (page && (!strcmp(s, "0") || !strcmp(s, "1")));
      default:
         return editor_qr_number(s, 16, id == 3 || id == 4);
   }
}

/* RAP1 adds a fixed-order page header before the descriptor rows.
 * Empty fields inherit loader defaults. No arbitrary CFG keys or paths. */
static const char *const editor_qr_page_keys[] = {
   "_name", "_aspect_ratio", "_alpha_mod", "_range_mod", "_full_screen",
   "_block_x_separation", "_block_y_separation", "_display"
};

static bool editor_qr_page_value(unsigned i, const char *s)
{
   if (!*s)
      return true;
   if (strpbrk(s, "|\t\r\n\"\\"))
      return false;
   if (!i)
      return strlen(s) < 64;
   if (i <= 3)
      return editor_qr_number(s, 16, false);
   if (i <= 6)
      return !strcmp(s, "true") || !strcmp(s, "false");
   return !strcmp(s, "auto") || !strcmp(s, "primary") || !strcmp(s, "secondary");
}

static const char *editor_qr_setting(const char *suffix)
{
   char key[64];
   snprintf(key, sizeof(key), "overlay%u%s", editor_page, suffix);
   return editor_field(key);
}

static size_t editor_qr_write(char *out, size_t cap, unsigned index,
      const bool *marked, bool page, enum overlay_qr_error *error)
{
   unsigned i, n = overlay_editor_count(), count = 0, visible = 0;
   size_t used = sizeof(EDITOR_QR_TAG) - 1;
   enum overlay_qr_error ignored;
   if (!error)
      error = &ignored;
   *error = OVERLAY_QR_UNSUPPORTED;
   if (!out || !editor_doc || editor_saving)
      return 0;
   if (cap <= used)
      goto too_large;
   if (cap > 2954)
      cap = 2954;
   if (!n)
      return 0;
   memcpy(out, page ? EDITOR_QR_PAGE_TAG : EDITOR_QR_TAG, used);
   if (page)
   {
      if (*editor_qr_setting("_overlay"))
      {
         *error = OVERLAY_QR_RASTER;
         return 0;
      }
      if (*editor_qr_setting("_rect") || *editor_qr_setting("_viewport"))
         return 0;
      if (n > EDITOR_QR_PAGE_MAX)
         goto too_large;
      for (i = 0; i < ARRAY_SIZE(editor_qr_page_keys); i++)
      {
         const char *s = editor_qr_setting(editor_qr_page_keys[i]);
         size_t len = strlen(s);
         if (!editor_qr_page_value(i, s))
            return 0;
         if (len + 1 >= cap - used)
            goto too_large;
         memcpy(out + used, s, len);
         used += len;
         out[used++] = i + 1 == ARRAY_SIZE(editor_qr_page_keys) ? '\n' : '|';
      }
   }
   for (i = 0; i < n; i++)
   {
      const char *desc, *type, *comma;
      float v[4];
      unsigned j;
      size_t start = used, len;
      if (!page && (marked ? !marked[i] : i != index))
         continue;
      desc = editor_desc(i, "");
      type = editor_component(desc, 3);
      comma = strchr(desc, ',');
      if (!page && ++count > EDITOR_QR_MAX)
      {
         *error = OVERLAY_QR_TOO_MANY;
         return 0;
      }
      if (!type || !comma || !strchr(type, ',')
            || !editor_qr_binding(desc, comma - desc)
            || !overlay_editor_bounds(i, false, v, v+1, v+2, v+3))
         return 0;
      len = comma - desc;
      if (len >= cap - used)
         goto too_large;
      memcpy(out + used, desc, len);
      used += len;
      for (j = 0; j < 4; j++)
      {
         unsigned units, place;
         if (!(v[j] >= 0 && v[j] <= (page && j < 2 ? 9 : 1)))
            return 0;
         if (j == 2)
         {
            len = strcspn(type, ",");
            if (len + 1 >= cap - used)
               goto too_large;
            out[used++] = ',';
            memcpy(out + used, type, len);
            used += len;
         }
         /* Emit rounded millionths directly, stopping at the last
          * significant digit. No locale conversion or scratch string. */
         units = (unsigned)(v[j] * 1000000.0 + 0.5);
         if (cap - used < 3)
            goto too_large;
         out[used++] = ',';
         /* Page rows omit the optional zero before a decimal point. */
         if (!page || !units || units >= 1000000)
            out[used++] = '0' + units / 1000000;
         units %= 1000000;
         if (!units)
            continue;
         out[used++] = '.';
         for (place = 100000; units; place /= 10)
         {
            if (cap - used < 2)
               goto too_large;
            out[used++] = '0' + units / place;
            units %= place;
         }
      }
      out[used] = 0;
      if (!editor_qr_valid(0, out + start, page))
         return 0;
      for (j = 1; j < ARRAY_SIZE(editor_qr_fields); j++)
      {
         const char *value = editor_desc(i, editor_qr_fields[j]);
         size_t size;
         if (!*value || (j == 22 && !editor_switches_page(desc)))
            continue;
         size = strlen(value);
         if (j == 1 && strncmp(value, "@shape/", 7))
         {
            *error = OVERLAY_QR_RASTER;
            return 0;
         }
         if (!editor_qr_valid(j, value, page))
            return 0;
         if (page && j >= 16 && j <= 18)
         {
            value = *value == 't' || *value == '1' ? "1" : "0";
            size = 1;
         }
         if (size + 3 >= cap - used)
            goto too_large;
         if (j == 1)
            visible++;
         out[used++] = '\t';
         out[used++] = 'A' + j;
         memcpy(out + used, value, size);
         used += size;
      }
      if (cap - used < 2)
         goto too_large;
      out[used++] = '\n';
   }
   out[used] = 0;
   if (!visible)
      return 0;
   *error = OVERLAY_QR_OK;
   return used;
too_large:
   *error = OVERLAY_QR_TOO_LARGE;
   return 0;
}

size_t overlay_editor_qr_write(char *out, size_t cap, unsigned index,
      const bool *marked, enum overlay_qr_error *error)
{
   return editor_qr_write(out, cap, index, marked, false, error);
}

size_t overlay_editor_qr_write_page(char *out, size_t cap, enum overlay_qr_error *error)
{
   return editor_qr_write(out, cap, 0, NULL, true, error);
}

/* One aligned slot per row and per field. Reserve tail space for the
 * variable-length key in overlay_editor_change. Values point into the
 * private payload following the slots and live until confirmation. */
union editor_qr_slot
{
   struct editor_clip_control control;
   struct overlay_editor_change change;
   char storage[sizeof(struct overlay_editor_change) + sizeof("_range_mod_exclusive")];
};

struct editor_clip_control *overlay_editor_qr_read(const char *payload)
{
   struct editor_clip_control *head = NULL, **tail = &head;
   union editor_qr_slot *slots, *slot;
   unsigned rows = 0, fields = 0, visible = 0;
   size_t len, header = 0;
   char *text, *page = NULL;
   if (!payload)
      return NULL;
   if (!strncmp(payload, EDITOR_QR_PAGE_TAG, sizeof(EDITOR_QR_PAGE_TAG)-1))
   {
      const char *end = strchr(payload, '\n');
      if (!end || end - payload > 2953)
         return NULL;
      header = end + 1 - payload - (sizeof(EDITOR_QR_PAGE_TAG)-1);
   }
   else if (strncmp(payload, EDITOR_QR_TAG, sizeof(EDITOR_QR_TAG)-1))
      return NULL;
   payload += sizeof(EDITOR_QR_TAG)-1;
   /* Every newline terminates a descriptor and each tab adds one field. */
   for (len = header; payload[len]; len++)
   {
      if (len >= 2953 - (sizeof(EDITOR_QR_TAG)-1))
         return NULL;
      if (payload[len] == '\n')
         rows++;
      else if (payload[len] == '\t')
         fields++;
   }
   if (!rows || rows > (header ? EDITOR_QR_PAGE_MAX : EDITOR_QR_MAX) || payload[len-1] != '\n'
         || fields > rows * (ARRAY_SIZE(editor_qr_fields) - 1))
      return NULL;
   slot = slots = (union editor_qr_slot*)malloc(
         (2 * rows + fields) * sizeof(*slots) + len + 1);
   if (!slots)
      return NULL;
   text = (char*)(slots + 2 * rows + fields);
   memcpy(text, payload, len + 1);
   if (header)
   {
      unsigned i;
      page = text;
      for (i = 0; i < ARRAY_SIZE(editor_qr_page_keys); i++)
      {
         char *end = strpbrk(text, "|\n");
         if (!end || (*end == '\n') != (i + 1 == ARRAY_SIZE(editor_qr_page_keys)))
            goto fail;
         *end = 0;
         if (!editor_qr_page_value(i, text))
            goto fail;
         text = end + 1;
      }
   }
   while (*text)
   {
      char *end = strchr(text, '\n'), *field = text;
      unsigned id = 0;
      struct editor_clip_control *c;
      if (!end)
         goto fail;
      *end = 0;
      text = end + 1;
      c = &slot++->control;
      memset(c, 0, sizeof(*c));
      *tail = c;
      tail = &c->next;
      for (;;)
      {
         struct overlay_editor_change *f;
         const char *key = editor_qr_fields[id];
         size_t key_size = strlen(key) + 1;
         size_t offset = offsetof(struct overlay_editor_change, key);
         char *next = strchr(field, '\t');
         if (next)
            *next++ = 0;
         if (!editor_qr_valid(id, field, page != NULL)
               || (id == 22 && !editor_switches_page(editor_clip_field(c, ""))))
            goto fail;
         if (id == 1)
            visible++;
         if (key_size > sizeof(*slot) - offset)
            goto fail;
         f = &slot->change;
         memcpy((char*)slot++ + offset, key, key_size);
         f->value = field;
         f->next = c->fields;
         c->fields = f;
         if (!next)
            break;
         if (*next <= (int)('A' + id) || *next >= (int)('A' + ARRAY_SIZE(editor_qr_fields)))
            goto fail;
         id = *next - 'A';
         field = next + 1;
      }
   }
   if (visible)
   {
      head->page_header = page;
      return head;
   }
fail:
   free(slots);
   return NULL;
}

unsigned overlay_editor_qr_page(const struct editor_clip_control *selection,
      unsigned first, overlay_qr_binding_t *rows, unsigned limit)
{
   unsigned count = 0;
   for (; selection; selection = selection->next, count++)
      if (count >= first && count - first < limit)
      {
         const char *desc = editor_clip_field(selection, "");
         size_t len = strcspn(desc, ",");
         const char *led = editor_clip_field(selection, "_led");
         const char *target = editor_clip_field(selection, "_next_target");
         char *row = rows[count - first];
         if (*led)
         {
            unsigned number = (unsigned)strtoul(led, NULL, 10);
            if (len == 3 && !memcmp(desc, "nul", 3))
               snprintf(row, sizeof(*rows), "LED %u", number);
            else
               snprintf(row, sizeof(*rows), "%.*s + LED %u", (int)len, desc, number);
         }
         else
         {
            memcpy(row, desc, len);
            row[len] = 0;
         }
         if (*target)
         {
            strlcat(row, " -> ", sizeof(*rows));
            strlcat(row, target, sizeof(*rows));
         }
      }
   return count;
}

const char *overlay_editor_qr_page_name(const struct editor_clip_control *selection)
{
   return selection ? selection->page_header : NULL;
}

const char *overlay_editor_qr_missing_target(const struct editor_clip_control *selection)
{
   const char *page = overlay_editor_qr_page_name(selection);
   for (; selection; selection = selection->next)
   {
      const char *target = editor_clip_field(selection, "_next_target");
      if (!*target || (page && !strcmp(page, target)))
         continue;
      if (!editor_doc || editor_saving || !editor_has_page(target))
         return target;
   }
   return NULL;
}

/* Append without translating, regrouping or clamping off-screen controls.
 * Publish the new page count last so a failed edit leaves the old page active. */
static bool editor_qr_append_page(const struct editor_clip_control *selection,
      unsigned *index)
{
   const char *source = selection->page_header;
   const char *value = source;
   char name[64], key[96], number[16];
   unsigned i, n = 0, serial = editor_pages;
   if (editor_pages >= 65535 || editor_gesture)
      return false;
   strlcpy(name, source, sizeof(name));
   if (!*name || editor_has_page(name))
   {
      const char *orientation = strstr(source, "portrait") ? "portrait" : "landscape";
      do
         snprintf(name, sizeof(name), "%s-qr-%u", orientation, ++serial);
      while (editor_has_page(name));
   }
   editor_start_change();
   for (i = 0; i < ARRAY_SIZE(editor_qr_page_keys); i++)
   {
      snprintf(key, sizeof(key), "overlay%u%s", editor_pages, editor_qr_page_keys[i]);
      if ((!i || *value) && !editor_set(key, i ? value : name))
         return false;
      value += strlen(value) + 1;
   }
   snprintf(key, sizeof(key), "overlay%u_normalized", editor_pages);
   if (!editor_set(key, "true"))
      return false;
   for (; selection; selection = selection->next, n++)
   {
      const struct overlay_editor_change *f;
      for (f = selection->fields; f; f = f->next)
      {
         const char *v = f->value;
         if ((!strcmp(f->key, "_range_mod_exclusive") || !strcmp(f->key, "_exclusive")
                  || !strcmp(f->key, "_movable")) && !v[1])
            v = *v == '1' ? "true" : "false";
         if (!strcmp(f->key, "_next_target") && !strcmp(v, source))
            v = name;
         snprintf(key, sizeof(key), "overlay%u_desc%u%s", editor_pages, n, f->key);
         if (!editor_set(key, v))
            return false;
      }
   }
   snprintf(key, sizeof(key), "overlay%u_descs", editor_pages);
   snprintf(number, sizeof(number), "%u", n);
   if (!editor_set(key, number))
      return false;
   snprintf(number, sizeof(number), "%u", editor_pages + 1);
   if (!editor_set("overlays", number))
      return false;
   editor_return_page = editor_page;
   editor_page = editor_pages++;
   if (index)
      *index = 0;
   return true;
}

void overlay_editor_qr_free(struct editor_clip_control *selection)
{
   free(selection);
}

bool overlay_editor_qr_insert(struct editor_clip_control *selection,
      float x, float y, unsigned *index)
{
   if (!selection || !editor_doc || editor_saving || overlay_editor_qr_missing_target(selection))
      return false;
   if (selection->page_header)
      return editor_qr_append_page(selection, index);
   return editor_insert_clip(selection, x, y, index);
}
