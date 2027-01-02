/* SPDX-License-Identifier: GPL-3.0-or-later */
static bool editor_has_page(const char *name)
{
   unsigned i;
   for (i = 0; i < editor_pages; i++)
      if (!strcmp(name, overlay_editor_page_label(i)))
         return true;
   return false;
}

/* Return the exact page suffix, preserving custom manifest fields too. */
static const char *editor_page_suffix(const char *key, unsigned *index)
{
   char *end;
   unsigned long n;
   if (!key || strncmp(key, "overlay", 7) || key[7] < '0' || key[7] > '9')
      return NULL;
   n = strtoul(key + 7, &end, 10);
   if (*end != '_' || n >= 65535)
      return NULL;
   *index = (unsigned)n;
   return end;
}

static bool editor_page_target_suffix(const char *suffix)
{
   size_t digits;
   if (suffix && !strcmp(suffix, "_rotation_target"))
      return true;
   if (!suffix || strncmp(suffix, "_desc", 5))
      return false;
   digits = strspn(suffix + 5, "0123456789");
   return digits && !strcmp(suffix + 5 + digits, "_next_target");
}

bool overlay_editor_page_linked(void)
{
   const struct config_entry_list *entry;
   const char *name = overlay_editor_page_name();
   if (!*name)
      return false;
   for (entry = editor_doc->entries; entry; entry = entry->next)
   {
      unsigned page;
      const char *suffix = editor_page_suffix(entry->key, &page);
      if (suffix && page != editor_page && page < editor_pages &&
            editor_page_target_suffix(suffix) &&
            entry->value && !strcmp(entry->value, name))
         return true;
   }
   return false;
}

static bool editor_page_set(unsigned page, const char *suffix, const char *value)
{
   char key[128];
   int len = snprintf(key, sizeof(key), "overlay%u%s", page, suffix);
   if (len < 0 || (size_t)len >= sizeof(key))
      return false;
   return editor_set(key, value);
}

bool overlay_editor_rename_page(const char *name)
{
   const struct config_entry_list *entry;
   const char *old, *orientation;
   char qualified[64];
   unsigned i;
   bool first = true;
   if (!editor_doc || editor_saving || editor_gesture || !name || !*name ||
         strlen(name) >= sizeof(qualified) || strpbrk(name, "\t\r\n\"\\#") ||
         *name == ' ' || name[strlen(name) - 1] == ' ')
      return false;
   old = overlay_editor_page_name();
   /* Rotation looks for these markers in both names and targets. */
   orientation = strstr(old, "portrait") ? "portrait" :
         strstr(old, "landscape") ? "landscape" : NULL;
   if ((strstr(name, "portrait") && !strstr(old, "portrait")) ||
         (strstr(name, "landscape") && !strstr(old, "landscape")))
      return false;
   if (orientation && !strstr(name, orientation))
   {
      int n = snprintf(qualified, sizeof(qualified), "%s-%s", orientation, name);
      if (n < 0 || (size_t)n >= sizeof(qualified))
         return false;
      name = qualified;
   }
   if (!strcmp(old, name))
      return true;
   if (editor_has_page(name))
      return false;
   /* Only the first occurrence of a duplicate name receives links. */
   for (i = 0; i < editor_page; i++)
      if (!strcmp(old, overlay_editor_page_label(i)))
         first = false;

   editor_start_change();
   /* Keep the old name borrowed until all references have been rewritten. */
   if (first && *old)
      for (entry = editor_doc->entries; entry; entry = entry->next)
      {
         unsigned page;
         const char *suffix = editor_page_suffix(entry->key, &page);
         if (editor_page_target_suffix(suffix) && page < editor_pages &&
               entry->value && !strcmp(entry->value, old) &&
               !editor_set(entry->key, name))
            return false;
      }
   return editor_page_set(editor_page, "_name", name);
}

static const char *editor_rotation_override(unsigned page)
{
   char key[64];
   snprintf(key, sizeof(key), "overlay%u_rotation_target", page);
   return editor_field(key);
}

bool overlay_editor_has_rotation_override(void)
{
   return editor_doc && !editor_saving && *editor_rotation_override(editor_page);
}

bool overlay_editor_rotation_candidate(unsigned page)
{
   const char *source = overlay_editor_page_name();
   const char *target = overlay_editor_page_label(page);
   enum overlay_orientation from = input_overlay_name_orientation(source);
   enum overlay_orientation to = input_overlay_name_orientation(target);
   return from && to && from != to && strlen(source) < 64 && strlen(target) < 64;
}

