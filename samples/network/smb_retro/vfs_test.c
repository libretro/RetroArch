/* The real vfs_implementation_smb.c over the built-in client: the path
 * a core takes when it opens smb://server/share/file. Same arguments
 * as smb_test; expects rsmb_test.bin from that run to exist. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <time.h>
#include <compat/strl.h>
#include <net/net_compat.h>
#include <file/file_path.h>
#include <vfs/vfs.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include "../../../libretro-common/vfs/vfs_implementation_smb.h"
#if defined(SMB_TEST_STAT_COUNT) || defined(SMB_TEST_CONNECT_COUNT)
#ifdef HAVE_RETROSMB
#include <net/net_smb2.h>
#else
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#endif
#endif

#ifdef SMB_TEST_STAT_COUNT
static unsigned metadata_stat_calls;
int __real_rsmb_stat(struct rsmb_ctx *c, const char *path, struct rsmb_stat *st);
int __wrap_rsmb_stat(struct rsmb_ctx *c, const char *path, struct rsmb_stat *st)
{
   metadata_stat_calls++;
   return __real_rsmb_stat(c, path, st);
}
#endif

#ifdef SMB_TEST_CONNECT_COUNT
static unsigned share_connect_calls;
static char share_connected[512];     /* the last one asked for */
static bool share_connect_none;       /* only note it: no server is dialed */
#ifdef HAVE_RETROSMB
int __real_rsmb_connect(struct rsmb_ctx *c, const char *server, const char *share);
int __wrap_rsmb_connect(struct rsmb_ctx *c, const char *server, const char *share)
{
   share_connect_calls++;
   strlcpy(share_connected, share, sizeof(share_connected));
   if (share_connect_none)
      return -1;
   return __real_rsmb_connect(c, server, share);
}
#else
int __real_smb2_connect_share(struct smb2_context *c, const char *server,
      const char *share, const char *user);
int __wrap_smb2_connect_share(struct smb2_context *c, const char *server,
      const char *share, const char *user)
{
   share_connect_calls++;
   strlcpy(share_connected, share, sizeof(share_connected));
   if (share_connect_none)
      return -1;
   return __real_smb2_connect_share(c, server, share, user);
}
#endif
#endif

#ifdef HAVE_RETROSMB
static bool directory_cancelled(void *userdata)
{
   return *(bool*)userdata;
}

static int directory_cancel(const char *url)
{
   bool cancelled = false;
   smb_dir_handle *dir;
#ifdef SMB_TEST_CONNECT_COUNT
   unsigned before;
#endif
   smb_cancel_t scope = { directory_cancelled, &cancelled };
   smb_cancel_t *previous = smb_cancel_scope(&scope);
   dir = retro_vfs_opendir_smb(url, false);
   smb_cancel_scope(previous);
   if (!dir)
      return 1;
   /* The handle must retain its token after the task's call scope ends. */
   cancelled = true;
   retro_vfs_closedir_smb(dir);
#ifdef SMB_TEST_CONNECT_COUNT
   before = share_connect_calls;
#endif
   /* A new caller has no token. Its pool slot must reconnect, and must
    * not inherit the previous caller's already-cancelled stack token. */
   if (!(dir = retro_vfs_opendir_smb(url, false)))
   {
      fprintf(stderr, "FAIL: directory inherited a cancelled callback\n");
      return 1;
   }
   retro_vfs_closedir_smb(dir);
#ifdef SMB_TEST_CONNECT_COUNT
   if (share_connect_calls != before + 1)
   {
      fprintf(stderr, "FAIL: cancelled directory session was reused\n");
      return 1;
   }
#endif
   printf("ok:   cancelled directory retires its session and releases its token\n");
   return 0;
}
#endif

static int directory_metadata(const char *url)
{
   libretro_vfs_implementation_dir *dir = retro_vfs_opendir_impl(url, false);
   int found = 0;
   if (!dir) return 1;
   while (retro_vfs_readdir_impl(dir))
   {
      int64_t size = -1, mtime = -1;
      int flags;
#ifdef SMB_TEST_STAT_COUNT
      unsigned before = metadata_stat_calls;
#endif
      if (strcmp(retro_vfs_dirent_get_name_impl(dir), "rsmb_test.bin")) continue;
      flags = retro_vfs_dirent_stat_impl(dir, &size, &mtime);
      if (!(flags & RETRO_VFS_STAT_IS_VALID) || size != 200000 || mtime <= 0)
      {
         fprintf(stderr, "FAIL: directory metadata lost size or modification time\n");
         retro_vfs_closedir_impl(dir);
         return 1;
      }
#ifdef SMB_TEST_STAT_COUNT
      if (metadata_stat_calls != before)
      {
         fprintf(stderr, "FAIL: directory metadata issued an extra SMB stat\n");
         retro_vfs_closedir_impl(dir);
         return 1;
      }
#endif
      found = 1;
   }
   retro_vfs_closedir_impl(dir);
   if (!found) fprintf(stderr, "FAIL: directory metadata fixture missing\n");
   return !found;
}

