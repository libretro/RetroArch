#ifndef WEBDAV_REAUTH_STUBS_H
#define WEBDAV_REAUTH_STUBS_H

#include <stddef.h>
#include <boolean.h>

#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"

/* The most recent request the driver started, and how many it has
 * started since stub_reset(). */
typedef struct
{
   unsigned count;
   const char *method;
   bool had_auth;
   retro_task_callback_t cb;
   void *user_data;
   char *put_data;
   size_t put_len;
} stub_request_t;

extern stub_request_t stub_req;

/* A download whose file cannot be created is not started. */
extern bool stub_refuse_download;

void stub_reset(void);

/* The tap of the last download begun, for the test to feed */
extern task_http_tap_t stub_tap;
extern void          *stub_tap_data;

#endif
