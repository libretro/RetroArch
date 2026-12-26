#ifndef GDRIVE_BACKUP_STUBS_H
#define GDRIVE_BACKUP_STUBS_H

#include <stddef.h>
#include <boolean.h>

#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"

/* The request the driver has started and the test has not answered. */
typedef struct
{
   char method[16];
   char url[1024];
   char headers[2048];
   size_t body_len;
   char body[1024];
   char type[96];   /* of a body with content */
   bool overlapped;
   bool completed;
   bool streamed;   /* body pulled from a source rather than handed over */
   bool rewound;    /* the source restarted after being read to its end */
   retro_task_callback_t cb;
   void *user_data;
} stub_request_t;

extern stub_request_t stub_pending;
extern bool           stub_has_pending;

#define STUB_MULTI_MAX 64
extern stub_request_t stub_multi_requests[STUB_MULTI_MAX];
extern unsigned       stub_multi_count;
extern bool           stub_multi_mode;
extern bool           stub_fail_next_push;
void stub_multi_reset(void);
void stub_multi_complete(unsigned index, int status, const char *body);

/* The polling task's parks and wakes. */
extern unsigned     stub_parks;
extern retro_time_t stub_park_usec;
extern unsigned     stub_wakes;
extern uint32_t     stub_woken_ident;

/* The tap of the last download begun, for the test to feed */
extern task_http_tap_t stub_tap;
extern void          *stub_tap_data;

/* Times the driver said that the server is silent */
extern unsigned stub_silences;
/* and that it failed the call itself */
extern unsigned stub_heards;

#endif