static unsigned editor_named_page(const char *name)
{
   unsigned i;
   if (*name)
      for (i = 0; i < editor_pages; i++)
         if (!strcmp(name, overlay_editor_page_label(i)))
            return i;
   return editor_pages;
}

/* Release only the reverse edge of a reciprocal override. Ordinary
 * overlay_next buttons and unrelated one-way links remain intact. */
static bool editor_detach_rotation(unsigned page)
{
   unsigned old = editor_named_page(editor_rotation_override(page));
   if (old < editor_pages && old != page &&
         !strcmp(editor_rotation_override(old), overlay_editor_page_label(page)))
      return editor_page_set(old, "_rotation_target", NULL);
   return true;
}

bool overlay_editor_pair_rotation(unsigned page)
{
   const char *source, *target;
   if (!editor_doc || editor_saving || editor_gesture ||
         !overlay_editor_rotation_candidate(page))
      return false;
   source = overlay_editor_page_name();
   target = overlay_editor_page_label(page);
   if (editor_named_page(source) != editor_page || editor_named_page(target) != page)
      return false;
   if (!strcmp(editor_rotation_override(editor_page), target) &&
         !strcmp(editor_rotation_override(page), source))
      return true;
   editor_start_change();
   return editor_detach_rotation(editor_page) && editor_detach_rotation(page) &&
         editor_page_set(editor_page, "_rotation_target", target) &&
         editor_page_set(page, "_rotation_target", source);
}

bool overlay_editor_clear_rotation(void)
{
   if (editor_gesture || !overlay_editor_has_rotation_override())
      return false;
   editor_start_change();
   return editor_detach_rotation(editor_page) &&
         editor_page_set(editor_page, "_rotation_target", NULL);
}

/* Match runtime priority, including switches outside the visible canvas. */
static unsigned editor_rotation_target(void)
{
   const char *name = overlay_editor_page_name();
   const char *match = strstr(name, "landscape") ? "portrait" :
         strstr(name, "portrait") ? "landscape" : NULL;
   unsigned i, n = overlay_editor_count();
   unsigned explicit_page = editor_named_page(editor_rotation_override(editor_page));
   if (explicit_page < editor_pages && overlay_editor_rotation_candidate(explicit_page))
      return explicit_page;
   if (match)
      for (i = 0; i < n; i++)
      {
         const char *target = editor_desc(i, "_next_target");
         if (strstr(target, match) && editor_switches_page(editor_desc(i, "")))
            return editor_named_page(target);
      }
   return editor_pages;
}

unsigned overlay_editor_rotation_partner(void)
{
   unsigned source = editor_page, partner;
   if (!editor_doc || editor_saving || editor_gesture)
      return editor_pages;
   partner = editor_rotation_target();
   if (partner == editor_pages || partner == source)
      return editor_pages;
   editor_page = partner;
   if (editor_rotation_target() != source)
      partner = editor_pages;
   editor_page = source;
   return partner;
}

static void editor_copy_name(char *name, size_t size, const char *source)
{
   unsigned serial = 1;
   const char *base = *source && strlen(source) < 46 ? source :
         strstr(source, "portrait") ? "portrait" : "landscape";
   do
      snprintf(name, size, "%s-copy-%u", base, serial++);
   while (editor_has_page(name));
}

/* Fit the controls uniformly, bottom aligned in portrait and centred
 * horizontally in landscape. Preserve off-screen rotation switches. */
static bool editor_fit_controls(unsigned dest, bool portrait)
{
   float aspect = overlay_editor_aspect();
   float target = portrait ? 0.5625f : 1.7777778f;
   float sx = MIN(1.0f, aspect / target);
   float sy = MIN(1.0f, target / aspect);
   unsigned i, n = overlay_editor_count();
   if (!editor_page_set(dest, "_normalized", "true"))
      return false;
   for (i = 0; i < n; i++)
   {
      unsigned dims = editor_control_dims(i);
      float x, y, w, h;
      float scale_x = editor_scale(i, "_layout_scale_x") * sx;
      float scale_y = editor_scale(i, "_layout_scale_y") * sy;
      char key[64];
      if (!overlay_editor_bounds(i, false, &x, &y, &w, &h))
         return false;
      if (dims)
      {
         scale_x /= VIDEO_SCALE_W(dims);
         scale_y /= VIDEO_SCALE_H(dims);
      }
      if (x >= 0 && x <= 1 && y >= 0 && y <= 1)
      {
         x = 0.5f + (x - 0.5f) * sx;
         y = 1.0f + (y - 1.0f) * sy;
      }
      snprintf(key, sizeof(key), "overlay%u_desc%u_center_x", dest, i);
      if (!editor_set_number(key, x))
         return false;
      snprintf(key, sizeof(key), "overlay%u_desc%u_center_y", dest, i);
      if (!editor_set_number(key, y))
         return false;
      snprintf(key, sizeof(key), "overlay%u_desc%u_layout_scale_x", dest, i);
      if (!editor_set_number(key, scale_x))
         return false;
      snprintf(key, sizeof(key), "overlay%u_desc%u_layout_scale_y", dest, i);
      if (!editor_set_number(key, scale_y))
         return false;
   }
   return true;
}

