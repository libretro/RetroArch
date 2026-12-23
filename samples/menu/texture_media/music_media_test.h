#ifdef MEDIA_TEST_MUSIC
#include "../../../gfx/gfx_music_player.h"
#include "../../../gfx/gfx_music_visualizer.h"
#include "../../../tasks/task_audio_mixer.h"

/* Optional sink for hosts whose real endpoint is held exclusively. The
 * decoder, mixer, observer, resampler and menu transport remain real. */
extern audio_driver_t audio_null;
static unsigned music_sink;
static void *music_sink_init(const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{ (void)device; (void)latency; *new_rate = rate; return &music_sink; }
static ssize_t music_sink_write(void *data, const void *pcm, size_t bytes)
{ (void)data; (void)pcm; return (ssize_t)bytes; }
static bool music_sink_alive(void *data) { (void)data; return true; }
static bool music_sink_start(void *data, bool shutdown)
{ (void)data; (void)shutdown; return true; }
static void music_sink_free(void *data) { (void)data; }
static void music_sink_nonblock(void *data, bool toggle) { (void)data; (void)toggle; }
static void media_music_silent_sink(void)
{
   audio_null.init = music_sink_init;
   audio_null.write = music_sink_write;
   audio_null.alive = audio_null.stop = audio_null.use_float = music_sink_alive;
   audio_null.start = music_sink_start;
   audio_null.free = music_sink_free;
   audio_null.set_nonblock_state = music_sink_nonblock;
}

static retro_atomic_int_t music_feeds, music_observers, music_frees, music_news, music_bad_owner;
static uint32_t music_hash;
static retro_atomic_int_t music_changes_value, music_dims_value, music_meshes, music_rasters;
#define MUSIC_CHANGES() ((unsigned)retro_atomic_load_acquire_int(&music_changes_value))
#define MUSIC_DIMS() ((unsigned)retro_atomic_load_acquire_int(&music_dims_value))
struct music_mesh_probe
{
   gfx_display_mesh_sink_t sink;
   void *sink_user;
   const gfx_display_mesh_stream_t *stream;
   unsigned dims;
};
static void music_record(uint32_t hash, unsigned dims)
{
   retro_atomic_store_release_int(&music_dims_value, (int)dims);
   if (hash != music_hash) retro_atomic_fetch_add_int(&music_changes_value, 1);
   music_hash = hash;
}
static unsigned music_probe_write(void *user, gfx_display_mesh_vertex_t *vertices)
{
   struct music_mesh_probe *probe = (struct music_mesh_probe*)user;
   unsigned count = probe->stream->write(probe->stream->user, vertices), i;
   uint32_t hash = 2166136261u;
   if (!vertices) return count;
   for (i = 0; i < count; i += 29)
   {
      uint32_t bits;
      memcpy(&bits, &vertices[i].x, sizeof(bits)); hash = (hash ^ bits) * 16777619u;
      memcpy(&bits, &vertices[i].y, sizeof(bits)); hash = (hash ^ bits) * 16777619u;
      memcpy(&bits, vertices[i].rgba, sizeof(bits)); hash = (hash ^ bits) * 16777619u;
   }
   music_record(hash, probe->dims);
   retro_atomic_fetch_add_int(&music_meshes, 1);
   return count;
}
static bool music_probe_sink(void *user, const gfx_display_mesh_stream_t *stream)
{
   struct music_mesh_probe *probe = (struct music_mesh_probe*)user;
   gfx_display_mesh_stream_t wrapped = *stream;
   probe->stream = stream;
   wrapped.write = music_probe_write; wrapped.user = probe;
   return probe->sink(probe->sink_user, &wrapped);
}
bool __real_gfx_music_visualizer_mesh(gfx_music_visualizer_t*, unsigned, int64_t,
      bool, gfx_display_mesh_sink_t, void*);
bool __wrap_gfx_music_visualizer_mesh(gfx_music_visualizer_t *v, unsigned dims,
      int64_t now, bool paused, gfx_display_mesh_sink_t sink, void *user)
{
   struct music_mesh_probe probe;
   probe.sink = sink; probe.sink_user = user; probe.stream = NULL; probe.dims = dims;
   return __real_gfx_music_visualizer_mesh(v, dims, now, paused, music_probe_sink, &probe);
}

struct music_spectrum_probe { gfx_music_spectrum_sink_t sink; void *user; };
static retro_atomic_int_t music_deforms, music_grid_writes, music_uploaded_rows;
static enum video_texture_update (*music_native_upload)(void*, uintptr_t, unsigned, const void*);
static enum video_texture_update music_probe_upload(void *data, uintptr_t texture, unsigned row, const void *pixels)
{
   enum video_texture_update result = music_native_upload(data, texture, row, pixels);
   if (result == VIDEO_TEXTURE_UPDATE_DONE) retro_atomic_fetch_add_int(&music_uploaded_rows, 1);
   return result;
}
static bool music_spectrum_probe_sink(void *user, const gfx_music_spectrum_t *frame)
{
   struct music_spectrum_probe *probe = (struct music_spectrum_probe*)user;
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *original = display->dispctx, wrapped = *original;
   bool result;
   /* This synchronous borrow and its callback run only on the render owner. */
   music_native_upload = original->music_upload_row;
   wrapped.music_upload_row = music_probe_upload; display->dispctx = &wrapped;
   result = probe->sink(probe->user, frame);
   display->dispctx = original;
   if (result)
   {
      uint32_t bits;
      memcpy(&bits, &frame->fraction, sizeof(bits));
      music_record((bits ^ (uint32_t)frame->head ^ (frame->lod ? 0x80000000u : 0)) * 16777619u, frame->dims);
      retro_atomic_fetch_add_int(&music_deforms, 1);
   }
   return result;
}
bool __real_gfx_music_visualizer_spectrum(gfx_music_visualizer_t*, unsigned, int64_t,
      bool, gfx_music_spectrum_sink_t, void*);
bool __wrap_gfx_music_visualizer_spectrum(gfx_music_visualizer_t *v, unsigned dims,
      int64_t now, bool paused, gfx_music_spectrum_sink_t sink, void *user)
{
   struct music_spectrum_probe probe;
   probe.sink = sink; probe.user = user;
   return __real_gfx_music_visualizer_spectrum(v, dims, now, paused, music_spectrum_probe_sink, &probe);
}
unsigned __real_gfx_music_visualizer_grid(unsigned, bool, gfx_display_mesh_vertex_t*);
unsigned __wrap_gfx_music_visualizer_grid(unsigned dims, bool lod, gfx_display_mesh_vertex_t *vertices)
{
   if (vertices) retro_atomic_fetch_add_int(&music_grid_writes, 1);
   return __real_gfx_music_visualizer_grid(dims, lod, vertices);
}

void __real_gfx_music_visualizer_feed(gfx_music_visualizer_t*,
      const void*, size_t, bool, unsigned);
void __wrap_gfx_music_visualizer_feed(gfx_music_visualizer_t *v,
      const void *pcm, size_t frames, bool floating, unsigned rate)
{
   retro_atomic_fetch_add_int(&music_feeds, 1);
   __real_gfx_music_visualizer_feed(v, pcm, frames, floating, rate);
}
bool __real_gfx_music_visualizer_render(gfx_music_visualizer_t*, uint32_t*, size_t,
      unsigned, bool, int64_t, bool);
bool __wrap_gfx_music_visualizer_render(gfx_music_visualizer_t *v,
      uint32_t *pixels, size_t pitch, unsigned dims, bool rgba,
      int64_t now_us, bool paused)
{
   bool result = __real_gfx_music_visualizer_render(v, pixels, pitch, dims, rgba, now_us, paused);
   retro_atomic_fetch_add_int(&music_rasters, 1);
   if (result)
   {
      unsigned x, y;
      uint32_t hash = 2166136261u;

      for (y = 0; y < VIDEO_SCALE_H(dims); y += 3)
      {
         const uint32_t *row = (const uint32_t*)((const uint8_t*)pixels + y * pitch);
         for (x = 0; x < VIDEO_SCALE_W(dims); x += 3)
            hash = (hash ^ row[x]) * 16777619u;
      }
      music_record(hash, dims);
   }
   return result;
}
gfx_music_visualizer_t *__real_gfx_music_visualizer_new(void);
gfx_music_visualizer_t *__wrap_gfx_music_visualizer_new(void)
{
   gfx_music_visualizer_t *v = __real_gfx_music_visualizer_new();
   if (v) retro_atomic_fetch_add_int(&music_news, 1);
   return v;
}
void __real_gfx_music_visualizer_free(gfx_music_visualizer_t*);
void __wrap_gfx_music_visualizer_free(gfx_music_visualizer_t *v)
{
   if (v) retro_atomic_fetch_add_int(&music_frees, 1);
   __real_gfx_music_visualizer_free(v);
}
bool __real_audio_driver_mixer_add_stream_observed(audio_mixer_stream_params_t*,
      audio_mixer_voice_t**, size_t*, const audio_mixer_observer_t*);
bool __wrap_audio_driver_mixer_add_stream_observed(audio_mixer_stream_params_t *params,
      audio_mixer_voice_t **voice, size_t *serial, const audio_mixer_observer_t *observer)
{
   retro_atomic_fetch_add_int(&music_observers, 1);
   /* A borrowed WAV must publish its resident wall before the voice starts;
    * the audio thread may consume it before the first feeder tick. */
   if (!params->buf_owner || (params->type != AUDIO_MIXER_TYPE_WAV_STREAM
               && params->type != AUDIO_MIXER_TYPE_FLAC)
         || (params->type == AUDIO_MIXER_TYPE_WAV_STREAM && !params->avail)
         || params->avail > params->bufsize)
      retro_atomic_store_release_int(&music_bad_owner, 1);
   return __real_audio_driver_mixer_add_stream_observed(params, voice, serial, observer);
}

bool __real_audio_driver_mixer_add_prepared_stream_observed(audio_mixer_stream_params_t*,
      audio_mixer_sound_t*, audio_mixer_voice_t**, size_t*, const audio_mixer_observer_t*);
bool __wrap_audio_driver_mixer_add_prepared_stream_observed(audio_mixer_stream_params_t *params,
      audio_mixer_sound_t *sound, audio_mixer_voice_t **voice, size_t *serial,
      const audio_mixer_observer_t *observer)
{
   retro_atomic_fetch_add_int(&music_observers, 1);
   if (!params->buf_owner || params->type != AUDIO_MIXER_TYPE_FLAC || !params->avail)
      retro_atomic_store_release_int(&music_bad_owner, 1);
   return __real_audio_driver_mixer_add_prepared_stream_observed(params, sound, voice, serial, observer);
}

static void media_music_pump(struct menu_state *menu_st,
      void (*draw)(struct menu_state*), enum menu_action action)
{
   task_queue_check();
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(), config_get_ptr(),
         action, cpu_features_get_time_usec());
   audio_driver_menu_sample(false);
   draw(menu_st);
   gfx_music_player_reap();
   retro_sleep(1);
}

