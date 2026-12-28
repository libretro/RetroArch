/* Portable, single-store MTP responder. */
#ifndef LIBRETRO_MTP_SERVER_H
#define LIBRETRO_MTP_SERVER_H

#include <stddef.h>
#include <stdint.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define MTP_STORE_ID 0x00010001u
#define MTP_ROOT 0xffffffffu
#define MTP_FILE 0x3000
#define MTP_FOLDER 0x3001

enum mtp_result
{
   MTP_OK = 0x2001,
   MTP_ERROR = 0x2002,
   MTP_INCOMPLETE = 0x2007,
   MTP_BAD_HANDLE = 0x2009,
   MTP_FULL = 0x200c,
   MTP_READ_ONLY = 0x200e,
   MTP_DENIED = 0x200f,
   MTP_BAD_PARENT = 0x201a,
   MTP_BAD_PARAMETER = 0x201d,
   MTP_BAD_NAME = 0xa803
};

/* Host byte order. Names are terminated UTF-16, up to 254 code units.
 * Handles must be unique and stable during a session, excluding 0 and
 * MTP_ROOT. Use parent 0 for top-level objects. */
struct mtp_object
{
   uint64_t size;
   /* Stable object identifier, independent of session handle. */
   uint64_t persistent_id;
   uint32_t handle;
   uint32_t parent;
   uint16_t format;
   uint16_t name[255];
};

/* Callbacks return an MTP result code. The store owns its handles and
 * enforces access policy, including confinement and filename collisions.
 * list must visit each object once, propagating visitor failures.
 * read and write transfer exactly count bytes on success.
 * For a writable store supply create, write and finish together. create
 * reserves a handle in object and stages a new file or directory. finish
 * publishes it on commit or discards it on cancellation. A failed commit
 * must also discard it. Optional operations are advertised individually.
 * relocate must reject cycles and return the new handle for copies. */
typedef uint16_t (*mtp_visit_t)(void *, const struct mtp_object *);
struct mtp_store
{
   void *userdata;
   uint16_t (*space)(void *, uint64_t *total, uint64_t *available);
   uint16_t (*list)(void *, mtp_visit_t, void *);
   uint16_t (*stat)(void *, uint32_t, struct mtp_object *);
   uint16_t (*read)(void *, uint32_t, uint64_t, void *, size_t);
   uint16_t (*create)(void *, struct mtp_object *);
   uint16_t (*write)(void *, uint32_t, uint64_t, const void *, size_t);
   uint16_t (*finish)(void *, uint32_t, int commit);
   uint16_t (*erase)(void *, uint32_t);
   uint16_t (*rename_object)(void *, uint32_t, const uint16_t *);
   uint16_t (*relocate)(void *, uint32_t, uint32_t parent, uint32_t *copy);
   /* Optional Android editing. begin_edit stages a copy. write, truncate
    * and finish then operate on the staged handle as for create. */
   uint16_t (*begin_edit)(void *, uint32_t);
   uint16_t (*truncate_object)(void *, uint32_t, uint64_t);
   /* Optional borrowed ASCII strings, at most 254 characters. */
   const char *model;
   const char *serial;
   /* Optional fast path for a single directory. Parent zero is the root. */
   uint16_t (*children)(void *, uint32_t parent, mtp_visit_t, void *);
};

/* The transport handles packet boundaries, including USB short packets.
 * Receive exactly count bytes, retaining any excess until the next call.
 * Coalesce sends until final terminates the current container. Return
 * nonzero on success, zero on truncation, disconnect or cancellation.
 * All buffers are borrowed for the duration of the callback only. */
struct mtp_io
{
   void *userdata;
   int (*receive)(void *, void *, size_t count);
   int (*send)(void *, const void *, size_t count, int final);
};

struct mtp_server;
/* One owner per connection. Call on an I/O worker. The store descriptor
 * is copied. Its userdata must outlive the server. */
struct mtp_server *mtp_server_new(const struct mtp_store *store);
/* Process one complete command container and its data and response phases.
 * Zero means framing or transport failure. Resynchronise the transport
 * before submitting another command. */
int mtp_server_step(struct mtp_server *, const struct mtp_io *);
void mtp_server_reset(struct mtp_server *);
void mtp_server_free(struct mtp_server *);

RETRO_END_DECLS
#endif
