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
            !strncmp(suffix, "_desc", 5) && strstr(suffix, "_next_target") &&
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

static bool editor_change_page_count(bool duplicate)
{
   struct editor_page_state next = {0};
   const struct config_entry_list *entry;
   unsigned count = duplicate ? editor_pages + 1 : editor_pages - 1;
   char name[64], number[16];
   const char *source;
   if (!editor_doc || editor_saving || editor_gesture || !editor_pages ||
         (duplicate ? editor_pages >= 65535 : editor_pages == 1 || overlay_editor_page_linked()))
      return false;

   source = overlay_editor_page_name();
   if (duplicate)
   {
      unsigned serial = 1;
      const char *base = *source && strlen(source) < 46 ? source :
            strstr(source, "portrait") ? "portrait" : "landscape";
      do
         snprintf(name, sizeof(name), "%s-copy-%u", base, serial++);
      while (editor_has_page(name));
   }

   next.page = duplicate ? editor_pages : MIN(editor_page, count - 1);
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
         unsigned from = duplicate ? (i == editor_pages ? editor_page : i)
               : (i >= editor_page ? i + 1 : i);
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
   if (duplicate)
   {
      for (entry = editor_doc->entries; entry; entry = entry->next)
      {
         unsigned page;
         const char *suffix = editor_page_suffix(entry->key, &page);
         const char *value = entry->value;
         if (!suffix || page != editor_page || !value || !strcmp(suffix, "_name"))
            continue;
         if (*source && strstr(suffix, "_next_target") && !strcmp(value, source))
            value = name;
         if (!editor_page_set(editor_pages, suffix, value))
            goto fail;
      }
      if (!editor_page_set(editor_pages, "_name", name))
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

bool overlay_editor_duplicate_page(void)
{
   return editor_change_page_count(true);
}

bool overlay_editor_remove_page(void)
{
   return editor_change_page_count(false);
}
