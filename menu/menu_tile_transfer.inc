/* A file belongs to the current selection, the clipboard or one queued
 * transfer. Never keep pointers into a replaceable browser listing. */
struct menu_tile_pick
{
   struct menu_tile_pick *next;
   char *path;
   const char *name;
#ifdef MENU_TILES_NATIVE_MOVE
   struct retro_vfs_file_identity identity;
   bool identified;
#endif
   bool completed;
};

struct menu_tile_set
{
   struct menu_tile_pick *first;
   unsigned count;
};

static struct menu_tile_set tiles_marks, tiles_clipboard, tiles_single_drop;
static char tiles_drop_dir[PATH_MAX_LENGTH];
static size_t tiles_drop_index;
static bool tiles_file_cut, tiles_transfer_busy, tiles_transfer_detached;

static void menu_tiles_clear_set(struct menu_tile_set *set)
{
   while (set->first)
   {
      struct menu_tile_pick *item = set->first;
      set->first = item->next;
      free(item);
   }
   set->count = 0;
}

static void menu_tiles_clear_clipboard(void)
{
   /* A task that outlives the menu must not restore its clipboard. */
   tiles_transfer_detached = tiles_transfer_busy;
   menu_tiles_clear_set(&tiles_clipboard);
}

static void menu_tiles_clear_marks(void)
{
   if (tiles_marks.count)
   {
      menu_tiles_clear_set(&tiles_marks);
      tiles_dirty = true;
   }
   menu_tiles_clear_set(&tiles_single_drop);
}

static struct menu_tile_pick *menu_tiles_pick(const char *dir, const char *name,
      bool may_move)
{
   struct menu_tile_pick *item;
   size_t length = strlen(dir) + strlen(name) + 2;
   if (length > PATH_MAX_LENGTH)
      return NULL;
   item = (struct menu_tile_pick*)calloc(1, sizeof(*item) + length);
   if (!item)
      return NULL;
   item->path = (char*)(item + 1);
   if (fill_pathname_join(item->path, dir, name, length) >= length)
   {
      free(item);
      return NULL;
   }
   item->name = path_basename_nocompression(item->path);
#ifdef MENU_TILES_NATIVE_MOVE
   if (may_move)
      item->identified = filestream_stat_identity(item->path, &item->identity) == 1;
#else
   (void)may_move;
#endif
   return item;
}

static struct menu_tile_pick **menu_tiles_mark(const char *name)
{
   struct menu_tile_pick **link = &tiles_marks.first;
   while (*link && !string_is_equal((*link)->name, name))
      link = &(*link)->next;
   return link;
}

#ifdef MENU_TILES_NATIVE_MOVE
static bool menu_tiles_can_move(const struct menu_tile_set *set)
{
   const struct menu_tile_pick *item;
   for (item = set->first; item; item = item->next)
      if (!item->identified)
         return false;
   return true;
}
#endif

static void menu_tiles_path_message(enum msg_hash_enums id);

struct menu_tile_transfer
{
   struct retro_vfs_copy_handle *copy;
   struct menu_tile_set files;
   struct menu_tile_pick *current;
   unsigned processed, succeeded;
   bool drop;
   char directory[PATH_MAX_LENGTH];
   enum msg_hash_enums result;
   bool move;
   char destination[PATH_MAX_LENGTH];
#ifdef MENU_TILES_NATIVE_MOVE
   size_t staging_dir_len;
   char staging[PATH_MAX_LENGTH];
#endif
};

#ifdef MENU_TILES_NATIVE_MOVE
/* filestream_rename() can replace a destination. Neither a move nor
 * publication of a completed copy may do so, even after a race. */
static bool menu_tiles_rename_new(const char *src, const char *dst)
{
#ifdef _WIN32
   wchar_t *from = utf8_to_utf16_string_alloc(src);
   wchar_t *to = utf8_to_utf16_string_alloc(dst);
   bool moved = from && to && _wrename(from, to) == 0;
   free(from);
   free(to);
   return moved;
#else
   return renameat2(AT_FDCWD, src, AT_FDCWD, dst, RENAME_NOREPLACE) == 0;
#endif
}
#endif

