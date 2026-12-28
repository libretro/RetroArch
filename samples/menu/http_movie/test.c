/* Compile the real dispatch, cache and completion paths with no network. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <formats/image.h>

#define PATH_MAX_LENGTH 1024
#define DIR_MAX_LENGTH 512
#define PATH_DEFAULT_SLASH_C() '/'
#define path_get_extension(s) (strrchr(s, '.') + 1)
#define path_basename(s) (strrchr(s, '/') + 1)
#define string_is_equal_noncase(a,b) (!strcasecmp(a,b))
#define string_is_equal(a,b) (!strcmp(a,b))
#define menu_driver_media_can_open(s) true
#define menu_paste_viewer_active() viewer_active
#define menu_media_music_supported(s) (!strcasecmp(path_get_extension(s), "mp3"))
#define path_is_valid(s) true
#define menu_content_target(row,label) false
#define menu_load_content_row(i) ((i) == 7)
#define path_is_empty(a) true
#define fill_pathname_basedir(...) abort()
#define path_is_directory(a) true
#define path_mkdir(a) false
#define retro_vfs_mkdir_impl(a) 0
#define filestream_delete(a) ((void)0)
#define cpu_features_get_time_usec() 42
#define fill_pathname_join(dst,parent,leaf,n) snprintf(dst,n,"%s/%s",parent,leaf)
#define msg_hash_to_str(x) "error"
#define runloop_msg_queue_push(...) abort()
#define task_push_http_transfer(...) (abort(), NULL)
#define MENU_ENVIRON_OPEN_HTTP_MOVIE 1
#define MENU_ENVIRON_OPEN_MUSIC 3
#define HAVE_NETWORKING

typedef int retro_task_t;
typedef struct { int status; char *data; size_t len; } http_transfer_data_t;
struct menu_row { const char *path, *label; unsigned type; };
typedef struct { size_t size; struct menu_row *list; } menu_rows_t;
struct driver { int (*environ_cb)(int, void *, void *); };
struct menu_state {
   struct driver *driver_ctx;
   void *userdata;
   size_t selection_ptr;
   struct { menu_rows_t *list; } entries;
};
typedef struct { struct { const char *directory_cache; } paths;
   struct { unsigned menu_file_browser_remote_video, video_hw_decode; } uints;
   struct { bool menu_thumbnail_preview_audio; } bools;
} settings_t;
static settings_t settings = {{"cache"}, {0}, {true}};
static settings_t *config_get_ptr(void) { return &settings; }
static retro_task_t task_id, *menu_content_download;
static size_t menu_content_download_row;
static bool menu_content_download_viewer;
static const char *expected = "mov";
static unsigned synchronous, queued, opened, music_opened;
static bool viewer_active;
static void *pending;
static void (*finish)(retro_task_t *, void *, void *, const char *);

static const char *stream_url = "https://example.org/a%20b.mp4?x=1";
static int stream_result;
#ifdef MENU_ASYNC_MOVIE
/* The test explicitly completes each worker to control ordering. */
#define MENU_ENVIRON_HAS_HTTP_MOVIE 2
#define VIDEO_HW_DECODE_OFF 0
typedef int retro_atomic_int_t;
#define retro_atomic_store_release_int(p,v) (*(p) = (v))
#define retro_atomic_load_acquire_int(p) (*(p))
static int menu_media_startup, menu_movie_loading;
static unsigned menu_media_launch_serial;
#define menu_driver_media_startup_token() menu_media_startup
typedef void sthread_t;
#define sthread_create(fn,data) (data)
#define sthread_join(thread) ((void)0)
typedef struct gfx_anim_preview { bool primed; } gfx_anim_preview_t;
#define gfx_anim_preview_open_viewer(...) calloc(1, sizeof(gfx_anim_preview_t))
#define gfx_anim_preview_prime_audio(p) ((p)->primed = true)
#define gfx_anim_preview_close(p) free(p)
static bool live;
struct gfx_anim_preview *menu_driver_take_http_preview(const char *url);
#endif
static int open_now(int type, void *url, void *user)
{
   if (type == MENU_ENVIRON_OPEN_MUSIC)
   {
      assert(!strncmp(url, "cache/", 6));
      music_opened++;
      return 0;
   }
#ifdef MENU_ASYNC_MOVIE
   if (type == MENU_ENVIRON_HAS_HTTP_MOVIE)
      return live ? 0 : -1;
   if (!live)
   {
      gfx_anim_preview_t *p = menu_driver_take_http_preview(url);
      assert(p && p->primed && !menu_driver_take_http_preview(url));
      free(p);
   }
#endif
   assert(type == MENU_ENVIRON_OPEN_HTTP_MOVIE);
   assert(!strcmp(url, stream_url));
   synchronous++;
   return stream_result;
}
static struct driver driver = {open_now};
static struct menu_state menu_driver_state = {&driver, NULL, 0, {NULL}};

static bool menu_driver_media_open(const char *file)
{
   assert(!strncmp(file, "cache/", 6));
   assert(!strcasecmp(path_get_extension(file), expected));
   opened++;
   return true;
}

