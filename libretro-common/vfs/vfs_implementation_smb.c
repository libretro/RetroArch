/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2025 - The RetroArch Team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdio.h>
#include <stdint.h>  /* UINT32_MAX, INT64_MAX -- via compat shim on VC6 */
#include <string.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#ifdef HAVE_RETROSMB
#include <net/net_smb2_compat.h>
#else
/* a system libsmb2 (6.0 or later: the share enumeration API of
 * libsmb2-share-enum.h) */
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/libsmb2-raw.h>
#include <smb2/libsmb2-share-enum.h>
#endif
#include <net/net_socket.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <net/net_compat.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include <vfs/vfs_prefetch.h>
#include "vfs_implementation_smb.h"
#include "vfs_cfg_snapshot.h"
#include "vfs_quiet.h"
#ifdef HAVE_RETROSMB
#include "vfs_cancel_scope.h"
#endif


#define SMB_PREFIX "smb://"

#include "vfs_smb_discovery.h"

#include "vfs_smb_discovery.h"

#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

/* Older libsmb2 releases keep client contexts on a global list without
 * a lock. Serialise creation and destruction for those releases. */
#if defined(HAVE_THREADS) && !defined(HAVE_RETROSMB)
static retro_atomic_ptr_t smb_list_lock_ptr;   /* slock_t * */

static slock_t *smb_list_lock(void)
{
   slock_t *l = (slock_t*)retro_atomic_load_acquire_ptr(&smb_list_lock_ptr);
   if (!l)
   {
      slock_t *fresh = slock_new();
      if (!fresh)
         return NULL;
      if (retro_atomic_cas_ptr(&smb_list_lock_ptr, NULL, fresh))
         l = fresh;
      else
      {
         slock_free(fresh);             /* another thread published first */
         l = (slock_t*)retro_atomic_load_acquire_ptr(&smb_list_lock_ptr);
      }
   }
   return l;
}

struct smb2_context *smb_ctx_new(void)
{
   struct smb2_context *ctx;
   slock_t *l = smb_list_lock();
   if (!l)
      return NULL;
   slock_lock(l);
   ctx = smb2_init_context();
   slock_unlock(l);
   return ctx;
}

void smb_ctx_free(struct smb2_context *ctx)
{
   slock_t *l = smb_list_lock();
   if (!l)
      return;
   slock_lock(l);
   smb2_destroy_context(ctx);
   slock_unlock(l);
}

#else
struct smb2_context *smb_ctx_new(void)
{
   return smb2_init_context();
}

void smb_ctx_free(struct smb2_context *ctx)
{
   smb2_destroy_context(ctx);
}

#endif

/* The last dial or call had no answer from the server */
static retro_atomic_int_t smb_silent;
static vfs_quiet_t smb_quiet;

#ifdef HAVE_RETROSMB
#define smb_ctx_active(ctx)  smb2_context_active(ctx)
#define smb_timed_out(ctx, rc) rsmb_timed_out(SMB2_CTX(ctx))
#define smb_hang_up(ctx)     rsmb_hang_up(SMB2_CTX(ctx))

smb_cancel_t *smb_cancel_scope(smb_cancel_t *scope)
{
   return vfs_cancel_set(scope);
}

static bool smb_given_up(void)
{
   smb_cancel_t *scope = vfs_cancel_now();
   return scope && scope->cancelled && scope->cancelled(scope->userdata);
}

static void smb_bind_cancel(struct smb2_context *ctx)
{
   smb_cancel_t *scope = vfs_cancel_now();
   rsmb_set_cancel(SMB2_CTX(ctx), scope ? scope->cancelled : NULL,
         scope ? scope->userdata : NULL);
}
#else
/* Recent libsmb2 only lists server contexts as active. */
#define smb_ctx_active(ctx)  ((intptr_t)smb2_get_fd(ctx) != -1)
#define smb_timed_out(ctx, rc) ((rc) == -ETIMEDOUT)
#define smb_given_up() false
/* libsmb2 frees one without a word to the server */
#define smb_hang_up(ctx) ((void)0)
#endif

/* The connection pools, without a lock. A pool serves one connection
 * key (server, share, credentials); each slot is one connection and a
 * busy flag that a caller swaps from 0 to 1 to take the connection
 * alone. An SMB file or directory handle belongs to its session, so a
 * stream keeps its slot from open to close while stat and enumeration
 * borrow one per call. When every slot is busy, or no pool can be had
 * for the key, the caller connects privately for its own use: slower,
 * never blocked, never waiting behind someone else's stalled server.
 * Slots connect lazily, on first take.
 *
 * Pools live in a static table and are never freed, so a thread
 * holding a stale pool only ever touches valid memory. Each pool's
 * word carries its state above SMB_POOL_SHIFT and its users below: a
 * lookup in progress or a held slot. Only an idle pool is evicted,
 * and the last user out of a retired one closes its connections. */
#define SMB_MAX_SLOTS 16
#define SMB_MAX_POOLS 4

#define SMB_POOL_SHIFT     24
#define SMB_POOL_FREE      0
#define SMB_POOL_BUILDING  1
#define SMB_POOL_LIVE      2
#define SMB_POOL_RETIRED   3
#define SMB_POOL_RECLAIM   4
#define SMB_POOL_STATE(w)  ((w) >> SMB_POOL_SHIFT)
#define SMB_POOL_WORD(s)   ((s) << SMB_POOL_SHIFT)

struct smb_pool;

struct smb_slot
{
   struct smb2_context *ctx;
   struct smb_pool     *pool;
   retro_atomic_int_t   busy;
};

struct smb_conn_key
{
   unsigned timeout;
   unsigned num_contexts;
   unsigned auth_mode;
   char server_address[256];
   char share[256];
   char username[256];
   char password[256];
   char workgroup[256];
   char realm[128];
   char kdc[256];
   unsigned readahead;
};

struct smb_pool
{
   struct smb_slot     slots[SMB_MAX_SLOTS];
   struct smb_conn_key key;         /* fixed while the pool has users */
   retro_atomic_int_t  word;        /* state and users */
   retro_atomic_int_t  hash;        /* of key, read before taking a use */
   retro_atomic_int_t  auth_mode;   /* resolved by the first connect */
   /* the settings copy last found to match key (0: none): a take on
    * that copy and the key's share skips building and comparing a key */
   retro_atomic_int_t  gen;
   retro_atomic_int_t  failure;     /* enum smb_failure of the last connect */
   retro_atomic_int_t  key_sum;     /* of all of key, read without a use */
   unsigned            count;
};

static struct smb_pool    smb_pools[SMB_MAX_POOLS];
/* The settings as last handed over: a copy that never changes, held
 * between smb_cfg_enter() and smb_cfg_leave() (vfs_cfg_snapshot.h).
 * gen tells copies apart; 0 is never one. */
struct smb_cfg_snap
{
   vfs_cfg_hdr_t       hdr;
   struct smb_settings s;
   int                 gen;
   char                server_address[256];
   char                share[256];
   char                username[256];
   char                password[256];
   char                workgroup[256];
   char                subdir[PATH_MAX_LENGTH];
   char                realm[128];
   char                kdc[256];
   bool                share_fits;  /* share is all of it, and can be sent */
};
static vfs_cfg_slot_t     smb_cfg_slot;
static retro_atomic_int_t smb_cfg_gen;
/* Last error for smb_get_last_error(), kept as nfs_get_last_error()
 * keeps it: a writer takes a free ring slot, fills it and publishes
 * its index for the reader. The counter only says where to start
 * looking: once it wraps, two writers can start on the same slot, and
 * the slot's busy flag is what keeps one of them out. */
#define SMB_ERR_SLOTS 8
static char               smb_err_ring[SMB_ERR_SLOTS][256];
static retro_atomic_int_t smb_err_busy[SMB_ERR_SLOTS];
static retro_atomic_int_t smb_err_seq;
static retro_atomic_int_t smb_err_latest;

/* The settings copy (NULL: none), valid until smb_cfg_leave(*@h). */
static const struct smb_cfg_snap *smb_cfg_enter(vfs_cfg_hdr_t **h)
{
   *h = vfs_cfg_enter(&smb_cfg_slot);
   return (const struct smb_cfg_snap*)*h;
}

static void smb_cfg_leave(vfs_cfg_hdr_t *h)
{
   vfs_cfg_leave(&smb_cfg_slot, h);
}

/* "@what: @why", or @what alone when the client gave no reason. */
static void smb_note_error(const char *what, const char *why)
{
   int i;
   int slot   = retro_atomic_fetch_add_int(&smb_err_seq, 1);
   int latest = retro_atomic_load_acquire_int(&smb_err_latest)
              & (SMB_ERR_SLOTS - 1);
   /* Never the published slot, which a reader may be holding; with
    * every other one taken this message goes unrecorded */
   for (i = 0; i < SMB_ERR_SLOTS; i++, slot++)
   {
      slot &= (SMB_ERR_SLOTS - 1);
      if (     slot != latest
            && retro_atomic_cas_int(&smb_err_busy[slot], 0, 1))
         break;
   }
   if (i == SMB_ERR_SLOTS)
      return;
   strlcpy(smb_err_ring[slot], what, sizeof(smb_err_ring[slot]));
   if (why && *why)
   {
      strlcat(smb_err_ring[slot], ": ", sizeof(smb_err_ring[slot]));
      strlcat(smb_err_ring[slot], why, sizeof(smb_err_ring[slot]));
   }
   retro_atomic_store_release_int(&smb_err_latest, slot);
   retro_atomic_store_release_int(&smb_err_busy[slot], 0);
}

const char *smb_get_last_error(void)
{
   int slot = retro_atomic_load_acquire_int(&smb_err_latest);
   return smb_err_ring[slot & (SMB_ERR_SLOTS - 1)];
}

#ifdef HAVE_RETROSMB
/* The built-in client cuts a longer path, which then names another file */
#define smb_path_fits(path) rsmb_path_fits(path)
#else
/* Whether @path is UTF-8 throughout. libsmb2 has no bound on its length. */
static bool smb_path_fits(const char *path)
{
   const uint8_t *p = (const uint8_t*)path;
   while (*p)
   {
      unsigned more;
      if (*p < 0x80)
         more = 0;
      else if (*p >= 0xc2 && *p <= 0xdf)
         more = 1;
      else if (*p >= 0xe0 && *p <= 0xef)
         more = 2;
      else if (*p >= 0xf0 && *p <= 0xf4)
         more = 3;
      else
         return false;
      /* overlong, a surrogate, or past U+10FFFF */
      if (     (*p == 0xe0 && p[1] < 0xa0)
            || (*p == 0xed && p[1] > 0x9f)
            || (*p == 0xf0 && p[1] < 0x90)
            || (*p == 0xf4 && p[1] > 0x8f))
         return false;
      for (p++; more; more--, p++)
         if ((*p & 0xc0) != 0x80)
            return false;
   }
   return true;
}
#endif