static void menu_tiles_transfer_step(retro_task_t *task)
{
   struct menu_tile_transfer *job = (struct menu_tile_transfer*)task->state;
   struct menu_tile_pick *item = job->current;
   int64_t done = 0, total = 0;
   int status;
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      goto finish;
   if (!job->copy)
   {
      int flags = path_stat(item->path);
      const char *output = job->destination;
      job->result = MSG_TILES_TRANSFER_FAILED;
      if (fill_pathname_join(job->destination, job->directory, item->name,
               sizeof(job->destination)) >= sizeof(job->destination) ||
            !(flags & RETRO_VFS_STAT_IS_VALID) ||
            (flags & (RETRO_VFS_STAT_IS_DIRECTORY | RETRO_VFS_STAT_IS_CHARACTER_SPECIAL)))
         goto finish;
      if (path_stat(output) & RETRO_VFS_STAT_IS_VALID)
      {
         job->result = MSG_TILES_FILE_EXISTS;
         goto finish;
      }
#ifdef MENU_TILES_NATIVE_MOVE
      if (job->move)
      {
         struct retro_vfs_file_identity current;
         /* A cut may outlive the listing. Do not move a replacement. */
         if (item->identified && filestream_stat_identity(item->path, &current) == 1 &&
               current.dev == item->identity.dev &&
               !memcmp(current.id, item->identity.id, sizeof(current.id)) &&
               menu_tiles_rename_new(item->path, output))
            job->result = MSG_TILES_FILE_MOVED;
         goto finish;
      }
      /* Own a fresh directory before creating a partial file. Never
       * reuse or clean up another operation's staging directory. */
      if (!filestream_atomic_temp_name(job->staging, sizeof(job->staging), output)
            || strlen(job->staging) + sizeof("/data") > sizeof(job->staging)
            || retro_vfs_mkdir_impl(job->staging) != 0)
         goto finish;
      job->staging_dir_len = strlen(job->staging);
      strlcat(job->staging, "/data", sizeof(job->staging));
      output = job->staging;
#endif
      job->copy = filestream_copy_begin(item->path, output, 0);
      if (!job->copy)
         goto finish;
   }
   status = filestream_copy_step(job->copy, 256 * 1024, &done, &total);
   if (status == RETRO_VFS_COPY_RUNNING)
   {
      if (total > 0)
         task_set_progress(task, (int8_t)(100.0 * (job->processed +
               (double)done / total) / job->files.count));
      return;
   }
   if (filestream_copy_close(job->copy) == 0 && status == RETRO_VFS_COPY_DONE)
   {
#ifdef MENU_TILES_NATIVE_MOVE
      if (!menu_tiles_rename_new(job->staging, job->destination))
         filestream_delete(job->staging);
      else
#endif
         job->result = MSG_TILES_FILE_COPIED;
   }
   job->copy = NULL;

finish:
   if (job->copy)
      filestream_copy_close(job->copy);
#ifdef MENU_TILES_NATIVE_MOVE
   if (job->staging_dir_len)
   {
      job->staging[job->staging_dir_len] = 0;
      path_rmdir(job->staging);
      job->staging_dir_len = 0;
   }
#endif
   if (job->result == MSG_TILES_FILE_COPIED || job->result == MSG_TILES_FILE_MOVED)
   {
      item->completed = true;
      job->succeeded++;
   }
   /* Yield between files, including fast renames and conflicts. */
   job->processed++;
   if (item->next && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      job->current = item->next;
      job->result = MSG_TILES_TRANSFER_FAILED;
      task_set_progress(task, (int8_t)(100.0 * job->processed / job->files.count));
      return;
   }
   /* The callback reports the result, including name conflicts. */
   task_set_flags(task, RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_FINISHED, true);
}

static bool menu_tiles_in_directory(const char *file, const char *dir)
{
   size_t len = path_basename_nocompression(file) - file;
   size_t n = strlen(dir);
   while (len && PATH_CHAR_IS_SLASH(file[len-1]))
      len--;
   while (n && PATH_CHAR_IS_SLASH(dir[n-1]))
      n--;
   return n == len && !memcmp(file, dir, len);
}

