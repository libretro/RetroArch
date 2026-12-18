#define audio_init_thread unused_audio_init_thread
#define audio_thread_parked unused_audio_thread_parked
#define command_event unused_command_event
#include "../pipeline_clocked/stubs_retroarch.c"
#undef audio_init_thread
#undef audio_thread_parked
#undef command_event
void audio_mixer_mix_unclipped(float *buffer, size_t frames, float gain, bool override)
{
   audio_mixer_mix(buffer, frames, gain, override);
}

void audio_mixer_mix_s16_into_float(float *dst, int16_t *scratch,
      unsigned frames, int32_t gain_override, bool override)
{
   unreachable("audio_mixer_mix_s16_into_float");
}
#ifdef HAVE_PYROWAVE
void record_pyrowave_receiver_audio_control(bool exiting) { (void)exiting; }
bool record_pyrowave_receiver_audio_enabled(void) { return false; }
bool record_pyrowave_receiver_audio_run(void) { return false; }
#endif

/* These fixtures have no wrapper worker: it is always parked. */
bool audio_thread_parked(void *data)
{
   (void)data;
   return true;
}

/* Run the real initialization and pipeline, scheduling passes explicitly. */
bool audio_init_thread(const audio_driver_t **out_driver, void **out_data,
      const char *device, unsigned out_rate, unsigned *new_rate,
      unsigned latency, bool raise_priority, bool prefer_fast_cores,
      const audio_driver_t *driver)
{
   (void)raise_priority;
   (void)prefer_fast_cores;
   *out_driver = driver;
   *out_data = driver->init(device, out_rate, latency, new_rate);
   return *out_data != NULL;
}

bool command_event(enum event_command action, void *data)
{
   (void)data;
   if (action == CMD_EVENT_DSP_FILTER_INIT)
      return true;
   unreachable("command_event");
   return false;
}
