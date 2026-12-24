/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RAO1: one normalized descriptor per line followed by tab-separated
 * fields. The letter tags are stable wire IDs. Never read arbitrary
 * config keys, paths or directives from a scanned symbol. */
#define EDITOR_QR_TAG "RAO1\n"
#define EDITOR_QR_MAX 32
static const char *const editor_qr_fields[] = {
   "", "_overlay", "_group", "_visual_scale_x", "_visual_scale_y",
   "_reach_x", "_reach_y", "_reach_left", "_reach_right", "_reach_up",
   "_reach_down", "_anim_trigger", "_anim_ms", "_anim_scale", "_anim_opacity",
   "_range_mod", "_range_mod_exclusive", "_exclusive", "_movable",
   "_saturate_pct", "_led", "_alpha_mod", "_next_target"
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
      "dpad_area", "abxy_area", "analog_left", "analog_right",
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

/* A reassigned button may still have the previous binding's target. */
static bool editor_qr_switches_page(const char *desc)
{
   const char *p = desc;
   while (*p)
   {
      size_t n = strcspn(p, "|,");
      if (n == sizeof("overlay_next") - 1 && !memcmp(p, "overlay_next", n))
         return true;
      if (p[n] != '|')
         break;
      p += n + 1;
   }
   return false;
}

static bool editor_qr_valid(unsigned id, const char *s)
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
                  : !editor_qr_number(part, 1, i > 3))
               return false;
            p += n;
         }
         return true;
      }
      case 1:
      {
         uint32_t tile[32 * 32];
         return !strncmp(s, "@shape/", 7) && input_overlay_v2_render_tile(tile, s);
      }
      case 2:
         return strlen(s) <= 63 &&
               !s[strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")];
      case 22:
         /* The loader stores page names in a 64-byte buffer. */
         return strlen(s) <= 63 && !strchr(s, '\\');
      case 11:
         return !strcmp(s, "press") || !strcmp(s, "loop") || !strcmp(s, "off");
      case 12:
      case 20:
         return !s[strspn(s, "0123456789")]
               && editor_qr_number(s, id == 12 ? 60000 : MAX_LEDS, true);
      case 16:
      case 17:
      case 18:
         return !strcmp(s, "true") || !strcmp(s, "false");
      default:
         return editor_qr_number(s, id == 19 ? 100 : 16, id == 3 || id == 4);
   }
}

size_t overlay_editor_qr_write(char *out, size_t cap, unsigned index,
      const bool *marked, enum overlay_qr_error *error)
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
   memcpy(out, EDITOR_QR_TAG, used);
   for (i = 0; i < n; i++)
   {
      const char *desc, *type, *comma;
      float v[4];
      unsigned j;
      size_t start = used, len;
      if (marked ? !marked[i] : i != index)
         continue;
      desc = editor_desc(i, "");
      type = editor_component(desc, 3);
      comma = strchr(desc, ',');
      if (++count > EDITOR_QR_MAX)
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
         if (!(v[j] >= 0 && v[j] <= 1))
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
         out[used++] = units == 1000000 ? '1' : '0';
         if (!units || units == 1000000)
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
      if (!editor_qr_valid(0, out + start))
         return 0;
      for (j = 1; j < ARRAY_SIZE(editor_qr_fields); j++)
      {
         const char *value = editor_desc(i, editor_qr_fields[j]);
         size_t size;
         if (!*value || (j == 22 && !editor_qr_switches_page(desc)))
            continue;
         size = strlen(value);
         if (j == 1 && strncmp(value, "@shape/", 7))
         {
            *error = OVERLAY_QR_RASTER;
            return 0;
         }
         if (size + 3 >= cap - used)
            goto too_large;
         if (!editor_qr_valid(j, value))
            return 0;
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
   size_t len;
   char *text;
   if (!payload || strncmp(payload, EDITOR_QR_TAG, sizeof(EDITOR_QR_TAG)-1))
      return NULL;
   payload += sizeof(EDITOR_QR_TAG)-1;
   /* Every newline terminates a descriptor and each tab adds one field. */
   for (len = 0; payload[len]; len++)
   {
      if (len >= 2953 - (sizeof(EDITOR_QR_TAG)-1))
         return NULL;
      if (payload[len] == '\n')
         rows++;
      else if (payload[len] == '\t')
         fields++;
   }
   if (!rows || rows > EDITOR_QR_MAX || payload[len-1] != '\n'
         || fields > rows * (ARRAY_SIZE(editor_qr_fields) - 1))
      return NULL;
   slot = slots = (union editor_qr_slot*)malloc(
         (2 * rows + fields) * sizeof(*slots) + len + 1);
   if (!slots)
      return NULL;
   text = (char*)(slots + 2 * rows + fields);
   memcpy(text, payload, len + 1);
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
         if (!editor_qr_valid(id, field)
               || (id == 22 && !editor_qr_switches_page(editor_clip_field(c, ""))))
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
      return head;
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

const char *overlay_editor_qr_missing_target(const struct editor_clip_control *selection)
{
   for (; selection; selection = selection->next)
   {
      const char *target = editor_clip_field(selection, "_next_target");
      unsigned i;
      if (!*target)
         continue;
      for (i = 0; editor_doc && !editor_saving && i < editor_pages; i++)
      {
         char key[48];
         snprintf(key, sizeof(key), "overlay%u_name", i);
         if (!strcmp(target, editor_field(key)))
            break;
      }
      if (!editor_doc || editor_saving || i == editor_pages)
         return target;
   }
   return NULL;
}

void overlay_editor_qr_free(struct editor_clip_control *selection)
{
   free(selection);
}

bool overlay_editor_qr_insert(struct editor_clip_control *selection,
      float x, float y, unsigned *index)
{
   return !overlay_editor_qr_missing_target(selection)
         && editor_insert_clip(selection, x, y, index);
}