static void menu_tiles_forget_moved(const char *path)
{
   struct menu_tile_pick **link = &tiles_clipboard.first;
   while (*link && !string_is_equal((*link)->path, path))
      link = &(*link)->next;
   if (*link)
   {
      struct menu_tile_pick *item = *link;
      *link = item->next;
      free(item);
      tiles_clipboard.count--;
   }
}

static void menu_tiles_transfer_done(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   struct menu_tile_transfer *job = (struct menu_tile_transfer*)task->state;
   menu_rows_t *list;
   const char *path;
   bool cancelled = (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) != 0;
   bool partial = job->succeeded < job->files.count;
   bool browsing, in_source;
   struct menu_tile_set *keep = job->drop ? &tiles_marks : &tiles_clipboard;
   struct menu_tile_pick **tail = &keep->first;
   (void)data;
   (void)userdata;
   (void)error;
   tiles_transfer_busy = false;
   if (tiles_transfer_detached)
      return;
   browsing = menu_tiles_context(&list, &path);
   in_source = browsing && menu_tiles_in_directory(job->files.first->path, path);
   if (job->succeeded && browsing &&
         (string_is_equal(path, job->directory) || (job->move && in_source)))
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH |
            MENU_ST_FLAG_PREVENT_POPULATE;
   if (job->files.count > 1)
   {
      char msg[128];
      snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_TILES_BATCH_RESULT),
            job->succeeded, job->files.count);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, partial
            ? MESSAGE_QUEUE_CATEGORY_ERROR : MESSAGE_QUEUE_CATEGORY_INFO);
   }
   else if (!cancelled)
      menu_tiles_path_message(job->result);

   /* Keep failed items for a retry. A complete copy stays on the
    * clipboard for another paste. A drop uses its own selection. */
   while (job->files.first)
   {
      struct menu_tile_pick *item = job->files.first;
      bool retain = job->drop
            ? (!item->completed && tiles.grid && in_source && job->files.count > 1)
            : (!item->completed || (!job->move && !partial));
      job->files.first = item->next;
      if (job->move && item->completed && job->drop)
         menu_tiles_forget_moved(item->path);
      if (!retain)
      {
         free(item);
         continue;
      }
      item->completed = false;
      item->next = NULL;
      *tail = item;
      tail = &item->next;
      keep->count++;
   }
   if (job->drop && keep->count)
      tiles_dirty = true;
}

static void menu_tiles_transfer_free(retro_task_t *task)
{
   struct menu_tile_transfer *job = (struct menu_tile_transfer*)task->state;
   menu_tiles_clear_set(&job->files);
   free(job);
}

/* The parent row contains a translated label. Resolve it from the
 * listing path for both clipboard actions and pointer drops. */
static bool menu_tiles_folder_target(char *out, size_t size, const char *dir,
      unsigned type, const char *name)
{
   if (type == FILE_TYPE_PARENT_DIRECTORY)
      return strlen(dir) < size && fill_pathname_parent_dir(out, dir, size) &&
            path_is_absolute(out) && !string_is_equal(out, dir);
   return type == FILE_TYPE_DIRECTORY && name && *name &&
         fill_pathname_join(out, dir, name, size) < size;
}