#define MUSIC_REQUIRE(condition) do { if (!(condition)) { \
   printf("music viewer failure at line %u\n", __LINE__); return false; } } while (0)

static bool media_music_button(struct menu_state *menu_st,
      void (*draw)(struct menu_state*),
      bool (*target_at)(struct menu_state*, gfx_media_target_t*),
      menu_media_controls_t *media, unsigned button, const char *path)
{
   gfx_media_target_t target;
   gfx_media_playback_state_t state;
   gfx_media_rect_t rect;
   unsigned i;
   int64_t started = menu_st->current_time_us;
   bool ready = false;
   int x, y;
   MUSIC_REQUIRE(media->controls.layout.button_count > button);
   MUSIC_REQUIRE(media->controls.target.directions & (button == 4 ? 1 : 2));
   rect = media->controls.layout.buttons[button];
   x = rect.x + rect.w / 2; y = rect.y + rect.h / 2;
   gfx_media_controls_pointer(&media->controls, x, y, false, true, menu_st->current_time_us);
   gfx_media_controls_pointer(&media->controls, x, y, true, true, menu_st->current_time_us);
   MUSIC_REQUIRE(menu_media_controls_release(media, (unsigned)x, (unsigned)y, menu_st->current_time_us));
   for (i = 0; i < 4000 && menu_st->current_time_us - started < 10000000; i++)
   {
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
      if (target_at(menu_st, &target) && target.source_path
            && string_is_equal(target.source_path, path)
            && target.state(target.user, menu_st->current_time_us, &state)
            && state.position_us > 0) { ready = true; break; }
   }
   if (!ready)
      printf("music navigation: wanted=%s actual=%s\n", path,
            target_at(menu_st, &target) && target.source_path ? target.source_path : "(none)");
   MUSIC_REQUIRE(ready);
   printf("PASS: music %s button starts %s\n", button == 4 ? "previous" : "next", path);
   return true;
}

