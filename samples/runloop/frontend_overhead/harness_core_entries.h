/* The harness core's entry points. In instance mode
 * (HARNESS_CORE_INSTANCE) the core logs each one's own format string
 * first, so the harness can tell which entry of which image a log came
 * from. */
#ifndef HARNESS_CORE_ENTRIES_H
#define HARNESS_CORE_ENTRIES_H

#define HARNESS_CORE_ENTRIES(X) \
   X(set_environment) \
   X(init) \
   X(load_game) \
   X(set_video_refresh) \
   X(set_audio_sample) \
   X(set_audio_sample_batch) \
   X(set_input_poll) \
   X(set_input_state) \
   X(set_controller_port_device) \
   X(get_system_info) \
   X(get_system_av_info) \
   X(run) \
   X(reset) \
   X(serialize_size) \
   X(serialize) \
   X(unserialize) \
   X(cheat_reset) \
   X(cheat_set) \
   X(get_memory_data) \
   X(get_memory_size) \
   X(unload_game) \
   X(deinit) \
   X(destructor) \
   X(keyboard) \
   X(frame_time) \
   X(audio_buffer_status) \
   X(options_update_display) \
   X(audio_callback) \
   X(audio_set_state) \
   X(disk_get_num_images) \
   X(disk_get_image_index) \
   X(log_thread) \
   X(netpacket_receive) \
   X(netpacket_stop)

#define HARNESS_ENTRY_ENUM(name) HARNESS_ENTRY_##name,
enum harness_core_entry
{
   HARNESS_CORE_ENTRIES(HARNESS_ENTRY_ENUM)
   HARNESS_ENTRY_COUNT
};
#undef HARNESS_ENTRY_ENUM

#endif