static bool menu_tiles_transfer_action(enum msg_hash_enums action, const char *dir)
{
   struct menu_tile_transfer *job;
   retro_task_t *task;
   bool drop = action == MSG_TILES_COPY_TO || action == MSG_TILES_MOVE_TO;
   struct menu_tile_set *set = &tiles_clipboard;
   bool into = action == MSG_TILES_PASTE_INTO || action == MSG_TILES_MOVE_INTO;
   if (action == MSG_TILES_CLEAR_CLIPBOARD)
   {
      if (!tiles_transfer_busy)
      {
         menu_tiles_clear_clipboard();
         tiles_file_cut = false;
         tiles_dirty = true;
      }
      return true;
   }
   if (action == MSG_TILES_CLEAR_SELECTION)
   {
      menu_tiles_clear_marks();
      return true;
   }
   if (!drop && !into && action != MSG_TILES_COPY_FILE && action != MSG_TILES_CUT_FILE &&
         action != MSG_TILES_COPY_SELECTED && action != MSG_TILES_CUT_SELECTED &&
         action != MSG_TILES_SELECT_FILES &&
         action != MSG_TILES_PASTE_FILE && action != MSG_TILES_MOVE_FILE)
      return false;
   if (tiles_transfer_busy || !path_is_absolute(dir) || strstr(dir, "://"))
      goto fail;
   if (action == MSG_TILES_SELECT_FILES)
   {
      struct menu_tile_pick **link = menu_tiles_mark(tiles_press_name);
      if (*link)
      {
         struct menu_tile_pick *item = *link;
         *link = item->next;
         free(item);
         tiles_marks.count--;
      }
      else
      {
         if (!(*link = menu_tiles_pick(dir, tiles_press_name, true)))
            goto fail;
         tiles_marks.count++;
      }
      tiles_dirty = true;
      return true;
   }
   if (action == MSG_TILES_COPY_FILE || action == MSG_TILES_CUT_FILE ||
         action == MSG_TILES_COPY_SELECTED || action == MSG_TILES_CUT_SELECTED)
   {
      bool cut = action == MSG_TILES_CUT_FILE || action == MSG_TILES_CUT_SELECTED;
      bool multiple = action == MSG_TILES_COPY_SELECTED || action == MSG_TILES_CUT_SELECTED;
      struct menu_tile_set picked = tiles_marks;
      if (!multiple)
      {
         picked.first = menu_tiles_pick(dir, tiles_press_name, cut);
         picked.count = 1;
      }
      if (!picked.first)
         goto fail;
#ifdef MENU_TILES_NATIVE_MOVE
      if (cut && !menu_tiles_can_move(&picked))
      {
         if (!multiple)
            menu_tiles_clear_set(&picked);
         goto fail;
      }
#endif
      menu_tiles_clear_set(&tiles_clipboard);
      tiles_clipboard = picked;
      tiles_file_cut = cut;
      if (multiple)
      {
         memset(&tiles_marks, 0, sizeof(tiles_marks));
         tiles_dirty = true;
      }
      menu_tiles_path_message(multiple
            ? (cut ? MSG_TILES_READY_MOVES : MSG_TILES_READY_COPIES)
            : (cut ? MSG_TILES_READY_MOVE : MSG_TILES_READY_COPY));
      return true;
   }
   if (drop)
   {
      dir = tiles_drop_dir;
      set = tiles_marks.count ? &tiles_marks : &tiles_single_drop;
   }
   else if (tiles_file_cut != (action == MSG_TILES_MOVE_FILE || action == MSG_TILES_MOVE_INTO))
      goto fail;
   if (!set->first || strlen(dir) >= PATH_MAX_LENGTH)
      goto fail;
   job = (struct menu_tile_transfer*)calloc(1, sizeof(*job));
   if (!job)
      goto fail;
   if (into)
   {
      if (!menu_tiles_folder_target(job->directory, sizeof(job->directory),
               dir, tiles_press_type, tiles_press_name))
      {
         free(job);
         goto fail;
      }
   }
   else
      strlcpy(job->directory, dir, sizeof(job->directory));
   if (!(task = task_init()))
   {
      free(job);
      goto fail;
   }
   job->files = *set;
   memset(set, 0, sizeof(*set));
   tiles_dirty = true;
   job->current = job->files.first;
   job->drop = drop;
   job->move = drop ? action == MSG_TILES_MOVE_TO : tiles_file_cut;
   job->result = MSG_TILES_TRANSFER_FAILED;
   task->state = job;
   task->handler = menu_tiles_transfer_step;
   task->callback = menu_tiles_transfer_done;
   task->cleanup = menu_tiles_transfer_free;
   task->title = strdup(msg_hash_to_str(action));
   tiles_transfer_detached = false;
   tiles_transfer_busy = true;
   task_queue_push(task);
   return true;

fail:
   menu_tiles_path_message(MSG_TILES_TRANSFER_FAILED);
   return true;
}