static const char *failure_name(enum smb_failure f)
{
   static const char *const names[] = { "unknown", "connected", "resolve", "connect", "login", "share" };
   return (unsigned)f < sizeof(names) / sizeof(*names) ? names[f] : "?";
}

/* With no share configured, the stat of smb://server/@share fails and
 * the share's code is @want. With SMB_WAIT_OK=<seconds> the stat is
 * then retried until it works (the caller thaws the server): the code
 * reads connected, and a missing path leaves it so. */
static int expect_failure(struct smb_settings *cfg, const char *share,
      const char *want)
{
   char url[512];
   char missing[600];
   int tries;
   cfg->share   = "";
   cfg->timeout = 2;
   if (!smb_init_cfg(cfg))
      return 1;
   snprintf(url, sizeof(url), "smb://%s/%s", cfg->server_address, share);
   if (retro_vfs_stat_smb(url, NULL, NULL) != 0)
   {
      fprintf(stderr, "FAIL: %s was reached\n", url);
      return 1;
   }
   if (strcmp(failure_name(smb_url_failure(url)), want) != 0)
   {
      fprintf(stderr, "FAIL: %s: code %s, want %s\n", url,
            failure_name(smb_url_failure(url)), want);
      return 1;
   }
   printf("ok: %s: %s\n", url, want);
   fflush(stdout);
   if (!getenv("SMB_WAIT_OK"))
      return 0;
   for (tries = atoi(getenv("SMB_WAIT_OK")) * 5; tries > 0; tries--)
   {
      if (retro_vfs_stat_smb(url, NULL, NULL) != 0)
         break;
      retro_sleep(200);
   }
   snprintf(missing, sizeof(missing), "%s/rsmb_missing.bin", url);
   if (!tries || smb_url_failure(url) != SMB_FAILURE_CONNECTED
         || retro_vfs_stat_smb(missing, NULL, NULL) != 0
         || smb_url_failure(missing) != SMB_FAILURE_CONNECTED)
   {
      fprintf(stderr, "FAIL: %s: %s after the server came back, want connected\n",
            url, tries ? failure_name(smb_url_failure(url)) : "never reached");
      return 1;
   }
   printf("ok: %s: connected once the server answered, and after a missing path\n", url);
   return 0;
}

static const char *check_name(enum smb_url_result r)
{
   static const char *const names[] = { "ok", "no server", "share differs" };
   return (unsigned)r < sizeof(names) / sizeof(*names) ? names[r] : "?";
}

/* smb_url_check(@url) with @server and @share configured gives @want
 * and @detail. */
static int check_url(struct smb_settings *cfg, const char *server,
      const char *share, const char *url, enum smb_url_result want,
      const char *detail)
{
   char got[256];
   enum smb_url_result r;
   cfg->server_address = server;
   cfg->share          = share;
   if (!smb_init_cfg(cfg))
   {
      fprintf(stderr, "FAIL: smb_init_cfg\n");
      return 1;
   }
   r = smb_url_check(url, got, sizeof(got));
   if (r != want || strcmp(got, detail) != 0)
   {
      fprintf(stderr, "FAIL: %s, server \"%s\" share \"%s\": %s \"%s\", want %s \"%s\"\n",
            url, server, share, check_name(r), got, check_name(want), detail);
      return 1;
   }
   printf("ok: %s, server \"%s\" share \"%s\": %s\n", url, server, share, check_name(r));
   return 0;
}

/* The folder the menu's SMB entry opens, as
 * menu_displaylist_build_smb_root() builds it, and one the browser
 * joins below it, both pass. */
static int check_menu(struct smb_settings *cfg, const char *server,
      const char *share, const char *subdir)
{
   char root[512];
   char below[600];
   snprintf(root, sizeof(root), "smb://%s%s%s%s%s", server,
         *share ? "/" : "", share, *subdir && *subdir != '/' ? "/" : "", subdir);
   snprintf(below, sizeof(below), "%s/Nintendo - NES", root);
   return check_url(cfg, server, share, root, SMB_URL_OK, "")
         + check_url(cfg, server, share, below, SMB_URL_OK, "");
}

/* SMB_CHECK_URLS: URLs against the settings, before network_init(), with
 * no server. The host is never compared, so any host passes and only
 * the share decides. */
