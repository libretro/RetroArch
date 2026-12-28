/* A screenshot takes the place of the last file of its name once it is
 * whole. The shipping tasks/task_screenshot.c, PNG or BMP encoder and file
 * streams, on a disk that is full after so many bytes (RLIMIT_FSIZE): what
 * is short may be told by a write or only by the close. */
#include <signal.h>
#include <stdio.h>
#include <sys/resource.h>

#include <streams/file_stream.h>
static int test_delete(const char *path);
#define filestream_delete test_delete
#include "../../../tasks/task_screenshot.c"
#undef filestream_delete

#define NAME "screenshot_write_test.png"
#define W 64
#define H 48

static unsigned failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
   printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* What the task reaches of the rest of RetroArch */
static settings_t settings_none;
static video_driver_state_t video_none;
static runloop_state_t runloop_none;
static unsigned files_changed;
settings_t *config_get_ptr(void) { return &settings_none; }
video_driver_state_t *video_state_get_ptr(void) { return &video_none; }
runloop_state_t *runloop_state_get_ptr(void) { return &runloop_none; }
uint32_t runloop_get_flags(void) { return 0; }
void runloop_savestate_files_changed(void) { files_changed++; }
void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category) { }
const char *msg_hash_to_str(enum msg_hash_enums msg) { return "message"; }
bool core_get_system_info(struct retro_system_info *info) { return false; }
const char *path_get(enum rarch_path_type type) { return NULL; }
bool path_is_empty(enum rarch_path_type type) { return true; }
void task_nbio_slice_open(nbio_budget_t *b) { }
void task_nbio_slice_close(nbio_budget_t *b) { }
/* one check a call, so that the encode is seen between its steps */
bool task_nbio_slice_within_budget(void *ud, size_t done, size_t todo)
{ return false; }
void video_driver_cached_frame(void) { }
bool video_driver_cached_frame_info(unsigned *dims, size_t *pitch,
      bool *has_cpu_pixels) { return false; }
bool video_driver_cached_frame_is_hw_render(void) { return false; }
void video_driver_cached_frame_read(void *ud, void (*cb)(void *ud,
         const void *data, unsigned dims, size_t pitch)) { }
bool video_driver_get_viewport_info(struct video_viewport *vp)
{ return false; }
bool video_driver_is_hw_context(void) { return false; }
bool video_driver_render_context_is_main_thread_only(void) { return false; }
bool video_thread_hw_allowed(void) { return false; }

/* tasks/task_save.c has the shipping one, of the same calls */
bool content_finish_tmp(const char *path, bool ok)
{
   return filestream_finish_atomic(path, ok) == 0;
}

static uint32_t frame[W * H];

/* Set, a delete of the last picture makes room for this many bytes */
static rlim_t room_after;
static void disk_room(rlim_t bytes);
static int test_delete(const char *path)
{
   int ret = filestream_delete(path);
   if (ret == 0 && room_after && !strcmp(path, NAME))
      disk_room(room_after);
   return ret;
}

static bool holds(const char *text)
{
   char     buf[16];
   FILE    *f = fopen(NAME, "rb");
   size_t len = f ? fread(buf, 1, sizeof(buf), f) : 0;
   if (f)
      fclose(f);
   return len == strlen(text) && !memcmp(buf, text, len);
}

static void last_picture(void)
{
   FILE *f = fopen(NAME, "wb");
   fputs("last", f);
   fclose(f);
}

static screenshot_task_state_t *shot(uint16_t flags)
{
   screenshot_task_state_t *state =
      (screenshot_task_state_t*)calloc(1, sizeof(*state));
   strlcpy(state->filename, NAME, sizeof(state->filename));
   state->flags             = flags;
   state->dims              = VIDEO_SCALE_PACK(W, H);
   state->out_dims          = state->dims;
   state->pixel_format_type = RETRO_PIXEL_FORMAT_XRGB8888;
   state->pitch             = -(int)(W * sizeof(uint32_t));
   state->frame             = frame + (H - 1) * W;
   return state;
}

