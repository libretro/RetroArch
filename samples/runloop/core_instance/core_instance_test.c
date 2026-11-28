/* core_instance.c: the entered instance, its nesting across threads and
 * init, instance 0's helpers and the accessors. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <rthreads/rthreads.h>

#include "core_instance.h"

static runloop_state_t st;

runloop_state_t *runloop_state_get_ptr(void) { return &st; }

#define CHECK(cond) \
   do { if (!(cond)) { \
      printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      exit(1); } } while (0)

static void pass(const char *name)
{
   printf("[pass] %s\n", name);
}

/* What a body sees: the raw value, so nothing entered shows as NULL. */
static struct retro_core_t *seen_now(void)
{
#ifdef DEBUG
   return core_instance_entered_raw();
#else
   return core_instance_entered();
#endif
}

static void test_before_init(void)
{
   struct retro_core_t *p1;
   struct retro_core_t *p0 = core_instance_enter(&st.current_core);
   CHECK(p0 == NULL);
   CHECK(core_instance_entered() == &st.current_core);
   p1 = core_instance_enter(&st.secondary_core);
   CHECK(p1 == &st.current_core);
   CHECK(core_instance_entered() == &st.secondary_core);
   core_instance_leave(p1);
   CHECK(core_instance_entered() == &st.current_core);
   core_instance_leave(p0);
   CHECK(core_instance_entered() == &st.current_core);
   pass("before_init");
}

static void test_nothing_entered_is_main(void)
{
   CHECK(core_instance_main() == &st.current_core);
   CHECK(core_instance_entered() == &st.current_core);
#ifdef DEBUG
   CHECK(core_instance_entered_raw() == NULL);
#endif
   pass("nothing_entered_is_main");
}

/* Nested enter and leave, checked on the raw value. */
static void nest(void)
{
   struct retro_core_t *p1;
   struct retro_core_t *p0 = core_instance_enter(&st.current_core);
   CHECK(p0 == NULL);
   p1 = core_instance_enter(&st.secondary_core);
   CHECK(p1 == &st.current_core);
   CHECK(core_instance_entered() == &st.secondary_core);
   core_instance_leave(p1);
#ifdef DEBUG
   CHECK(core_instance_entered_raw() == &st.current_core);
#endif
   CHECK(core_instance_entered() == &st.current_core);
   core_instance_leave(p0);
#ifdef DEBUG
   CHECK(core_instance_entered_raw() == NULL);
#endif
}

static void test_nested_enter_restores(void)
{
   nest();
   pass("nested_enter_restores");
}

static void test_init_twice(void)
{
   struct retro_core_t *prev;
   core_instance_init();
   core_instance_init();
   prev = core_instance_enter(&st.secondary_core);
   CHECK(prev == NULL);
   CHECK(core_instance_entered() == &st.secondary_core);
   core_instance_leave(prev);
   CHECK(core_instance_entered() == &st.current_core);
   core_instance_deinit();
   core_instance_deinit();
   nest();
   pass("init_twice");
}

#ifdef HAVE_THREADS
struct thread_seen
{
   struct retro_core_t *before;
   struct retro_core_t *prev;
   struct retro_core_t *inside;
   struct retro_core_t *after;
};

static void other_thread(void *data)
{
   struct thread_seen *seen = (struct thread_seen*)data;
   seen->before = core_instance_entered();
   seen->prev   = core_instance_enter(&st.secondary_core);
   seen->inside = core_instance_entered();
   core_instance_leave(seen->prev);
   seen->after  = core_instance_entered();
}

static void test_other_thread(void)
{
   struct thread_seen seen;
   sthread_t *thread;
   struct retro_core_t *prev = core_instance_enter(&st.secondary_core);
   memset(&seen, 0, sizeof(seen));
   thread = sthread_create(other_thread, &seen);
   CHECK(thread != NULL);
   sthread_join(thread);
   CHECK(seen.before == &st.current_core);
   CHECK(seen.prev == NULL);
#ifdef HAVE_THREAD_STORAGE
   CHECK(seen.inside == &st.secondary_core);
#else
   CHECK(seen.inside == &st.current_core);
#endif
   CHECK(seen.after == &st.current_core);
   CHECK(core_instance_entered() == &st.secondary_core);
   core_instance_leave(prev);
   CHECK(core_instance_entered() == &st.current_core);
   pass("other_thread");
}
#endif

#ifdef HAVE_THREADS
static void checked_off_main(void *data)
{
   *(struct retro_core_t**)data = core_instance_checked();
}
#endif

