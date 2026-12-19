/* Compile the real dispatch, cache and completion paths with no network. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PATH_MAX_LENGTH 1024
#define DIR_MAX_LENGTH 512
#define PATH_DEFAULT_SLASH_C() '/'
#define path_get_extension(s) (strrchr(s, '.') + 1)
#define path_basename(s) (strrchr(s, '/') + 1)
#define string_is_equal_noncase(a,b) (!strcasecmp(a,b))
#define string_is_equal(a,b) (!strcmp(a,b))
#define image_texture_get_type(s) (s)
#define image_type_is_movie(s) true
#define menu_driver_media_can_open(s) true
#define menu_paste_viewer_active() false
#define menu_load_content_row(i) ((i) == 7)
#define menu_http_directory_page() NULL
#define MENU_LIST_GET_SELECTION(a,b) NULL
#define net_http_url_join(...) (-1)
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

typedef int retro_task_t;
typedef struct { int status; } http_transfer_data_t;
struct item_file { const char *path, *label; };
typedef struct { size_t size; struct item_file *list; } file_list_t;
struct driver { int (*environ_cb)(int, void *, void *); };
struct menu_state { struct driver *driver_ctx; void *userdata; };
static struct { struct { const char *directory_cache; } paths; } settings = {{"cache"}};
#define config_get_ptr() (&settings)
static retro_task_t task_id, *menu_content_download;
static size_t menu_content_download_row;
static bool menu_content_download_viewer;
static unsigned synchronous, queued, opened;
static void *pending;
static void (*finish)(retro_task_t *, void *, void *, const char *);

static int open_now(int type, void *url, void *user)
{
   synchronous++;
   return 0;
}
static struct driver driver = {open_now};
static struct menu_state menu_driver_state = {&driver, NULL};

static bool menu_driver_media_open(const char *file)
{
   assert(!strncmp(file, "cache/", 6));
   assert(!strcasecmp(path_get_extension(file), "mov"));
   opened++;
   return true;
}

static void *task_push_http_download_file(const char *url, const char *file,
      bool mute, const char *name,
      void (*cb)(retro_task_t *, void *, void *, const char *), void *user)
{
   assert(!strcasecmp(name, "2vuy.mov"));
   queued++;
   finish = cb;
   pending = user;
   return &task_id;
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
   menu_content_download = NULL;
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
   menu_request_content_url("https://example.org/movie.mp4", false, 7);
   assert(synchronous == 1 && queued == 3);
   menu_http_movie_free(menu_cached_movie);
   puts("PASS: MOV paste defers opening, reuses cache and ignores stale completion");
   return 0;
}
