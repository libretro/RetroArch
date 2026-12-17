/* The parts of RetroArch audio/drivers/xaudio.c reaches for. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "configuration.h"
#include "audio/audio_driver.h"
#include "audio/audio_upmix.h"

void RARCH_LOG(const char *f, ...)  { (void)f; }
void RARCH_WARN(const char *f, ...) { (void)f; }
void RARCH_ERR(const char *f, ...)
{
   va_list args;
   va_start(args, f);
   vfprintf(stderr, f, args);
   va_end(args);
}
void RARCH_DBG(const char *f, ...)  { (void)f; }

static audio_driver_state_t audio_state;
audio_driver_state_t *audio_state_get_ptr(void) { return &audio_state; }

static settings_t settings;
settings_t *config_get_ptr(void) { return &settings; }
uint32_t audio_driver_requested_layout(void) { return AUDIO_LAYOUT_STEREO; }
unsigned audio_layout_channels(uint32_t layout) { return 2; }
