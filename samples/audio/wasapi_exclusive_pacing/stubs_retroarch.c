/* The frontend logging entry points audio/drivers/alsa.c and
 * audio/common/alsa.c reach for. Signatures copied from verbosity.h
 * rather than guessed; everything goes to stdout so a failing
 * scenario's driver-side complaints are visible in the test log. */

#include <stdio.h>
#include <stdarg.h>

#include "../../../configuration.h"
#include "../../../defaults.h"
#include "../../../audio/audio_driver.h"

/* audio/common/alsa.c reads one field - audio_format_negotiation -
 * during hw-params setup; zero is AUTO, which lets the null PCM pick
 * its own sample format. */
settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

/* wasapi.c's mmdevice-watcher spawn hands the thread a pointer to
 * audio_state_get_ptr()->reinit_request - the capture happens at the
 * spawn site inside wasapi.c, so this sim needs the getter the real
 * frontend provides. The scenarios never spawn the watcher, but the
 * linker wants the symbol either way. */
audio_driver_state_t *audio_state_get_ptr(void)
{
   static audio_driver_state_t audio_st;
   return &audio_st;
}

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

void RARCH_DBG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
}

/* The device stage the driver reports for the statistics overlay;
 * nothing here reads it. */
void audio_driver_set_device_latency(size_t frames) { (void)frames; }
void audio_driver_set_device_period(size_t frames) { (void)frames; }

/* The layout the driver under test asks the frontend for: stereo
 * unless a case sets otherwise. */
uint32_t stub_requested_layout = 0x3u;
uint32_t audio_driver_requested_layout(void) { return stub_requested_layout; }

/* The platform's audio defaults: audio_driver_device_block_frames()
 * reads the device's transfer granularity from here, and no platform
 * in a harness reports one. */
struct defaults g_defaults;
