/* File operations use an internal clipboard. The worker borrows the
 * source until its main-thread callback releases the busy flag. */
static char tiles_file_source[PATH_MAX_LENGTH];
/* A drop must not replace a file previously picked for Paste. */
static char tiles_drop_source[PATH_MAX_LENGTH];
static char tiles_drop_dir[PATH_MAX_LENGTH];
static size_t tiles_drop_index;
static bool tiles_file_cut, tiles_transfer_busy;
#ifdef MENU_TILES_NATIVE_MOVE
static struct retro_vfs_file_identity tiles_cut_identity, tiles_drop_identity;
#endif

static void menu_tiles_path_message(enum msg_hash_enums id);

struct menu_tile_transfer
{
   struct retro_vfs_copy_handle *copy;
   const char *source;
   enum msg_hash_enums result;
   bool move;
   char destination[PATH_MAX_LENGTH];
#ifdef MENU_TILES_NATIVE_MOVE
   const struct retro_vfs_file_identity *identity;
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
   int64_t done = 0, total = 0;
   int status;
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      goto finish;
   if (!job->copy)
   {
      int flags = path_stat(job->source);
      const char *output = job->destination;
      if (!(flags & RETRO_VFS_STAT_IS_VALID) ||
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
         if (filestream_stat_identity(job->source, &current) == 1 &&
               current.dev == job->identity->dev &&
               !memcmp(current.id, job->identity->id, sizeof(current.id)) &&
               menu_tiles_rename_new(job->source, output))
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
      job->copy = filestream_copy_begin(job->source, output, 0);
      if (!job->copy)
         goto finish;
   }
   status = filestream_copy_step(job->copy, 256 * 1024, &done, &total);
   if (status == RETRO_VFS_COPY_RUNNING)
   {
      if (total > 0)
         task_set_progress(task, (int8_t)(100.0 * done / total));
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
   }
#endif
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

static void menu_tiles_transfer_done(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   struct menu_tile_transfer *job = (struct menu_tile_transfer*)task->state;
   file_list_t *list;
   const char *path;
   (void)data;
   (void)userdata;
   (void)error;
   tiles_transfer_busy = false;
   if ((job->result == MSG_TILES_FILE_COPIED || job->result == MSG_TILES_FILE_MOVED) &&
         menu_tiles_context(&list, &path) &&
         (menu_tiles_in_directory(job->destination, path) ||
          (job->move && menu_tiles_in_directory(job->source, path))))
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH |
            MENU_ST_FLAG_PREVENT_POPULATE;
   if (job->result == MSG_TILES_FILE_MOVED && string_is_equal(job->source, tiles_file_source))
      tiles_file_source[0] = 0;
   if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      menu_tiles_path_message(job->result);
}

static void menu_tiles_transfer_free(retro_task_t *task)
{
   free(task->state);
}

static bool menu_tiles_transfer_action(enum msg_hash_enums action, const char *dir)
{
   struct menu_tile_transfer *job;
   retro_task_t *task;
   bool drop = action == MSG_TILES_COPY_TO || action == MSG_TILES_MOVE_TO;
   const char *source = drop ? tiles_drop_source : tiles_file_source;
   if (!drop && action != MSG_TILES_COPY_FILE && action != MSG_TILES_CUT_FILE &&
         action != MSG_TILES_PASTE_FILE && action != MSG_TILES_MOVE_FILE)
      return false;
   if (tiles_transfer_busy || !path_is_absolute(dir) || strstr(dir, "://"))
      goto fail;
   if (action == MSG_TILES_COPY_FILE || action == MSG_TILES_CUT_FILE)
   {
      if (fill_pathname_join(tiles_file_source, dir, tiles_press_name,
               sizeof(tiles_file_source)) >= sizeof(tiles_file_source))
      {
         tiles_file_source[0] = 0;
         goto fail;
      }
      tiles_file_cut = action == MSG_TILES_CUT_FILE;
#ifdef MENU_TILES_NATIVE_MOVE
      if (tiles_file_cut &&
            filestream_stat_identity(tiles_file_source, &tiles_cut_identity) != 1)
      {
         tiles_file_source[0] = 0;
         goto fail;
      }
#endif
      menu_tiles_path_message(tiles_file_cut ? MSG_TILES_READY_MOVE : MSG_TILES_READY_COPY);
      return true;
   }
   if (drop)
      dir = tiles_drop_dir;
   else if (!*source || tiles_file_cut != (action == MSG_TILES_MOVE_FILE))
      goto fail;
   job = (struct menu_tile_transfer*)calloc(1, sizeof(*job));
   if (!job)
      goto fail;
   if (fill_pathname_join(job->destination, dir, path_basename_nocompression(source),
            sizeof(job->destination)) >= sizeof(job->destination) || !(task = task_init()))
   {
      free(job);
      goto fail;
   }
   job->source = source;
   job->move = drop ? action == MSG_TILES_MOVE_TO : tiles_file_cut;
#ifdef MENU_TILES_NATIVE_MOVE
   job->identity = drop ? &tiles_drop_identity : &tiles_cut_identity;
#endif
   job->result = MSG_TILES_TRANSFER_FAILED;
   task->state = job;
   task->handler = menu_tiles_transfer_step;
   task->callback = menu_tiles_transfer_done;
   task->cleanup = menu_tiles_transfer_free;
   task->title = strdup(msg_hash_to_str(action));
   tiles_transfer_busy = true;
   task_queue_push(task);
   return true;

fail:
   menu_tiles_path_message(MSG_TILES_TRANSFER_FAILED);
   return true;
}
