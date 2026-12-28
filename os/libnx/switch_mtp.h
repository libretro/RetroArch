#ifndef SWITCH_MTP_H
#define SWITCH_MTP_H

#include <mtp/mtp_server.h>

RETRO_BEGIN_DECLS

void switch_mtp_enable(int enabled);
void switch_mtp_exit(void);

/* root is the SD mount, without a trailing slash. */
int switch_mtp_store_init(struct mtp_store *store, const char *root,
      int (*stopping)(void));
void switch_mtp_store_free(struct mtp_store *store);

RETRO_END_DECLS
#endif