static bool media_music_browser_art(struct menu_state *menu_st, const char *path,
      void (*draw)(struct menu_state*), bool (*ready)(struct menu_state*))
{
   char *directory = strdup(path);
   menu_rows_t *list;
   unsigned tick;
   size_t row;
   bool selected = false;
   int64_t started = cpu_features_get_time_usec();
   MUSIC_REQUIRE(directory && ready);
   config_get_ptr()->uints.gfx_thumbnails = 3;
   config_get_ptr()->bools.menu_rgui_inline_thumbnails = true;
   path_basedir(directory);
   MUSIC_REQUIRE(generic_action_ok_displaylist_push(NULL, directory,
            MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY, 0, 0,
            ACTION_OK_DL_CONTENT_LIST) == 0);
   free(directory);
   for (tick = 0; tick < 4000 && menu_st->current_time_us - started < 10000000; tick++)
   {
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
      if (menu_dirwalk_pending() || MENU_ENTRIES_NEEDS_REFRESH(menu_st)) continue;
      if (!selected)
      {
         menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
         if (stack && stack->size && menu_st->driver_ctx->populate_entries)
         {
            struct menu_row *entry = &stack->list[stack->size - 1];
            menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;
            menu_st->driver_ctx->populate_entries(menu_st->userdata,
                  entry->path, entry->label, entry->type);
         }
         list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
         for (row = 0; list && row < list->size; row++)
            if (string_is_equal(list->list[row].path, path_basename(path))) break;
         if (!list || row == list->size) continue;
         menu_st->selection_ptr = row;
         if (menu_st->driver_ctx->navigation_set)
            menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
         selected = true;
      }
      if (ready(menu_st)) break;
   }
   if (!ready(menu_st))
      printf("artwork browser: selected=%u content=%s core=%s right=%s\n", selected,
            menu_st->thumbnail_path_data->content_path, menu_st->thumbnail_path_data->content_core_name,
            menu_st->thumbnail_path_data->right_path);
   MUSIC_REQUIRE(ready(menu_st));
   for (tick = 0; tick < 30; tick++) media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(ready(menu_st) && !retro_atomic_load_acquire_int(&music_news)
         && !retro_atomic_load_acquire_int(&music_feeds)
         && !retro_atomic_load_acquire_int(&music_observers));
   if (getenv("MEDIA_TEST_GPU") && getenv("MEDIA_TEST_CAPTURE_DIR"))
   {
      unsigned nonblack = 0;
      MUSIC_REQUIRE(media_native_startup_black(&nonblack));
   }
   puts("PASS: file browser shows embedded cover without a player, PCM decoding or visualizer");
   return true;
}