/* Extracts the first path component after the server from an smb:// URL.
 * Returns its length, 0 when the URL names a server and nothing else; one
 * that is not under @len is not copied. */
static size_t smb_url_share(const char *path, char *s, size_t len)
{
   const char *p;
   const char *end;
   size_t _len;

   s[0] = '\0';

   if (!path || !string_starts_with(path, SMB_PREFIX))
      return 0;

   p = path + STRLEN_CONST(SMB_PREFIX);

   while (*p && *p != '/')
      p++;
   if (*p != '/')
      return 0;
   p++;

   end = p;
   while (*end && *end != '/')
      end++;

   _len = (size_t)(end - p);
   if (_len < len)
   {
      memcpy(s, p, _len);
      s[_len] = '\0';
   }
   return _len;
}

/* The share a path resolves to: a configured share covers every path, and
 * otherwise the share is the leading component of the URL itself, "" when
 * it has none. False for a share that cannot be asked for whole: what is
 * left of its name can be another share's. */
static bool smb_effective_share(const char *path, char *s, size_t len)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   bool set = snap && *snap->share;
   bool ok  = set && snap->share_fits;
   if (ok)
      strlcpy(s, snap->share, len);
   smb_cfg_leave(h);
   if (!set)
      ok = smb_url_share(path, s, len) < len && smb_path_fits(s);
   if (ok)
      return true;
   s[0] = '\0';
   smb_note_error("the share's name is too long or not UTF-8", NULL);
   return false;
}

/* @key for @share from the settings copy @cfg (NULL: none). */
static void smb_conn_key_fill_with(struct smb_conn_key *key,
      const struct smb_settings *cfg, const char *share)
{
   memset(key, 0, sizeof(*key));
   if (!cfg)
      return;
   if (share)
      strlcpy(key->share, share, sizeof(key->share));
   if (cfg->server_address)
      strlcpy(key->server_address, cfg->server_address, sizeof(key->server_address));
   if (cfg->username)
      strlcpy(key->username, cfg->username, sizeof(key->username));
   if (cfg->password)
      strlcpy(key->password, cfg->password, sizeof(key->password));
   if (cfg->workgroup)
      strlcpy(key->workgroup, cfg->workgroup, sizeof(key->workgroup));
   if (cfg->realm)
      strlcpy(key->realm, cfg->realm, sizeof(key->realm));
   if (cfg->kdc)
      strlcpy(key->kdc, cfg->kdc, sizeof(key->kdc));
   key->timeout      = cfg->timeout ? cfg->timeout : RETRO_SMB2_DEFAULT_CLIENT_TIMEOUT;
   key->num_contexts = cfg->num_contexts ? cfg->num_contexts : RETRO_SMB2_DEFAULT_MAX_CLIENTS;
   key->auth_mode    = cfg->auth_mode;
   key->readahead    = cfg->readahead;
}

static void smb_conn_key_fill(struct smb_conn_key *key, const char *share)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   smb_conn_key_fill_with(key, snap ? &snap->s : NULL, share);
   smb_cfg_leave(h);
}

/* Why the connect on @ctx failed. */
static int smb_failure_of(struct smb2_context *ctx)
{
#ifdef HAVE_RETROSMB
   switch (smb2_get_phase(ctx))
   {
      case RSMB_PHASE_RESOLVE:
         return SMB_FAILURE_RESOLVE;
      case RSMB_PHASE_CONNECT:
         return SMB_FAILURE_CONNECT;
      case RSMB_PHASE_TREE:
         return SMB_FAILURE_SHARE;
      default:
         /* the session; none: a KRB5 request with no realm or ticket */
         break;
   }
   return SMB_FAILURE_LOGIN;
#else
   switch ((uint32_t)smb2_get_nterror(ctx))
   {
      case SMB2_STATUS_LOGON_FAILURE:
      case SMB2_STATUS_ACCOUNT_RESTRICTION:
      case SMB2_STATUS_PASSWORD_EXPIRED:
      case SMB2_STATUS_ACCOUNT_DISABLED:
         return SMB_FAILURE_LOGIN;
      case SMB2_STATUS_BAD_NETWORK_NAME:
      case SMB2_STATUS_ACCESS_DENIED:
      case SMB2_STATUS_NETWORK_ACCESS_DENIED:
         return SMB_FAILURE_SHARE;
      default:
         /* 0 too: a failed lookup, refused or timed out connect */
         break;
   }
   return SMB_FAILURE_CONNECT;
#endif
}

/* A context set up from @key with @auth, connected to the key's share;
 * on failure *@failure says why. */
static struct smb2_context *smb_connect_with(const struct smb_conn_key *key, int auth,
      int *failure)
{
   struct smb2_context *ctx = smb_ctx_new();
   const char *username = *key->username ? key->username : NULL;
   if (!ctx)
   {
      smb_note_error("out of memory", NULL);
      return NULL;
   }
#ifdef HAVE_RETROSMB
   smb_bind_cancel(ctx);
#endif
   if (username)
      smb2_set_user(ctx, username);
   if (*key->password)
      smb2_set_password(ctx, key->password);
   if (*key->workgroup)
      smb2_set_domain(ctx, key->workgroup);
   smb2_set_timeout(ctx, key->timeout);
   smb2_set_security_mode(ctx, auth);
   smb2_set_authentication(ctx, auth);
#ifdef HAVE_RETROSMB
   smb2_set_kerberos(ctx, key->realm, key->kdc, 0);
   /* 0 is off: one request per read, as before read-ahead existed */
   smb2_set_readahead(ctx, key->readahead * 1024);
#endif
   if (smb2_connect_share(ctx, key->server_address, key->share, username) < 0)
   {
      char what[192];
      snprintf(what, sizeof(what), "connect to %.64s, share %.64s (%s)",
            key->server_address, key->share,
            auth == RETRO_SMB2_SEC_KRB5 ? "Kerberos" : "NTLMSSP");
      smb_note_error(what, smb2_get_error(ctx));
      *failure = smb_failure_of(ctx);
      smb_ctx_free(ctx);
      return NULL;
   }
   return ctx;
}

/* Connect for @key in *@auth_mode, or - when undefined - Kerberos
 * first and NTLMSSP after it, the first success settling the mode.
 * *@failure gets the outcome, the last attempt's. */
static struct smb2_context *smb_create_context(const struct smb_conn_key *key,
      retro_atomic_int_t *auth_mode, retro_atomic_int_t *failure)
{
   int mode = retro_atomic_load_acquire_int(auth_mode);
   int why  = SMB_FAILURE_UNKNOWN;
   int began = vfs_quiet_time();
   struct smb2_context *ctx;
   if (mode != RETRO_SMB2_SEC_UNDEFINED)
      ctx = smb_connect_with(key, mode, &why);
   else if ((ctx = smb_connect_with(key, RETRO_SMB2_SEC_KRB5, &why)))
      retro_atomic_store_release_int(auth_mode, RETRO_SMB2_SEC_KRB5);
#ifdef HAVE_RETROSMB
   /* the server itself did not answer: it would not in the other mode */
   else if (why == SMB_FAILURE_CONNECT || why == SMB_FAILURE_RESOLVE)
      ;
#endif
   else if ((ctx = smb_connect_with(key, RETRO_SMB2_SEC_NTLMSSP, &why)))
      retro_atomic_store_release_int(auth_mode, RETRO_SMB2_SEC_NTLMSSP);
   retro_atomic_store_release_int(failure, ctx ? SMB_FAILURE_CONNECTED : why);
   retro_atomic_store_release_int(&smb_silent, !ctx && why == SMB_FAILURE_CONNECT);
   /* One that failed sooner was refused. What is made is only as good
    * as the calls on it: smb_give() has the answer. */
   if (     !ctx && why == SMB_FAILURE_CONNECT && !smb_given_up()
         && vfs_quiet_time() - began >= 2)
      vfs_quiet_add(&smb_quiet, key->server_address);
   return ctx;
}

/* Closes a retired pool with no users left and frees its entry; the
 * claim makes one caller do it. A lookup arriving meanwhile finds the
 * state not live and leaves again. */
static void smb_pool_reclaim(struct smb_pool *p)
{
   unsigned i;
   if (!retro_atomic_cas_int(&p->word, SMB_POOL_WORD(SMB_POOL_RETIRED),
            SMB_POOL_WORD(SMB_POOL_RECLAIM)))
      return;
   for (i = 0; i < SMB_MAX_SLOTS; i++)
      if (p->slots[i].ctx)
      {
         /* No goodbye to a server that leaves calls unanswered: each
          * connection would wait for one */
         if (retro_atomic_load_acquire_int(&smb_silent))
            smb_hang_up(p->slots[i].ctx);
         else
         {
            smb2_disconnect_share(p->slots[i].ctx);
            if (smb_timed_out(p->slots[i].ctx, 0))
               retro_atomic_store_release_int(&smb_silent, 1);
         }
         smb_ctx_free(p->slots[i].ctx);
         p->slots[i].ctx = NULL;
      }
   retro_atomic_fetch_sub_int(&p->word, SMB_POOL_WORD(SMB_POOL_RECLAIM));
}

static void smb_pool_put(struct smb_pool *p)
{
   if (retro_atomic_fetch_sub_int(&p->word, 1) - 1
         == SMB_POOL_WORD(SMB_POOL_RETIRED))
      smb_pool_reclaim(p);
}

/* A use of @p, while it is live. */
static bool smb_pool_get(struct smb_pool *p)
{
   if (SMB_POOL_STATE(retro_atomic_fetch_add_int(&p->word, 1))
         == SMB_POOL_LIVE)
      return true;
   smb_pool_put(p);
   return false;
}

/* Stops new uses of @p; its connections close with the last one out. */
static void smb_pool_retire(struct smb_pool *p)
{
   int w = retro_atomic_load_acquire_int(&p->word);
   while (SMB_POOL_STATE(w) == SMB_POOL_LIVE)
   {
      if (retro_atomic_cas_int(&p->word, w,
               w + SMB_POOL_WORD(SMB_POOL_RETIRED - SMB_POOL_LIVE)))
      {
         if (w == SMB_POOL_WORD(SMB_POOL_LIVE))
            smb_pool_reclaim(p);
         return;
      }
      w = retro_atomic_load_acquire_int(&p->word);
   }
}

