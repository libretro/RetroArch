#ifndef WEBDAV_BACKUP_STUBS_H
#define WEBDAV_BACKUP_STUBS_H

#include <boolean.h>

#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"

/* The request the driver has started and the test has not answered. */
typedef struct
{
   const char *method;
   char url[512];
   char dest[512];
   bool had_auth;
   char headers[512];
   bool overlapped;
   retro_task_callback_t cb;
   void *user_data;
} stub_request_t;

extern stub_request_t stub_pending;
extern bool           stub_has_pending;
/* N: the Nth request from here on cannot start, and has no callback */
extern unsigned       stub_fail_start;
/* Set, requests are kept here in order, for files uploaded side by side */
extern stub_request_t *stub_queue;
extern unsigned       stub_queued;

/* The tap of the last download begun, for the test to feed */
extern task_http_tap_t stub_tap;
extern void          *stub_tap_data;

/* Times the driver said that the server is silent */
extern unsigned stub_silences;
/* and that it failed the call itself */
extern unsigned stub_heards;

#endif