static bool media_test_music(struct menu_state *menu_st, const char *path,
      void (*draw)(struct menu_state*),
      bool (*target_at)(struct menu_state*, gfx_media_target_t*),
      menu_media_controls_t *media, bool (*art_ready)(struct menu_state*))
{
   bool movie = image_texture_get_type(path) == IMAGE_TYPE_MP4;
   unsigned i, changed;
   int feeds;
   size_t frees;
   gfx_media_target_t target;
   gfx_media_playback_state_t state, paused;
   gfx_music_player_t *canceled;
   enum rarch_core_type core = runloop_state_get_ptr()->current_core_type;
   printf("music audio flags=%d output=%u device=%s\n", AUDIO_FLAGS_GET(audio_state_get_ptr()),
         audio_state_get_ptr()->output_samples_buf != NULL, config_get_ptr()->arrays.audio_driver);
   printf("music audio actual=%s enabled=%u data=%u\n",
         audio_state_get_ptr()->current_audio ? audio_state_get_ptr()->current_audio->ident : "none",
         config_get_ptr()->bools.audio_enable, audio_state_get_ptr()->context_audio_data != NULL);
   retro_atomic_int_init(&music_feeds, 0);
   retro_atomic_int_init(&music_observers, 0);
   retro_atomic_int_init(&music_frees, 0);
   retro_atomic_int_init(&music_news, 0);
   retro_atomic_int_init(&music_bad_owner, 0);
   if (getenv("MEDIA_TEST_MUSIC_ART"))
   {
      MUSIC_REQUIRE(media_music_browser_art(menu_st, path, draw, art_ready));
      if (getenv("MEDIA_TEST_MUSIC_ART_BROWSER")) return true;
   }
   /* Audio-only MOV fixtures enter through the movie viewer. */
   if (!movie)
   {
      MUSIC_REQUIRE(task_push_audio_mixer_load_and_play(path, NULL, NULL, false,
               AUDIO_MIXER_SLOT_SELECTION_MANUAL, 0));
      for (i = 0; i < 100; i++) media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
      MUSIC_REQUIRE(!retro_atomic_load_acquire_int(&music_feeds));
      MUSIC_REQUIRE(!retro_atomic_load_acquire_int(&music_observers));
      audio_driver_mixer_remove_stream(0);
   }
   MUSIC_REQUIRE(menu_driver_media_open(path));
   for (i = 0; i < 4000; i++)
   {
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
      if (target_at(menu_st, &target) && target.state(target.user,
               menu_st->current_time_us, &state) && state.position_us > 0
            && MUSIC_CHANGES() > 1) break;
   }
   printf("music ready: ticks=%u feeds=%d observers=%d changes=%u startup=%d target=%u\n",
         i, retro_atomic_load_acquire_int(&music_feeds),
         retro_atomic_load_acquire_int(&music_observers), MUSIC_CHANGES(),
         menu_driver_media_startup_token(), target_at(menu_st, &target));
   if (target_at(menu_st, &target) && target.state(target.user, menu_st->current_time_us, &state))
      printf("music position=%.0f paused=%u\n", (double)state.position_us, state.paused);
   if (movie)
   {
      unsigned step;
      MUSIC_REQUIRE(i < 4000 && retro_atomic_load_acquire_int(&music_feeds) > 0);
      MUSIC_REQUIRE(state.seekable && target.pause(target.user, true, menu_st->current_time_us));
      for (step = 0; step < 2; step++)
      {
         int64_t dest = state.duration_us / (step ? 8 : 2);
         MUSIC_REQUIRE(target.seek(target.user, dest, menu_st->current_time_us));
         for (i = 0; i < 4000; i++)
         {
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
            if (target.state(target.user, menu_st->current_time_us, &state)
                  && !state.seeking) break;
         }
         MUSIC_REQUIRE(i < 4000 && state.paused && !state.seek_failed
               && state.position_us >= dest - 100 && state.position_us <= dest + 100);
      }
      feeds = retro_atomic_load_acquire_int(&music_feeds);
      MUSIC_REQUIRE(target.pause(target.user, false, menu_st->current_time_us));
      for (i = 0; i < 4000 && retro_atomic_load_acquire_int(&music_feeds) == feeds; i++)
         media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
      MUSIC_REQUIRE(i < 4000);
      MUSIC_REQUIRE(runloop_state_get_ptr()->current_core_type == core);
      puts("PASS: audio-only movie advances the menu music visualizer");
      return true;
   }
   printf("music deformation draws=%d grid writes=%d uploaded rows=%d (%d bytes)\n", retro_atomic_load_acquire_int(&music_deforms), retro_atomic_load_acquire_int(&music_grid_writes), retro_atomic_load_acquire_int(&music_uploaded_rows), retro_atomic_load_acquire_int(&music_uploaded_rows) * 1936);
   printf("music render paths: meshes=%d raster=%d\n",
         retro_atomic_load_acquire_int(&music_meshes), retro_atomic_load_acquire_int(&music_rasters));
   if (getenv("MEDIA_TEST_GPU_DEFORM"))
      MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_deforms) > 0);
   if (getenv("MEDIA_TEST_GPU_MESH"))
      MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_meshes) + retro_atomic_load_acquire_int(&music_deforms) > 0);
   if (getenv("MEDIA_TEST_MUSIC_HDR"))
   {
      video_driver_state_t *video = video_state_get_ptr();
      struct video_viewport vp;
      uint16_t *capture;
      bool hdr;
      memset(&vp, 0, sizeof(vp));
      MUSIC_REQUIRE(video->current_video && video->current_video->read_viewport_hdr);
      MUSIC_REQUIRE(video_driver_get_viewport_info(&vp) && VIDEO_SCALE_W(vp.dims) && VIDEO_SCALE_H(vp.dims));
      capture = (uint16_t*)calloc((size_t)VIDEO_SCALE_W(vp.dims) * VIDEO_SCALE_H(vp.dims), 8);
      MUSIC_REQUIRE(capture);
      hdr = video->current_video->read_viewport_hdr(video->data, capture, false, NULL);
      free(capture);
      MUSIC_REQUIRE(hdr && retro_atomic_load_acquire_int(&music_deforms) > 0);
      MUSIC_REQUIRE(!retro_atomic_load_acquire_int(&music_meshes)
            && !retro_atomic_load_acquire_int(&music_rasters));
      puts("PASS: active HDR swapchain and GPU deformation without CPU geometry/raster fallback");
   }
   MUSIC_REQUIRE(i < 4000);
   MUSIC_REQUIRE(media_statusbars_check(menu_st, media, draw));
   MUSIC_REQUIRE(runloop_state_get_ptr()->current_core_type == core);
   /* Auto draws at the menu's size; a picked size applies while playing. */
   printf("music visualizer %ux%u, menu %ux%u\n", VIDEO_SCALE_W(MUSIC_DIMS()),
         VIDEO_SCALE_H(MUSIC_DIMS()), VIDEO_SCALE_W(disp_get_ptr()->framebuf_dims),
         VIDEO_SCALE_H(disp_get_ptr()->framebuf_dims));
   MUSIC_REQUIRE(config_get_ptr()->uints.media_player_visualizer_resolution
         == GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO);
   MUSIC_REQUIRE(MUSIC_DIMS() == gfx_music_visualizer_pick_dims(
            GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO, disp_get_ptr()->framebuf_dims));
   MUSIC_REQUIRE(state.dims == MUSIC_DIMS());
   config_get_ptr()->uints.media_player_visualizer_resolution
      = GFX_MUSIC_VISUALIZER_RESOLUTION_640X360;
   for (i = 0; i < 400 && MUSIC_DIMS() != VIDEO_SCALE_PACK(640, 360); i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(MUSIC_DIMS() == VIDEO_SCALE_PACK(640, 360));
   MUSIC_REQUIRE(target.state(target.user, menu_st->current_time_us, &state)
         && state.dims == MUSIC_DIMS());
   config_get_ptr()->uints.media_player_visualizer_resolution
      = GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO;
   for (i = 0; i < 400 && MUSIC_DIMS() == VIDEO_SCALE_PACK(640, 360); i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(MUSIC_DIMS() == gfx_music_visualizer_pick_dims(
            GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO, disp_get_ptr()->framebuf_dims));
   MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_observers) == 1);
   MUSIC_REQUIRE(!retro_atomic_load_acquire_int(&music_bad_owner));
   MUSIC_REQUIRE(target.pause(target.user, true, menu_st->current_time_us));
   for (i = 0; i < 100; i++) media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(target.state(target.user, menu_st->current_time_us, &paused) && paused.paused);
   feeds = retro_atomic_load_acquire_int(&music_feeds);
   changed = MUSIC_CHANGES();
   for (i = 0; i < 100; i++) media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(target.state(target.user, menu_st->current_time_us, &state));
   MUSIC_REQUIRE(state.position_us == paused.position_us);
   MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_feeds) == feeds && MUSIC_CHANGES() == changed);
   config_get_ptr()->bools.media_player_visualizer_lod = false;
   for (i = 0; i < 400 && MUSIC_CHANGES() == changed; i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(MUSIC_CHANGES() > changed);
   changed = MUSIC_CHANGES();
   config_get_ptr()->bools.media_player_visualizer_lod = true;
   for (i = 0; i < 400 && MUSIC_CHANGES() == changed; i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(MUSIC_CHANGES() > changed);
   MUSIC_REQUIRE(target.state(target.user, menu_st->current_time_us, &state)
         && state.position_us == paused.position_us);
   if (string_is_equal_noncase(path_get_extension(path), "flac"))
   {
      int64_t positions[] = {7000000, 1000000, 5000000};
      unsigned seek;
      MUSIC_REQUIRE(state.seekable);
      if (state.duration_us > 130000000)
      {
         positions[0] = 127000000;
         positions[2] = 65000000;
      }
      for (seek = 0; seek < 3; seek++)
      {
         MUSIC_REQUIRE(target.seek(target.user, positions[seek], menu_st->current_time_us));
         for (i = 0; i < 4000; i++)
         {
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
            if (target.state(target.user, menu_st->current_time_us, &state)
                  && !state.seeking) break;
         }
         printf("FLAC seek target=%lld ticks=%u position=%lld seeking=%u failed=%u paused=%u\n",
               (long long)positions[seek],i,(long long)state.position_us,state.seeking,state.seek_failed,state.paused);
         MUSIC_REQUIRE(i < 4000 && !state.seek_failed && state.paused
               && state.position_us >= positions[seek] - 100
               && state.position_us <= positions[seek] + 100);
         MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_feeds) == feeds);
      }
      /* Every superseded preparation must retire without ever playing. */
      for (seek = 0; seek < 8; seek++)
         MUSIC_REQUIRE(target.seek(target.user, seek & 1 ? 3000000 : 6000000,
                  menu_st->current_time_us));
      for (i = 0; i < 4000; i++)
      {
         media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         if (target.state(target.user, menu_st->current_time_us, &state) && !state.seeking) break;
      }
      MUSIC_REQUIRE(i < 4000 && !state.seek_failed && state.paused
            && state.position_us >= 2999900 && state.position_us <= 3000100);
      MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_feeds) == feeds);
      puts("PASS: FLAC paused forward/backward seeks and latest-request-wins without mixed PCM");
   }
   MUSIC_REQUIRE(target.pause(target.user, false, menu_st->current_time_us));
   for (i = 0; i < 100 && retro_atomic_load_acquire_int(&music_feeds) == feeds; i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_feeds) > feeds);
   if (state.seekable)
   {
      /* The harness's ALSA null device keeps no time: the audio thread
       * mixes as fast as it can, and the track runs on by however much
       * it mixed before the state is read, a frame or less of the
       * menu's but no fixed length of audio. Seek to half the track
       * and allow a quarter of it: an ignored seek leaves playback
       * near the start, well short of the target. */
      int64_t seek_us;
      MUSIC_REQUIRE(state.duration_us >= 8000000);
      seek_us = state.duration_us / 2;
      MUSIC_REQUIRE(target.seek(target.user, seek_us, menu_st->current_time_us));
      for (i = 0; i < 4000; i++)
      {
         media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         if (target.state(target.user, menu_st->current_time_us, &state) && !state.seeking) break;
      }
      MUSIC_REQUIRE(i < 4000 && !state.seek_failed && !state.paused
            && state.position_us >= seek_us - 100
            && state.position_us < seek_us + state.duration_us / 4);
      puts("PASS: FLAC playing seek resumes at requested time");
   }
   if (getenv("MEDIA_TEST_MUSIC_PREVIOUS") && getenv("MEDIA_TEST_MUSIC_NEXT"))
   {
      MUSIC_REQUIRE(media_music_button(menu_st, draw, target_at, media, 5,
               getenv("MEDIA_TEST_MUSIC_NEXT")));
      MUSIC_REQUIRE(media_music_button(menu_st, draw, target_at, media, 4, path));
      MUSIC_REQUIRE(media_music_button(menu_st, draw, target_at, media, 4,
               getenv("MEDIA_TEST_MUSIC_PREVIOUS")));
      MUSIC_REQUIRE(media_music_button(menu_st, draw, target_at, media, 5, path));
      MUSIC_REQUIRE(target_at(menu_st, &target)
            && target.state(target.user, menu_st->current_time_us, &state));
   }
   /* Closing during preparation must retire both transports. */
   if (state.seekable)
      MUSIC_REQUIRE(target.seek(target.user, 4000000, menu_st->current_time_us));
   media_music_pump(menu_st, draw, MENU_ACTION_CANCEL);
   for (i = 0; i < 4000 && retro_atomic_load_acquire_int(&music_frees) != retro_atomic_load_acquire_int(&music_news); i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_frees) == retro_atomic_load_acquire_int(&music_news));
   if (getenv("MEDIA_TEST_MUSIC_ART"))
   {
      int64_t started = menu_st->current_time_us;
#ifdef TEST_MATERIALUI
      if (!native_gpu)
      {
         materialui_handle_t *mui = (materialui_handle_t*)menu_st->userdata;
         settings_t *settings = config_get_ptr();
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
         MUSIC_REQUIRE(mui->browser_preview);
         settings->bools.multimedia_builtin_mediaplayer_enable = false;
         materialui_browser_update(mui, menu_st, false);
         MUSIC_REQUIRE(!mui->browser_preview && !*mui->browser_path);
         settings->bools.multimedia_builtin_mediaplayer_enable = true;
         materialui_browser_update(mui, menu_st, false);
         MUSIC_REQUIRE(mui->browser_preview && string_is_equal(mui->browser_path, path));
         puts("PASS: music preview follows player settings on the same row");
      }
#endif
      for (i = 0; i < 4000 && menu_st->current_time_us - started < 10000000; i++)
      {
         media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         if (art_ready(menu_st)) break;
      }
      MUSIC_REQUIRE(art_ready(menu_st));
      puts("PASS: closing music restores the browser cover without moving selection");
#ifdef TEST_MATERIALUI
      if (!native_gpu)
      {
         materialui_handle_t *mui = (materialui_handle_t*)menu_st->userdata;
         const size_t album_row = menu_st->selection_ptr;
         size_t selected = album_row;
         int player_count;
         unsigned x, y;
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
         MUSIC_REQUIRE(mui->browser_pane_width && mui->browser_preview);
         x = 1280 - VIDEO_SCALE_W(mui->nav_bar_layout_dims) - mui->browser_pane_width / 2;
         y = (disp_get_ptr()->header_height + 720 - VIDEO_SCALE_H(mui->nav_bar_layout_dims)) / 2;
         /* A hold that starts outside the list cannot activate the selected row. */
         {
            menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
            void *saved = rows->list[selected].userdata;
            materialui_node_t row = {0};
            materialui_node_t *replacement;
            struct menu_row_view entry;
            unsigned header = disp_get_ptr()->header_height;
            unsigned row_y = header + 32;
            unsigned g;
            static const enum menu_input_pointer_gesture gestures[] = {
               MENU_INPUT_GESTURE_TAP, MENU_INPUT_GESTURE_SHORT_PRESS, MENU_INPUT_GESTURE_LONG_PRESS
            };
            unsigned edge = 1280 - VIDEO_SCALE_W(mui->nav_bar_layout_dims) - mui->browser_pane_width;
            /* The null driver does not draw the rows. Supply a hit box. */
            row.layout.y = mui->scroll_y;
            row.layout.entry_width = edge;
            row.layout.entry_height = 64;
            MENU_ENTRY_INITIALIZE(entry);
            menu_entry_get(&entry, 0, selected, NULL, true);
            rows->list[selected].userdata = &row;
            materialui_pointer_down(mui, edge + 2, row_y, 0, NULL, NULL, 0);
            materialui_pointer_up(mui, edge - 2, row_y, selected,
                  MENU_INPUT_GESTURE_LONG_PRESS, NULL, &entry, 0);
            rows->list[selected].userdata = saved;
            MUSIC_REQUIRE(!test_showing(mui) && art_ready(menu_st));
            puts("PASS: holding across the preview divider does not open the track");

            for (g = 0; g < ARRAY_SIZE(gestures); g++)
            {
               rows->list[selected].userdata = &row;
               materialui_pointer_down(mui, edge / 2, header - 2, 0, NULL, NULL, 0);
               materialui_pointer_up(mui, edge / 2, header + 2, selected,
                     gestures[g], NULL, &entry, 0);
               rows->list[selected].userdata = saved;
               MUSIC_REQUIRE(!test_showing(mui) && art_ready(menu_st));
            }
            puts("PASS: taps and holds across the header edge do not open the track");

            /* The hover index can change before release at a row boundary. */
            for (g = 0; g < ARRAY_SIZE(gestures); g++)
            {
               size_t initial = gestures[g] == MENU_INPUT_GESTURE_SHORT_PRESS
                     ? (selected ? 0 : 1) : selected;
               menu_st->selection_ptr = initial;
               rows->list[selected].userdata = &row;
               materialui_pointer_down(mui, edge / 2, header + 66, 0, NULL, NULL, 0);
               materialui_pointer_up(mui, edge / 2, header + 62, selected,
                     gestures[g], NULL, &entry, 0);
               rows->list[selected].userdata = saved;
               MUSIC_REQUIRE(!test_showing(mui) && menu_st->selection_ptr == initial);
               menu_st->selection_ptr = selected;
            }
            menu_st->selection_ptr = selected ? 0 : 1;
            rows->list[selected].userdata = &row;
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            materialui_pointer_up(mui, edge / 2, row_y + 2, selected,
                  MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
            rows->list[selected].userdata = saved;
            MUSIC_REQUIRE(menu_st->selection_ptr == selected && !test_showing(mui));
            puts("PASS: crossing a row edge cannot select or open the track");

            /* Appending a later file leaves the pressed row intact. */
            menu_st->selection_ptr = selected ? 0 : 1;
            rows->list[selected].userdata = &row;
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            MUSIC_REQUIRE(menu_rows_append(rows, "later.wav", "", FILE_TYPE_MUSIC, 0, 0));
            materialui_list_insert(mui, rows, "later.wav", "", "",
                  rows->size - 1, FILE_TYPE_MUSIC);
            materialui_pointer_up(mui, edge / 2, row_y, selected,
                  MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
            MUSIC_REQUIRE(menu_st->selection_ptr == selected && !test_showing(mui));
            puts("PASS: appending a file preserves a press on an existing row");

            /* Refresh the other row in place during a second press. */
            menu_st->selection_ptr = selected ? 0 : 1;
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            mui->touch_feedback_selection = (unsigned)selected;
            mui->touch_feedback_node = (uintptr_t)&row;
            mui->touch_feedback_alpha = 0.5f;
            materialui_list_insert(mui, rows, "later.wav", "", "",
                  rows->size - 1, FILE_TYPE_MUSIC);
            materialui_pointer_up(mui, edge / 2, row_y, selected,
                  MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
            rows->list[selected].userdata = saved;
            menu_rows_pop(rows, NULL);
            MUSIC_REQUIRE(menu_st->selection_ptr == selected && mui->touch_feedback_alpha == 0.5f);
            puts("PASS: refreshing another row preserves the press and highlight");

            /* A new row under a held pointer needs a fresh press. */
            {
               unsigned blank_y = 720 - VIDEO_SCALE_H(mui->nav_bar_layout_dims)
                     - mui->status_bar.height - 32;
               unsigned added = (unsigned)rows->size;
               unsigned idx;
               for (idx = 0; idx < added; idx++)
                  MUSIC_REQUIRE(!materialui_pointer_on_row(mui->scroll_y, rows,
                        idx, edge / 2, blank_y, header));
               materialui_pointer_down(mui, edge / 2, blank_y, 0, NULL, NULL, 0);
               MUSIC_REQUIRE(!mui->pointer_outside_list && !mui->pointer_press_cancelled);
               /* Empty space can retain the previous hover index. */
               {
                  menu_input_pointer_t pointer = mui->pointer;
                  unsigned hover = menu_st->input_state.ptr;
                  menu_st->input_state.ptr = 0;
                  mui->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
                  mui->pointer.press_duration = MENU_INPUT_PRESS_TIME_SHORT / 2;
                  materialui_render_entry_touch_feedback(mui, disp_get_ptr(), NULL,
                        &menu_st->input_state, rows, VIDEO_SCALE_PACK(1280, 720), header, 0, selected, false);
                  mui->pointer = pointer;
                  menu_st->input_state.ptr = hover;
                  MUSIC_REQUIRE(mui->touch_feedback_alpha == 0.0f);
                  puts("PASS: pressing empty space does not highlight the first row");
               }
               MUSIC_REQUIRE(menu_rows_append(rows, "new.wav", "", FILE_TYPE_MUSIC, 0, 0));
               materialui_list_insert(mui, rows, "new.wav", "", "", added, FILE_TYPE_MUSIC);
               replacement = (materialui_node_t*)rows->list[added].userdata;
               MUSIC_REQUIRE(replacement);
               replacement->layout.y = mui->scroll_y + blank_y - header - 32;
               replacement->layout.entry_width = edge;
               replacement->layout.entry_height = 64;
               materialui_pointer_up(mui, edge / 2, blank_y, added,
                     MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
               MUSIC_REQUIRE(menu_st->selection_ptr == selected);
               materialui_pointer_down(mui, edge / 2, blank_y, 0, NULL, NULL, 0);
               materialui_pointer_up(mui, edge / 2, blank_y, added,
                     MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
               MUSIC_REQUIRE(menu_st->selection_ptr == added);
               menu_st->selection_ptr = selected;
               menu_rows_pop(rows, NULL);
               puts("PASS: a file appearing in empty space requires a fresh press");
            }

            /* Sorting the appended item into the tap target invalidates it. */
            rows->list[selected].userdata = &row;
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            MUSIC_REQUIRE(menu_rows_append(rows, "another.wav", "", FILE_TYPE_MUSIC, 0, 0));
            materialui_list_insert(mui, rows, "another.wav", "", "",
                  rows->size - 1, FILE_TYPE_MUSIC);
            replacement = (materialui_node_t*)rows->list[rows->size - 1].userdata;
            MUSIC_REQUIRE(replacement);
            replacement->layout.y = row.layout.y;
            replacement->layout.entry_width = row.layout.entry_width;
            replacement->layout.entry_height = row.layout.entry_height;
            rows->list[selected].userdata = replacement;
            materialui_pointer_up(mui, edge / 2, row_y, selected,
                  MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
            rows->list[selected].userdata = saved;
            menu_rows_pop(rows, NULL);
            MUSIC_REQUIRE(!test_showing(mui) && art_ready(menu_st));
            puts("PASS: an appended row moved under a press cannot inherit it");

            /* A stationary hold can select a row before pointer-up. */
            {
               menu_input_pointer_t saved_pointer = menu_st->input_state.pointer;
               menu_input_pointer_t cached_pointer = mui->pointer;
               size_t begin = menu_st->entries.begin;
               size_t first = mui->first_onscreen_entry;
               size_t last = mui->last_onscreen_entry;
               unsigned saved_ptr = menu_st->input_state.ptr;
               unsigned added = (unsigned)rows->size;
               unsigned moved;
               for (moved = 0; moved < 2; moved++)
               {
                  unsigned hovered = moved ? added : (unsigned)selected;
                  /* Start elsewhere so a valid hold must actively select the row. */
                  if (!moved)
                     menu_st->selection_ptr = selected ? 0 : 1;
                  rows->list[selected].userdata = &row;
                  materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
                  MUSIC_REQUIRE(menu_rows_append(rows, "held.wav", "", FILE_TYPE_MUSIC, 0, 0));
                  materialui_list_insert(mui, rows, "held.wav", "", "", added, FILE_TYPE_MUSIC);
                  replacement = (materialui_node_t*)rows->list[added].userdata;
                  MUSIC_REQUIRE(replacement);
                  replacement->layout.y = row.layout.y + (moved ? 0 : row.layout.entry_height);
                  replacement->layout.entry_width = row.layout.entry_width;
                  replacement->layout.entry_height = row.layout.entry_height;
                  if (moved)
                     rows->list[selected].userdata = saved;
                  menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
                  menu_st->input_state.pointer.pos = VIDEO_POS_PACK(edge / 2, row_y);
                  menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
                  menu_st->input_state.pointer.press_duration = MENU_INPUT_PRESS_TIME_SHORT;
                  materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
                  MUSIC_REQUIRE(menu_st->input_state.ptr == hovered);
                  menu_st->input_state.ptr = saved_ptr;
                  menu_st->input_state.pointer = saved_pointer;
                  mui->pointer = cached_pointer;
                  MUSIC_REQUIRE(menu_st->selection_ptr == selected);
                  materialui_pointer_up(mui, edge / 2, row_y, hovered,
                        MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
                  if (!moved)
                  {
                     /* A sort can replace a row while its feedback fades. */
                     float delta = anim_get_ptr()->delta_time;
                     bool fading;
                     anim_get_ptr()->delta_time = 1.0f;
                     mui->touch_feedback_alpha = 0.75f;
                     materialui_render_entry_touch_feedback(mui, disp_get_ptr(), NULL,
                           &menu_st->input_state, rows, VIDEO_SCALE_PACK(1280, 720), header, 0, selected, false);
                     fading = mui->touch_feedback_alpha > 0.0f;
                     rows->list[added].userdata = &row;
                     rows->list[selected].userdata = replacement;
                     materialui_render_entry_touch_feedback(mui, disp_get_ptr(), NULL,
                           &menu_st->input_state, rows, VIDEO_SCALE_PACK(1280, 720), header, 0, selected, false);
                     rows->list[added].userdata = replacement;
                     rows->list[selected].userdata = saved;
                     anim_get_ptr()->delta_time = delta;
                     MUSIC_REQUIRE(fading && mui->touch_feedback_alpha == 0.0f);
                     puts("PASS: fading feedback stays with the original row");
                  }
                  rows->list[selected].userdata = saved;
                  menu_rows_pop(rows, NULL);
                  mui->first_onscreen_entry = first;
                  mui->last_onscreen_entry = last;
                  menu_st->entries.begin = begin;
                  MUSIC_REQUIRE(menu_st->selection_ptr == selected);
               }
               puts("PASS: a stationary hold selects the unchanged row after an append");
               puts("PASS: a new row under a stationary hold cannot take selection");
            }

            /* An incremental refresh can reuse the same row coordinates. */
            rows->list[selected].userdata = &row;
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            rows->list[selected].userdata = NULL;
            materialui_list_insert(mui, rows, rows->list[selected].path, "", "",
                  selected, rows->list[selected].type);
            replacement = (materialui_node_t*)rows->list[selected].userdata;
            MUSIC_REQUIRE(replacement);
            replacement->layout.y = row.layout.y;
            replacement->layout.entry_width = row.layout.entry_width;
            replacement->layout.entry_height = row.layout.entry_height;
            materialui_pointer_up(mui, edge / 2, row_y, selected,
                  MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);

            /* Reusing the pressed node itself must still cancel the tap. */
            materialui_pointer_down(mui, edge / 2, row_y, 0, NULL, NULL, 0);
            materialui_list_insert(mui, rows, rows->list[selected].path, "", "",
                  selected, rows->list[selected].type);
            MUSIC_REQUIRE(mui->pointer_press_cancelled);
            materialui_pointer_up(mui, edge / 2, row_y, selected,
                  MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);

            /* A released highlight can outlive an in-place row refresh. */
            mui->touch_feedback_selection = (unsigned)selected;
            mui->touch_feedback_node = (uintptr_t)replacement;
            mui->touch_feedback_alpha = 0.75f;
            materialui_list_insert(mui, rows, "refreshed.wav", "", "",
                  selected, FILE_TYPE_MUSIC);
            MUSIC_REQUIRE(rows->list[selected].userdata == replacement);
            menu_rows_free_userdata(rows, selected);
            rows->list[selected].userdata = saved;
            MUSIC_REQUIRE(!test_showing(mui) && art_ready(menu_st));
            puts("PASS: a rebuilt row cannot inherit a pending tap");
            MUSIC_REQUIRE(mui->touch_feedback_alpha == 0.0f
                  && mui->touch_feedback_selection == UINT_MAX);
            puts("PASS: an in-place row refresh clears fading feedback");
         }
         /* A small movement from an adjacent tab must not trigger Back. */
         {
            size_t depth = MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0);
            unsigned tabs = mui->nav_bar.num_menu_tabs + MUI_NAV_BAR_NUM_ACTION_TABS;
            unsigned edge = 720 - 720 / tabs;
            unsigned nav_y;
            unsigned nav_x = 1280 - VIDEO_SCALE_W(mui->nav_bar_layout_dims) / 2;
            struct menu_row_view entry;
            MUSIC_REQUIRE(mui->nav_bar.location == MUI_NAV_BAR_LOCATION_RIGHT
                  && mui->nav_bar.back_tab.enabled);
            MENU_ENTRY_INITIALIZE(entry);
            menu_entry_get(&entry, 0, selected, NULL, true);
            materialui_pointer_down(mui, nav_x, edge - 2, 0, NULL, NULL, 0);
            materialui_pointer_up(mui, nav_x, edge + 2, selected,
                  MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
            MUSIC_REQUIRE(MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) == depth);

            /* In portrait Back is the first tab on the bottom bar. */
            materialui_render(mui, VIDEO_SCALE_PACK(720, 1280), false);
            MUSIC_REQUIRE(mui->nav_bar.location == MUI_NAV_BAR_LOCATION_BOTTOM
                  && mui->nav_bar.back_tab.enabled);
            edge = (720 + tabs - 1) / tabs;
            nav_y = 1280 - VIDEO_SCALE_H(mui->nav_bar_layout_dims) / 2;
            materialui_pointer_down(mui, edge + 2, nav_y, 0, NULL, NULL, 0);
            materialui_pointer_up(mui, edge - 2, nav_y, selected,
                  MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
            MUSIC_REQUIRE(MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) == depth);
            materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
            puts("PASS: crossing into Back from an adjacent tab keeps the browser open");

            MUSIC_REQUIRE(mui->sys_bar_height >= 2);
            materialui_pointer_down(mui, mui->icon_size / 2, mui->sys_bar_height - 2,
                  0, NULL, NULL, 0);
            materialui_pointer_up(mui, mui->icon_size / 2, mui->sys_bar_height + 2,
                  selected, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
            MUSIC_REQUIRE(MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) == depth);
            puts("PASS: crossing from the system bar into Back keeps the browser open");
         }
         /* Search borders the system bar, navigation bar and title padding. */
         {
            unsigned right = 1280 - VIDEO_SCALE_W(mui->nav_bar_layout_dims);
            unsigned search_y = mui->sys_bar_height + mui->icon_size / 2;
            MUSIC_REQUIRE(right < 1280 && materialui_header_has_search(mui)
                  && !menu_input_dialog_get_display_kb());
            materialui_pointer_down(mui, right + 2, search_y, 0, NULL, NULL, 0);
            test_release(mui, right - 2, search_y);
            MUSIC_REQUIRE(!menu_input_dialog_get_display_kb());
            materialui_pointer_down(mui, right - 2, mui->sys_bar_height - 2, 0, NULL, NULL, 0);
            test_release(mui, right - 2, mui->sys_bar_height + 2);
            MUSIC_REQUIRE(!menu_input_dialog_get_display_kb());
            materialui_pointer_down(mui, right - mui->icon_size - 2, search_y, 0, NULL, NULL, 0);
            test_release(mui, right - mui->icon_size + 2, search_y);
            MUSIC_REQUIRE(!menu_input_dialog_get_display_kb());
            materialui_pointer_down(mui, right - 2, search_y, 0, NULL, NULL, 0);
            test_release(mui, right - 2, search_y);
            MUSIC_REQUIRE(menu_input_dialog_get_display_kb());
            menu_input_dialog_end();
            puts("PASS: Search opens only when the tap starts and ends on the button");
         }
         /* Changing rows before release must not open either track. */
         materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
         menu_st->selection_ptr = selected ? 0 : 1;
         test_release(mui, x, y);
         MUSIC_REQUIRE(art_ready(menu_st));
         menu_st->selection_ptr = selected;

         /* Selection can move before pointer-down while the old cover
          * is still visible, then return before the next redraw. */
         menu_st->selection_ptr = selected ? 0 : 1;
         materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
         menu_st->selection_ptr = selected;
         test_release(mui, x, y);
         MUSIC_REQUIRE(art_ready(menu_st));
         puts("PASS: returning to the displayed track cannot revive a stale preview press");

         /* This track shares the pane but has no embedded artwork. */
         {
            menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
            for (selected = 0; selected < rows->size; selected++)
               if (string_is_equal(rows->list[selected].path, "uncovered.wav")) break;
            MUSIC_REQUIRE(selected < rows->size);
         }
         menu_st->selection_ptr = selected;
         menu_st->driver_ctx->navigation_set(mui, true);
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
         MUSIC_REQUIRE(mui->browser_preview && !mui->browser_thumbnail->texture
               && !mui->browser_thumbnail->music_player && !mui->browser_preview_due);
         /* A later file can arrive while the user taps the WAV icon. */
         {
            menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
            menu_input_pointer_t saved_pointer = menu_st->input_state.pointer;
            menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
            menu_st->input_state.pointer.pos = VIDEO_POS_PACK(x, y);
            menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
            materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
            /* A refresh can temporarily move selection before the next redraw. */
            player_count = retro_atomic_load_acquire_int(&music_news);
            MUSIC_REQUIRE(mui->pointer_press_in_preview && !mui->pointer_press_cancelled);
            menu_st->selection_ptr = album_row;
            materialui_list_insert(mui, rows, rows->list[selected].path, "", "",
                  selected, rows->list[selected].type);
            menu_st->selection_ptr = selected;
            test_release(mui, x, y);
            MUSIC_REQUIRE(!test_showing(mui)
                  && retro_atomic_load_acquire_int(&music_news) == player_count);
            puts("PASS: refreshing the original preview cancels a tap across selection changes");

            materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
            MUSIC_REQUIRE(menu_rows_append(rows, "z-last.wav", "", FILE_TYPE_MUSIC, 0, 0));
            materialui_list_insert(mui, rows, "z-last.wav", "", "",
                  rows->size - 1, FILE_TYPE_MUSIC);
            /* Refresh the appended row without changing the preview. */
            materialui_list_insert(mui, rows, "z-last.wav", "", "",
                  rows->size - 1, FILE_TYPE_MUSIC);
            MUSIC_REQUIRE(!mui->pointer_press_cancelled);
            materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
            menu_st->input_state.pointer = saved_pointer;
            test_release(mui, x, y);
            menu_rows_pop(rows, NULL);
            MUSIC_REQUIRE(test_showing(mui) && menu_st->selection_ptr == selected);
         }
         for (i = 0; i < 4000; i++)
         {
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
            if (target_at(menu_st, &target) && target.source_path
                  && string_is_equal(path_basename(target.source_path), "uncovered.wav")
                  && target.state(target.user, menu_st->current_time_us, &state)
                  && state.position_us > 0) break;
         }
         MUSIC_REQUIRE(i < 4000);
         media_music_pump(menu_st, draw, MENU_ACTION_CANCEL);
         for (i = 0; i < 4000 && retro_atomic_load_acquire_int(&music_frees)
               != retro_atomic_load_acquire_int(&music_news); i++)
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         MUSIC_REQUIRE(i < 4000 && !test_showing(mui) && menu_st->selection_ptr == selected);
         puts("PASS: the WAV tap survives an append, plays the track and Back retains its selection");

         /* A press on the icon must not transfer to a newly loaded cover. */
         player_count = retro_atomic_load_acquire_int(&music_news);
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
         MUSIC_REQUIRE(mui->browser_preview && !mui->browser_thumbnail->texture
               && !mui->browser_thumbnail->music_player && !mui->browser_preview_due);
         materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
         MUSIC_REQUIRE(mui->pointer_press_in_preview && !mui->pointer_press_cancelled);
         menu_st->selection_ptr = album_row;
         menu_st->driver_ctx->navigation_set(mui, true);
         for (i = 0; i < 4000 && !art_ready(menu_st); i++)
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         MUSIC_REQUIRE(art_ready(menu_st) && string_is_equal(mui->browser_path, path));
         /* The null driver pumps frames at 640x480. Release inside the same pane. */
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);
         MUSIC_REQUIRE(materialui_in_preview_pane(mui, x, y));
         test_release(mui, x, y);
         media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
         MUSIC_REQUIRE(!test_showing(mui) && art_ready(menu_st)
               && menu_st->selection_ptr == album_row
               && retro_atomic_load_acquire_int(&music_news) == player_count);
         puts("PASS: switching from the WAV icon to an album cover cancels the pending tap");
         materialui_render(mui, VIDEO_SCALE_PACK(1280, 720), false);

         materialui_pointer_down(mui, x, y, 0, NULL, NULL, 0);
         test_release(mui, x, y);
         for (i = 0; i < 4000; i++)
         {
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
            if (target_at(menu_st, &target) && target.source_path
                  && string_is_equal(target.source_path, path)
                  && target.state(target.user, menu_st->current_time_us, &state)
                  && state.position_us > 0) break;
         }
         MUSIC_REQUIRE(i < 4000 && menu_st->selection_ptr == album_row);
         media_music_pump(menu_st, draw, MENU_ACTION_CANCEL);
         for (i = 0; i < 4000; i++)
         {
            media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
            if (art_ready(menu_st) && retro_atomic_load_acquire_int(&music_frees)
                  == retro_atomic_load_acquire_int(&music_news)) break;
         }
         MUSIC_REQUIRE(i < 4000 && menu_st->selection_ptr == album_row);
         puts("PASS: a fresh tap plays the album track after cancellation and Back restores its cover");
      }
#endif
   }
   feeds = retro_atomic_load_acquire_int(&music_feeds);
   frees = (size_t)retro_atomic_load_acquire_int(&music_frees);
   canceled = gfx_music_player_new(path);
   MUSIC_REQUIRE(canceled);
   gfx_music_player_close(canceled);
   for (i = 0; i < 1000 && (size_t)retro_atomic_load_acquire_int(&music_frees) == frees; i++)
      media_music_pump(menu_st, draw, MENU_ACTION_NOOP);
   MUSIC_REQUIRE((size_t)retro_atomic_load_acquire_int(&music_frees) == frees + 1);
   MUSIC_REQUIRE(retro_atomic_load_acquire_int(&music_feeds) == feeds);
   puts("PASS: menu music uses borrowed streaming audio, changing visualizer pixels, retained core, pause/resume, close and canceled load; background audio has no visualizer");
   return true;
}
#undef MUSIC_REQUIRE
#endif
