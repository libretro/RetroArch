/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (jni_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* vfs_implementation_saf.c, built for the host, driving the real Java
 * class in a JVM over FakeProvider: every method ID it looks up at init
 * and every JNI call it makes afterwards. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jni.h>
#include <vfs/vfs_implementation_saf.h>

#define TREE "content://com.android.externalstorage.documents/tree/primary%3ATree"

static JNIEnv *test_env;
static int     failures;
static unsigned env_lookups;
static const void *watched;
static unsigned watched_frees;

/* Linked with --wrap=free, to see a close let go of its stream */
void __real_free(void *ptr);
void __wrap_free(void *ptr);
void __wrap_free(void *ptr)
{
   if (ptr && ptr == watched)
      watched_frees++;
   __real_free(ptr);
}

static JNIEnv *get_env(void)
{
   env_lookups++;
   return test_env;
}

static void check(int ok, const char *what)
{
   printf("%s %s\n", ok ? "[SUCCESS]" : "[FAILED]", what);
   if (!ok)
      failures++;
}

static void test_content_uri(void)
{
   char *path = retro_vfs_path_from_content_saf(
         "content://p/tree/a%3Ab/document/a:b%2fgame%20one%00%2");
   check(path && !strcmp(path, "saf://content:%2F%2Fp%2Ftree%2Fa%253Ab//game one%00%2"),
         "tree prefix uses decoded length and invalid escapes stay literal");
   free(path);
   path = retro_vfs_path_from_content_saf("content://p/document/a%2Fb");
   check(path && !strcmp(path, "saf://content:%2F%2Fp%2Fdocument%2Fa%252Fb//"),
         "standalone document keeps the entire URI as its tree");
   free(path);
   path = retro_vfs_path_from_content_saf("content://p/tree/a/document/a");
   check(path && !strcmp(path, "saf://content:%2F%2Fp%2Ftree%2Fa//"),
         "tree root has a slash path");
   free(path);
   check(!retro_vfs_path_from_content_saf("content://p"),
         "content URI without a path is rejected");
}

static void test_path_view(void)
{
   char input[] = "saf://a%2Fb%25/dir/file%20name";
   const char root[] = "saf://tree";
   struct retro_vfs_saf_path_view view;
   struct libretro_vfs_implementation_saf_path_split_result owned;

   check(retro_vfs_path_view_saf(&view, input)
         && !strcmp(view.tree, "a/b%")
         && view.path == input + sizeof("saf://a%2Fb%25/") - 1,
         "only the tree is decoded and the suffix is borrowed");
   free(view.tree);
   check(retro_vfs_path_view_saf(&view, root)
         && view.path == root + sizeof(root) - 1,
         "the tree root borrows the terminating NUL");
   free(view.tree);
   check(!retro_vfs_path_view_saf(&view, "other://tree")
         && !view.tree && !view.path, "invalid scheme clears the view");

   if (retro_vfs_path_split_saf(&owned, input))
   {
      memset(input, 0, sizeof(input));
      check(!strcmp(owned.tree, "a/b%") && !strcmp(owned.path, "dir/file%20name"),
            "the owning splitter still returns independent strings");
      free(owned.path);
      free(owned.tree);
   }
   else
      check(0, "owning split");
}

static void test_tree_buffer(void)
{
   struct retro_vfs_saf_path_buffer buffer;
   char input[sizeof(buffer.local_tree) + 10] = "saf://";
   size_t n;

   for (n = sizeof(buffer.local_tree) - 1; n <= sizeof(buffer.local_tree); n++)
   {
      memset(input + 6, 'a', n);
      memcpy(input + 6 + n, "/x", 3);
      check(retro_vfs_path_buffer_saf(&buffer, input)
            && (buffer.view.tree == buffer.local_tree) == (n < sizeof(buffer.local_tree))
            && strlen(buffer.view.tree) == n && buffer.view.path == input + 7 + n,
            n < sizeof(buffer.local_tree) ? "tree fits with terminator" : "long tree uses heap");
      retro_vfs_path_buffer_free_saf(&buffer);
   }
}

static void test_stat(void)
{
   int64_t size  = -1;
   int64_t mtime = -1;
   int     dst   = -1;
   int     r     = retro_vfs_stat_saf(TREE, "/big.bin", &size, &mtime);
   check(r == RETRO_VFS_STAT_IS_VALID && size == 5000000000LL, "stat of a file gives its size");
   check(mtime == 1700000000LL, "stat of a file gives its mtime in seconds");
   mtime = -1;
   r = retro_vfs_stat_saf(TREE, "/roms", NULL, &mtime);
   check(r == (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY), "stat of a directory");
   check(mtime == -1, "an mtime the provider does not know is left alone");
   size = 7;
   r = retro_vfs_stat_saf(TREE, "/missing", &size, NULL);
   check(r == 0 && size == 7, "stat of a missing path is 0 and leaves the size alone");
   r = retro_vfs_copy_stat_saf(TREE, "/missing", &size, "/roms", &dst);
   check(!r && size == 7 && dst == -1, "missing copy source skips destination");
   r = retro_vfs_copy_stat_saf(TREE, "/roms", &size, "/big.bin", &dst);
   check((r & RETRO_VFS_STAT_IS_DIRECTORY) && dst == -1, "directory source skips destination");
   r = retro_vfs_copy_stat_saf(TREE, "/big.bin", &size, "/roms", &dst);
   check(r == RETRO_VFS_STAT_IS_VALID && size == 5000000000LL
         && dst == (RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY),
         "paired stats keep source size and destination type");
}

static void test_readdir(void)
{
   libretro_vfs_implementation_saf_dir *d = retro_vfs_opendir_saf(TREE, "/roms", false);
   unsigned count = 0, games = 0;
   int      odd = 0, sub = 0, order = 1;
   char     want[32];

   check(d != NULL, "opendir");
   if (!d)
      return;
   env_lookups = 0;
   while (retro_vfs_readdir_saf(d))
   {
      const char *name = retro_vfs_dirent_get_name_saf(d);
      bool        dir  = retro_vfs_dirent_is_dir_saf(d);
      count++;
      if (!strcmp(name, "sub"))
         sub = dir;
      /* U+1F3AE as the two surrogates GetStringUTFChars encodes, NUL as C0 80 */
      else if (!strcmp(name, "caf\xc3\xa9 \xed\xa0\xbc\xed\xbe\xae \xc0\x80x"))
         odd = !dir;
      else
      {
         sprintf(want, "game%03u.sfc", games % 1000u);
         if (strcmp(name, want) || dir)
            order = 0;
         games++;
      }
   }
   check(count == 302 && games == 300, "readdir walks every child across batches");
   check(order, "readdir keeps names intact across batch boundaries");
   check(odd, "readdir hands names over in modified UTF-8");
   check(sub, "readdir flags directories");
   check(!retro_vfs_readdir_saf(d) && retro_vfs_dirent_get_name_saf(d) == NULL, "readdir stays exhausted");
   check(retro_vfs_closedir_saf(d) == 0, "closedir");

   check(env_lookups == 2, "only the two batch fills request a JNI environment");

   d = retro_vfs_opendir_saf(TREE, "/roms", false);
   check(d && retro_vfs_readdir_saf(d), "read one entry from a full batch");
   env_lookups = 0;
   check(d && retro_vfs_closedir_saf(d) == 0 && env_lookups == 1,
         "early close still reaches Java");

   d = retro_vfs_opendir_saf(TREE, "/empty", false);
   env_lookups = 0;
   check(d && !retro_vfs_readdir_saf(d), "readdir of an empty directory");
   check(d && retro_vfs_closedir_saf(d) == 0 && env_lookups == 1,
         "empty directory needs no JNI lookup at close");

   d = retro_vfs_opendir_saf(TREE, "/roms", false);
   check(d && retro_vfs_readdir_saf(d), "read one entry before Java is refused");
   if (d)
   {
      JNIEnv *env = test_env;
      test_env    = NULL;
      watched     = d;
      check(retro_vfs_closedir_saf(d) == -1 && watched_frees == 1,
            "close without a JNI environment fails and frees the stream");
      watched     = NULL;
      test_env    = env;
   }
}

static void test_copy_open(void)
{
   int dst;
   /* The fake provider returns numbers, not descriptors to close. */
   env_lookups = 0;
   check(retro_vfs_copy_open_saf(TREE, "/big.bin", "/copy.bin", &dst) >= 0
         && dst >= 0 && env_lookups == 1, "same-tree opens share one JNI environment");
   check(retro_vfs_copy_open_saf(TREE, "/missing", "/untouched", &dst) == -1
         && dst == -1 && !retro_vfs_stat_saf(TREE, "/untouched", NULL, NULL),
         "missing source leaves destination absent");
   check(retro_vfs_copy_open_saf(TREE, "/big.bin", "/missing/file", &dst) >= 0
         && dst == -1, "failed destination leaves source for caller cleanup");
}

static void test_mutations(void)
{
   int64_t size = -1;
   check(retro_vfs_mkdir_saf(TREE, "/newdir") == 0, "mkdir");
   check(retro_vfs_mkdir_saf(TREE, "/newdir") == -2, "mkdir of an existing directory");
   /* The descriptor is the fake provider's number, not one to close */
   check(retro_vfs_file_open_saf(TREE, "/newdir/new.srm", RETRO_VFS_FILE_ACCESS_WRITE) >= 0, "open for write creates");
   check(retro_vfs_file_open_saf(TREE, "/missing.srm", RETRO_VFS_FILE_ACCESS_READ) == -1, "open for read of a missing file");
   check(retro_vfs_file_rename_saf(TREE, "/newdir/new.srm", TREE, "/newdir/old.srm") == 0, "rename");
   check(retro_vfs_stat_saf(TREE, "/newdir/old.srm", &size, NULL) == RETRO_VFS_STAT_IS_VALID && size == 0, "renamed file is there");
   check(retro_vfs_file_remove_saf(TREE, "/newdir/old.srm") == 0, "remove");
   check(retro_vfs_stat_saf(TREE, "/newdir/old.srm", NULL, NULL) == 0, "removed file is gone");
}

int main(void)
{
   JavaVM        *vm;
   JavaVMInitArgs args;
   JavaVMOption   option;
   jclass         cls;
   jmethodID      ctor;
   jobject        activity;

   option.optionString       = (char *)"-Djava.class.path=build";
   option.extraInfo          = NULL;
   args.version              = JNI_VERSION_1_6;
   args.nOptions             = 1;
   args.options              = &option;
   args.ignoreUnrecognized   = JNI_FALSE;
   if (JNI_CreateJavaVM(&vm, (void **)&test_env, &args) != JNI_OK)
   {
      printf("[FAILED] JNI_CreateJavaVM\n");
      return 1;
   }

   if (     !(cls = (*test_env)->FindClass(test_env, "FakeActivity"))
         || !(ctor = (*test_env)->GetMethodID(test_env, cls, "<init>", "()V"))
         || !(activity = (*test_env)->NewObject(test_env, cls, ctor)))
   {
      (*test_env)->ExceptionDescribe(test_env);
      printf("[FAILED] FakeActivity\n");
      return 1;
   }

   check(retro_vfs_init_saf(get_env, activity), "init finds every class and method it uses");
   if (!failures)
   {
      test_content_uri();
      test_path_view();
      test_tree_buffer();
      test_stat();
      test_readdir();
      test_copy_open();
      test_mutations();
      check(retro_vfs_deinit_saf(), "deinit");
   }

   (*vm)->DestroyJavaVM(vm);

   if (failures)
   {
      printf("%d SAF JNI test(s) failed\n", failures);
      return 1;
   }
   printf("All SAF JNI tests passed.\n");
   return 0;
}
