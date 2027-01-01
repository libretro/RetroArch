/* The parts of RetroArch audio/drivers/dsound.c reaches for. */
#include <stdarg.h>
#include <string.h>
#include <windows.h>
#include "configuration.h"
#include "audio/audio_driver.h"
#include "audio/audio_upmix.h"
#include "audio/common/mmdevice_common.h"

void RARCH_LOG(const char *f, ...)  { (void)f; }
void RARCH_WARN(const char *f, ...) { (void)f; }
void RARCH_ERR(const char *f, ...)  { (void)f; }
void RARCH_DBG(const char *f, ...)  { (void)f; }

static audio_driver_state_t audio_state;
audio_driver_state_t *audio_state_get_ptr(void) { return &audio_state; }

static settings_t settings;
settings_t *config_get_ptr(void) { return &settings; }
uint32_t audio_driver_requested_layout(void) { return AUDIO_LAYOUT_STEREO; }
unsigned audio_layout_channels(uint32_t layout) { return 2; }

bool mmdevice_watch_start(mmdevice_watch_t *watch, retro_atomic_int_t *reinit_request)
{ (void)watch; (void)reinit_request; return true; }
void mmdevice_set_active_id(const char *id, unsigned flow) { (void)id; (void)flow; }
void mmdevice_set_active_device(void *data, unsigned flow) { (void)data; (void)flow; }
void mmdevice_watch_stop(mmdevice_watch_t *watch) { (void)watch; }
