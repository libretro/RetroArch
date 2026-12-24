/* The whole-buffer patch appliers: tasks/task_patch.c itself, and the
 * parts of the frontend that it reports to, stubbed. For a test's one
 * source file. */
#ifndef TASK_PATCH_UNIT_H
#define TASK_PATCH_UNIT_H

#include "../../../tasks/task_patch.c"

static settings_t unit_settings;
settings_t *config_get_ptr(void) { return &unit_settings; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   (void)msg;
   return "";
}
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}
bool path_is_valid(const char *path)
{
   (void)path;
   return false;
}
const char *path_basename_nocompression(const char *path) { return path; }
int64_t filestream_read_file(const char *path, void **buf, int64_t *len)
{
   (void)path; (void)buf; (void)len;
   return 0;
}

#endif
