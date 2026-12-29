#ifndef FAKE_NFS_H
#define FAKE_NFS_H

#include <stdint.h>
#include <stddef.h>
#include <retro_miscellaneous.h>

/* An in-memory export standing in for net_nfs3.c, keeping its status
 * contract: each call leaves the server's answer in rnfs_get_status(),
 * or RNFS_STATUS_NONE when a call is made to fail unanswered. */

#define FAKE_NFS_MAX_NODES 64

enum fake_nfs_op
{
   FAKE_OP_OPEN = 0,
   FAKE_OP_READ,
   FAKE_OP_WRITE,
   FAKE_OP_CLOSE,
   FAKE_OP_STAT,
   FAKE_OP_UNLINK,
   FAKE_OP_MKDIR,
   FAKE_OP_RENAME,
   FAKE_OP_LINK,
   FAKE_OP_COUNT
};

typedef struct
{
   int      used;
   int      dir;
   char     path[PATH_MAX_LENGTH + 64];
   uint8_t *data;
   size_t   size;
   uint64_t mtime;   /* in ns: the clock ticks at every write */
   unsigned file;    /* a number that the links of one file share */
} fake_node_t;

typedef struct
{
   fake_node_t nodes[FAKE_NFS_MAX_NODES];
   unsigned    calls[FAKE_OP_COUNT];
   size_t      written;
   /* the fail_nth call of fail_op fails with fail_status */
   int         fail_op;
   unsigned    fail_nth;
   uint32_t    fail_status;
   /* with fail_path set, every fail_op call on that path fails instead */
   char        fail_path[PATH_MAX_LENGTH + 64];
   /* MKDIR finds the directory made by someone else first */
   int         mkdir_race;
   /* this directory cannot be listed; listings begun and not ended */
   const char *fail_opendir_of;
   int         open_dirs;
   int         close_drops;  /* a file closed lost its last byte */
   unsigned    files;
   int         wrote_linked; /* a file was written that has another name */
   long        brings;       /* how much of a file comes with its opening:
                              * 0 for 8, -1 for none */
   int         open_files;   /* handles that are not closed */
   unsigned    locks;        /* directories made for one, and ... */
   int         lock_goes_after; /* another's, gone after so many tries */
   const char *lock_leaves;  /* the save it changed before it went */
   int         no_locks;     /* none can be made */
   int         unlocked_change; /* a save was replaced or removed without */
   int         want_lock;    /* and that is looked for */
   unsigned    gets;         /* files opened to be read */
   unsigned    sames;        /* looked at and changed in one request */
   unsigned    places;       /* put where there is none in one, likewise */
   unsigned    aheads;       /* pieces sent and not waited for */
   int         ahead_ends;   /* no place for the one after so many */
   int         ahead_fails;  /* so many of them fail, as is told later */
   int         cuts;         /* listings end early, and say so */
   int         cut_connects; /* so many go once there */
   int silent_connects; /* get no answer, for 5 seconds */
   int         refuse_connects;
   unsigned    connects;
   unsigned    requests;
   unsigned    drop_at;      /* this one gets no answer, ... */
   int         drop_done;    /* ... and is done, or not */
   unsigned    drops;
   unsigned    away;         /* nor do so many after it */
   unsigned    unanswered;
   unsigned    puts;         /* files written in one request */
   int         put_says;     /* what the next one says instead */
   const char *race_to;      /* a file put here as a link to it is asked */
   const char *gap_of;       /* a look at this file after every change... */
   int         gaps;         /* ... that found none */
   uint64_t    clock;
   uint64_t    clock_step;   /* ns between two writes */
} fake_nfs_t;

extern fake_nfs_t fake_nfs;
/* What the server says to a link, or 0 to make it. Not of the export: a
 * reset leaves it. */
extern uint32_t fake_nfs_no_links;
/* Nor takes a file in one request, or says at its close what it is */
extern int fake_nfs_no_put;
/* 3 or 4: whether it looks at a file as it replaces it; and with 4, that it
 * does not after all */
extern unsigned fake_nfs_version;
extern int fake_nfs_no_same;

void         fake_nfs_reset(void);
void         fake_nfs_fail(int op, unsigned nth, uint32_t status);
void         fake_nfs_reset_fail(void);
void         fake_nfs_fail_path(int op, const char *path, uint32_t status);
fake_node_t *fake_nfs_find(const char *path);
fake_node_t *fake_nfs_put(const char *path, const char *text);
fake_node_t *fake_nfs_mkdir_node(const char *path);
void         fake_nfs_dir_now(const char *path);   /* made at this time */
unsigned     fake_nfs_count(void);

/* The test's: its clock goes on by @ms */
bool cloud_sync_wait(unsigned ms);

#endif