/* A filter ahead of the key compare: what differs between pools. */
static int smb_key_hash(const struct smb_conn_key *key)
{
   const char *s[3];
   const char *c;
   uint32_t    h = 2166136261u;
   unsigned    i;
   s[0] = key->share;
   s[1] = key->server_address;
   s[2] = key->username;
   for (i = 0; i < 3; i++)
   {
      for (c = s[i]; *c; c++)
         h = (h ^ (uint8_t)*c) * 16777619u;
      h = (h ^ 0xff) * 16777619u;
   }
   return (int)h;
}

/* All of @key: smb_url_failure() finds a pool without a use, so it
 * must not read the pool's key. */
static int smb_key_sum(const struct smb_conn_key *key)
{
   const uint8_t *b = (const uint8_t*)key;
   uint32_t       h = 2166136261u;
   size_t         i;
   for (i = 0; i < sizeof(*key); i++)
      h = (h ^ b[i]) * 16777619u;
   return (int)h;
}

/* A use of the live pool for @key, or NULL. */
static struct smb_pool *smb_pool_find(const struct smb_conn_key *key, int h)
{
   unsigned i;
   for (i = 0; i < SMB_MAX_POOLS; i++)
   {
      struct smb_pool *p = &smb_pools[i];
      if (   SMB_POOL_STATE(retro_atomic_load_acquire_int(&p->word)) == SMB_POOL_LIVE
          && retro_atomic_load_acquire_int(&p->hash) == h
          && smb_pool_get(p))
      {
         if (!memcmp(&p->key, key, sizeof(*key)))
            return p;
         smb_pool_put(p);
      }
   }
   return NULL;
}

/* A use of the pool for @key: the live one, else one built in a free
 * entry, else in an idle one evicted for it. NULL when every entry has
 * users, and the caller connects privately. */
static struct smb_pool *smb_pool_for(const struct smb_conn_key *key)
{
   int      h = smb_key_hash(key);
   unsigned i, pass;
   struct smb_pool *p;
   if ((p = smb_pool_find(key, h)))
      return p;
   if (!network_init())
      return NULL;
   for (pass = 0; pass < 2; pass++)
      for (i = 0; i < SMB_MAX_POOLS; i++)
      {
         unsigned j;
         p = &smb_pools[i];
         if (pass && retro_atomic_cas_int(&p->word,
                  SMB_POOL_WORD(SMB_POOL_LIVE), SMB_POOL_WORD(SMB_POOL_RETIRED)))
            smb_pool_reclaim(p);
         if (!retro_atomic_cas_int(&p->word,
                  SMB_POOL_WORD(SMB_POOL_FREE), SMB_POOL_WORD(SMB_POOL_BUILDING)))
            continue;
         p->key   = *key;
         retro_atomic_store_release_int(&p->gen, 0);
         p->count = key->num_contexts > SMB_MAX_SLOTS
               ? SMB_MAX_SLOTS : key->num_contexts;
         for (j = 0; j < SMB_MAX_SLOTS; j++)
            p->slots[j].pool = p;
         retro_atomic_store_release_int(&p->auth_mode, (int)key->auth_mode);
         retro_atomic_store_release_int(&p->failure, SMB_FAILURE_UNKNOWN);
         retro_atomic_store_release_int(&p->key_sum, smb_key_sum(key));
         retro_atomic_store_release_int(&p->hash, h);
         /* live, with this caller's use */
         retro_atomic_fetch_add_int(&p->word,
               SMB_POOL_WORD(SMB_POOL_LIVE - SMB_POOL_BUILDING) + 1);
         return p;
      }
   return NULL;
}

/* A use of the live pool last matched to settings copy @gen and built
 * for @share, or NULL: no key built, no key compared. */
static struct smb_pool *smb_pool_find_gen(int gen, const char *share)
{
   unsigned i;
   for (i = 0; i < SMB_MAX_POOLS; i++)
   {
      struct smb_pool *p = &smb_pools[i];
      if (   retro_atomic_load_acquire_int(&p->gen) == gen
          && SMB_POOL_STATE(retro_atomic_load_acquire_int(&p->word)) == SMB_POOL_LIVE
          && smb_pool_get(p))
      {
         /* the use holds the key still; the copy may have moved on */
         if (   retro_atomic_load_acquire_int(&p->gen) == gen
             && string_is_equal(p->key.share, share ? share : ""))
            return p;
         smb_pool_put(p);
      }
   }
   return NULL;
}

/* The auth mode a live pool on @server settled for @user, else @mode. */
static int smb_settled_mode(const char *server, const char *user, int mode)
{
   unsigned i;
   if (mode != RETRO_SMB2_SEC_UNDEFINED)
      return mode;
   for (i = 0; i < SMB_MAX_POOLS; i++)
   {
      struct smb_pool *p = &smb_pools[i];
      if (   SMB_POOL_STATE(retro_atomic_load_acquire_int(&p->word)) == SMB_POOL_LIVE
          && smb_pool_get(p))
      {
         if (   string_is_equal(p->key.server_address, server)
             && string_is_equal(p->key.username, user ? user : ""))
            mode = retro_atomic_load_acquire_int(&p->auth_mode);
         smb_pool_put(p);
         if (mode != RETRO_SMB2_SEC_UNDEFINED)
            break;
      }
   }
   return mode;
}

#define SMB_SNAP_STR(field) \
   if (new_cfg->field) \
      strlcpy(snap->field, new_cfg->field, sizeof(snap->field)); \
   snap->s.field = snap->field

/* @new_cfg is copied, strings included, so the caller may change or
 * free it at once. */
bool smb_init_cfg(const struct smb_settings *new_cfg)
{
   struct smb_cfg_snap *snap = NULL;
   if (new_cfg)
   {
      if (!(snap = (struct smb_cfg_snap*)calloc(1, sizeof(*snap))))
         return false;
      snap->s = *new_cfg;
      SMB_SNAP_STR(server_address);
      SMB_SNAP_STR(share);
      SMB_SNAP_STR(username);
      SMB_SNAP_STR(password);
      SMB_SNAP_STR(workgroup);
      SMB_SNAP_STR(subdir);
      SMB_SNAP_STR(realm);
      SMB_SNAP_STR(kdc);
      snap->share_fits = !new_cfg->share
            || (   strlen(new_cfg->share) < sizeof(snap->share)
                && smb_path_fits(new_cfg->share));
      snap->gen = retro_atomic_fetch_add_int(&smb_cfg_gen, 1) + 1;
      if (!snap->gen)           /* past a wrap: 0 means none */
         snap->gen = retro_atomic_fetch_add_int(&smb_cfg_gen, 1) + 1;
   }
   vfs_cfg_publish(&smb_cfg_slot, snap ? &snap->hdr : NULL);
   vfs_quiet_clear(&smb_quiet);
   return true;
}

unsigned smb_settings_generation(void)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   unsigned gen = snap ? (unsigned)snap->gen : 0;
   smb_cfg_leave(h);
   return gen;
}

/* No use is taken, as giving one back can close a retired pool's
 * connections; an entry rebuilt meanwhile gives at worst a stale code. */
enum smb_failure smb_url_failure(const char *url)
{
   struct smb_conn_key key;
   unsigned            i;
   int                 sum;
   smb_conn_key_fill(&key, NULL);
   if (!smb_effective_share(url, key.share, sizeof(key.share)))
      return SMB_FAILURE_SHARE;
   sum = smb_key_sum(&key);
   for (i = 0; i < SMB_MAX_POOLS; i++)
   {
      struct smb_pool *p = &smb_pools[i];
      if (   SMB_POOL_STATE(retro_atomic_load_acquire_int(&p->word)) == SMB_POOL_LIVE
          && retro_atomic_load_acquire_int(&p->key_sum) == sum)
         return (enum smb_failure)retro_atomic_load_acquire_int(&p->failure);
   }
   return SMB_FAILURE_UNKNOWN;
}

/* The host a URL names is not compared: every URL is read from the
 * configured server, so a playlist saved under an older server
 * address still refreshes. */
enum smb_url_result smb_url_check(const char *url, char *detail, size_t len)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   enum smb_url_result r = SMB_URL_OK;
   char got[256];
   detail[0] = '\0';
   if (!snap || !*snap->server_address)
      r = SMB_URL_NO_SERVER;
   /* an empty URL share differs too: the VFS would read the
    * configured share in its place */
   else if (   *snap->share
            && (   !smb_url_share(url, got, sizeof(got))
                || !string_is_equal_case_insensitive(got, snap->share)))
   {
      strlcpy(detail, snap->share, len);
      r = SMB_URL_SHARE_DIFFERS;
   }
   smb_cfg_leave(h);
   return r;
}

/* A private connection for @key, owned by the caller; the outcome is
 * recorded on @key's pool when there is one. */
static struct smb2_context *smb_connect_private(const struct smb_conn_key *key)
{
   retro_atomic_int_t   mode;
   retro_atomic_int_t   failure;
   struct smb2_context *ctx;
   struct smb_pool     *p;
   if (!*key->server_address || !network_init())
   {
      smb_note_error(*key->server_address ? "network init failed"
            : "no SMB server set", NULL);
      return NULL;
   }
   retro_atomic_int_init(&mode, smb_settled_mode(key->server_address,
            key->username, (int)key->auth_mode));
   retro_atomic_int_init(&failure, SMB_FAILURE_UNKNOWN);
   ctx = smb_create_context(key, &mode, &failure);
   if ((p = smb_pool_find(key, smb_key_hash(key))))
   {
      retro_atomic_store_release_int(&p->failure,
            retro_atomic_load_acquire_int(&failure));
      smb_pool_put(p);
   }
   return ctx;
}

/* A connection to @want_share for one caller. *slot is the pool slot
 * held, or NULL for a private connection the caller owns. With
 * @reading, none is made to a server that has gone quiet. */
