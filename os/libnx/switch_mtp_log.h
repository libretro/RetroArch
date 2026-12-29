#ifndef SWITCH_MTP_LOG_H
#define SWITCH_MTP_LOG_H

#include <stdio.h>
#include <stdint.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

FILE *switch_mtp_log_open(const char *path, int append, void **cookie);
int switch_mtp_log_access(void *cookie, const char *path, uint64_t *size,
      uint64_t offset, void *data, size_t count);

void switch_mtp_log_child(const char *dir, char *name, size_t capacity);
void switch_mtp_log_find(void *cookie, const char *dir, char *name,
      size_t capacity);

/* Pass size to query the length, or a buffer for an exact range.
 * Returns zero for a different file, one on success, -1 on I/O error. */
int switch_mtp_log_read(const char *path, uint64_t *size,
      uint64_t offset, void *data, size_t count);

RETRO_END_DECLS
#endif
