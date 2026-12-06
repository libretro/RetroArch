/* Frontend symbols audio/audio_thread_wrapper.c references. The
 * warning counter is what the handshake cases assert on: RARCH_WARN
 * is the wrapper's only report that a handshake has stalled. */

#include <stdio.h>
#include <stdarg.h>

#include <boolean.h>
#include <retro_atomic.h>

retro_atomic_int_t warn_count = RETRO_ATOMIC_INT_INITIALIZER(0);

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   retro_atomic_fetch_add_int(&warn_count, 1);
   va_start(ap, fmt);
   printf("WARN: ");
   vprintf(fmt, ap);
   va_end(ap);
}

/* The wrapper drives these around its stop/start transitions; the
 * pipeline is not under test here. */
void audio_driver_disable_callback(void) { }
void audio_driver_enable_callback(void) { }
void audio_driver_pipeline_wake(void) { }
void audio_driver_pipeline_consumer_exit(void) { }

/* The callback loop's idle park, as audio_driver.c keeps it: the test
 * sets the bound the loop parks for and plays the main thread's
 * resume notify through stub_callback_resume(). */
#include <stdint.h>
#include <rthreads/retro_eventcount.h>
static retro_eventcount_t *stub_cb_park;
retro_atomic_int_t stub_idle_us = RETRO_ATOMIC_INT_INITIALIZER(1000);
retro_atomic_int_t stub_park_held = RETRO_ATOMIC_INT_INITIALIZER(0);
void audio_driver_callback_park_set(retro_eventcount_t *park)
{
   stub_cb_park = park;
   retro_atomic_store_release_int(&stub_park_held, 1);
}
void audio_driver_callback_park_clear(retro_eventcount_t *park)
{
   if (stub_cb_park == park)
   {
      stub_cb_park = NULL;
      retro_atomic_store_release_int(&stub_park_held, 0);
   }
}
int64_t audio_driver_callback_idle_us(void)
{
   return retro_atomic_load_acquire_int(&stub_idle_us);
}
void stub_callback_resume(void)
{
   if (stub_cb_park)
      retro_eventcount_notify(stub_cb_park);
}