static struct smb2_context *smb_take(const char *want_share, struct smb_slot **slot,
      bool reading)
{
   struct smb_conn_key key;
   struct smb_pool    *pool;
   struct smb2_context *ctx;
   unsigned            i;
   vfs_cfg_hdr_t      *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);

   *slot = NULL;
   if (!snap || !*snap->server_address)
   {
      smb_cfg_leave(h);
      smb_note_error("no SMB server set", NULL);
      return NULL;
   }
   reading = reading && vfs_quiet_now(&smb_quiet, snap->server_address,
         VFS_QUIET_WAITS);
   /* the pool this copy of the settings already found: nothing to
    * build or compare; else the key, and the pool it names */
   if (!(pool = smb_pool_find_gen(snap->gen, want_share)))
   {
      smb_conn_key_fill_with(&key, &snap->s, want_share);
      if ((pool = smb_pool_for(&key)))
         retro_atomic_store_release_int(&pool->gen, snap->gen);
   }
   if (pool)
   {
      for (i = 0; i < pool->count; i++)
      {
         struct smb_slot *sl = &pool->slots[i];
         if (!retro_atomic_cas_int(&sl->busy, 0, 1))
            continue;
         if (!sl->ctx || !smb_ctx_active(sl->ctx))
         {
            if (sl->ctx)
               smb_ctx_free(sl->ctx);
            sl->ctx = reading ? NULL : smb_create_context(&pool->key,
                  &pool->auth_mode, &pool->failure);
         }
         if (sl->ctx)
         {
#ifdef HAVE_RETROSMB
            smb_bind_cancel(sl->ctx);
#endif
            *slot = sl;                  /* the slot keeps the use */
            smb_cfg_leave(h);
            return sl->ctx;
         }
         retro_atomic_store_release_int(&sl->busy, 0);
         smb_pool_put(pool);
         smb_cfg_leave(h);
         return NULL;                    /* the server is not answering */
      }
      smb_pool_put(pool);
   }
   /* every slot busy, or no pool to be had: a private connection */
   if (reading)
   {
      smb_cfg_leave(h);
      return NULL;
   }
   smb_conn_key_fill_with(&key, &snap->s, want_share);
   ctx = smb_connect_private(&key);
   smb_cfg_leave(h);
   return ctx;
}

/* Whether the last call on @ctx had an answer */
static void smb_note_answer(struct smb2_context *ctx, struct smb_slot *slot)
{
   bool silent = smb_timed_out(ctx, 0) != 0;
   retro_atomic_store_release_int(&smb_silent, silent);
   if (!silent)
      vfs_quiet_clear(&smb_quiet);
   else if (slot)
      vfs_quiet_add(&smb_quiet, slot->pool->key.server_address);
}

static void smb_give(struct smb2_context *ctx, struct smb_slot *slot)
{
   if (ctx)
      smb_note_answer(ctx, slot);
#ifdef HAVE_RETROSMB
   if (ctx)
      rsmb_set_cancel(SMB2_CTX(ctx), NULL, NULL);
#endif
   if (slot)
   {
      retro_atomic_store_release_int(&slot->busy, 0);
      smb_pool_put(slot->pool);
   }
   else if (ctx)
   {
      smb2_disconnect_share(ctx);
      smb_ctx_free(ctx);
   }
}

/* A dead transport while a slot is held: reconnect it in place (the
 * holder is the only user) or, for a private connection, afresh.
 * *dead is set when the transport is gone and could not be replaced. */
static struct smb2_context *smb_heal(struct smb2_context *ctx, struct smb_slot *slot,
      const char *want_share, bool *dead)
{
   struct smb2_context *fresh;
   *dead = false;
   if (smb2_echo(ctx) == 0)
      return NULL;
   if (slot)
      fresh = smb_create_context(&slot->pool->key, &slot->pool->auth_mode,
            &slot->pool->failure);
   else
   {
      struct smb_conn_key key;
      smb_conn_key_fill(&key, want_share);
      fresh = smb_connect_private(&key);
   }
   if (!fresh)
   {
      *dead = true;
      return NULL;
   }
   smb_ctx_free(ctx);
   if (slot)
      slot->ctx = fresh;
   return fresh;
}

/* Gives back a connection a failed call holds; a dead one is freed
 * without the round trips of a goodbye, a pooled one reconnected on
 * its next take. */
static void smb_drop(struct smb2_context *ctx, struct smb_slot *slot, bool dead)
{
   if (dead)
   {
      if (smb_timed_out(ctx, 0))
         smb_note_answer(ctx, slot);
      retro_atomic_store_release_int(&smb_silent, 1);
      smb_ctx_free(ctx);
      if (!slot)
         return;
      slot->ctx = NULL;
      ctx = NULL;
   }
   smb_give(ctx, slot);
}

/* Share enumeration borrows an exclusive IPC$ pool slot. */
#ifndef HAVE_RETROSMB
/* libsmb2 changed its share enumeration types in place (upstream
 * 48e2461, 2026-10-01): the srvsvc_* structures, SHARE_INFO_1 and
 * SRVSVC_SHARE_TYPE_* gave way to a flat smb2_share_enum_reply,
 * SMB2_SHARE_INFO_1 and SMB2_SHARE_TYPE_*. The call and the level-1
 * fields used here are the same in both, so map the names. */
#ifdef SMB2_SHARE_TYPE_DISKTREE
typedef struct smb2_share_enum_reply smb_share_rep_t;
typedef struct smb2_share_info_1     smb_share_info1_t;
#define SMB_SHARE_LEVEL_1         SMB2_SHARE_INFO_1
#define SMB_STYPE_DISKTREE        SMB2_SHARE_TYPE_DISKTREE
#define SMB_STYPE_HIDDEN          SMB2_SHARE_TYPE_HIDDEN
#define SMB_STYPE_TEMPORARY       SMB2_SHARE_TYPE_TEMPORARY
#define SMB_REP_COUNT(rep)        ((rep)->entries_read)
#define SMB_REP_INFO1(rep)        ((rep)->share_info.info_1)
#else
typedef struct srvsvc_NetrShareEnum_rep smb_share_rep_t;
typedef struct srvsvc_SHARE_INFO_1      smb_share_info1_t;
#define SMB_SHARE_LEVEL_1         SHARE_INFO_1
#define SMB_STYPE_DISKTREE        SRVSVC_SHARE_TYPE_DISKTREE
#define SMB_STYPE_HIDDEN          SRVSVC_SHARE_TYPE_HIDDEN
#define SMB_STYPE_TEMPORARY       SRVSVC_SHARE_TYPE_TEMPORARY
#define SMB_REP_COUNT(rep)        ((rep)->ses.ShareEnum.Level1.EntriesRead)
#define SMB_REP_INFO1(rep)        ((rep)->ses.ShareEnum.Level1.share_info_1)
#endif

struct smb_enum_state
{
   smb_share_rep_t *rep;
   int status;
   bool finished;
};

static void smb_share_enum_cb(struct smb2_context *ctx, int status,
      void *command_data, void *private_data)
{
   struct smb_enum_state *state = (struct smb_enum_state*)private_data;

   (void)ctx;

   state->status   = status;
   state->rep      = (smb_share_rep_t*)command_data;
   state->finished = true;
}

static int smb_wait_for_reply(struct smb2_context *ctx,
      const bool *finished, unsigned timeout)
{
   time_t start = time(NULL);

   while (!*finished)
   {
      struct pollfd pfd;

      pfd.fd      = smb2_get_fd(ctx);
      pfd.events  = (short)smb2_which_events(ctx);
      pfd.revents = 0;

      if (socket_poll(&pfd, 1, 1000) < 0)
         return -1;
      if ((unsigned)(time(NULL) - start) > timeout)
         return -1;
      if (pfd.revents == 0)
         continue;
      if (smb2_service(ctx, pfd.revents) < 0)
         return -1;
   }

   return 0;
}

#endif

static void smb_free_share_list(char **shares, unsigned count)
{
   unsigned i;

   if (!shares)
      return;

   for (i = 0; i < count; i++)
      free(shares[i]);
   free(shares);
}

#ifdef HAVE_RETROSMB
/* Collects the disk shares the server exports through the built-in
 * client's NetrShareEnum. Hidden and administrative shares are left
 * out, as are printer, device and IPC entries. */
static bool smb_enum_shares_with(const struct smb_settings *smb_cfg,
      char ***out, unsigned *out_count)
{
   struct smb2_context *ctx;
   struct smb_slot *slot;
   struct rsmb_share *list;
   char **shares;
   unsigned count = 0;
   int      n, i;
   bool retried = false;

   (void)smb_cfg;
   *out       = NULL;
   *out_count = 0;

   if (!network_init() || !(ctx = smb_take("IPC$", &slot, false)))
      return false;
   if (!(list = (struct rsmb_share*)calloc(256, sizeof(*list))))
   {
      smb_give(ctx, slot);
      return false;
   }
retry:
   n = rsmb_enum_shares(SMB2_CTX(ctx), list, 256);
   if (n <= 0)
   {
      smb_note_error("share list", smb2_get_error(ctx));
      smb_drop(ctx, slot, true);
      if (!retried)
      {
         retried = true;
         if ((ctx = smb_take("IPC$", &slot, false)))
            goto retry;
      }
      free(list);
      return false;
   }
   smb_give(ctx, slot);
   if (n <= 0 || !(shares = (char**)calloc((size_t)n, sizeof(char*))))
   {
      free(list);
      return false;
   }
   if (n > 256)
      n = 256;
   for (i = 0; i < n; i++)
   {
      const char *name = list[i].name;
      size_t _len;
      if (!*name || (list[i].type & 3) != 0 || (list[i].type & 0xc0000000u)
            || name[strlen(name) - 1] == '$')
         continue;
      _len = strlen(name) + 1;
      if (!(shares[count] = (char*)malloc(_len)))
         break;
      memcpy(shares[count], name, _len);
      count++;
   }
   free(list);
   if (count == 0)
   {
      smb_note_error("share list: no disk shares", NULL);
      smb_free_share_list(shares, count);
      return false;
   }
   *out       = shares;
   *out_count = count;
   return true;
}
#else
/* Collects the disk shares the server exports.  Hidden and administrative
 * shares are left out, as are printer, device and IPC entries. */