enum editor_page_operation
{
   EDITOR_PAGE_REMOVE, EDITOR_PAGE_DUPLICATE, EDITOR_PAGE_PAIR, EDITOR_PAGE_FIT,
   EDITOR_PAGE_LANDSCAPE, EDITOR_PAGE_PORTRAIT
};

static bool editor_change_page_count(enum editor_page_operation op)
{
   bool append = op != EDITOR_PAGE_REMOVE;
   bool blank = op == EDITOR_PAGE_LANDSCAPE || op == EDITOR_PAGE_PORTRAIT;
   bool fit = op == EDITOR_PAGE_FIT, pair = op == EDITOR_PAGE_PAIR;
   bool portrait = op == EDITOR_PAGE_PORTRAIT;
   struct editor_page_state next = {0};
   const struct config_entry_list *entry;
   unsigned count = append ? editor_pages + 1 + pair : editor_pages - 1;
   unsigned partner = editor_pages;
   char name[64], other_name[64], number[16];
   const char *source, *other = NULL;
   if (!editor_doc || editor_saving || editor_gesture || !editor_pages ||
         (append ? count > 65535 : editor_pages == 1 || overlay_editor_page_linked()))
      return false;

   source = overlay_editor_page_name();
   if (pair)
   {
      partner = overlay_editor_rotation_partner();
      if (partner >= editor_pages)
         return false;
      other = overlay_editor_page_label(partner);
      editor_copy_name(other_name, sizeof(other_name), other);
   }
   if (fit)
   {
      if (!overlay_editor_count())
         return false;
      portrait = overlay_editor_aspect() >= 1.0f;
   }
   if (blank || fit)
   {
      unsigned serial = 1;
      const char *orientation = portrait ? "portrait" : "landscape";
      do
         snprintf(name, sizeof(name), "%s-page-%u", orientation, serial++);
      while (editor_has_page(name));
   }
   else if (append)
      editor_copy_name(name, sizeof(name), source);

   next.page = append ? editor_pages : MIN(editor_page, count - 1);
   next.active = true;
   if (editor_source_dims)
   {
      unsigned i;
      next.dims = (unsigned*)calloc(count, sizeof(unsigned));
      if (!next.dims)
         return false;
      next.count = count;
      for (i = 0; i < count; i++)
      {
         unsigned from = i;
         if (!append && i >= editor_page)
            from++;
         else if (i >= editor_pages)
         {
            if (blank || fit)
               break;
            from = i == editor_pages ? editor_page : partner;
         }
         if (from < editor_source_pages)
            next.dims[i] = editor_source_dims[from];
      }
   }
   if (!editor_page_original.active)
   {
      if (editor_source_dims && editor_source_pages)
      {
         size_t bytes = editor_source_pages * sizeof(unsigned);
         editor_page_original.dims = (unsigned*)malloc(bytes);
         if (!editor_page_original.dims)
         {
            free(next.dims);
            return false;
         }
         memcpy(editor_page_original.dims, editor_source_dims, bytes);
      }
      editor_page_original.count = editor_source_pages;
      editor_page_original.page = editor_page;
      editor_page_original.active = true;
   }

   editor_start_change();
   if (blank)
   {
      /* Orientation in the name supplies the default aspect ratio. */
      if (!editor_page_set(editor_pages, "_name", name) ||
            !editor_page_set(editor_pages, "_normalized", "true") ||
            !editor_page_set(editor_pages, "_descs", "0"))
         goto fail;
   }
   else if (append)
   {
      for (entry = editor_doc->entries; entry; entry = entry->next)
      {
         unsigned page;
         const char *suffix = editor_page_suffix(entry->key, &page);
         const char *value = entry->value;
         unsigned dest;
         if (!suffix || (page != editor_page && (!pair || page != partner))
               || !value || !strcmp(suffix, "_name"))
            continue;
         /* A single copy has no reciprocal partner of its own. */
         if (!pair && !strcmp(suffix, "_rotation_target"))
            continue;
         dest = editor_pages + (page != editor_page);
         if (fit)
         {
            if (!strcmp(suffix, "_overlay") || !strcmp(suffix, "_rect") ||
                  !strcmp(suffix, "_viewport") || !strcmp(suffix, "_aspect_ratio") ||
                  !strcmp(suffix, "_normalized"))
               continue;
            if (!strncmp(suffix, "_desc", 5))
            {
               const char *field = suffix + 5 + strspn(suffix + 5, "0123456789");
               if (!strcmp(field, "_normalized") || !strcmp(field, "_center_x") ||
                     !strcmp(field, "_center_y") || !strcmp(field, "_layout_scale_x") ||
                     !strcmp(field, "_layout_scale_y"))
                  continue;
            }
         }
         if (editor_page_target_suffix(suffix))
         {
            if (*source && !strcmp(value, source))
               value = name;
            else if (pair && !strcmp(value, other))
               value = other_name;
         }
         if (!editor_page_set(dest, suffix, value))
            goto fail;
      }
      /* A fitted second page is the only possible partner. Keep the
       * links and any required name qualification in the same undo step.
       * Never replace the pairing of a multi-page controller. */
      if (fit && editor_pages == 1)
      {
         enum overlay_orientation from = input_overlay_name_orientation(source);
         if (!from)
         {
            int len = snprintf(other_name, sizeof(other_name), "%s%s%s",
                  portrait ? "landscape" : "portrait", *source ? "-" : "", source);
            if (len >= 0 && (size_t)len < sizeof(other_name))
            {
               if (*source)
                  for (entry = editor_doc->entries; entry; entry = entry->next)
                  {
                     unsigned page;
                     const char *suffix = editor_page_suffix(entry->key, &page);
                     if (suffix && !page && editor_page_target_suffix(suffix) &&
                           entry->value && !strcmp(entry->value, source) &&
                           !editor_set(entry->key, other_name))
                        goto fail;
                  }
               if (!editor_page_set(0, "_name", other_name))
                  goto fail;
               source = other_name;
               from = input_overlay_name_orientation(source);
            }
         }
         if (strlen(source) < 64 && from == (portrait
                  ? OVERLAY_ORIENTATION_LANDSCAPE : OVERLAY_ORIENTATION_PORTRAIT))
            if (!editor_page_set(0, "_rotation_target", name) ||
                  !editor_page_set(editor_pages, "_rotation_target", source))
               goto fail;
      }
      if (!editor_page_set(editor_pages, "_name", name) ||
            (pair && !editor_page_set(editor_pages + 1, "_name", other_name)) ||
            (fit && !editor_fit_controls(editor_pages, portrait)))
         goto fail;
   }
   else
   {
      struct overlay_editor_change *field;
      /* Snapshot once before removing any keys. Borrow those stable values
       * while closing the gap, regardless of original CFG ordering. */
      for (entry = editor_doc->entries; entry; entry = entry->next)
      {
         unsigned page;
         if (editor_page_suffix(entry->key, &page) && page >= editor_page &&
               page < editor_pages && (!editor_remember(&editor_previous, entry->key)
                  || !editor_remember(&editor_original, entry->key)))
            goto fail;
      }
      for (field = editor_previous; field; field = field->next)
         config_unset(editor_doc, field->key);
      for (field = editor_previous; field; field = field->next)
      {
         unsigned page;
         const char *suffix = editor_page_suffix(field->key, &page);
         if (suffix && page > editor_page && !editor_page_set(page - 1, suffix, field->value))
            goto fail;
      }
   }
   snprintf(number, sizeof(number), "%u", count);
   if (!editor_set("overlays", number))
      goto fail;
   editor_page_swap(&next);
   editor_page_alt = next;
   editor_pages = count;
   return true;

fail:
   editor_clear_changes(&editor_previous, true);
   free(next.dims);
   return false;
}

bool overlay_editor_new_page(bool portrait)
{
   return editor_change_page_count(portrait ? EDITOR_PAGE_PORTRAIT : EDITOR_PAGE_LANDSCAPE);
}

bool overlay_editor_duplicate_page(void)
{
   return editor_change_page_count(EDITOR_PAGE_DUPLICATE);
}

bool overlay_editor_duplicate_pair(void)
{
   return editor_change_page_count(EDITOR_PAGE_PAIR);
}

bool overlay_editor_fit_page(void)
{
   return editor_change_page_count(EDITOR_PAGE_FIT);
}

bool overlay_editor_remove_page(void)
{
   return editor_change_page_count(EDITOR_PAGE_REMOVE);
}
