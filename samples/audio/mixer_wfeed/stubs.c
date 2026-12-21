/* The frontend, transfer, codec and task-queue surface the windowed
 * feeder references, stubbed down to what the race under test needs.
 *
 * data_transfer_open_window() refusing is what keeps the handler's
 * non-dead path short: it bails to the classic loader, whose task_init_with_state()
 * here returns none, so a pass costs a read of dead and little else.
 * That read is the whole point, so nothing below should do real work. */
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>

#include <boolean.h>
#include <queues/task_queue.h>

void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

/* Transfer windows: no window, so the feeder bails on its first tick. */
void  *data_transfer_open_window(const char *p, size_t keep) { (void)p; (void)keep; return NULL; }
void   data_transfer_free(void *dt) { (void)dt; }
const uint8_t *data_transfer_window_base(void *dt, size_t *len) { (void)dt; if (len) *len = 0; return NULL; }
/* What a feed reports, for the steady-state lanes; off by default. */
bool   stub_feed_ok = false;
bool   data_transfer_window_feed(void *dt, size_t tell, size_t lookahead,
      size_t margin) { (void)dt; (void)tell; (void)lookahead; (void)margin; return stub_feed_ok; }
bool   data_transfer_window_grow_keep(void *dt, size_t keep) { (void)dt; (void)keep; return false; }
void   data_transfer_window_punch(void *dt, size_t lo, size_t hi) { (void)dt; (void)lo; (void)hi; }

/* The mixer side of the borrow. */
bool   audio_driver_mixer_add_stream(void *params) { (void)params; return false; }
void audio_transfer_free(void *data, int type) { (void)data; (void)type; }
void audio_mixer_destroy(void *sound) { (void)sound; }
bool audio_driver_mixer_add_prepared_stream_observed(void *params, void *sound,
      void **voice, size_t *serial, const void *observer)
{
   (void)sound; (void)observer;
   *voice = NULL; *serial = 0;
   return audio_driver_mixer_add_stream(params);
}
bool audio_driver_mixer_add_stream_observed(void *params, void **voice,
      size_t *serial, const void *observer)
{
   (void)observer;
   *voice = NULL;
   *serial = 0;
   return audio_driver_mixer_add_stream(params);
}
unsigned stub_removed = 0;
void   audio_driver_mixer_remove_stream(unsigned i) { (void)i; stub_removed++; }
/* The decoder's position: -1 is a stopped stream. */
int64_t stub_tell = -1;
int64_t audio_driver_mixer_stream_byte_tell(unsigned i) { (void)i; return stub_tell; }
void   audio_driver_mixer_stream_set_avail(unsigned i, size_t avail) { (void)i; (void)avail; }
void   audio_driver_mixer_stream_set_paused(unsigned i, bool paused) { (void)i; (void)paused; }
bool audio_driver_mixer_add_stream_clocked(void *params, void **voice,
      size_t *serial)
{ *voice = NULL; *serial = 0; return audio_driver_mixer_add_stream(params); }
void audio_driver_mixer_remove_stream_clocked(unsigned i,
      void *voice, size_t serial)
{ (void)i; (void)voice; (void)serial; }

/* Codec probes the feeder uses to decide whether a file is windowable. */
int    audio_transfer_ogg_audio_type(const uint8_t *b, size_t l) { (void)b; (void)l; return 0; }
bool   rwav_parse(const void *b, size_t l, void *out) { (void)b; (void)l; (void)out; return false; }
void  *rwebm_open_memory_avail(const uint8_t *b, size_t l, size_t a) { (void)b; (void)l; (void)a; return NULL; }
void   rwebm_close(void *w) { (void)w; }
unsigned rwebm_num_tracks(void *w) { (void)w; return 0; }
void  *rwebm_get_track(void *w, unsigned i) { (void)w; (void)i; return NULL; }
int64_t rwebm_media_floor(void *w, int64_t t) { (void)w; (void)t; return 0; }

/* nbio, for the classic loader the bail path falls back to. */
void  *nbio_xfer_ptr(void *n, size_t *len) { (void)n; if (len) *len = 0; return NULL; }
void   nbio_xfer_close(void *n) { (void)n; }
bool   task_file_load_handler(retro_task_t *task) { (void)task; return true; }

/* Only the classic load test accepts a task. */
bool stub_load_enabled;
retro_task_t *stub_load;
retro_task_t *task_init(void) { return NULL; }
retro_task_t *task_init_with_state(size_t size)
{
   retro_task_t *task;
   if (!stub_load_enabled || size > (size_t)-1 - sizeof(*task))
      return NULL;
   task = (retro_task_t*)calloc(1, sizeof(*task) + size);
   if (task)
      task->state = task + 1;
   return task;
}

bool task_queue_push(retro_task_t *task)
{
   stub_load = task;
   return true;
}

void task_set_data(retro_task_t *task, void *data) { task->task_data = data; }

/* The feeder's parks, for the steady-state lanes. */
unsigned     stub_parks        = 0;
retro_time_t stub_park_horizon = 0;
void task_queue_park(retro_task_t *task, retro_time_t horizon_usec)
{
   (void)task;
   stub_parks++;
   stub_park_horizon = horizon_usec;
}

/* task_queue.c is not linked - it owns task_init() too - so the two
 * flag helpers the feeder uses come from here, on the task's own word. */
void task_set_flags(retro_task_t *task, uint8_t flags, bool set)
{
   if (!task)
      return;
   if (set)
      task->flags |=  flags;
   else
      task->flags &= ~flags;
}

uint8_t task_get_flags(retro_task_t *task)
{
   return task ? task->flags : 0;
}

/* file_path.c has path_get_size(), but it wants the VFS wired up; the
 * feeder only asks for a size it then bails on. */
int64_t path_get_size(const char *path) { (void)path; return -1; }
uint64_t mem_stats_free(void) { return 0; }
