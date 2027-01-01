#ifndef TASK_HTTP_THUMBNAIL_H
#define TASK_HTTP_THUMBNAIL_H

#include <queues/task_queue.h>

RETRO_BEGIN_DECLS

/* The playlist task keeps path valid and unchanged until the callback.
 * Only status and errors are needed, never the server's error page. */
void *task_push_http_thumbnail(const char *url, const char *path,
      retro_task_callback_t cb, void *user_data);

RETRO_END_DECLS

#endif