static bool smb_enum_shares_with(const struct smb_settings *smb_cfg,
      char ***out, unsigned *out_count)
{
   struct smb_enum_state state;
   struct smb2_context *ctx;
   struct smb_slot *slot;
   bool retried = false;
   const smb_share_info1_t *info1;
   uint32_t entries;
   char **shares;
   unsigned count = 0;
   unsigned i;
   unsigned timeout;

   *out       = NULL;
   *out_count = 0;

   if (!network_init() || !(ctx = smb_take("IPC$", &slot, false)))
      return false;
   timeout = smb_cfg && smb_cfg->timeout
         ? smb_cfg->timeout : RETRO_SMB2_DEFAULT_CLIENT_TIMEOUT;
retry:
   memset(&state, 0, sizeof(state));

   if (smb2_share_enum_async(ctx, SMB_SHARE_LEVEL_1,
            smb_share_enum_cb, &state) != 0)
   {
      smb_note_error("share list", smb2_get_error(ctx));
      goto failed;
   }

   if (smb_wait_for_reply(ctx, &state.finished, timeout) < 0
         || state.status != 0 || !state.rep)
   {
      smb_note_error(state.finished ? "share list" : "share list: no reply",
            smb2_get_error(ctx));
      goto failed;
   }

   info1   = SMB_REP_INFO1(state.rep);
   entries = SMB_REP_COUNT(state.rep);

   if (!info1 || entries == 0)
   {
      smb2_free_data(ctx, state.rep);
      smb_give(ctx, slot);
      return false;
   }

   if (!(shares = (char**)calloc(entries, sizeof(char*))))
   {
      smb2_free_data(ctx, state.rep);
      smb_give(ctx, slot);
      return false;
   }

   for (i = 0; i < entries; i++)
   {
      const smb_share_info1_t *info = &info1[i];
      const char *name = info->netname;

      if (!name || !*name)
         continue;
      if ((info->type & 3) != SMB_STYPE_DISKTREE)
         continue;
      if (info->type & (SMB_STYPE_HIDDEN | SMB_STYPE_TEMPORARY))
         continue;
      if (name[strlen(name) - 1] == '$')
         continue;

      {
         size_t _len = strlen(name) + 1;

         if (!(shares[count] = (char*)malloc(_len)))
            break;
         memcpy(shares[count], name, _len);
         count++;
      }
   }

   smb2_free_data(ctx, state.rep);
   smb_give(ctx, slot);

   if (count == 0)
   {
      smb_note_error("share list: no disk shares", NULL);
      smb_free_share_list(shares, count);
      return false;
   }

   *out       = shares;
   *out_count = count;
   return true;

failed:
   if (state.rep)
      smb2_free_data(ctx, state.rep);
   /* Destroy pending callbacks while their stack-owned state is live. */
   smb_drop(ctx, slot, true);
   if (!retried)
   {
      retried = true;
      if ((ctx = smb_take("IPC$", &slot, false)))
         goto retry;
   }
   return false;
}
#endif

void smb_shutdown(void)
{
   unsigned i;
   /* A pool still in use - an open stream nobody closed, a task the
    * exit's drain left stuck on a dead share - closes with its last
    * user instead of under them. */
   for (i = 0; i < SMB_MAX_POOLS; i++)
      smb_pool_retire(&smb_pools[i]);
}

/* Build full SMB path from settings */
static bool smb_build_path_with(const struct smb_settings *smb_cfg,
      char *dest, size_t dest_size, const char *relative_path)
{
   char temp_path[PATH_MAX_LENGTH];
   const char *p;

   /* If already has smb:// prefix, extract just the path component */
   if (string_starts_with(relative_path, SMB_PREFIX))
   {
      p = relative_path + strlen(SMB_PREFIX);
      /* Skip server */
      while (*p && *p != '/')
         p++;
      if (*p == '/')
         p++;
      /* Skip share */
      while (*p && *p != '/')
         p++;

      return strlcpy(dest, p, dest_size) < dest_size;
   }

   /* Build path from settings */
   temp_path[0] = '\0';

   {
      size_t _len = 0;
      size_t sz   = sizeof(temp_path);

      /* Add base folder if specified */
      if (smb_cfg && smb_cfg->subdir && *smb_cfg->subdir)
      {
         _len = strlcpy(temp_path, smb_cfg->subdir, sz);
         if (_len >= sz)
            return false;
         if (_len > 0 && temp_path[_len - 1] != '/')
         {
            if (_len + 1 >= sz)
               return false;
            temp_path[_len++] = '/';
            temp_path[_len  ] = '\0';
         }
      }

      /* Add relative path if provided */
      if (relative_path && relative_path[0])
      {
         if (relative_path[0] == '/')
            relative_path++;
         if (strlcpy(temp_path + _len, relative_path, sz - _len) >= sz - _len)
            return false;
      }
   }

   return strlcpy(dest, temp_path, dest_size) < dest_size;
}

/* The background prefetcher of a read-only stream: a connection and a
 * handle of its own, so its fetches never wait on the reader's. */
struct smb_prefetch
{
   struct vfs_prefetch *p;
   struct smb2_context *ctx;
   struct smb_slot     *slot;
   struct smb2fh       *fh;
   uint64_t             from_window;  /* octets served by the prefetcher */
   uint64_t             direct;       /* octets it missed, read directly */
};

/* What the prefetchers served and missed, in KiB, over the streams
 * closed since smb_take_readahead_stats() last took them. */
static retro_atomic_int_t smb_ra_window_kib;
static retro_atomic_int_t smb_ra_direct_kib;

void smb_take_readahead_stats(unsigned *window_kib, unsigned *direct_kib)
{
   *window_kib = (unsigned)retro_atomic_exchange_int(&smb_ra_window_kib, 0);
   *direct_kib = (unsigned)retro_atomic_exchange_int(&smb_ra_direct_kib, 0);
}

bool smb_pool_windows_ok(void)
{
#ifdef HAVE_RETROSMB
   unsigned i, j;
   for (i = 0; i < SMB_MAX_POOLS; i++)
   {
      struct smb_pool *p = &smb_pools[i];
      bool ok = true;
      if (   SMB_POOL_STATE(retro_atomic_load_acquire_int(&p->word)) != SMB_POOL_LIVE
          || !smb_pool_get(p))
         continue;
      for (j = 0; j < p->count; j++)
      {
         struct smb_slot *sl = &p->slots[j];
         if (!retro_atomic_cas_int(&sl->busy, 0, 1))
            continue;
         if (sl->ctx && smb2_get_readahead(sl->ctx) != p->key.readahead * 1024)
            ok = false;
         retro_atomic_store_release_int(&sl->busy, 0);
      }
      smb_pool_put(p);
      if (!ok)
         return false;
   }
#endif
   return true;
}

#ifdef HAVE_THREADS
static int64_t smb_prefetch_fetch(void *user, uint64_t off, uint8_t *buf, size_t len)
{
   struct smb_prefetch *sp = (struct smb_prefetch*)user;
   size_t done = 0;
   if (smb2_lseek(sp->ctx, sp->fh, (int64_t)off, SEEK_SET, NULL) == -EINVAL)
      return -1;
   while (done < len)
   {
      int r = smb2_read(sp->ctx, sp->fh, buf + done, (uint32_t)(len - done));
      if (r < 0)
         return done ? (int64_t)done : -1;
      if (r == 0)
         break;
      done += (size_t)r;
   }
   return (int64_t)done;
}
#endif

/* Start prefetching @path for a stream opened read-only. Nothing
 * happens without threads, without a spare connection, or with
 * read-ahead off: the stream then reads as before, holding no second
 * connection and no thread. */
static void smb_prefetch_start(libretro_vfs_implementation_file *stream,
      const char *share, const char *path)
{
#ifdef HAVE_THREADS
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   struct smb_prefetch *sp;
   size_t window = snap ? (size_t)snap->s.readahead * 1024 : 0;
   smb_cfg_leave(h);
   if (!window)
      return;
   if (!(sp = (struct smb_prefetch*)calloc(1, sizeof(*sp))))
      return;
   if (!(sp->ctx = smb_take(share, &sp->slot, true)))
   {
      free(sp);
      return;
   }
   if (!(sp->fh = smb2_open(sp->ctx, path, O_RDONLY)))
   {
      smb_give(sp->ctx, sp->slot);
      free(sp);
      return;
   }
#ifdef HAVE_RETROSMB
   /* windows are fetched whole and pipelined; the client's own window
    * would only copy them once more */
   smb2_set_readahead(sp->ctx, 0);
#endif
   if (!(sp->p = vfs_prefetch_new(smb_prefetch_fetch, sp, window, 2, 0)))
   {
      smb2_close(sp->ctx, sp->fh);
#ifdef HAVE_RETROSMB
      if (sp->slot)
         smb2_set_readahead(sp->ctx, sp->slot->pool->key.readahead * 1024);
#endif
      smb_give(sp->ctx, sp->slot);
      free(sp);
      return;
   }
   stream->smb_prefetch = (intptr_t)(uintptr_t)sp;
#else
   (void)stream; (void)share; (void)path;
#endif
}

static void smb_prefetch_stop(libretro_vfs_implementation_file *stream)
{
   struct smb_prefetch *sp = (struct smb_prefetch*)(void*)(uintptr_t)stream->smb_prefetch;
   if (!sp)
      return;
   vfs_prefetch_free(sp->p);              /* joins the thread first */
   retro_atomic_fetch_add_int(&smb_ra_window_kib, (int)((sp->from_window + 512) >> 10));
   retro_atomic_fetch_add_int(&smb_ra_direct_kib, (int)((sp->direct + 512) >> 10));
   if (smb_ctx_active(sp->ctx))
      smb2_close(sp->ctx, sp->fh);
#ifdef HAVE_RETROSMB
   /* the pooled connection goes back with its pool's window */
   if (sp->slot)
      smb2_set_readahead(sp->ctx, sp->slot->pool->key.readahead * 1024);
#endif
   smb_give(sp->ctx, sp->slot);
   free(sp);
   stream->smb_prefetch = (intptr_t)0;
}

#ifndef HAVE_RETROSMB
static void smb_close_dropped(struct smb2_context *ctx, int status,
      void *command_data, void *private_data)
{
   (void)ctx; (void)status; (void)command_data; (void)private_data;
}
#endif

/* How a stream's file is opened again after its connection went: the
 * share, the path in it, and the open flags less create and truncate,
 * so opening again never loses what was written. */
struct smb_reopen
{
   char share[256];
   char path[PATH_MAX_LENGTH];
   int  flags;
};

/* The stream's connection went - the server restarted, or dropped it
 * after an idle spell - or its handle did: the connection is mended in
 * place, the file opened again, and the position restored, so the call
 * that found it can go on. Its position is the client's own record,
 * good whatever happened to the server. */
