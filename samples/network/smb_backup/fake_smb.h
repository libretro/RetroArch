#ifndef FAKE_SMB_H
#define FAKE_SMB_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#define FAKE_SMB_MAX_NODES 64

typedef struct
{
   bool     used;
   bool     dir;
   bool     held;               /* goes with the connection */
   char     path[512];
   uint8_t *data;
   size_t   len;
   size_t   pos;
   uint64_t mtime;              /* in ns: the clock ticks at every write */
} fake_node_t;

typedef struct
{
   fake_node_t nodes[FAKE_SMB_MAX_NODES];
   /* Failure switches: -1 / 0 mean "never". */
   long     fail_write_after;   /* total bytes after which writes fail */
   unsigned fail_rename_number; /* 1-based: which rename call fails */
   bool     fail_unlink;        /* unlinks of real files fail */
   bool     fail_unlink_tmp;    /* and those of an upload's own */
   const char *fail_stat_of;    /* a stat of this path gets EIO */
   bool     fail_close;         /* closes report a failed write */
   int      names_taken;        /* renames refused with EEXIST */
   bool     short_writes;       /* writes take less than they are given */
   long     read_ends_at;       /* reads end here, short of the size */
   size_t   written;
   unsigned renames;
   unsigned overs;              /* files replaced by a rename */
   uint64_t find_mtime;         /* the test's */
   bool     fail_stat_after_copy;
   unsigned opens;              /* files opened with their first content */
   long     brings;             /* how much of it comes, 0 for 8, -1 none */
   int      open_files;         /* handles that are not closed */
   unsigned aheads;             /* pieces sent and not waited for */
   int      ahead_ends;         /* no place for the one after so many */
   int      ahead_fails;        /* so many of them fail, as is told later */
   bool     ahead_lost;         /* and nothing is answered after that */
   unsigned requests;
   unsigned drop_at;            /* the connection is lost at this one, ... */
   bool     drop_done;          /* ... which is done, or not */
   bool     down;
   unsigned drops;
   unsigned drop_next;          /* and once more so many after that */
   bool     cuts;               /* listings end early, and say so */
   unsigned connects;
   int      refuse_connects;    /* so many */
   int      cut_connects;       /* so many go once there */
   int      silent_connects;    /* get no answer, for 5 seconds */
   int      told_connects;      /* are told no */
   uint64_t previous;           /* the session the last one named */
   unsigned puts;               /* files written in one message */
   int      put_says;           /* what the next one says instead */
   unsigned mkdirs;             /* asked for */
   unsigned locks;              /* directories made for one, and ... */
   int      lock_goes_after;    /* another's, gone after so many tries */
   const char *lock_leaves;     /* the save it changed before it went */
   int      no_locks;           /* none can be made */
   bool     unlocked_change;    /* a save was replaced or removed without */
   bool     want_lock;          /* and that is looked for */
   unsigned truncates;
   unsigned stats;
   unsigned copies;             /* asked for */
   const char *race_copy;       /* a file written or, with race_gone, ... */
   bool     race_gone;          /* ... removed once there is a copy of it */
   const char *gap_of;          /* a look at this file after every change... */
   unsigned gaps;               /* ... that found none */
   const char *race_to;         /* a file put here as a rename to it begins */
   const char *fail_opendir_of; /* this directory cannot be listed */
   unsigned opendirs;
   int      open_dirs;          /* listings begun and not ended */
   uint64_t clock;
   uint64_t clock_step;         /* ns between two writes */
   unsigned reads;              /* files opened to be read */
   bool     close_drops;        /* a file closed lost its last byte */
} fake_smb_t;

extern fake_smb_t fake_smb;
/* No rename replaces a file. Not of the share: a reset leaves it. */
extern bool fake_smb_no_over;
/* Nor does the share make a copy, likewise */
extern bool fake_smb_no_copy;
/* Nor takes a file in one message, or says at its close what it is */
extern bool fake_smb_no_put;
/* A lock outlives the connection it was made on */
extern bool fake_smb_plain_locks;

struct smb2_context *fake_smb_ctx(void);
void         fake_smb_reset(void);
fake_node_t *fake_smb_find(const char *path);
void         fake_smb_add_dir(const char *path);
void         fake_smb_dir_now(const char *path);   /* made at this time */
void         fake_smb_put(const char *path, const char *text);
bool         fake_smb_is(const char *path, const char *text);

/* The test's: its clock goes on by @ms */
bool cloud_sync_wait(unsigned ms);

#endif
