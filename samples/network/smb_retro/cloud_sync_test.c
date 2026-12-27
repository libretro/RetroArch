/* Cloud sync connects and disconnects on one thread while the smb://
 * VFS connects privately on another, as during a scan. libsmb2 keeps
 * every context on one global list, so both must make and drop them
 * through the VFS's locked wrappers; the libsmb2 TSan lane reports
 * any that does not. A first sync then finds no server manifest,
 * which must read as absent rather than fail. Same arguments as
 * vfs_test; expects rsmb_test.bin to exist. */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <boolean.h>
#include <net/net_compat.h>
#include <vfs/vfs.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_file.h>
#include <rthreads/rthreads.h>
#include "../../../libretro-common/vfs/vfs_implementation_smb.h"

#include "../../../network/cloud_sync/smb.c"

#define ROUNDS 4

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

/* cloud_sync_driver.c's, for one that nobody stops */
bool cloud_sync_wait(unsigned ms)
{
   retro_sleep(ms);
   return true;
}
void cloud_sync_server_is(enum cloud_sync_server status) { (void)status; }

static char url[512];
static int  sync_bad, stat_bad;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   (void)path;
   (void)file;
   *(bool*)user_data = success;
}

static void syncer(void *arg)
{
   int i;
   (void)arg;
   for (i = 0; i < ROUNDS; i++)
   {
      bool ok = false;
      smb_sync_begin(on_done, &ok);
      if (!ok)
         sync_bad++;
      smb_sync_end(on_done, &ok);
   }
}

static void stater(void *arg)
{
   int i;
   int64_t size;
   (void)arg;
   for (i = 0; i < ROUNDS * 2; i++)
      if (retro_vfs_stat_smb(url, &size, NULL) == 0)
         stat_bad++;
}

/* A first sync: no manifest.server and no subdirectory yet */
static int first_sync_bad(void)
{
   static const char *missing[] = {
      "manifest.server", "rsmb_no_such_dir/manifest.server" };
   bool ok = false;
   int  bad = 0;
   unsigned i;
   smb_sync_begin(on_done, &ok);
   if (!ok)
      return 1;
   for (i = 0; i < sizeof(missing) / sizeof(missing[0]); i++)
   {
      ok = false;
      smb_read(missing[i], "cloud_sync_test.tmp", NULL, on_done, &ok);
      if (!ok)
      {
         fprintf(stderr, "FAIL: read of missing %s\n", missing[i]);
         bad++;
      }
      ok = false;
      smb_free(missing[i], NULL, on_done, &ok);
      if (!ok)
      {
         fprintf(stderr, "FAIL: free of missing %s\n", missing[i]);
         bad++;
      }
   }
   smb_sync_end(on_done, &ok);
   return bad;
}

static char    got[16];
static int64_t listed;

static void on_got(void *user_data, const char *path, bool success, RFILE *file)
{
   int64_t len = file ? filestream_read(file, got, sizeof(got) - 1) : 0;
   (void)path;
   got[len > 0 ? len : 0] = '\0';
   listed           = file ? filestream_get_size(file) : 0;
   if (file)
      filestream_close(file);
   *(bool*)user_data = success;
}

static bool sync_put(const char *text, cloud_sync_version_t *v)
{
   bool   ok = false;
   RFILE *f;
   if (     !filestream_write_file("cloud_sync_test.tmp", text, strlen(text))
         || !(f = filestream_open("cloud_sync_test.tmp",
               RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   smb_update("saves/a.srm", f, v, on_done, &ok);
   filestream_close(f);
   return ok;
}

/* A save made, replaced, refused to another and removed */
static int replace_bad(bool destructive)
{
   cloud_sync_version_t v, old;
   bool ok  = false;
   int  bad = 0;
   smb_set.destructive = destructive;
   memset(&v, 0, sizeof(v));
   smb_sync_begin(on_done, &ok);
   if (!ok)
      return 1;
#define STEP(cond, what) \
   do { if (!(cond)) { bad++; fprintf(stderr, "FAIL: %s, destructive %d\n", what, destructive); } } while (0)
   STEP(sync_put("one", &v) && v.known, "make");
   old = v;
   STEP(sync_put("three", &v) && strcmp(old.etag, v.etag), "replace");
   STEP(!sync_put("two", &old) && old.refused, "another's is refused");
   smb_read("saves/a.srm", "cloud_sync_test.tmp", NULL, on_got, &ok);
   STEP(ok && !strcmp(got, "three"), "read back");
   smb_list("cloud_sync_test.tmp", on_got, &ok);
   STEP(ok && listed == 12 && !strcmp(got, "saves/a.srm\n"), "one file, and nothing left beside it");
   smb_free("saves/a.srm", &v, on_done, &ok);
   STEP(ok, "remove");
   smb_read("saves/a.srm", "cloud_sync_test.tmp", NULL, on_got, &ok);
   STEP(ok && !*got, "removed");
#undef STEP
   smb_sync_end(on_done, &ok);
   filestream_delete("cloud_sync_test.tmp");
   return bad;
}

int main(int argc, char **argv)
{
   struct smb_settings cfg;
   libretro_vfs_implementation_file held;
   settings_t *settings = config_get_ptr();
   sthread_t *t[2];
   int i;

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
   cfg.num_contexts   = 1;   /* held below: every stat connects privately */
   cfg.auth_mode      = RETRO_SMB2_SEC_NTLMSSP;
   if (!smb_init_cfg(&cfg))
   {
      fprintf(stderr, "FAIL: smb_init_cfg\n");
      return 1;
   }
   strlcpy(settings->arrays.smb_client_server_address, cfg.server_address,
         sizeof(settings->arrays.smb_client_server_address));
   strlcpy(settings->arrays.smb_client_share, cfg.share,
         sizeof(settings->arrays.smb_client_share));
   strlcpy(settings->arrays.smb_client_username, cfg.username,
         sizeof(settings->arrays.smb_client_username));
   strlcpy(settings->arrays.smb_client_password, cfg.password,
         sizeof(settings->arrays.smb_client_password));
   strlcpy(settings->arrays.smb_client_workgroup, cfg.workgroup,
         sizeof(settings->arrays.smb_client_workgroup));
   settings->uints.smb_client_auth_mode = cfg.auth_mode;
   settings->uints.smb_client_timeout   = cfg.timeout;
   smb_sync_capture();

   snprintf(url, sizeof(url), "smb://%s/%s/rsmb_test.bin", argv[1], argv[2]);
   memset(&held, 0, sizeof(held));
   if (!retro_vfs_file_open_smb(&held, url, RETRO_VFS_FILE_ACCESS_READ, 0))
   {
      fprintf(stderr, "FAIL: open %s\n", url);
      return 1;
   }
   t[0] = sthread_create(syncer, NULL);
   t[1] = sthread_create(stater, NULL);
   for (i = 0; i < 2; i++)
      if (t[i])
         sthread_join(t[i]);
   retro_vfs_file_close_smb(&held);
   if (first_sync_bad() || replace_bad(true) || replace_bad(false))
   {
      smb_shutdown();
      return 1;
   }
   smb_shutdown();

   if (!t[0] || !t[1] || sync_bad || stat_bad)
   {
      fprintf(stderr, "FAIL: %d of %d cloud sync connects, %d of %d stats\n",
            sync_bad, ROUNDS, stat_bad, ROUNDS * 2);
      return 1;
   }
   printf("PASS: cloud sync beside private VFS connections, first sync, replaces\n");
   return 0;
}