/* No probe is set, so a check that trips aborts here. */
static void test_checked(void)
{
   struct retro_core_t *prev = core_instance_enter(&st.secondary_core);
#ifdef HAVE_THREADS
   struct retro_core_t *off_main = NULL;
   sthread_t *thread;
#endif
   CHECK(core_instance_checked() == &st.secondary_core);
   core_instance_leave(prev);
   prev = core_instance_enter(&st.current_core);
   CHECK(core_instance_checked() == &st.current_core);
   core_instance_leave(prev);
#ifndef HAVE_THREADS
   /* a core's own thread cannot be told from main: no check */
   CHECK(core_instance_checked() == &st.current_core);
#endif
#ifdef HAVE_THREADS
   /* the check is the main thread's */
   thread = sthread_create(checked_off_main, &off_main);
   CHECK(thread != NULL);
   sthread_join(thread);
   CHECK(off_main == &st.current_core);
#endif
   pass("checked");
}

/* A table whose every member notes which member ran and what was
 * entered while it ran. */
static const char *fake_name;
static struct retro_core_t *fake_entered;
static bool fake_args_ok;
static char fake_marker;
static struct retro_system_info fake_info;
static struct retro_system_av_info fake_av_info;
static struct retro_game_info fake_game;

static void fake_note(const char *name, bool args_ok)
{
   fake_name    = name;
   fake_entered = seen_now();
   fake_args_ok = args_ok;
}

static bool fake_env(unsigned cmd, void *data)
{ (void)cmd; (void)data; return false; }
static void fake_video(const void *data, unsigned w, unsigned h, size_t pitch)
{ (void)data; (void)w; (void)h; (void)pitch; }
static void fake_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t fake_batch(const int16_t *data, size_t frames)
{ (void)data; return frames; }
static void fake_poll(void) { }
static int16_t fake_state(unsigned port, unsigned device, unsigned idx,
      unsigned id)
{ (void)port; (void)device; (void)idx; (void)id; return 0; }

static void fake_init(void) { fake_note("init", true); }
static void fake_deinit(void) { fake_note("deinit", true); }
static unsigned fake_api_version(void)
{ fake_note("api_version", true); return 0x5eed; }
static void fake_get_system_info(struct retro_system_info *info)
{ fake_note("get_system_info", info == &fake_info); }
static void fake_get_system_av_info(struct retro_system_av_info *info)
{ fake_note("get_system_av_info", info == &fake_av_info); }
static void fake_set_environment(retro_environment_t cb)
{ fake_note("set_environment", cb == fake_env); }
static void fake_set_video_refresh(retro_video_refresh_t cb)
{ fake_note("set_video_refresh", cb == fake_video); }
static void fake_set_audio_sample(retro_audio_sample_t cb)
{ fake_note("set_audio_sample", cb == fake_sample); }
static void fake_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{ fake_note("set_audio_sample_batch", cb == fake_batch); }
static void fake_set_input_poll(retro_input_poll_t cb)
{ fake_note("set_input_poll", cb == fake_poll); }
static void fake_set_input_state(retro_input_state_t cb)
{ fake_note("set_input_state", cb == fake_state); }
static void fake_set_controller_port_device(unsigned port, unsigned device)
{ fake_note("set_controller_port_device", port == 3 && device == 5); }
static void fake_reset(void) { fake_note("reset", true); }
static void fake_run(void) { fake_note("run", true); }
static size_t fake_serialize_size(void)
{ fake_note("serialize_size", true); return 0x5eed; }
static bool fake_serialize(void *data, size_t len)
{ fake_note("serialize", data == &fake_marker && len == 7); return true; }
static bool fake_unserialize(const void *data, size_t len)
{ fake_note("unserialize", data == &fake_marker && len == 7); return true; }
static void fake_cheat_reset(void) { fake_note("cheat_reset", true); }
static void fake_cheat_set(unsigned idx, bool enabled, const char *code)
{ fake_note("cheat_set", idx == 2 && enabled && code == &fake_marker); }
static bool fake_load_game(const struct retro_game_info *game)
{ fake_note("load_game", game == &fake_game); return true; }
static bool fake_load_game_special(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   fake_note("load_game_special", type == 4 && info == &fake_game && num == 1);
   return true;
}
static void fake_unload_game(void) { fake_note("unload_game", true); }
static void *fake_get_memory_data(unsigned id)
{ fake_note("get_memory_data", id == 6); return &fake_marker; }
static size_t fake_get_memory_size(unsigned id)
{ fake_note("get_memory_size", id == 6); return 0x5eed; }