static void disk_room(rlim_t bytes)
{
   struct rlimit limit;
   getrlimit(RLIMIT_FSIZE, &limit);
   limit.rlim_cur = bytes == RLIM_INFINITY ? limit.rlim_max : bytes;
   setrlimit(RLIMIT_FSIZE, &limit);
}

/* As a task, or at once; false when the file was not written */
static bool take(uint16_t flags, bool as_task, bool cancel)
{
   retro_task_t task;
   unsigned     i;
   bool         written;
   screenshot_task_state_t *state = shot(flags);

   if (!as_task)
      written = screenshot_dump_direct(state);
   else
   {
      memset(&task, 0, sizeof(task));
      task.state = state;
      for (i = 0; i < 10000 && !(task_get_flags(&task)
               & RETRO_TASK_FLG_FINISHED); i++)
      {
         task_screenshot_handler(&task);
         /* still encoding: the last picture is the one there is */
         if (i == 0 && !task_get_progress(&task))
         {
            CHECK(holds("last"));
            if (cancel)
               task_set_flags(&task, RETRO_TASK_FLG_CANCELLED, true);
         }
      }
      CHECK(i < 10000);
      written = (state->flags & SS_TASK_FLAG_WRITTEN) != 0;
   }
   CHECK(!strcmp(state->filename, NAME));
   CHECK(!path_is_valid(NAME ".tmp"));
   free(state);
   return written;
}

int main(void)
{
   static const uint16_t kinds[] = { 0, SS_TASK_FLAG_SAVESTATE };
   unsigned i, k, task;
   long     whole, room;
   char     long_name[PATH_MAX_LENGTH];
   screenshot_task_state_t *state;

   signal(SIGXFSZ, SIG_IGN);
   for (i = 0; i < W * H; i++)
      frame[i] = i * 2654435761u;

   for (k = 0; k < 2; k++)
      for (task = 0; task < 2; task++)
      {
         last_picture();
         CHECK(take(kinds[k], task != 0, false));
         CHECK(!holds("last") && !holds(""));
         whole = (long)path_get_size(NAME);
         CHECK(whole > 64);
         for (room = 0; room < whole; room += room < 64 ? 7 : whole / 7)
         {
            last_picture();
            disk_room((rlim_t)room);
            CHECK(!take(kinds[k], task != 0, false));
            disk_room(RLIM_INFINITY);
            /* a state's is of an older state, and goes */
            CHECK(kinds[k] ? !path_is_valid(NAME) : holds("last"));
         }
         /* room for one of them: the last one's goes to a state's */
         last_picture();
         disk_room(8);
         room_after = (rlim_t)whole;
         CHECK(take(kinds[k], task != 0, false) == (kinds[k] != 0));
         room_after = 0;
         disk_room(RLIM_INFINITY);
         CHECK(kinds[k] ? (long)path_get_size(NAME) == whole : holds("last"));
         last_picture();
         disk_room((rlim_t)whole);
         CHECK(take(kinds[k], task != 0, false));
         disk_room(RLIM_INFINITY);
         CHECK((long)path_get_size(NAME) == whole);
      }

#ifdef HAVE_RPNG
   last_picture();
   CHECK(!take(0, true, true));
   CHECK(holds("last"));
#endif

   /* a path with no room for the suffix is not written, nor changed */
   state = shot(0);
   memset(long_name, 'a', sizeof(long_name) - 1);
   long_name[sizeof(long_name) - 1] = '\0';
   strlcpy(state->filename, long_name, sizeof(state->filename));
   CHECK(!screenshot_dump_direct(state));
   CHECK(!strcmp(state->filename, long_name));
   free(state);

   remove(NAME);
   printf("%u checks, %u failed\n", checks, failures);
   return failures != 0;
}