static bool smb_stream_mend(libretro_vfs_implementation_file *stream)
{
   struct smb_reopen   *ro   = (struct smb_reopen*)(void*)(uintptr_t)stream->smb_reopen;
   struct smb2_context *ctx  = (struct smb2_context*)(void*)(uintptr_t)stream->smb_ctx;
   struct smb_slot     *slot = (struct smb_slot*)(void*)(uintptr_t)stream->smb_slot;
   struct smb2fh       *fh   = (struct smb2fh*)(void*)(uintptr_t)stream->smb_fh;
   struct smb2_context *fresh;
   bool                 prefetch = stream->smb_prefetch != 0;
   bool                 dead;
   uint64_t             pos      = 0;

   if (!ro || !ctx || !fh)
      return false;
   smb2_lseek(ctx, fh, 0, SEEK_CUR, &pos);
   if (prefetch)
      smb_prefetch_stop(stream);
   if (smb_ctx_active(ctx) && smb2_echo(ctx) == 0)
      smb2_close(ctx, fh);                 /* the connection lives: only the handle went */
   else
   {
#ifndef HAVE_RETROSMB
      /* libsmb2 frees a handle only through its close: queued here (it
       * sends nothing yet), it is answered with a shutdown, and the
       * handle freed, as the dead context is let go below. The built-in
       * client frees a context's files with it. */
      smb2_close_async(ctx, fh, smb_close_dropped, NULL);
#endif
      if (!(fresh = smb_heal(ctx, slot, ro->share, &dead)))
      {
         stream->smb_fh = (intptr_t)0;
         return false;
      }
      ctx = fresh;                         /* the old one went, handles and all */
   }
   stream->smb_ctx = (intptr_t)(uintptr_t)ctx;
   if (!(fh = smb2_open(ctx, ro->path, ro->flags)))
   {
      stream->smb_fh = (intptr_t)0;
      return false;
   }
   smb2_lseek(ctx, fh, (int64_t)pos, SEEK_SET, NULL);
   stream->smb_fh = (intptr_t)(uintptr_t)fh;
   if (prefetch)
      smb_prefetch_start(stream, ro->share, ro->path);
   return true;
}

/* The disk shares, on the settings as they are now. */
static bool smb_enum_shares(char ***out, unsigned *out_count)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   bool ok = smb_enum_shares_with(snap ? &snap->s : NULL, out, out_count);
   smb_cfg_leave(h);
   return ok;
}

/* The path under the share, on the settings as they are now. */
static bool smb_build_path(char *dest, size_t dest_size, const char *relative_path)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   bool ok = smb_build_path_with(snap ? &snap->s : NULL, dest, dest_size, relative_path);
   smb_cfg_leave(h);
   return ok && smb_path_fits(dest);
}

bool smb_url_path_fits(const char *url)
{
   char path[PATH_MAX_LENGTH];
   return    !string_starts_with(url, SMB_PREFIX)
          || smb_build_path(path, sizeof(path), url);
}

bool retro_vfs_file_open_smb(libretro_vfs_implementation_file *stream,
   const char *path, unsigned mode, unsigned hints)
{
   char full_path[PATH_MAX_LENGTH];
   char share[256];
   struct smb2fh *fh;
   int flags = 0;
   struct smb2_context *smb_context, *fresh;
   struct smb_slot *slot;
   bool dead;
   if (!stream)
      return false;

   /* reset file handle */
   stream->smb_fh = (intptr_t)0;
   stream->smb_ctx = (intptr_t)0;
   stream->smb_prefetch = (intptr_t)0;
   stream->smb_reopen = (intptr_t)0;
   stream->smb_writes = 0;

   if (!smb_effective_share(path, share, sizeof(share)) || !*share)
      return false;

   if (!smb_build_path(full_path, sizeof(full_path), path))
      return false;

   /* Strip leading slash ONLY for non-empty subpaths */
   if (full_path[0] == '/' && full_path[1] != '\0')
      memmove(full_path, full_path + 1, strlen(full_path));

   /* Do not treat empty string as a file path */
   if (full_path[0] == '\0')
      return false;

   /* Convert mode to SMB flags safely */
   if (mode & RETRO_VFS_FILE_ACCESS_READ)
   {
      if (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         flags = O_RDWR;
      else
         flags = O_RDONLY;
   }
   else if (mode & RETRO_VFS_FILE_ACCESS_WRITE)
   {
      flags = O_WRONLY;
   }

   if (!(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING) &&
       (mode & RETRO_VFS_FILE_ACCESS_WRITE))
      flags |= O_CREAT | O_TRUNC;

   /* the stream holds its connection from here to close */
   if (!(smb_context = smb_take(share, &slot, flags == O_RDONLY)))
      return false;
   fh = smb2_open(smb_context, full_path, flags);
   if (!fh)
   {
      if ((fresh = smb_heal(smb_context, slot, share, &dead)))
      {
         smb_context = fresh;
         fh          = smb2_open(smb_context, full_path, flags);
      }
      if (!fh)
      {
         smb_drop(smb_context, slot, dead);
         return false;
      }
   }
   stream->smb_fh     = (intptr_t)(uintptr_t)fh;
   stream->smb_ctx    = (intptr_t)(uintptr_t)smb_context;
   stream->smb_slot   = (intptr_t)(uintptr_t)slot;
   stream->smb_writes = (uint8_t)((flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) != 0);
   {
      struct smb_reopen *ro = (struct smb_reopen*)malloc(sizeof(*ro));
      if (ro)
      {
         strlcpy(ro->share, share, sizeof(ro->share));
         strlcpy(ro->path, full_path, sizeof(ro->path));
         ro->flags = flags & ~(O_CREAT | O_TRUNC | O_EXCL);
      }
      stream->smb_reopen = (intptr_t)(uintptr_t)ro;
   }
   stream->scheme   = VFS_SCHEME_SMB; /* ensure SMB dispatch on IO calls */
   if (flags == O_RDONLY)
      smb_prefetch_start(stream, share, full_path);
   return true;
}

/* Lends what the prefetcher holds at the position, without a copy;
 * -1 when it holds nothing there, and the caller reads instead. */
int64_t retro_vfs_file_view_smb(libretro_vfs_implementation_file *stream,
   uint64_t len, const uint8_t **ptr)
{
   struct smb_prefetch *sp;
   struct smb2_context *ctx;
   struct smb2fh       *fh;
   uint64_t             pos = 0;
   int64_t              got;

   if (!stream || !stream->smb_prefetch || !stream->smb_fh)
      return -1;
   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   fh  = (struct smb2fh *)(intptr_t)stream->smb_fh;
   if (!ctx || !fh || !smb_ctx_active(ctx))
      return -1;
   if (smb2_lseek(ctx, fh, 0, SEEK_CUR, &pos) == -EINVAL)
      return -1;
   sp = (struct smb_prefetch*)(void*)(uintptr_t)stream->smb_prefetch;
   if ((got = vfs_prefetch_view(sp->p, pos, ptr)) <= 0)
      return got;
   if ((uint64_t)got > len)
      got = (int64_t)len;
   smb2_lseek(ctx, fh, got, SEEK_CUR, NULL);
   sp->from_window += (uint64_t)got;
   return got;
}

int64_t retro_vfs_file_read_smb(libretro_vfs_implementation_file *stream,
   void *s, uint64_t len)
{
   uint8_t *ptr               = (uint8_t*)s;
   uint64_t total             = 0;
   uint64_t windowed          = 0;
   bool mended                = false;
   struct smb2_context *ctx;
   struct smb2fh *fh;

   if (!stream || !s || !stream->smb_fh)
      return -1;

   if (len == 0)
      return 0;

   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   if (!ctx)
      return -1;
   if (!smb_ctx_active(ctx))
   {
      if (!smb_stream_mend(stream))
         return -1;
      mended = true;
      ctx    = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   }

   fh = (struct smb2fh *)(intptr_t)stream->smb_fh;
   if (!fh)
      return -1;

   /* the prefetcher's windows first; what they do not cover, or all of
    * it on a miss, the stream reads from the network itself, and the
    * thread starts over from there */
   if (stream->smb_prefetch)
   {
      struct smb_prefetch *sp = (struct smb_prefetch*)(void*)(uintptr_t)stream->smb_prefetch;
      uint64_t pos = 0;
      if (smb2_lseek(ctx, fh, 0, SEEK_CUR, &pos) != -EINVAL)
      {
         int64_t got = vfs_prefetch_read(sp->p, pos, ptr, (size_t)len);
         if (got >= 0)
         {
            smb2_lseek(ctx, fh, got, SEEK_CUR, NULL);
            sp->from_window += (uint64_t)got;
            /* all of it, or a window that ends the file */
            if (got == 0 || (uint64_t)got == len)
               return got;
            total    = (uint64_t)got;
            windowed = total;
         }
      }
   }

   /* libsmb2 silently caps each smb2_read() to max_read_size / credits
    * (often 64 KiB–1 MiB).  Archive parsers (ZIP EOCD / central directory)
    * and other VFS callers compare against the exact requested length, so
    * a single short read looks like I/O failure and yields an empty
    * "Browse Archive" list.  Loop like fread() on a regular file. */
   while (total < len)
   {
      uint64_t want = len - total;
      int ret;

      if (want > (uint64_t)UINT32_MAX)
         want = UINT32_MAX;

      ret = smb2_read(ctx, fh, ptr + total, (uint32_t)want);
      if (ret < 0 && !mended)
      {
         /* the connection or the handle went: mend it and read on from
          * the position the stream had reached */
         mended = true;
         if (smb_stream_mend(stream))
         {
            ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
            fh  = (struct smb2fh *)(intptr_t)stream->smb_fh;
            continue;
         }
      }
      if (ret < 0)
         return (total > 0) ? (int64_t)total : -1;
      if (ret == 0)
         break; /* EOF */

      total += (uint64_t)ret;
   }

   /* what the prefetcher had nothing ready for */
   if (stream->smb_prefetch)
      ((struct smb_prefetch*)(void*)(uintptr_t)stream->smb_prefetch)->direct += total - windowed;
   return (int64_t)total;
}

int64_t retro_vfs_file_write_smb(libretro_vfs_implementation_file *stream,
   const void *s, uint64_t len)
{
   const uint8_t *ptr         = (const uint8_t*)s;
   uint64_t total             = 0;
   bool mended                = false;
   struct smb2_context *ctx;
   struct smb2fh *fh;

   if (!stream || !s || !stream->smb_fh)
      return -1;

   if (len == 0)
      return 0;

   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   if (!ctx)
      return -1;
   if (!smb_ctx_active(ctx))
   {
      if (!smb_stream_mend(stream))
         return -1;
      mended = true;
      ctx    = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   }

   fh = (struct smb2fh *)(intptr_t)stream->smb_fh;
   if (!fh)
      return -1;

   /* Same max_write_size / credits cap as reads — accumulate. */
   while (total < len)
   {
      uint64_t want = len - total;
      int ret;

      if (want > (uint64_t)UINT32_MAX)
         want = UINT32_MAX;

      ret = smb2_write(ctx, fh, ptr + total, (uint32_t)want);
      if (ret < 0 && !mended)
      {
         /* the connection or the handle went: mend it and write this
          * piece again at the position the stream had reached */
         mended = true;
         if (smb_stream_mend(stream))
         {
            ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
            fh  = (struct smb2fh *)(intptr_t)stream->smb_fh;
            continue;
         }
      }
      if (ret < 0)
         return (total > 0) ? (int64_t)total : -1;
      if (ret == 0)
         break;

      total += (uint64_t)ret;
   }

   return (int64_t)total;
}

int64_t retro_vfs_file_seek_smb(libretro_vfs_implementation_file *stream,
   int64_t offset, int whence)
{
   struct smb2fh *fh;
   struct smb2_context *ctx;

   if (!stream || !stream->smb_ctx)
      return -1;

   /* fd holds the pointer returned by smb2_open(); */
   if (stream->smb_fh == 0 || stream->smb_fh == (intptr_t)-1)
      return -1;

   /* Reconstruct the exact pointer safely */
   fh = (struct smb2fh *)(void *)(uintptr_t)stream->smb_fh;
   if (!fh)
      return -1;

   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   if (!ctx)
      return -1;
   if (!smb_ctx_active(ctx))
   {
      if (!smb_stream_mend(stream))
         return -1;
      ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
      fh  = (struct smb2fh *)(void *)(uintptr_t)stream->smb_fh;
   }

   /* Only allow valid values */
   if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)
      return -1;

   if (smb2_lseek(ctx, fh, offset, whence, NULL) == -EINVAL)
      return -1;

   return 0;
}

