/* runahead_tmp_dir_private(), extracted verbatim from runahead.c,
 * against real directories: the run-ahead copy of a core goes only
 * into a directory of ours that no one else could have written to. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#ifndef _WIN32
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(ANDROID) && !defined(_WIN32)
#include <compat/strl.h>
#endif

#define RARCH_WARN(...) do { } while (0)

#include "runahead_tmpdir_fragment.c"
#if defined(ANDROID) && !defined(_WIN32)
static const char *stub_app_cores_dir;

static const char *android_app_cores_dir(void)
{
   return stub_app_cores_dir;
}

#include "runahead_tmpdir_alloc_fragment.c"
#endif

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("   FAIL "); \
   printf(__VA_ARGS__); printf("\n"); } } while (0)

#ifndef _WIN32
static char base[64];
static char path[128];

static const char *at(const char *name)
{
   snprintf(path, sizeof(path), "%s/%s", base, name);
   return path;
}

static mode_t mode_of(const char *p)
{
   struct stat st;
   return lstat(p, &st) == 0 ? (st.st_mode & 0777) : 0;
}

static void make_dir(const char *name, mode_t mode)
{
   mkdir(at(name), 0700);
   chmod(at(name), mode);
}
#endif

#if defined(ANDROID) && !defined(_WIN32)
/* The directory a copy goes to: the app's own, then the core's */
static void android_dirs(void)
{
   const char *app_cores = "/data/user/0/com.retroarch.aarch64/cores";
   const char *sdcard    = "/sdcard/RetroArch/cores";
   char *got;

   stub_app_cores_dir = app_cores;
   got = get_tmpdir_alloc(sdcard);
   CHECK(got != NULL && strcmp(got, app_cores) == 0,
         "Android prefers app cores dir over override_dir (got \"%s\")",
         got ? got : "(null)");
   free(got);
   printf("   ok   Android prefers app cores dir over override_dir\n");

   stub_app_cores_dir = app_cores;
   got = get_tmpdir_alloc("");
   CHECK(got != NULL && strcmp(got, app_cores) == 0,
         "Android prefers app cores dir over empty override_dir (got \"%s\")",
         got ? got : "(null)");
   free(got);
   printf("   ok   Android prefers app cores dir over empty override_dir\n");

   stub_app_cores_dir = NULL;
   got = get_tmpdir_alloc(app_cores);
   CHECK(got != NULL && strcmp(got, app_cores) == 0,
         "Android falls back to override_dir when app cores dir is NULL (got \"%s\")",
         got ? got : "(null)");
   free(got);

   stub_app_cores_dir = "";
   got = get_tmpdir_alloc(app_cores);
   CHECK(got != NULL && strcmp(got, app_cores) == 0,
         "Android falls back to override_dir when app cores dir is empty (got \"%s\")",
         got ? got : "(null)");
   free(got);
   printf("   ok   Android falls back to override_dir when app cores dir is NULL or empty\n");

   stub_app_cores_dir = NULL;
   got = get_tmpdir_alloc("");
   CHECK(got == NULL,
         "Android returns NULL when app cores dir is NULL and override_dir is empty (got \"%s\")",
         got ? got : "(null)");
   free(got);
   printf("   ok   Android returns NULL when app cores dir is NULL and override_dir is empty\n");

   stub_app_cores_dir = NULL;
   got = get_tmpdir_alloc(NULL);
   CHECK(got != NULL && got[0] == '\0',
         "Android returns empty allocated string when both dirs are NULL (got \"%s\")",
         got ? got : "(null)");
   free(got);
   printf("   ok   Android returns empty string when both dirs are NULL\n");
}
#endif

int main(void)
{
#if !defined(_WIN32) && !defined(ANDROID) && !defined(__SWITCH2__)
   char target[128];
#endif

#ifdef _WIN32
   printf("   skip Windows takes its temp dir unchecked\n");
#else
   strcpy(base, "/tmp/ra_tmpdir_XXXXXX");
   if (!mkdtemp(base))
      return 2;

#if defined(__SWITCH2__) || defined(ANDROID)
   make_dir("world", 0777);
   CHECK(runahead_tmp_dir_private(at("world")), "a single-user temp dir refused");
   CHECK(mode_of(at("world")) == 0777, "a single-user temp dir's mode changed");
   printf("   ok   a single-user console takes its temp dir as is\n");
#ifdef ANDROID
   android_dirs();
#endif
#else

   make_dir("own", 0700);
   CHECK(runahead_tmp_dir_private(at("own")), "a 0700 directory of ours refused");
   printf("   ok   a directory of ours, closed to others, is used\n");

   make_dir("readable", 0755);
   CHECK(runahead_tmp_dir_private(at("readable")), "a 0755 directory of ours refused");
   CHECK(mode_of(at("readable")) == 0700, "left at %o, want 700", mode_of(at("readable")));
   printf("   ok   one others can only read is used, and closed to them\n");

   make_dir("upg", 0770);
   CHECK(runahead_tmp_dir_private(at("upg")), "a group-writable directory in our own group refused");
   printf("   ok   group-writable in our own group is used\n");

   make_dir("world", 0777);
   CHECK(!runahead_tmp_dir_private(at("world")), "a world-writable directory used");
   CHECK(mode_of(at("world")) == 0777, "a refused directory's mode changed");
   printf("   ok   one anyone could have written to is refused, as it is\n");

   make_dir("real", 0700);
   snprintf(target, sizeof(target), "%s/real", base);
   CHECK(symlink(target, at("link")) == 0, "symlink fixture");
   CHECK(!runahead_tmp_dir_private(at("link")), "a link to a directory used");
   printf("   ok   a link to a directory is refused\n");

   fclose(fopen(at("file"), "w"));
   CHECK(!runahead_tmp_dir_private(at("file")), "a regular file used");
   CHECK(!runahead_tmp_dir_private(at("missing")), "a missing directory used");
   printf("   ok   a file, or nothing, is refused\n");

   if (geteuid() == 0)
   {
      make_dir("theirs", 0700);
      CHECK(chown(at("theirs"), 65534, 65534) == 0, "chown fixture");
      CHECK(!runahead_tmp_dir_private(at("theirs")), "another user's directory used");
      make_dir("group", 0770);
      CHECK(chown(at("group"), 0, 65534) == 0, "chgrp fixture");
      CHECK(!runahead_tmp_dir_private(at("group")), "a directory another group can write used");
      printf("   ok   another user's, or one another group can write, is refused\n");
   }
   else
      printf("   skip another owner and another group need root to set up\n");
#endif

   {
      char cmd[96];
      snprintf(cmd, sizeof(cmd), "rm -rf %s", base);
      if (system(cmd) != 0) { }
   }
#endif
   if (failures)
   {
      printf("FAIL runahead_tmpdir_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("PASS runahead_tmpdir_test\n");
   return 0;
}