static void fake_table(struct retro_core_t *t)
{
   t->retro_init                       = fake_init;
   t->retro_deinit                     = fake_deinit;
   t->retro_api_version                = fake_api_version;
   t->retro_get_system_info            = fake_get_system_info;
   t->retro_get_system_av_info         = fake_get_system_av_info;
   t->retro_set_environment            = fake_set_environment;
   t->retro_set_video_refresh          = fake_set_video_refresh;
   t->retro_set_audio_sample           = fake_set_audio_sample;
   t->retro_set_audio_sample_batch     = fake_set_audio_sample_batch;
   t->retro_set_input_poll             = fake_set_input_poll;
   t->retro_set_input_state            = fake_set_input_state;
   t->retro_set_controller_port_device = fake_set_controller_port_device;
   t->retro_reset                      = fake_reset;
   t->retro_run                        = fake_run;
   t->retro_serialize_size             = fake_serialize_size;
   t->retro_serialize                  = fake_serialize;
   t->retro_unserialize                = fake_unserialize;
   t->retro_cheat_reset                = fake_cheat_reset;
   t->retro_cheat_set                  = fake_cheat_set;
   t->retro_load_game                  = fake_load_game;
   t->retro_load_game_special          = fake_load_game_special;
   t->retro_unload_game                = fake_unload_game;
   t->retro_get_memory_data            = fake_get_memory_data;
   t->retro_get_memory_size            = fake_get_memory_size;
}

static void fake_reset_note(void)
{
   fake_name    = NULL;
   fake_entered = NULL;
   fake_args_ok = false;
}

/* The member ran with its arguments, inside the instance, and the
 * entry left nothing entered. */
static void fake_check(const char *name, int line)
{
   if (     !fake_name || strcmp(fake_name, name)
         || fake_entered != &st.secondary_core
         || !fake_args_ok
         || seen_now() != NULL)
   {
      printf("[FAIL] %s:%d: helper %s: ran %s, entered %p (want %p), "
            "args %s\n", __FILE__, line, name,
            fake_name ? fake_name : "nothing", (void*)fake_entered,
            (void*)&st.secondary_core, fake_args_ok ? "ok" : "wrong");
      exit(1);
   }
   fake_reset_note();
}

static void test_helpers_enter(void)
{
   struct retro_core_t *t = &st.secondary_core;
   fake_table(&st.secondary_core);
   fake_reset_note();

   core_instance_retro_init(t);
   fake_check("init", __LINE__);
   core_instance_retro_deinit(t);
   fake_check("deinit", __LINE__);
   CHECK(core_instance_retro_api_version(t) == 0x5eed);
   fake_check("api_version", __LINE__);
   core_instance_retro_get_system_info(t, &fake_info);
   fake_check("get_system_info", __LINE__);
   core_instance_retro_get_system_av_info(t, &fake_av_info);
   fake_check("get_system_av_info", __LINE__);
   core_instance_retro_set_environment(t, fake_env);
   fake_check("set_environment", __LINE__);
   core_instance_retro_set_video_refresh(t, fake_video);
   fake_check("set_video_refresh", __LINE__);
   core_instance_retro_set_audio_sample(t, fake_sample);
   fake_check("set_audio_sample", __LINE__);
   core_instance_retro_set_audio_sample_batch(t, fake_batch);
   fake_check("set_audio_sample_batch", __LINE__);
   core_instance_retro_set_input_poll(t, fake_poll);
   fake_check("set_input_poll", __LINE__);
   core_instance_retro_set_input_state(t, fake_state);
   fake_check("set_input_state", __LINE__);
   core_instance_retro_set_controller_port_device(t, 3, 5);
   fake_check("set_controller_port_device", __LINE__);
   core_instance_retro_reset(t);
   fake_check("reset", __LINE__);
   core_instance_retro_run(t);
   fake_check("run", __LINE__);
   CHECK(core_instance_retro_serialize_size(t) == 0x5eed);
   fake_check("serialize_size", __LINE__);
   CHECK(core_instance_retro_serialize(t, &fake_marker, 7));
   fake_check("serialize", __LINE__);
   CHECK(core_instance_retro_unserialize(t, &fake_marker, 7));
   fake_check("unserialize", __LINE__);
   core_instance_retro_cheat_reset(t);
   fake_check("cheat_reset", __LINE__);
   core_instance_retro_cheat_set(t, 2, true, &fake_marker);
   fake_check("cheat_set", __LINE__);
   CHECK(core_instance_retro_load_game(t, &fake_game));
   fake_check("load_game", __LINE__);
   CHECK(core_instance_retro_load_game_special(t, 4, &fake_game, 1));
   fake_check("load_game_special", __LINE__);
   core_instance_retro_unload_game(t);
   fake_check("unload_game", __LINE__);
   CHECK(core_instance_retro_get_memory_data(t, 6) == &fake_marker);
   fake_check("get_memory_data", __LINE__);
   CHECK(core_instance_retro_get_memory_size(t, 6) == 0x5eed);
   fake_check("get_memory_size", __LINE__);

   memset(&st.secondary_core, 0, sizeof(st.secondary_core));
   pass("helpers_enter");
}