static void *task_push_http_download_file(const char *url, const char *file,
      bool mute, const char *name,
      void (*cb)(retro_task_t *, void *, void *, const char *), void *user)
{
   assert(!strcasecmp(path_get_extension(name), expected));
   assert(!strcmp(path_basename(file), name));
   queued++;
   finish = cb;
   pending = user;
   return &task_id;
}

#define FILE_TYPE_MOVIE 1
typedef struct { bool http_movie; const char *url; } gfx_thumbnail_t;
#define FILE_TYPE_HTTP_DIRECTORY_PAGE 2
#define FILE_TYPE_PARENT_DIRECTORY 3
#define MENU_ENUM_LABEL_FAVORITES_STR "favorites"
#define menu_browser_archive_label(s) false
#define menu_state_get_ptr() (&menu_driver_state)
#define menu_input_dialog_get_display_kb() false
#define MENU_LIST_GET(a,b) (a)
static struct menu_row test_page = {"https://example.org/", "url", FILE_TYPE_HTTP_DIRECTORY_PAGE};
static menu_rows_t stack = {1, &test_page};
static struct menu_row movie = {"a b.mp4", "a%20b.mp4", FILE_TYPE_MOVIE};
static menu_rows_t browser = {1, &movie};
static bool browsing;
#define menu_http_directory_page() (browsing ? &test_page : NULL)
#define MENU_LIST_GET_SELECTION(a,b) (&browser)
#define net_http_url_join(dst,n,base,href) snprintf(dst,n,"%s%s",base,href)
#define gfx_thumbnail_has_file(t,path) (!strcmp((t)->url,path))

/* The mixer download: what the table does with the body it is given. */
#define AUDIO_MIXER_MAX_STREAMS 8
typedef struct
{
   void *buf;
   char *basename;
   size_t bufsize;
   unsigned slot_selection_idx;
   void *buf_owner;
   void (*buf_owner_free)(void *owner);
} audio_mixer_stream_params_t;
static retro_task_t *menu_mixer_downloads[AUDIO_MIXER_MAX_STREAMS];
static unsigned mixer_failures, mixer_loads;
static void *mixer_owned;
static void menu_mixer_load_failed(void) { mixer_failures++; }
static bool audio_driver_mixer_add_stream(audio_mixer_stream_params_t *params)
{
   /* A stream without an owner is copied whole. */
   assert(params->buf_owner && params->buf_owner == params->buf);
   assert(params->buf_owner_free && params->bufsize == 5);
   assert(!memcmp(params->buf, "music", 5));
   mixer_loads++;
   if (params->slot_selection_idx == 1)
   {
      params->buf_owner_free(params->buf_owner);
      return false;
   }
   mixer_owned = params->buf_owner;
   return true;
}

static void menu_mixer_downloaded(retro_task_t *task, void *data,
      void *userdata, const char *error);

/* The transfer frees what is still in the response, as its cleanup does. */
static void mixer_download(unsigned slot, bool current, int status, const char *error)
{
   retro_task_t task = 0;
   http_transfer_data_t response;
   audio_mixer_stream_params_t *params =
      (audio_mixer_stream_params_t*)calloc(1, sizeof(*params));
   assert(params);
   params->basename           = (char*)malloc(4);
   params->slot_selection_idx = slot;
   response.status            = status;
   response.len               = 5;
   response.data              = (char*)malloc(65536);
   assert(response.data);
   memcpy(response.data, "music", 5);
   menu_mixer_downloads[slot] = current ? &task : NULL;
   menu_mixer_downloaded(&task, &response, params, error);
   assert(!menu_mixer_downloads[slot]);
   free(response.data);
}

#include "movie.inc"