/* return the current byte offset in an open file */
int64_t retro_vfs_file_tell_smb(libretro_vfs_implementation_file *stream)
{
   uint64_t cur = 0;
   struct smb2fh *fh;
   struct smb2_context *ctx;

   if (!stream || !stream->smb_ctx)
      return -1;

   if (stream->smb_fh == 0 || stream->smb_fh == (intptr_t)-1)
      return -1;

   fh = (struct smb2fh *)(void *)(uintptr_t)stream->smb_fh;
   if (!fh)
      return -1;

   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   if (!ctx || !smb_ctx_active(ctx))
      return -1;

   if (smb2_lseek(ctx, fh, 0, SEEK_CUR, &cur) == -EINVAL)
      return -1;

   return (int64_t)cur;
}

/* The connection went before the server answered the close of a file
 * that was written. It answered every write before that, so nothing is
 * missing as long as the file is that long, which is asked on a new
 * connection. *@ctx is that one, or @dead set where there is none. */
static bool smb_closed_whole(struct smb2_context **ctx, struct smb_slot *slot,
      const struct smb_reopen *ro, uint64_t size, bool *dead)
{
   struct smb2_stat_64  st;
   struct smb2_context *fresh = smb_heal(*ctx, slot, ro->share, dead);
   if (!fresh)
      return false;
   *ctx = fresh;
   return smb2_stat(fresh, ro->path, &st) >= 0 && st.smb2_size >= size;
}

int retro_vfs_file_close_smb(libretro_vfs_implementation_file *stream)
{
   int ret       = -1;
   bool dead     = false;
   uint64_t size = 0;
   bool writes;
   struct smb_reopen *ro;
   struct smb2_context *ctx;
   struct smb_slot *slot;
   intptr_t fh;
   if (!stream || !stream->smb_ctx)
      return -1;
   writes = stream->smb_writes != 0;
   ctx  = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   slot = (struct smb_slot *)(void *)(uintptr_t)stream->smb_slot;
   fh   = stream->smb_fh;
   ro   = (struct smb_reopen *)(void *)(uintptr_t)stream->smb_reopen;
   smb_prefetch_stop(stream);
   if (fh && writes)
      smb2_lseek(ctx, (struct smb2fh *)fh, 0, SEEK_CUR, &size);
   /* no handle after a failed mend; on a dead transport the handle
    * went with the session */
   if (fh && smb_ctx_active(ctx))
      ret = smb2_close(ctx, (struct smb2fh *)fh);
   /* Not again with a server that did not answer in time */
   if (     fh && writes && ret < 0 && ro && !smb_timed_out(ctx, ret)
         && smb_closed_whole(&ctx, slot, ro, size, &dead))
      ret = 0;
   stream->smb_fh     = (intptr_t)-1;
   stream->smb_ctx    = (intptr_t)0;
   stream->smb_slot   = (intptr_t)0;
   stream->smb_writes = 0;
   free(ro);
   stream->smb_reopen = (intptr_t)0;
   /* the server may be gone after a failed mend: no goodbye */
   if (!fh && !slot)
      smb_ctx_free(ctx);
   else
      smb_drop(ctx, slot, dead);
   /* The server may tell of a failed write only here */
   return writes && ret < 0 ? -1 : 0;
}

smb_dir_handle* retro_vfs_opendir_smb(const char *path, bool include_hidden)
{
   char full_path[PATH_MAX_LENGTH];
   char share[256];
   struct smb2dir *dir;
   struct smb2_context *smb_context, *fresh;
   struct smb_slot *slot;
   smb_dir_handle *handle;
   bool dead;

   (void)include_hidden;

   if (     !smb_effective_share(path, share, sizeof(share))
         && !string_is_equal(path, SMB_PREFIX))
      return NULL;

   /* Nothing to resolve a path against: the listing is the set of shares
    * the server exports. */
   if (!*share || string_is_equal(path, SMB_PREFIX))
   {
      char **shares  = NULL;
      unsigned count = 0;

      if (string_is_equal(path, SMB_PREFIX))
      {
         if (!smb_discover_servers(&shares, &count))
         {
            smb_note_error("SMB server discovery failed", NULL);
            return NULL;
         }
      }
      else if (!smb_enum_shares(&shares, &count))
         return NULL;

      if (!(handle = (smb_dir_handle*)malloc(sizeof(smb_dir_handle))))
      {
         smb_note_error("out of memory", NULL);
         smb_free_share_list(shares, count);
         return NULL;
      }

      handle->ctx         = NULL;
      handle->dir         = NULL;
      handle->slot        = NULL;
      handle->shares      = shares;
      handle->share_count = count;
      handle->share_index = 0;
      handle->entry_valid = false;
      handle->error       = false;
      return handle;
   }

   if (!smb_build_path(full_path, sizeof(full_path), path))
   {
      smb_note_error("opendir: bad path", NULL);
      return NULL;
   }

   /* Root-of-share: bare "/" should become "" for libsmb2 opendir */
   if (full_path[0] == '/' && full_path[1] == '\0')
      full_path[0] = '\0';
   /* Strip leading slash for non-root subpaths */
   else if (full_path[0] == '/' && full_path[1] != '\0')
      memmove(full_path, full_path + 1, strlen(full_path));

   /* the listing holds its connection until closedir */
   if (!(smb_context = smb_take(share, &slot, false)))
      return NULL;
   dir = smb2_opendir(smb_context, full_path);
   if (!dir)
   {
      smb_note_error("opendir", smb2_get_error(smb_context));
      if ((fresh = smb_heal(smb_context, slot, share, &dead)))
      {
         smb_context = fresh;
         if (!(dir = smb2_opendir(smb_context, full_path)))
            smb_note_error("opendir", smb2_get_error(smb_context));
      }
      if (!dir)
      {
         smb_drop(smb_context, slot, dead);
         return NULL;
      }
   }
   handle = (smb_dir_handle*)malloc(sizeof(smb_dir_handle));
   if (!handle)
   {
      smb_note_error("out of memory", NULL);
      smb2_closedir(smb_context, dir);
      smb_give(smb_context, slot);
      return NULL;
   }
   handle->ctx         = smb_context;
   handle->dir         = dir;
   handle->slot        = slot;
   handle->shares      = NULL;
   handle->share_count = 0;
   handle->share_index = 0;
   handle->entry_valid = false;
   handle->error       = false;
   return handle;
}

struct smbc_dirent* retro_vfs_readdir_smb(smb_dir_handle* dh)
{
   struct smb2dirent *ent;
   struct smbc_dirent *result;

   if (!dh)
      return NULL;
   result = &dh->ent;
   dh->entry_valid = false;

   if (dh->shares)
   {
      if (dh->share_index >= dh->share_count)
         return NULL;

      result->name = dh->shares[dh->share_index++];
      result->type = RETRO_SMB_DIRENT_DIR;
      result->size = 0;
      dh->entry_valid = true;

      return result;
   }

   /* a dead transport took the listing with it: not its end */
   if (!dh->ctx || !dh->dir || !smb_ctx_active(dh->ctx))
   {
      dh->error = true;
      return NULL;
   }

   ent = smb2_readdir(dh->ctx, dh->dir);
   if (!ent)
   {
#ifdef SMB2_HAVE_DIR_ENDED
      if (!smb2_dir_ended(dh->dir))
         dh->error = true;
#endif
      return NULL;
   }

   result->name = ent->name ? ent->name : "";
   result->type = (ent->st.smb2_type == SMB2_TYPE_DIRECTORY)
      ? RETRO_SMB_DIRENT_DIR
      : RETRO_SMB_DIRENT_FILE;
   result->size = ent->st.smb2_size > (uint64_t)INT64_MAX
         ? INT64_MAX : (int64_t)ent->st.smb2_size;
   dh->mtime = ent->st.smb2_mtime > (uint64_t)INT64_MAX
         ? INT64_MAX : (int64_t)ent->st.smb2_mtime;
   dh->entry_valid = true;

   return result;
}