static int check_urls(void)
{
   struct smb_settings cfg;
   char long_host[320];
   int bad = 0;
   memset(&cfg, 0, sizeof(cfg));
   if (!smb_init_cfg(&cfg))
      return 1;
   memcpy(long_host, "smb://", 6);
   memset(long_host + 6, 'a', 300);
   strcpy(long_host + 306, "/share/roms");
   bad += check_url(&cfg, "nas.INVALID", "share", "smb://NAS.invalid/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://localhost/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "localhost", "", "smb://127.0.0.1/share", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.2/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://nosuch.invalid/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "nosuch.invalid", "share", "smb://127.0.0.1/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb:///share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://[::1/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", long_host, SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://guest@127.0.0.1:445/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1:445", "share", "smb://127.0.0.1/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "::1", "share", "smb://[::1]/share/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "[::1]:445", "share", "smb://::1/share/roms", SMB_URL_OK, "");
#ifdef HAVE_INET6
   bad += check_url(&cfg, "0:0:0:0:0:0:0:1", "share", "smb://[::1]/share/roms", SMB_URL_OK, "");
#endif
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.1/other/roms", SMB_URL_SHARE_DIFFERS, "share");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.1/SHARE/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "", "smb://127.0.0.1/other/roms", SMB_URL_OK, "");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.1", SMB_URL_SHARE_DIFFERS, "share");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.1/", SMB_URL_SHARE_DIFFERS, "share");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.1//roms", SMB_URL_SHARE_DIFFERS, "share");
   bad += check_url(&cfg, "127.0.0.1", "share", "smb://127.0.0.2/other", SMB_URL_SHARE_DIFFERS, "share");
   bad += check_url(&cfg, "", "share", "smb://127.0.0.1/share/roms", SMB_URL_NO_SERVER, "");
   if (     !smb_url_path_fits("smb://127.0.0.1/share/Pok\xc3\xa9mon.srm")
         || !smb_url_path_fits("/local/Pok\xe9mon.srm"))
   {
      fprintf(stderr, "FAIL: a name that can be asked for is refused\n");
      bad++;
   }
   if (smb_url_path_fits("smb://127.0.0.1/share/Pok\xe9mon.srm"))
   {
      fprintf(stderr, "FAIL: a name that is not UTF-8 is not told\n");
      bad++;
   }
   bad += check_menu(&cfg, "127.0.0.1", "share", "roms");
   bad += check_menu(&cfg, "127.0.0.1", "share", "/roms/nes");
   bad += check_menu(&cfg, "127.0.0.1", "", "");
   bad += check_menu(&cfg, "NAS.invalid", "Retro", "");
   bad += check_menu(&cfg, "user@nas.invalid:1445", "share", "roms");
   bad += check_menu(&cfg, "::1", "share", "");
   bad += check_menu(&cfg, "[::1]:445", "share", "roms");
   if (bad)
      return 1;
   printf("ok: URLs checked against the settings\n");
   return 0;
}

struct smb2_context;
struct smb2_context *smb_ctx_new(void);

static int check_close_and_paths(void)
{
   struct test_reopen
   {
      char share[256];
      char path[PATH_MAX_LENGTH];
      int  flags;
   };
   unsigned i;
   int bad = 0;
#ifdef SMB_TEST_CONNECT_COUNT
   {
      struct smb_settings cfg;
      libretro_vfs_implementation_file s;
      smb_dir_handle *dh;
      size_t sub_cap = PATH_MAX_LENGTH + 64;
      size_t mb_cap  = PATH_MAX_LENGTH + 128;
      char *sub      = (char*)malloc(sub_cap);
      char *mb       = (char*)malloc(mb_cap);
      unsigned before;
      size_t k, n;

      if (!sub || !mb)
      {
         free(sub);
         free(mb);
         return 1;
      }
      memset(sub, 'd', PATH_MAX_LENGTH - 1);
      sub[PATH_MAX_LENGTH - 1] = '\0';
      memset(&cfg, 0, sizeof(cfg));
      cfg.server_address = "127.0.0.1";
      cfg.share          = "share";
      cfg.subdir         = sub;
      cfg.timeout        = 1;
      if (!smb_init_cfg(&cfg))
      {
         free(sub);
         free(mb);
         return 1;
      }
      before = share_connect_calls;
      memset(&s, 0, sizeof(s));
      if (     retro_vfs_stat_smb("game.srm", NULL, NULL) != 0
            || retro_vfs_file_open_smb(&s, "game.srm", RETRO_VFS_FILE_ACCESS_READ, 0)
            || share_connect_calls != before)
      {
         fprintf(stderr, "FAIL: PATH_MAX_LENGTH-1 subdir not rejected before connect (dials=%u)\n",
               share_connect_calls - before);
         bad = 1;
      }

      /* Valid UTF-8 under 1024 UTF-16 units whose share-relative UTF-8
       * byte length exceeds PATH_MAX_LENGTH (truncates on an ASCII byte). */
      cfg.subdir = "";
      if (!smb_init_cfg(&cfg))
      {
         free(sub);
         free(mb);
         return 1;
      }
      n = (size_t)snprintf(mb, mb_cap, "smb://127.0.0.1/share/");
      k = (PATH_MAX_LENGTH - 2) / 3;
      for (i = 0; i < k; i++)
      {
         mb[n++] = (char)0xe4;
         mb[n++] = (char)0xb8;
         mb[n++] = (char)0xad;
      }
      memcpy(mb + n, "abcd", 5);
      before = share_connect_calls;
      memset(&s, 0, sizeof(s));
      dh = retro_vfs_opendir_smb(mb, false);
      if (dh)
         retro_vfs_closedir_smb(dh);
      if (     dh != NULL
            || retro_vfs_stat_smb(mb, NULL, NULL) != 0
            || retro_vfs_file_open_smb(&s, mb, RETRO_VFS_FILE_ACCESS_READ, 0)
            || share_connect_calls != before)
      {
         fprintf(stderr, "FAIL: >=PATH_MAX_LENGTH multibyte SMB URL truncated instead of rejected (dials=%u)\n",
               share_connect_calls - before);
         bad = 1;
      }
      smb_shutdown();
      free(sub);
      free(mb);
   }
#endif
#if defined(HAVE_RETROSMB) && defined(SMB_TEST_CONNECT_COUNT)
   {
      static const char * const bad_utf8[] = {
         "\xff",
         "a\x80/b",
         "a\x81/b",
         "caf\xe9/game.srm",
         "cut2\xc3",
         "cut3\xe4\xb8",
         "cut4\xf0\x9f\x98",
         "over2/\xc0\xaf",
         "over3/\xe0\x80\xaf",
         "over4/\xf0\x80\x80\xaf",
         "surr/\xed\xa0\x80",
         "surr2/\xed\xbf\xbf",
         "hi1/\xf4\x90\x80\x80",
         "hi2/\xf5\x80\x80\x80"
      };
      struct smb_settings cfg;
      libretro_vfs_implementation_file s;
      struct rsmb_ctx *rc;
      struct rsmb_stat rst;
      char *big = (char*)malloc(2200);
      char url[128];
      unsigned before;
      size_t len;

      if (!big)
         return 1;
      memset(&cfg, 0, sizeof(cfg));
      cfg.server_address = "127.0.0.1";
      cfg.share          = "share";
      cfg.timeout        = 1;
      if (!smb_init_cfg(&cfg))
      {
         free(big);
         return 1;
      }
      len = (size_t)snprintf(big, 2200, "smb://127.0.0.1/share/");
      for (i = 0; i < 1025; i++)
         big[len + i] = (i % 8 == 7) ? '/' : 'a';
      big[len + i] = '\0';

      before = share_connect_calls;
      memset(&s, 0, sizeof(s));
      if (     retro_vfs_stat_smb(big, NULL, NULL) != 0
            || retro_vfs_file_open_smb(&s, big, RETRO_VFS_FILE_ACCESS_READ, 0)
            || retro_vfs_file_remove_smb(big) == 0
            || retro_vfs_file_rename_smb("smb://127.0.0.1/share/a", big) == 0
            || share_connect_calls != before)
      {
         fprintf(stderr, "FAIL: overlong ASCII SMB path not rejected before connect (dials=%u)\n",
               share_connect_calls - before);
         bad = 1;
      }

      /* 500 non-BMP codepoints (1000 UTF-16 units) + 25 ASCII = 1025 UTF-16 units (< PATH_MAX_LENGTH bytes). */
      len = (size_t)snprintf(big, 2200, "smb://127.0.0.1/share/");
      for (i = 0; i < 500; i++)
      {
         big[len++] = (char)0xf0;
         big[len++] = (char)0x9f;
         big[len++] = (char)0x98;
         big[len++] = (char)0x80;
      }
      memset(big + len, 'a', 25);
      big[len + 25] = '\0';
      before = share_connect_calls;
      if (     retro_vfs_stat_smb(big, NULL, NULL) != 0
            || retro_vfs_file_remove_smb(big) == 0
            || share_connect_calls != before)
      {
         fprintf(stderr, "FAIL: 1025-unit non-BMP SMB path not rejected (dials=%u)\n",
               share_connect_calls - before);
         bad = 1;
      }

      rc = rsmb_new();
      if (!rc)
      {
         smb_shutdown();
         free(big);
         return 1;
      }
      for (i = 0; i < (unsigned)(sizeof(bad_utf8) / sizeof(bad_utf8[0])); i++)
      {
         snprintf(url, sizeof(url), "smb://127.0.0.1/share/%s", bad_utf8[i]);
         before = share_connect_calls;
         memset(&s, 0, sizeof(s));
         if (     retro_vfs_stat_smb(url, NULL, NULL) != 0
               || retro_vfs_file_open_smb(&s, url, RETRO_VFS_FILE_ACCESS_READ, 0)
               || retro_vfs_file_remove_smb(url) == 0
               || retro_vfs_file_rename_smb("smb://127.0.0.1/share/a", url) == 0
               || rsmb_stat(rc, bad_utf8[i], &rst) == 0
               || share_connect_calls != before)
         {
            fprintf(stderr, "FAIL: invalid UTF-8 case %u not rejected before connect (dials=%u)\n",
                  i, share_connect_calls - before);
            bad = 1;
         }
      }
      rsmb_free(rc);

      /* Positive boundary checks: exact 1024 UTF-16 units and valid RFC 3629 scalars fit. */
      memset(big, 'a', 1024);
      big[1024] = '\0';
      if (!rsmb_path_fits(big))
         bad = 1;
      big[1024] = 'a';
      big[1025] = '\0';
      if (rsmb_path_fits(big))
         bad = 1;
      for (i = 0, len = 0; i < 512; i++)
      {
         big[len++] = (char)0xf0;
         big[len++] = (char)0x9f;
         big[len++] = (char)0x98;
         big[len++] = (char)0x80;
      }
      big[len] = '\0';
      if (!rsmb_path_fits(big))
         bad = 1;
      big[len]     = 'a';
      big[len + 1] = '\0';
      if (rsmb_path_fits(big))
         bad = 1;
      if (     !rsmb_path_fits("\xc2\x80/\xdf\xbf/\xe0\xa0\x80/\xed\x9f\xbf"
                  "/\xee\x80\x80/\xef\xbf\xbf/\xf0\x90\x80\x80/\xf4\x8f\xbf\xbf"))
         bad = 1;

      smb_shutdown();
      free(big);
   }
#endif
   for (i = 0; i < 4; i++)
   {
      libretro_vfs_implementation_file s;
      struct smb2_context *ctx = smb_ctx_new();
      struct test_reopen *ro   = NULL;
      bool writes              = i >= 2;
      int want                 = writes ? -1 : 0;
      int got;

      if (!ctx)
         return 1;
      if ((i & 1) == 0)
      {
         ro = (struct test_reopen*)calloc(1, sizeof(*ro));
         if (!ro)
            return 1;
         ro->flags = writes ? O_WRONLY : O_RDONLY;
      }
      memset(&s, 0, sizeof(s));
      s.smb_ctx    = (intptr_t)(uintptr_t)ctx;
      s.smb_reopen = (intptr_t)(uintptr_t)ro;
      s.smb_writes = (uint8_t)writes;
      got = retro_vfs_file_close_smb(&s);
      if (got != want)
      {
         fprintf(stderr, "FAIL: SMB close (writes=%d, reopen=%d): got %d, want %d\n",
               (int)writes, (i & 1) == 0, got, want);
         bad = 1;
      }
   }
   if (!bad)
      printf("ok: SMB path bounds and close write tracking\n");
   return bad;
}

#ifdef SMB_TEST_CONNECT_COUNT
/* Nothing can be done under @share, taken from the settings or from the
 * URL, and the server is not asked. */
static int check_share_refused(const char *share, bool configured)
{
   struct smb_settings cfg;
   libretro_vfs_implementation_file s;
   char url[600];
   char to[610];
   smb_dir_handle *dh;
   unsigned before = share_connect_calls;
   int bad         = 0;

   memset(&cfg, 0, sizeof(cfg));
   cfg.server_address = "127.0.0.1";
   cfg.share          = configured ? share : "";
   cfg.auth_mode      = RETRO_SMB2_SEC_NTLMSSP;
   cfg.timeout        = 1;
   if (!smb_init_cfg(&cfg))
      return 1;
   snprintf(url, sizeof(url), "smb://127.0.0.1/%s/game.srm", configured ? "Saves" : share);
   snprintf(to, sizeof(to), "%s.bak", url);
#define REFUSED(cond, what) do { if (!(cond)) { \
   fprintf(stderr, "FAIL: %s share %.16s (%u octets): %s\n", \
         configured ? "configured" : "URL", share, (unsigned)strlen(share), what); \
   bad = 1; } } while (0)
   REFUSED(retro_vfs_stat_smb(url, NULL, NULL) == 0, "stat finds something");
   REFUSED(retro_vfs_presence_smb(url) == -1, "presence is known");
   memset(&s, 0, sizeof(s));
   REFUSED(!retro_vfs_file_open_smb(&s, url, RETRO_VFS_FILE_ACCESS_READ, 0), "opened to read");
   memset(&s, 0, sizeof(s));
   REFUSED(!retro_vfs_file_open_smb(&s, url, RETRO_VFS_FILE_ACCESS_WRITE, 0), "opened to write");
   REFUSED(retro_vfs_file_remove_smb(url) != 0, "removed");
   REFUSED(retro_vfs_file_rename_smb(url, to) != 0, "renamed");
   REFUSED(retro_vfs_mkdir_smb(url) == -1, "a folder made");
   REFUSED(retro_vfs_rmdir_smb(url) == -1, "a folder removed");
   *strrchr(url, '/') = '\0';
   REFUSED(!(dh = retro_vfs_opendir_smb(url, false)), "listed");
   if (dh)
      retro_vfs_closedir_smb(dh);
   REFUSED(smb_url_failure(url) == SMB_FAILURE_SHARE, "the share is not blamed");
   REFUSED(retro_vfs_stat_smb("smb://", NULL, NULL)
         == (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY), "the discovery root is gone");
   if (share_connect_calls != before)
   {
      fprintf(stderr, "FAIL: %s share %.16s (%u octets): dialed %u times, last for %.16s (%u octets)\n",
            configured ? "configured" : "URL", share, (unsigned)strlen(share),
            share_connect_calls - before, share_connected, (unsigned)strlen(share_connected));
      bad = 1;
   }
