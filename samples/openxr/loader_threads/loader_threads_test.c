/* The vendored OpenXR loader under concurrent use, against a stand-in
 * runtime. The loader shares a runtime and an active instance between
 * threads without a lock; run under -fsanitize=thread or address, a
 * race or a use-after-free in either fails the run.
 *
 *   enumerators  xrEnumerateInstanceExtensionProperties in a loop: each
 *                call loads or finds the runtime and dwells inside it.
 *   rival        xrCreateInstance in a loop: refused while the instance
 *                is claimed, otherwise a full create and destroy, which
 *                unloads the runtime under the enumerators.
 *   reinit       xrInitializeLoaderKHR: unloads the runtime when it can
 *                take the instance claim.
 *   main         create, a runtime function resolved by name through
 *                xrGetInstanceProcAddr and called, destroy. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openxr/openxr.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#define ENUMERATORS 3
#define ROUNDS      150
/* The main thread goes on past ROUNDS until the other threads have got
 * in this often, or it has gone this many rounds. */
#define CONTENDED   50
#define ROUNDS_MAX  200000

#define STUB_EXTENSION "XR_STUB_loader_threads"

/* The stand-in runtime's own function: the instance it was called with. */
typedef XrResult (XRAPI_PTR *stub_ping_t)(XrInstance instance,
      XrInstance *seen);

static retro_atomic_int_t stop_threads;
static retro_atomic_int_t failures;
static retro_atomic_int_t enumerations;
static retro_atomic_int_t rival_creates;
static retro_atomic_int_t reinits;
static retro_atomic_int_t pings;
static char manifest_path[1024];

static void fail(const char *fmt, ...)
{
   va_list ap;
   fprintf(stderr, "FAIL loader_threads_test: ");
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fprintf(stderr, "\n");
   retro_atomic_fetch_add_int(&failures, 1);
}

static bool running(void)
{
   return !retro_atomic_load_acquire_int(&stop_threads);
}

static void fill_create_info(XrInstanceCreateInfo *info,
      const char *const *exts)
{
   memset(info, 0, sizeof(*info));
   info->type                            = XR_TYPE_INSTANCE_CREATE_INFO;
   strcpy(info->applicationInfo.applicationName, "loader_threads_test");
   info->applicationInfo.apiVersion      = XR_MAKE_VERSION(1, 0, 0);
   info->enabledExtensionCount           = 1;
   info->enabledExtensionNames           = exts;
}

static void enumerator(void *data)
{
   XrExtensionProperties props[16];
   (void)data;
   while (running())
   {
      uint32_t i;
      uint32_t count     = 0;
      bool has_stub      = false;
      XrResult res       = xrEnumerateInstanceExtensionProperties(
            NULL, 0, &count, NULL);
      if (res != XR_SUCCESS || count < 1 || count > 16)
      {
         fail("enumerate count: result %d, %u extensions", (int)res,
               (unsigned)count);
         return;
      }
      for (i = 0; i < count; i++)
      {
         memset(&props[i], 0, sizeof(props[i]));
         props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
      }
      if ((res = xrEnumerateInstanceExtensionProperties(
                  NULL, count, &count, props)) != XR_SUCCESS)
      {
         fail("enumerate: result %d", (int)res);
         return;
      }
      for (i = 0; i < count; i++)
      {
         if (!strcmp(props[i].extensionName, STUB_EXTENSION))
            has_stub  = true;
      }
      if (!has_stub)
      {
         fail("enumerate: the runtime's extension is missing");
         return;
      }
      retro_atomic_fetch_add_int(&enumerations, 1);
   }
}

static void rival(void *data)
{
   const char *exts[1];
   XrInstanceCreateInfo info;
   (void)data;
   exts[0] = STUB_EXTENSION;
   fill_create_info(&info, exts);
   while (running())
   {
      XrInstance instance = XR_NULL_HANDLE;
      XrResult res        = xrCreateInstance(&info, &instance);
      if (res == XR_SUCCESS)
      {
         if (xrDestroyInstance(instance) != XR_SUCCESS)
            fail("rival: destroy failed");
         retro_atomic_fetch_add_int(&rival_creates, 1);
      }
      else if (res != XR_ERROR_LIMIT_REACHED)
      {
         fail("rival: create returned %d", (int)res);
         return;
      }
   }
}