int main(void)
{
   const char *url = "https://samples.ffmpeg.org/mov/2vuy.mov";
   http_transfer_data_t response = {200};
   menu_request_content_url(url, false, 7);
   assert(!synchronous && !opened && queued == 1);
   assert(menu_content_download == &task_id);
   finish(&task_id, &response, pending, NULL);
   assert(opened == 1 && !menu_content_download);
   menu_request_content_url(url, false, 7);
   assert(!synchronous && opened == 2 && queued == 1);
   menu_request_content_url("https://example.org/2vuy.MOV?x=1#t=0", false, 7);
   assert(!synchronous && opened == 2 && queued == 2);
   settings.uints.menu_file_browser_remote_video = 1;
   assert(menu_http_movie_open(stream_url, "a b.mp4", 3, false) == 0);
#ifdef MENU_ASYNC_MOVIE
   menu_movie_poll(false);
   assert(!synchronous && menu_movie_loading == 1);
   menu_movie_cancel();
   assert(!menu_movie_loading);
   menu_request_content_url(stream_url, false, 7);
   menu_movie_poll(false);
   assert(!synchronous && menu_movie_jobs->next);
   menu_movie_worker(menu_movie_current);
   menu_movie_poll(false);
   assert(menu_movie_loading == menu_media_startup && (menu_media_startup & 1));
   menu_movie_worker(menu_movie_jobs);
   menu_movie_poll(false);
   assert(!menu_movie_jobs);
   live = true;
#endif
   assert(!menu_content_download && synchronous == 1 && queued == 2);
   menu_request_content_url(stream_url, false, 7);
   assert(synchronous == 2 && queued == 2);
   stream_result = -1;
   assert(menu_http_movie_open(stream_url, "a b.mp4", 3, false) == -1);
   assert(synchronous == 3 && queued == 2);
   settings.uints.menu_file_browser_remote_video = 0;
   synchronous = 0;
   finish(&task_id, &response, pending, NULL);
   assert(opened == 2);
   /* The HTTP directory shares the policy. A failed transfer must
    * never replace the last usable cached file. */
   assert(menu_http_movie_open("https://example.org/2vuy.mov",
            "2vuy.mov", 3, false) == 0);
   assert(!synchronous && opened == 2 && queued == 3);
   finish(&task_id, NULL, pending, "failed");
   assert(!menu_content_download && opened == 2);
   menu_request_content_url(url, false, 7);
   assert(opened == 3 && queued == 3);
   {
      static const char *movies[] = {
         "https://samples.ffmpeg.org/mov/Sample_V_mpeg2_A_mpeg1Layer2.mp4",
         "https://samples.ffmpeg.org/mov/resolution.mp4",
         "https://samples.ffmpeg.org/mov/aacaudio.mov",
         "https://samples.ffmpeg.org/MPEG-4/encoded.m4v",
         "https://samples.ffmpeg.org/Matroska/H264+EAC3.mkv",
         "https://samples.ffmpeg.org/ffmpeg-bugs/trac/ticket1555/res_silence_then_sound.webm",
         "https://samples.ffmpeg.org/ffmpeg-bugs/trac/ticket1430/Sam%20and%20Cocoa%20shaky%20original.webm",
         "https://samples.ffmpeg.org/avi/2-audio-streams.avi",
      };
      unsigned i;
      for (i = 0; i < sizeof(movies) / sizeof(movies[0]); i++)
      {
         expected = path_get_extension(movies[i]);
         menu_request_content_url(movies[i], false, 7);
         assert(!synchronous && queued == 4 + i && opened == 3 + i);
         assert(menu_content_download == &task_id);
         finish(&task_id, &response, pending, NULL);
         assert(opened == 4 + i && !menu_content_download);
      }
   }
   {
      /* The viewer plays music from the cached file, and only while open. */
      static const char *song = "https://example.org/song.mp3";
      unsigned was_queued = queued, was_opened = opened;
      expected = "mp3";
      viewer_active = true;
      menu_request_content_url(song, true, 0);
      assert(queued == was_queued + 1 && !music_opened);
      finish(&task_id, &response, pending, NULL);
      assert(music_opened == 1 && !menu_content_download);
      menu_request_content_url(song, true, 0);
      assert(music_opened == 2 && queued == was_queued + 1);
      menu_request_content_url("https://example.org/other.mp3", true, 0);
      assert(queued == was_queued + 2);
      viewer_active = false;
      finish(&task_id, &response, pending, NULL);
      assert(music_opened == 2 && opened == was_opened && !menu_content_download);
   }
   {
      gfx_thumbnail_t thumb = {true, "https://example.org/a%20b.mp4"};
      assert(!menu_driver_http_movie_selected(&thumb));
      assert(!menu_driver_http_movie_row(NULL));
      {
         menu_rows_t *rows;
         const char *path;
         menu_driver_state.entries.list = &stack;
         /* Remote listings start with a file, without a parent row. */
         assert(menu_tiles_context(&rows, &path));
         assert(rows == &browser && path == test_page.path);
         test_page.type = 0;
         assert(!menu_tiles_context(&rows, &path));
         test_page.type = FILE_TYPE_HTTP_DIRECTORY_PAGE;
      }
      browsing = true;
      assert(menu_driver_http_movie_row(NULL));
      assert(menu_driver_http_movie_row(thumb.url));
      assert(!menu_driver_http_movie_row("https://example.org/a b.mp4"));
      assert(menu_driver_http_movie_selected(&thumb));
      menu_driver_state.selection_ptr++;
      assert(!menu_driver_http_movie_selected(&thumb));
      menu_driver_state.selection_ptr = 0;
      test_page.path = "https://example.org/other/";
      assert(!menu_driver_http_movie_selected(&thumb));
   }
   /* Taken; refused by the mixer; replaced meanwhile; and failed. */
   mixer_download(0, true, 200, NULL);
   assert(mixer_loads == 1 && !mixer_failures && mixer_owned);
   free(mixer_owned);
   mixer_download(1, true, 200, NULL);
   assert(mixer_loads == 2 && mixer_failures == 1);
   mixer_download(2, false, 200, NULL);
   assert(mixer_loads == 2 && mixer_failures == 1);
   mixer_download(3, true, 404, NULL);
   mixer_download(4, true, 200, "failed");
   assert(mixer_loads == 2 && mixer_failures == 3);
   menu_http_movie_free(menu_cached_movie);
   puts("PASS: remote movie dispatch, streaming, cache reuse and stale completion");
   return 0;
}