#undef REFUSED
   return bad;
}

/* The server is asked for @share, whole */
static int check_share_asked(const char *share, bool configured)
{
   struct smb_settings cfg;
   char url[600];
   unsigned before = share_connect_calls;

   memset(&cfg, 0, sizeof(cfg));
   cfg.server_address = "127.0.0.1";
   cfg.share          = configured ? share : "";
   cfg.auth_mode      = RETRO_SMB2_SEC_NTLMSSP;
   cfg.timeout        = 1;
   if (!smb_init_cfg(&cfg))
      return 1;
   snprintf(url, sizeof(url), "smb://127.0.0.1/%s/game.srm", share);
   share_connected[0] = '\0';
   retro_vfs_stat_smb(url, NULL, NULL);
   if (share_connect_calls != before && !strcmp(share_connected, share))
      return 0;
   fprintf(stderr, "FAIL: %s share %.16s (%u octets): dialed %u times, last for %.16s\n",
         configured ? "configured" : "URL", share, (unsigned)strlen(share),
         share_connect_calls - before, share_connected);
   return 1;
}

static int check_share_names(void)
{
   static const char * const refused[] = {
      "Saves\x81", "Saves\xff", "Saves\xc3", "Saves\xe4\xb8", "Saves\xf0\x9f\x98",
      "Saves\x81more", "\x81Saves", "Saves\xc1\xbf", "Saves\xe0\x9f\xbf",
      "Saves\xed\xa0\x80", "Saves\xed\xbf\xbf", "Saves\xf0\x8f\xbf\xbf",
      "Saves\xf4\x90\x80\x80", "Saves\xf5\x80\x80\x80"
   };
   static const char * const asked[] = {
      "Saves", "Saves$", "My Saves", "S\xc3\xa4ves",
      "\xe3\x82\xbb\xe3\x83\xbc\xe3\x83\x96", "\xf0\x9f\x98\x80",
      "\xc2\x80\xdf\xbf", "\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbf",
      "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"
   };
   char name[301];
   unsigned i, k;
   int bad = 0;

   share_connect_none = true;
   for (k = 0; k < 2; k++)
   {
      for (i = 0; i < sizeof(refused) / sizeof(*refused); i++)
         bad |= check_share_refused(refused[i], k != 0);
      for (i = 0; i < sizeof(asked) / sizeof(*asked); i++)
         bad |= check_share_asked(asked[i], k != 0);
      /* 255 octets are the most that are kept of a share */
      for (i = 0; i < 255; i += 3)
         memcpy(name + i, "\xe4\xb8\xad", 3);
      name[255] = '\0';
      bad |= check_share_asked(name, k != 0);
      memset(name, 'a', sizeof(name));
      name[256] = '\0';
      bad |= check_share_refused(name, k != 0);
      name[256] = 'a';
      name[300] = '\0';
      bad |= check_share_refused(name, k != 0);
   }
   share_connect_none = false;
   smb_shutdown();
   if (!bad)
      printf("ok: SMB share names go whole or not at all\n");
   return bad;
}
#endif

