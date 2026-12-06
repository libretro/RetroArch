/* core_load_file_instance on glibc: a second instance of a core mapped
 * from the descriptor of its own file, beside the instance loaded
 * already - its own state, a working thread, and the file the
 * descriptor holds whatever the path names by then; opened and closed
 * again and again without running out of namespaces. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>

#include "core_load_file.h"

static int test_fd = -1;
static unsigned failures;

#define CHECK(cond, msg) do { if (!(cond)) { \
   printf("FAIL: %s (line %d)\n", msg, __LINE__); failures++; } } while (0)

/* core_signature_io.c's: the descriptor the file was opened on */
int core_file_fd(core_file_t *f) { (void)f; return test_fd; }

typedef int (*int_fn)(void);
typedef int (*int_int_fn)(int);

static void *sym(void *lib, const char *name)
{
   return lib ? dlsym(lib, name) : NULL;
}

#if defined(__SANITIZE_THREAD__)
#define TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TEST_TSAN 1
#endif
#endif

int main(void)
{
#if defined(CORE_LOAD_FILE_INSTANCE) && defined(TEST_TSAN)
   /* ThreadSanitizer cannot follow the second instance's own threads:
    * it gets none, and the copy is made */
   char path[4096];
   if (!realpath("instance_core_a.so", path))
      return 1;
   test_fd = open(path, O_RDONLY);
   CHECK(!core_load_file_instance((core_file_t*)&test_fd, path),
         "a second instance under ThreadSanitizer");
   close(test_fd);
   if (failures)
      return 1;
   printf("[pass] instance_load: none under ThreadSanitizer, the copy is made\n");
   return 0;
#elif defined(CORE_LOAD_FILE_INSTANCE)
   char path[4096];
   core_file_t *f = (core_file_t*)&test_fd; /* only its descriptor is read */
   void *primary, *second;
   void *inst[3];
   int_fn bump1, bump2, id2, bumps[3];
   int_int_fn thread2;
   unsigned i, cycles = 0;

   if (!realpath("instance_core_a.so", path))
   {
      printf("FAIL: instance_core_a.so not built\n");
      return 1;
   }
   primary = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
   CHECK(primary != NULL, "the primary instance did not load");
   test_fd = open(path, O_RDONLY);
   CHECK(test_fd >= 0, "the core's file did not open");

   second  = (void*)core_load_file_instance(f, path);
   CHECK(second != NULL && second != primary, "no second instance");
   bump1   = (int_fn)sym(primary, "instance_core_bump");
   bump2   = (int_fn)sym(second, "instance_core_bump");
   CHECK(bump1 && bump2 && bump1 != bump2,
         "the second instance's code is the primary's");
   if (bump1 && bump2 && bump1 != bump2)
   {
      bump1(); bump1();
      CHECK(bump2() == 1, "the second instance shares the primary's state");
      CHECK(bump1() == 3, "the primary's state moved with the second's");
   }
   thread2 = (int_int_fn)sym(second, "instance_core_thread");
   CHECK(thread2 && thread2(7) == 22,
         "a thread of the second instance's own did not work");
   if (second)
      dlclose(second);

   /* three consoles at once, each its own instance and state */
   for (i = 0; i < 3; i++)
   {
      inst[i]  = (void*)core_load_file_instance(f, path);
      bumps[i] = (int_fn)sym(inst[i], "instance_core_bump");
   }
   CHECK(inst[0] && inst[1] && inst[2],
         "three namespaces beside the base: the default static TLS covers them");
   CHECK(bumps[0] && bumps[1] && bumps[2] && bumps[0] != bumps[1]
         && bumps[1] != bumps[2] && bumps[0] != bumps[2] && bumps[0] != bump1,
         "two of three instances share their code");
   if (bumps[0] && bumps[1] && bumps[2])
   {
      for (i = 0; i < 3; i++)
      {
         unsigned n;
         for (n = 0; n < i; n++)
            bumps[i]();
      }
      CHECK(bumps[0]() == 1 && bumps[1]() == 2 && bumps[2]() == 3,
            "an instance's state moved with another's");
      CHECK(bump1 && bump1() == 4, "the primary's state moved with the three");
   }
   for (i = 0; i < 3; i++)
      if (inst[i])
         dlclose(inst[i]);

   /* the descriptor's file, not the path's: another build put in its
    * place after the open */
   if (rename("instance_core_b.so", "instance_core_a.so") == 0)
   {
      second = (void*)core_load_file_instance(f, path);
      id2    = (int_fn)sym(second, "instance_core_id");
      CHECK(id2 && id2() == 1, "the second instance came from the path, not the file held");
      if (second)
         dlclose(second);
   }
   else
      CHECK(0, "the replacement build could not be put in place");

   /* closed and opened again many times over: no namespace is kept */
   for (i = 0; i < 40; i++)
   {
      second = (void*)core_load_file_instance(f, path);
      thread2 = (int_int_fn)sym(second, "instance_core_thread");
      if (!second || !thread2 || thread2((int)i) != (int)i * 3 + 1)
         break;
      dlclose(second);
      cycles++;
   }
   CHECK(cycles == 40, "the second instance stopped loading after some cycles");

   close(test_fd);
   if (primary)
      dlclose(primary);
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("[pass] instance_load: a second instance from the core's own file, its own state and threads, %u cycles\n",
         cycles);
   return 0;
#else
   printf("[skip] instance_load: no second instance from a core's own file on this libc\n");
   return 0;
#endif
}