static void test_accessors(void)
{
   CHECK(core_instance_parent(&st.secondary_core) == &st.current_core);
   CHECK(core_instance_parent(&st.current_core) == NULL);
   CHECK(core_instance_lib_handle(&st.secondary_core)
         == &st.secondary_lib_handle);
   CHECK(core_instance_lib_handle(&st.current_core) == &st.lib_handle);
   CHECK(core_instance_system(&st.secondary_core) == &st.system);
   CHECK(core_instance_system(&st.current_core) == &st.system);
   CHECK(core_instance_options(&st.secondary_core) == &st.core_options);
   CHECK(core_instance_options(&st.current_core) == &st.core_options);
   CHECK(core_instance_key_event(&st.secondary_core)
         == &st.secondary_key_event);
   CHECK(core_instance_key_event(&st.current_core) == &st.key_event);
   CHECK(core_instance_callbacks(&st.secondary_core)
         == &st.secondary_callbacks);
   CHECK(core_instance_callbacks(&st.current_core) == &st.retro_ctx);
   CHECK(core_instance_frame_time(&st.secondary_core) == &st.frame_time);
   CHECK(core_instance_frame_time(&st.current_core) == &st.frame_time);
   CHECK(core_instance_audio_buffer_status(&st.secondary_core)
         == &st.audio_buffer_status);
   CHECK(core_instance_audio_buffer_status(&st.current_core)
         == &st.audio_buffer_status);
   CHECK(core_instance_options_update_display(&st.secondary_core)
         == &st.core_options_callback);
   CHECK(core_instance_options_update_display(&st.current_core)
         == &st.core_options_callback);
   pass("accessors");
}

#ifdef DEBUG
static unsigned probe_calls;
static const char *probe_body;
static const void *probe_detail;
static const struct retro_core_t *probe_given;
static const struct retro_core_t *probe_entered;

static void probe(const char *body, const void *detail,
      const struct retro_core_t *given, const struct retro_core_t *entered)
{
   probe_calls++;
   probe_body    = body;
   probe_detail  = detail;
   probe_given   = given;
   probe_entered = entered;
}

static void test_probe(void)
{
   struct retro_core_t *prev;
   CORE_INSTANCE_PROBE("video", (void*)1, &st.current_core);
   CHECK(probe_calls == 0);
   core_instance_set_probe(probe);
   prev = core_instance_enter(&st.secondary_core);
   CORE_INSTANCE_PROBE("video", (void*)1, &st.current_core);
   core_instance_leave(prev);
   core_instance_set_probe(NULL);
   CORE_INSTANCE_PROBE("video", (void*)1, &st.current_core);
   CHECK(probe_calls == 1);
   CHECK(probe_body && !strcmp(probe_body, "video"));
   CHECK(probe_detail == (void*)1);
   CHECK(probe_given == &st.current_core);
   CHECK(probe_entered == &st.secondary_core);
   pass("probe");
}

/* With a probe set, a miss on main goes to it as "check" and gets
 * instance 0. */
static void test_checked_probe(void)
{
   struct retro_core_t *prev;
   unsigned calls = probe_calls;
   core_instance_set_probe(probe);
   prev = core_instance_enter(&st.secondary_core);
   CHECK(core_instance_checked() == &st.secondary_core);
   core_instance_leave(prev);
   CHECK(probe_calls == calls);
   CHECK(core_instance_checked() == &st.current_core);
   core_instance_set_probe(NULL);
#ifdef HAVE_THREADS
   CHECK(probe_calls == calls + 1);
   CHECK(probe_body && !strcmp(probe_body, "check"));
   CHECK(probe_detail == NULL);
   CHECK(probe_given == &st.current_core);
   CHECK(probe_entered == NULL);
#else
   CHECK(probe_calls == calls);
#endif
   pass("checked_probe");
}
#endif

int main(void)
{
   test_before_init();
   core_instance_init();
   test_nothing_entered_is_main();
   test_nested_enter_restores();
   test_helpers_enter();
   test_accessors();
   test_checked();
#ifdef DEBUG
   test_probe();
   test_checked_probe();
#endif
#ifdef HAVE_THREADS
   test_other_thread();
#endif
   core_instance_deinit();
   test_init_twice();
   printf("core_instance: all passed\n");
   return 0;
}
