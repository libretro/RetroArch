/* core_instance.h/.c: the slot tables, the probe's slot-to-instance
 * mapping and the accessors. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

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

/* A callback built the way the frontend builds its own: a body taking
 * the slot, slot 0's function under the callback's name, the shadow's
 * beside it and the table of both. */
static unsigned body_slot;
static unsigned body_calls;

static void sample_body(unsigned slot, int16_t left, int16_t right)
{
   CORE_INSTANCE_PROBE("audio_sample", NULL, slot);
   body_slot = slot;
   body_calls++;
   (void)left;
   (void)right;
}

static void sample_cb(int16_t left, int16_t right)
{
   sample_body(CORE_INSTANCE_MAIN_SLOT, left, right);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static void sample_shadow(int16_t left, int16_t right)
{
   sample_body(CORE_INSTANCE_SHADOW_SLOT, left, right);
}
#endif

#ifdef CORE_INSTANCE_HAVE_SHADOW
#define SAMPLE_CB_CONSOLE(k) \
static void sample_cb_console##k(int16_t left, int16_t right) \
{ \
   sample_body(CORE_INSTANCE_CONSOLE_SLOT(k), left, right); \
}
CORE_INSTANCE_FOR_CONSOLES(SAMPLE_CB_CONSOLE)
#endif

static const retro_audio_sample_t sample_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(sample_cb, sample_shadow);

static void test_slot_table(void)
{
   CHECK(sizeof(sample_slot) / sizeof(sample_slot[0]) == CORE_INSTANCE_SLOTS);
   CHECK(sample_slot[CORE_INSTANCE_MAIN_SLOT] == sample_cb);
   sample_slot[CORE_INSTANCE_MAIN_SLOT](0, 0);
   CHECK(body_slot == CORE_INSTANCE_MAIN_SLOT);
#ifdef CORE_INSTANCE_HAVE_SHADOW
   CHECK(CORE_INSTANCE_SHADOW_SLOT != CORE_INSTANCE_MAIN_SLOT);
   CHECK(sample_slot[CORE_INSTANCE_SHADOW_SLOT] == sample_shadow);
   sample_slot[CORE_INSTANCE_SHADOW_SLOT](0, 0);
   CHECK(body_slot == CORE_INSTANCE_SHADOW_SLOT);
#else
   /* without a shadow, code naming one gets instance 0's */
   CHECK(CORE_INSTANCE_SHADOW_SLOT == CORE_INSTANCE_MAIN_SLOT);
   CHECK(sample_slot[CORE_INSTANCE_SHADOW_SLOT] == sample_cb);
#endif
   pass("slot_table");
}

static void test_accessors(void)
{
#ifdef CORE_INSTANCE_HAVE_SHADOW
   CHECK(core_instance_parent(&st.secondary_core) == &st.current_core);
#ifdef HAVE_DYNAMIC
   CHECK(core_instance_lib_handle(&st.secondary_core)
         == &st.secondary_lib_handle);
#endif
   CHECK(core_instance_key_event(&st.secondary_core)
         == &st.secondary_key_event);
   CHECK(core_instance_callbacks(&st.secondary_core)
         == &st.secondary_callbacks);
   CHECK(core_instance_system(&st.secondary_core) == &st.system);
   CHECK(core_instance_options(&st.secondary_core) == &st.core_options);
   CHECK(core_instance_frame_time(&st.secondary_core) == &st.frame_time);
   CHECK(core_instance_audio_buffer_status(&st.secondary_core)
         == &st.audio_buffer_status);
   CHECK(core_instance_options_update_display(&st.secondary_core)
         == &st.core_options_callback);
#endif
   CHECK(core_instance_parent(&st.current_core) == NULL);
#ifdef HAVE_DYNAMIC
   CHECK(core_instance_lib_handle(&st.current_core) == &st.lib_handle);
#endif
   CHECK(core_instance_key_event(&st.current_core) == &st.key_event);
   CHECK(core_instance_callbacks(&st.current_core) == &st.retro_ctx);
   CHECK(core_instance_system(&st.current_core) == &st.system);
   CHECK(core_instance_options(&st.current_core) == &st.core_options);
   CHECK(core_instance_frame_time(&st.current_core) == &st.frame_time);
   CHECK(core_instance_audio_buffer_status(&st.current_core)
         == &st.audio_buffer_status);
   CHECK(core_instance_options_update_display(&st.current_core)
         == &st.core_options_callback);
   pass("accessors");
}

/* Consoles 1..3, wherever the shadow builds: slots 2..4, each its own
 * record. */
static void test_consoles(void)
{
#ifdef CORE_INSTANCE_HAVE_SHADOW
   unsigned k;
   CHECK(CORE_INSTANCE_SLOTS == 5);
   CHECK(CORE_INSTANCE_CONSOLE_SLOT(0) == CORE_INSTANCE_MAIN_SLOT);
   CHECK(CORE_INSTANCE_SLOT_CONSOLE(CORE_INSTANCE_MAIN_SLOT) == 0);
   CHECK(CORE_INSTANCE_SLOT_CONSOLE(CORE_INSTANCE_SHADOW_SLOT) == 0);
   CHECK(core_instance_of_slot(CORE_INSTANCE_MAIN_SLOT) == &st.current_core);
   CHECK(core_instance_of_slot(CORE_INSTANCE_SHADOW_SLOT)
         == &st.secondary_core);
   CHECK(core_instance_console(&st.current_core) == 0);
   CHECK(core_instance_console(&st.secondary_core) == 0);
   CHECK(core_instance_console(&st.consoles[0].core) == 0);
   for (k = 1; k < RUNLOOP_CONSOLES; k++)
   {
      struct retro_core_t *inst = &st.consoles[k].core;
      sample_slot[CORE_INSTANCE_CONSOLE_SLOT(k)](1, 1);
      CHECK(body_slot == k + 1);
      CHECK(CORE_INSTANCE_SLOT_CONSOLE(k + 1) == k);
      CHECK(core_instance_of_slot(k + 1) == inst);
      CHECK(core_instance_console(inst) == k);
      CHECK(!core_instance_parent(inst));
#ifdef HAVE_DYNAMIC
      CHECK(core_instance_lib_handle(inst) == &st.consoles[k].lib_handle);
#endif
      CHECK(core_instance_key_event(inst) == &st.consoles[k].key_event);
      CHECK(core_instance_callbacks(inst) == &st.consoles[k].callbacks);
      CHECK(core_instance_system(inst) == &st.consoles[k].system);
      CHECK(core_instance_options(inst) == &st.consoles[k].core_options);
      CHECK(core_instance_options_update_display(inst)
            == &st.consoles[k].core_options_callback);
      CHECK(core_instance_frame_time(inst) == &st.consoles[k].frame_time);
      CHECK(core_instance_audio_buffer_status(inst)
            == &st.consoles[k].audio_buffer_status);
   }
   CHECK(core_instance_system(&st.secondary_core) == &st.system);
#else
   CHECK(CORE_INSTANCE_SLOTS == 1);
   CHECK(core_instance_of_slot(CORE_INSTANCE_MAIN_SLOT) == &st.current_core);
   CHECK(core_instance_console(&st.current_core) == 0);
#endif
   pass("consoles");
}

#ifdef DEBUG
static unsigned probe_calls;
static const char *probe_body;
static const void *probe_detail;
static const struct retro_core_t *probe_given;

static void probe(const char *body, const void *detail,
      const struct retro_core_t *given)
{
   probe_calls++;
   probe_body   = body;
   probe_detail = detail;
   probe_given  = given;
}

static void test_probe(void)
{
   unsigned calls;
   CORE_INSTANCE_PROBE("video", (void*)1, CORE_INSTANCE_MAIN_SLOT);
   CHECK(probe_calls == 0);
   core_instance_set_probe(probe);
   CORE_INSTANCE_PROBE("video", (void*)1, CORE_INSTANCE_MAIN_SLOT);
   CHECK(probe_calls == 1);
   CHECK(probe_body && !strcmp(probe_body, "video"));
   CHECK(probe_detail == (void*)1);
   CHECK(probe_given == &st.current_core);
   CORE_INSTANCE_PROBE("video", NULL, CORE_INSTANCE_SHADOW_SLOT);
#ifdef CORE_INSTANCE_HAVE_SHADOW
   CHECK(probe_given == &st.secondary_core);
#else
   CHECK(probe_given == &st.current_core);
#endif
#ifdef CORE_INSTANCE_HAVE_SHADOW
   CORE_INSTANCE_PROBE("video", NULL, CORE_INSTANCE_CONSOLE_SLOT(1));
   CHECK(probe_given == &st.consoles[1].core);
   CORE_INSTANCE_PROBE("video", NULL, CORE_INSTANCE_CONSOLE_SLOT(RUNLOOP_CONSOLES - 1));
   CHECK(probe_given == &st.consoles[RUNLOOP_CONSOLES - 1].core);
#endif
   calls = probe_calls;
   core_instance_set_probe(NULL);
   CORE_INSTANCE_PROBE("video", (void*)1, CORE_INSTANCE_MAIN_SLOT);
   CHECK(probe_calls == calls);
   pass("probe");
}
#endif

#ifdef HAVE_THREADS
/* A thread of the core's own calls the shadow's function: the call is
 * the shadow's all the same, with nothing set up on that thread. */
static void core_thread(void *data)
{
   (void)data;
   sample_slot[CORE_INSTANCE_SHADOW_SLOT](1, 1);
}

static void test_other_thread(void)
{
   unsigned calls = body_calls;
   sthread_t *t;
   body_slot = 0xff;
   CHECK((t = sthread_create(core_thread, NULL)) != NULL);
   sthread_join(t);
   CHECK(body_calls == calls + 1);
   CHECK(body_slot == CORE_INSTANCE_SHADOW_SLOT);
   pass("other_thread");
}
#endif

int main(void)
{
   test_slot_table();
   test_accessors();
   test_consoles();
#ifdef DEBUG
   test_probe();
#endif
#ifdef HAVE_THREADS
   test_other_thread();
#endif
   printf("core_instance: all passed\n");
   return 0;
}