static void reinit(void *data)
{
   PFN_xrInitializeLoaderKHR init = NULL;
   XrLoaderInitInfoBaseHeaderKHR header;
   (void)data;
   if (     xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
               (PFN_xrVoidFunction*)&init) != XR_SUCCESS
         || !init)
   {
      fail("reinit: no xrInitializeLoaderKHR");
      return;
   }
   memset(&header, 0, sizeof(header));
   while (running())
   {
      XrResult res = init(&header);
      if (res == XR_SUCCESS)
         retro_atomic_fetch_add_int(&reinits, 1);
      else if (res != XR_ERROR_INITIALIZATION_FAILED)
      {
         fail("reinit: result %d", (int)res);
         return;
      }
   }
}

static void one_round(const XrInstanceCreateInfo *info)
{
   XrInstance instance = XR_NULL_HANDLE;
   XrInstance seen     = XR_NULL_HANDLE;
   stub_ping_t ping    = NULL;
   XrResult res;

   while ((res = xrCreateInstance(info, &instance)) == XR_ERROR_LIMIT_REACHED)
      ;
   if (res != XR_SUCCESS)
   {
      fail("create returned %d", (int)res);
      return;
   }

   /* A function the loader does not know is the runtime's own. */
   if (     xrGetInstanceProcAddr(instance, "xrStubPing",
               (PFN_xrVoidFunction*)&ping) != XR_SUCCESS
         || !ping)
      fail("the runtime's function was not handed back");
   else if (ping(instance, &seen) != XR_SUCCESS || seen != instance)
      fail("the runtime's function saw another instance");
   else
      retro_atomic_fetch_add_int(&pings, 1);

   if ((res = xrDestroyInstance(instance)) != XR_SUCCESS)
      fail("destroy returned %d", (int)res);
}

static bool write_manifest(const char *dir)
{
   FILE *f;
   size_t len = strlen(dir);
   if (len + 64 > sizeof(manifest_path))
      return false;
   sprintf(manifest_path, "%s/stub_runtime.json", dir);
   if (!(f = fopen(manifest_path, "w")))
      return false;
   fprintf(f,
         "{\n"
         "   \"file_format_version\": \"1.0.0\",\n"
         "   \"runtime\": { \"library_path\": \"./%s\" }\n"
         "}\n",
#if defined(_WIN32)
         "stub_runtime.dll"
#else
         "libstub_runtime.so"
#endif
         );
   fclose(f);
   return true;
}

int main(int argc, char *argv[])
{
   unsigned i;
   int rounds;
   const char *exts[1];
   XrInstanceCreateInfo info;
   sthread_t *threads[ENUMERATORS + 2];
   char var[1100];

   if (!write_manifest(argc > 1 ? argv[1] : "."))
   {
      fprintf(stderr, "cannot write the runtime manifest\n");
      return 1;
   }
   sprintf(var, "XR_RUNTIME_JSON=%s", manifest_path);
   putenv(var);

   for (i = 0; i < ENUMERATORS; i++)
      threads[i] = sthread_create(enumerator, NULL);
   threads[ENUMERATORS]     = sthread_create(rival, NULL);
   threads[ENUMERATORS + 1] = sthread_create(reinit, NULL);

   exts[0] = STUB_EXTENSION;
   fill_create_info(&info, exts);
   for (rounds = 0; rounds < ROUNDS_MAX; rounds++)
   {
      if (     rounds >= ROUNDS
            && retro_atomic_load_acquire_int(&rival_creates) >= CONTENDED
            && retro_atomic_load_acquire_int(&reinits)       >= CONTENDED)
         break;
      one_round(&info);
   }

   retro_atomic_store_release_int(&stop_threads, 1);
   for (i = 0; i < ENUMERATORS + 2; i++)
      if (threads[i])
         sthread_join(threads[i]);

   if (retro_atomic_load_acquire_int(&pings) != rounds)
      fail("%d of %d rounds reached the runtime's function",
            (int)retro_atomic_load_acquire_int(&pings), rounds);
   if (     retro_atomic_load_acquire_int(&rival_creates) < CONTENDED
         || retro_atomic_load_acquire_int(&reinits)       < CONTENDED)
      fail("the other threads never got in: %d rival creates, %d reinits",
            (int)retro_atomic_load_acquire_int(&rival_creates),
            (int)retro_atomic_load_acquire_int(&reinits));
   if (!retro_atomic_load_acquire_int(&enumerations))
      fail("no enumeration completed");

   if (retro_atomic_load_acquire_int(&failures))
   {
      fprintf(stderr, "%d failure(s)\n",
            (int)retro_atomic_load_acquire_int(&failures));
      return 1;
   }
   printf("PASS loader_threads_test: %d rounds, %d enumerations, "
         "%d rival creates, %d reinits\n", rounds,
         (int)retro_atomic_load_acquire_int(&enumerations),
         (int)retro_atomic_load_acquire_int(&rival_creates),
         (int)retro_atomic_load_acquire_int(&reinits));
   return 0;
}