int retro_vfs_dirent_stat_smb(smb_dir_handle *dh, int64_t *size, int64_t *mtime)
{
   if (!dh || !dh->entry_valid)
      return 0;
   if (size)
      *size = dh->ent.size;
   if (mtime && !dh->shares)
      *mtime = dh->mtime;
   return RETRO_VFS_STAT_IS_VALID
         | (dh->ent.type == RETRO_SMB_DIRENT_DIR ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}

int retro_vfs_closedir_smb(smb_dir_handle* dh)
{
   if (!dh)
      return -1;

   if (dh->shares)
   {
      smb_free_share_list(dh->shares, dh->share_count);
      free(dh);
      return 0;
   }
   if (!dh->ctx || !dh->dir)
      return -1;
   /* The built-in wrapper owns its directory allocation even after the
    * transport closes. libsmb2 owns it as part of the session. */
#ifndef HAVE_RETROSMB
   if (smb_ctx_active(dh->ctx))
#endif
      smb2_closedir(dh->ctx, dh->dir);
   smb_give(dh->ctx, (struct smb_slot*)dh->slot);
   free(dh);
   return 0;
}

/* *@missing is set when the server answered that nothing is at @path. */
static int smb_stat_path(const char *path, int64_t *size, int64_t *mtime,
      bool *missing, bool reading)
{
   char rel_path[PATH_MAX_LENGTH];
   char share[256];
   struct smb2_stat_64 st;
   struct smb2_context *smb_context, *fresh;
   struct smb_slot *slot;
   bool dead;
   int rc;

   *missing = false;

   if (     !smb_effective_share(path, share, sizeof(share))
         && !string_is_equal(path, SMB_PREFIX))
      return 0;

   /* The discovery root, server root and shares are directories. */
   if (!*share || string_is_equal(path, SMB_PREFIX))
   {
      if (size)
         *size = 0;
      return RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY;
   }

   if (!smb_build_path(rel_path, sizeof(rel_path), path))
      return 0;

   /* Root-of-share: normalize "/" to "" for libsmb2 */
   if (rel_path[0] == '/' && rel_path[1] == '\0')
      rel_path[0] = '\0';

   /* Strip leading slash safely (preserve NULL terminator) */
   if (rel_path[0] == '/' && rel_path[1] != '\0')
      memmove(rel_path, rel_path + 1, strlen(rel_path));

   /* a connection for this one call */
   if (!(smb_context = smb_take(share, &slot, reading)))
      return 0;
   memset(&st, 0, sizeof(st));
   if ((rc = smb2_stat(smb_context, rel_path, &st)) < 0)
   {
      if ((fresh = smb_heal(smb_context, slot, share, &dead)))
      {
         smb_context = fresh;
         rc          = smb2_stat(smb_context, rel_path, &st);
      }
      if (rc < 0)
      {
         *missing = !dead && rc == -ENOENT;
         smb_drop(smb_context, slot, dead);
         return 0;
      }
   }
   smb_give(smb_context, slot);

   /* smb2_size is uint64_t; *size is int64_t.  A naked cast on
    * files > INT64_MAX (8 EiB) would produce a negative value
    * that callers may interpret as a stat error.  Saturate to
    * INT64_MAX -- unreachable in practice today, but the fix is
    * cheap and keeps sign semantics sane. */
   if (size)
      *size = (st.smb2_size > (uint64_t)INT64_MAX)
         ? INT64_MAX
         : (int64_t)st.smb2_size;

   /* 0: no time reported */
   if (mtime && st.smb2_mtime > 0 && st.smb2_mtime <= (uint64_t)INT64_MAX)
      *mtime = (int64_t)st.smb2_mtime;

   return RETRO_VFS_STAT_IS_VALID |
         (st.smb2_type == SMB2_TYPE_DIRECTORY ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}

int retro_vfs_stat_smb(const char *path, int64_t *size, int64_t *mtime)
{
   bool missing;
   return smb_stat_path(path, size, mtime, &missing, true);
}

bool retro_vfs_quiet_smb(int waits)
{
   vfs_cfg_hdr_t *h;
   const struct smb_cfg_snap *snap = smb_cfg_enter(&h);
   bool ret = snap && vfs_quiet_now(&smb_quiet, snap->server_address, waits);
   smb_cfg_leave(h);
   return ret;
}

int retro_vfs_presence_smb(const char *path)
{
   bool missing;
   /* Asked before a save is read, or written over: always worth a wait */
   if (smb_stat_path(path, NULL, NULL, &missing, false))
      return 1;
   return missing ? 0 : -1;
}

/* The part of an smb:// URL under its share, "" for the share itself */
static const char *smb_url_file(const char *path)
{
   const char *p = strchr(path + STRLEN_CONST(SMB_PREFIX), '/');
   if (p)
      p = strchr(p + 1, '/');
   if (!p)
      return "";
   while (*p == '/')
      p++;
   return p;
}

#ifdef HAVE_RETROSMB
/* The built-in client asks the server to replace the destination */
#define smb_replace(ctx, from, to, aside) smb2_rename_over(ctx, from, to)
#else
/* libsmb2 asks the server not to: a destination in the way is moved to
 * its first free aside name (fill_pathname_aside()), and
 * back if @from cannot take its place. *@aside: the name it may still
 * have, NULL for none. On a second try, the name from the first. */
static int smb_replace(struct smb2_context *ctx, const char *from,
      const char *to, char **aside)
{
   unsigned n;
   int rc = smb2_rename(ctx, from, to);

   if (rc != -EEXIST)
   {
      if (!*aside)
         return rc;
      /* @from is gone: was only the answer lost? Then @to is there,
       * and else this puts it back. */
      if (rc == -ENOENT && smb2_rename(ctx, *aside, to) == -EEXIST)
         rc = 0;
      if (rc < 0)
         return rc;
   }
   else
   {
      size_t aside_size = strlen(to) + PATH_ASIDE_SUFFIX_SIZE;
      free(*aside);
      if (!(*aside = (char*)malloc(aside_size)))
         return -ENOMEM;
      for (n = 1; rc == -EEXIST && fill_pathname_aside(*aside, to, n, aside_size); n++)
         rc = smb2_rename(ctx, to, *aside);
      if (rc < 0)
         return rc;
      if ((rc = smb2_rename(ctx, from, to)) < 0)
      {
         if (smb2_rename(ctx, *aside, to) < 0)
            return rc;
         free(*aside);
         *aside = NULL;
         return rc;
      }
   }
   if (smb2_unlink(ctx, *aside) >= 0)
   {
      free(*aside);
      *aside = NULL;
   }
   return rc;
}
#endif

/* Moves @from over @to, or without @to deletes it; both are under the
 * share of @path. */
static int smb_change(const char *path, const char *from, const char *to)
{
   char share[256];
   struct smb2_context *ctx, *fresh;
   struct smb_slot *slot;
   char *aside = NULL;
   bool dead   = false;
   int rc;

   if (     !smb_effective_share(path, share, sizeof(share))
         || !*share || !smb_path_fits(from) || (to && !smb_path_fits(to))
         || !(ctx = smb_take(share, &slot, false)))
      return -1;
   rc = to ? smb_replace(ctx, from, to, &aside) : smb2_unlink(ctx, from);
   /* No second try with a server that did not answer the first in time,
    * but for a destination left aside */
   if (rc < 0 && !aside && smb_timed_out(ctx, rc))
      dead = true;
   else if (  (rc < 0 || aside)
         && (fresh = smb_heal(ctx, slot, share, &dead)))
   {
      ctx = fresh;
      if (rc >= 0)
         smb2_unlink(ctx, aside);
      /* One that was done, and only its answer lost, finds no @from:
       * then @to is there */
      else
      {
         struct smb2_stat_64 st;
         rc = to ? smb_replace(ctx, from, to, &aside) : smb2_unlink(ctx, from);
         if (rc == -ENOENT && (!to || smb2_stat(ctx, to, &st) >= 0))
            rc = 0;
      }
   }
   free(aside);
   smb_drop(ctx, slot, dead);
   return rc < 0 ? -1 : 0;
}

int retro_vfs_file_remove_smb(const char *path)
{
   const char *file = smb_url_file(path);
   /* The temporary of a write the server stopped answering in is not
    * worth another wait: the next save takes its place */
   if (     !*file
         || (  retro_atomic_load_acquire_int(&smb_silent)
            && string_ends_with(file, ".tmp")))
      return -1;
   return smb_change(path, file, NULL);
}

int retro_vfs_file_rename_smb(const char *old_path, const char *new_path)
{
   const char *from, *to;
   size_t _len;

   if (     !old_path || !string_starts_with(old_path, SMB_PREFIX)
         || !new_path || !string_starts_with(new_path, SMB_PREFIX))
      return -1;
   from = smb_url_file(old_path);
   to   = smb_url_file(new_path);
   _len = (size_t)(from - old_path);
   if (     !*from || !*to
         || (size_t)(to - new_path) != _len
         || strncmp(old_path, new_path, _len))
      return -1;
   return smb_change(old_path, from, to);
}

static int smb_change_dir(const char *path, bool make)
{
   char share[256];
   char dir[PATH_MAX_LENGTH];
   struct smb2_context *ctx, *fresh;
   struct smb_slot *slot;
   bool dead   = false;
   size_t _len = strlcpy(dir, smb_url_file(path), sizeof(dir));
   int rc;

   if (_len >= sizeof(dir))
      return -1;
   while (_len && dir[_len - 1] == '/')
      dir[--_len] = '\0';
   if (     !smb_effective_share(path, share, sizeof(share))
         || !_len || !*share || !smb_path_fits(dir)
         || !(ctx = smb_take(share, &slot, false)))
      return -1;
   rc = make ? smb2_mkdir(ctx, dir) : smb2_rmdir(ctx, dir);
   if (rc < 0 && smb_timed_out(ctx, rc))
      dead = true;
   else if (rc < 0 && rc != -EEXIST
         && (fresh = smb_heal(ctx, slot, share, &dead)))
   {
      ctx = fresh;
      rc  = make ? smb2_mkdir(ctx, dir) : smb2_rmdir(ctx, dir);
   }
   smb_drop(ctx, slot, dead);
   if (rc == -EEXIST)
      return -2;
   return rc < 0 ? -1 : 0;
}

int retro_vfs_mkdir_smb(const char *path)
{
   return smb_change_dir(path, true);
}

int retro_vfs_rmdir_smb(const char *path)
{
   return smb_change_dir(path, false);
}

int retro_vfs_file_error_smb(libretro_vfs_implementation_file *stream)
{
   struct smb2_context *ctx;
   const char *err;

   if (!stream || stream->smb_fh == 0 || stream->smb_fh == (intptr_t)-1)
      return -1;

   if (!stream->smb_ctx)
      return -1;

   ctx = (struct smb2_context *)(void *)(uintptr_t)stream->smb_ctx;
   if (!ctx || !smb_ctx_active(ctx))
      return -1;

   err = smb2_get_error(ctx);
   if (err && err[0] != '\0')
      return -1;

   return 0;
}