/* Reach discovery through the same VFS dispatch as the file browser. */
static int discovery_root(void)
{
   libretro_vfs_implementation_dir *dir;
   if (check_close_and_paths() != 0)
      return 1;
#ifdef SMB_TEST_CONNECT_COUNT
   if (check_share_names() != 0)
      return 1;
#endif
   dir = retro_vfs_opendir_impl("smb://", false);
   if (!dir)
   {
      if (dir)
         retro_vfs_closedir_impl(dir);
      fprintf(stderr, "FAIL: VFS did not open the SMB discovery root\n");
      return 1;
   }
   while (retro_vfs_readdir_impl(dir))
      puts(retro_vfs_dirent_get_name_impl(dir));
   retro_vfs_closedir_impl(dir);
   return 0;
}

int main(int argc, char **argv)
{
   struct smb_settings cfg;
   libretro_vfs_implementation_file stream;
   libretro_vfs_implementation_file held[2];
   smb_dir_handle *dh;
   libretro_vfs_implementation_dir *rdir;
   struct smbc_dirent *ent;
   char url[512];
   uint8_t buf[4096];
   int64_t size  = 0;
   int64_t mtime = 0;
   time_t now;
   int found = 0;
   int i;

   if (getenv("SMB_DISCOVERY_TEST"))
      return discovery_root();
   if (getenv("SMB_CHECK_URLS"))
      return check_urls();
   if (argc < 5)
      return 2;
   network_init();
   memset(&cfg, 0, sizeof(cfg));
   cfg.server_address = argv[1];
   cfg.share          = argv[2];
   cfg.username       = argv[3];
   cfg.password       = argv[4];
   cfg.workgroup      = argc > 5 ? argv[5] : "";
   cfg.timeout        = 5;
   cfg.num_contexts   = 2;
   cfg.auth_mode      = RETRO_SMB2_SEC_NTLMSSP;
   if (!smb_init_cfg(&cfg))
   {
      fprintf(stderr, "FAIL: smb_init_cfg\n");
      return 1;
   }
   /* SMB_EXPECT_FAILURE (resolve, connect, login or share) */
   if (getenv("SMB_EXPECT_FAILURE"))
      return expect_failure(&cfg, argv[2], getenv("SMB_EXPECT_FAILURE"));
   snprintf(url, sizeof(url), "smb://%s/%s/rsmb_test.bin", argv[1], argv[2]);
   if (smb_url_failure(url) != SMB_FAILURE_UNKNOWN)
   {
      fprintf(stderr, "FAIL: a code before any connect\n");
      return 1;
   }
   now = time(NULL);
   if (retro_vfs_stat_smb(url, &size, &mtime) == 0 || size != 200000)
   {
      fprintf(stderr, "FAIL: stat (%lld)\n", (long long)size);
      return 1;
   }
   if (mtime < (int64_t)now - 300 || mtime > (int64_t)now + 300)
   {
      fprintf(stderr, "FAIL: mtime %lld, now %lld\n",
            (long long)mtime, (long long)now);
      return 1;
   }
   mtime = 0;
   if (     !path_get_mtime(url, &mtime)
         || mtime < (int64_t)now - 300 || mtime > (int64_t)now + 300)
   {
      fprintf(stderr, "FAIL: path_get_mtime %lld, now %lld\n",
            (long long)mtime, (long long)now);
      return 1;
   }
   if (smb_url_failure(url) != SMB_FAILURE_CONNECTED)
   {
      fprintf(stderr, "FAIL: code %s after a connect, want connected\n",
            failure_name(smb_url_failure(url)));
      return 1;
   }
   memset(&stream, 0, sizeof(stream));
   if (!retro_vfs_file_open_smb(&stream, url, RETRO_VFS_FILE_ACCESS_READ, 0))
   {
      fprintf(stderr, "FAIL: open\n");
      return 1;
   }
   if (retro_vfs_file_seek_smb(&stream, 100, RETRO_VFS_SEEK_POSITION_START) != 0
         || retro_vfs_file_read_smb(&stream, buf, 16) != 16
         || buf[0] != (uint8_t)(100 * 31 + 7)
         || retro_vfs_file_tell_smb(&stream) != 116
         || stream.smb_writes != 0)
   {
      fprintf(stderr, "FAIL: seek/read/tell\n");
      return 1;
   }
   free((void*)(uintptr_t)stream.smb_reopen);
   stream.smb_reopen = (intptr_t)0;
   if (retro_vfs_file_close_smb(&stream) != 0)
   {
      fprintf(stderr, "FAIL: read-only close without reopen record\n");
      return 1;
   }

   snprintf(url, sizeof(url), "smb://%s/%s", argv[1], argv[2]);
   if (!(dh = retro_vfs_opendir_smb(url, false)))
   {
      fprintf(stderr, "FAIL: opendir\n");
      return 1;
   }
   while ((ent = retro_vfs_readdir_smb(dh)))
      if (strcmp(ent->name, "rsmb_test.bin") == 0 && ent->size == 200000)
         found = 1;
   retro_vfs_closedir_smb(dh);
   if (!found)
   {
      fprintf(stderr, "FAIL: readdir\n");
      return 1;
   }
   if (directory_metadata(url)) return 1;
   printf("ok: directory metadata uses listing size and mtime without extra stat\n");
   /* both pool slots held by open files: a missing path's stat, open
    * and opendir each connect privately, and LSan sees any of those
    * connections a failure does not close */
   snprintf(url, sizeof(url), "smb://%s/%s/rsmb_test.bin", argv[1], argv[2]);
   memset(held, 0, sizeof(held));
   for (i = 0; i < 2; i++)
      if (!retro_vfs_file_open_smb(&held[i], url, RETRO_VFS_FILE_ACCESS_READ, 0))
      {
         fprintf(stderr, "FAIL: open %d of 2\n", i + 1);
         return 1;
      }
   snprintf(url, sizeof(url), "smb://%s/%s/rsmb_missing.bin", argv[1], argv[2]);
   memset(&stream, 0, sizeof(stream));
   if (     retro_vfs_stat_smb(url, NULL, NULL) != 0
         || retro_vfs_file_open_smb(&stream, url, RETRO_VFS_FILE_ACCESS_READ, 0)
         || retro_vfs_opendir_smb(url, false))
   {
      fprintf(stderr, "FAIL: a missing path was found\n");
      return 1;
   }
   if (smb_url_failure(url) != SMB_FAILURE_CONNECTED)
   {
      fprintf(stderr, "FAIL: code %s after a missing path, want connected\n",
            failure_name(smb_url_failure(url)));
      return 1;
   }
   for (i = 0; i < 2; i++)
      retro_vfs_file_close_smb(&held[i]);
#ifdef HAVE_RETROSMB
   snprintf(url, sizeof(url), "smb://%s/%s", argv[1], argv[2]);
   if (directory_cancel(url))
      return 1;
#endif
   /* the share browser: with no share configured, smb://server lists
    * the shares; "share" is there, IPC$ and the hidden one are not */
   smb_shutdown();
   cfg.share = "";
   if (!smb_init_cfg(&cfg))
   {
      fprintf(stderr, "FAIL: smb_init_cfg (browse)\n");
      return 1;
   }
   snprintf(url, sizeof(url), "smb://%s", argv[1]);
   found = 0;
   if (!(dh = retro_vfs_opendir_smb(url, false)))
   {
      fprintf(stderr, "FAIL: opendir server\n");
      return 1;
   }
   while ((ent = retro_vfs_readdir_smb(dh)))
   {
      if (strcmp(ent->name, argv[2]) == 0)
         found = 1;
      if (strcmp(ent->name, "IPC$") == 0 || strcmp(ent->name, "hidden$") == 0)
         found = -1;
   }
   retro_vfs_closedir_smb(dh);
   if (found != 1)
   {
      fprintf(stderr, "FAIL: share browse (%d)\n", found);
      return 1;
   }
   /* the same listing through the dispatcher, as the menu browses it */
#ifdef SMB_TEST_CONNECT_COUNT
   i = (int)share_connect_calls;
#endif
   found = 0;
   if (!(rdir = retro_vfs_opendir_impl(url, false)))
   {
      fprintf(stderr, "FAIL: dispatcher opendir server\n");
      return 1;
   }
   while (retro_vfs_readdir_impl(rdir))
      if (     strcmp(retro_vfs_dirent_get_name_impl(rdir), argv[2]) == 0
            && retro_vfs_dirent_is_dir_impl(rdir))
         found = 1;
   retro_vfs_closedir_impl(rdir);
#ifdef SMB_TEST_CONNECT_COUNT
   if (share_connect_calls != (unsigned)i)
   {
      fprintf(stderr, "FAIL: returning to the share list logged in again\n");
      return 1;
   }
#endif
   if (found != 1)
   {
      fprintf(stderr, "FAIL: dispatcher share browse\n");
      return 1;
   }
   cfg.password = "rsmb-deliberately-wrong-password";
   if (!smb_init_cfg(&cfg)) return 1;
   if ((dh = retro_vfs_opendir_smb(url, false)))
   {
      retro_vfs_closedir_smb(dh);
      fprintf(stderr, "FAIL: share browser reused another password's connection\n");
      return 1;
   }
   cfg.password = argv[4];
   if (!smb_init_cfg(&cfg) || !(dh = retro_vfs_opendir_smb(url, false)))
   {
      fprintf(stderr, "FAIL: share browser did not recover its credentials\n");
      return 1;
   }
   retro_vfs_closedir_smb(dh);
   smb_shutdown();
   printf("ok: VFS over the SMB backend\n");
   return 0;
}
