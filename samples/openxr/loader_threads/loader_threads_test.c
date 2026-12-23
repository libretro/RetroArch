/* The OpenXR loader (deps/openxr) against a stand-in runtime and
 * stand-in API layers.
 *
 * First, alone on one thread, what the loader finds and chains:
 *
 *   no layers    the runtime's extensions, and a call that reaches it.
 *   explicit     a layer XR_ENABLE_API_LAYERS names, or the
 *                application: its extensions, its place in the chain,
 *                and two of them in the order they are named.
 *   implicit     a layer found in the configuration directories, with
 *                the variable that disables it, and above an explicit
 *                one (not on Windows, where these are registry
 *                entries).
 *   refusals     a layer or an extension nothing provides.
 *
 * The runtime and the layers are named through the environment, which
 * an elevated Windows process does not read: there they come from the
 * registry.
 *
 * Then under concurrent use. The loader shares a runtime and an
 * active instance between threads without a lock; run under
 * -fsanitize=thread or address, a race or a use-after-free in either
 * fails the run.
 *
 *   enumerators  xrEnumerateInstanceExtensionProperties in a loop: each
 *                call finds the runtime or loads it, dwelling inside.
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
#include <file/file_path.h>
#include <rthreads/rthreads.h>

#define ENUMERATORS 3
#define ROUNDS      150
/* The main thread goes on past ROUNDS until the other threads have got
 * in this often, or it has gone this many rounds. */
#define CONTENDED   50
#define ROUNDS_MAX  200000

#define STUB_EXTENSION     "XR_STUB_loader_threads"
#define LAYER_EXTENSION    "XR_STUB_layer_extension"
#define IMPLICIT_EXTENSION "XR_STUB_implicit_extension"
#define LAYER_NAME         "XR_APILAYER_STUB_explicit"
#define SECOND_NAME        "XR_APILAYER_STUB_second"
#define IMPLICIT_NAME      "XR_APILAYER_STUB_implicit"
#define IMPLICIT_DISABLE   "XR_STUB_DISABLE_IMPLICIT"

#if defined(_WIN32)
#define LIST_SEP    ";"
#define LIB_RUNTIME "stub_runtime.dll"
#define LIB_LAYER   "stub_layer.dll"
#define LIB_LAYER2  "stub_layer2.dll"
#else
#define LIST_SEP    ":"
#define LIB_RUNTIME "libstub_runtime.so"
#define LIB_LAYER   "libstub_layer.so"
#define LIB_LAYER2  "libstub_layer2.so"
#endif

/* The stand-in runtime's own functions: the instance it was called
 * with, and the marks of the layers a call came back through. */
typedef XrResult (XRAPI_PTR *stub_ping_t)(XrInstance instance,
      XrInstance *seen);
typedef XrResult (XRAPI_PTR *stub_trace_t)(XrInstance instance,
      uint32_t *trace);

static retro_atomic_int_t stop_threads;
static retro_atomic_int_t failures;
static retro_atomic_int_t enumerations;
static retro_atomic_int_t rival_creates;
static retro_atomic_int_t reinits;
static retro_atomic_int_t pings;
static bool verbose;

/* The loader logs through the frontend. */
static void log_line(const char *fmt, va_list ap)
{
   if (verbose)
      vfprintf(stderr, fmt, ap);
}
void RARCH_DBG(const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(fmt, ap); va_end(ap); }
void RARCH_LOG(const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(fmt, ap); va_end(ap); }
void RARCH_WARN(const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(fmt, ap); va_end(ap); }
void RARCH_ERR(const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(fmt, ap); va_end(ap); }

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

/* Sets a variable, or with no value removes it. */
static void set_env(const char *name, const char *value)
{
#if defined(_WIN32)
   char var[1200];
   sprintf(var, "%s=%s", name, value ? value : "");
   _putenv(var);
#else
   if (value)
      setenv(name, value, 1);
   else
      unsetenv(name);
#endif
}

static void fill_create_info(XrInstanceCreateInfo *info,
      const char *const *exts, uint32_t ext_count,
      const char *const *layers, uint32_t layer_count)
{
   memset(info, 0, sizeof(*info));
   info->type                            = XR_TYPE_INSTANCE_CREATE_INFO;
   strcpy(info->applicationInfo.applicationName, "loader_threads_test");
   info->applicationInfo.apiVersion      = XR_MAKE_VERSION(1, 0, 0);
   info->enabledExtensionCount           = ext_count;
   info->enabledExtensionNames           = exts;
   info->enabledApiLayerCount            = layer_count;
   info->enabledApiLayerNames            = layers;
}

/* The version the loader lists an extension at, 0 when it does not, and
 * how many times it lists it. */
static uint32_t listed(const char *name, unsigned *times)
{
   uint32_t i;
   XrExtensionProperties props[16];
   uint32_t count   = 0;
   uint32_t version = 0;
   *times           = 0;
   if (     xrEnumerateInstanceExtensionProperties(NULL, 0, &count, NULL)
         != XR_SUCCESS
         || count > 16)
   {
      fail("enumerate count: %u extensions", (unsigned)count);
      return 0;
   }
   /* An array too small is refused with the size it takes. */
   if (count > 1)
   {
      uint32_t needed = 0;
      props[0].type   = XR_TYPE_EXTENSION_PROPERTIES;
      if (     xrEnumerateInstanceExtensionProperties(NULL, 1, &needed,
               props) != XR_ERROR_SIZE_INSUFFICIENT
            || needed != count)
         fail("a short array was not refused with the count");
   }
   for (i = 0; i < count; i++)
   {
      memset(&props[i], 0, sizeof(props[i]));
      props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
   }
   if (xrEnumerateInstanceExtensionProperties(NULL, count, &count, props)
         != XR_SUCCESS)
   {
      fail("enumerate failed");
      return 0;
   }
   for (i = 0; i < count; i++)
      if (!strcmp(props[i].extensionName, name))
      {
         version = props[i].extensionVersion;
         (*times)++;
      }
   return version;
}

/* Creates an instance, reads the chain's trace and destroys it:
 * the trace, or -1 with the result in res. */
static int traced(const XrInstanceCreateInfo *info, XrResult *res)
{
   XrInstance instance = XR_NULL_HANDLE;
   stub_trace_t trace  = NULL;
   uint32_t marks      = 99;
   if ((*res = xrCreateInstance(info, &instance)) != XR_SUCCESS)
      return -1;
   if (     xrGetInstanceProcAddr(instance, "xrStubTrace",
               (PFN_xrVoidFunction*)&trace) != XR_SUCCESS
         || !trace
         || trace(instance, &marks) != XR_SUCCESS)
      fail("the chain did not carry a call to the runtime");
   if (xrDestroyInstance(instance) != XR_SUCCESS)
      fail("destroy failed");
   return (int)marks;
}

/* What the loader finds and chains, alone on this thread. Every case
 * destroys its instance, which unloads the runtime, so the next one
 * looks at the environment again. */
static void layer_cases(void)
{
   XrResult res;
   unsigned times;
   int marks;
   XrInstanceCreateInfo info;
   const char *exts[2];
   const char *layers[1];

   exts[0]   = STUB_EXTENSION;
   exts[1]   = LAYER_EXTENSION;
   layers[0] = LAYER_NAME;

   /* No layers: the runtime's extension, and nothing in the chain. */
   set_env(IMPLICIT_DISABLE, "1");
   set_env("XR_ENABLE_API_LAYERS", NULL);
   if (listed(STUB_EXTENSION, &times) != 1 || times != 1)
      fail("no layers: the runtime's extension is not listed once at its version");
   if (listed(LAYER_EXTENSION, &times) || listed(IMPLICIT_EXTENSION, &times))
      fail("no layers: a layer's extension is listed");
   fill_create_info(&info, exts, 1, NULL, 0);
   if ((marks = traced(&info, &res)) != 0)
      fail("no layers: trace %d, result %d", marks, (int)res);

   /* An extension nothing provides. */
   fill_create_info(&info, exts, 2, NULL, 0);
   if (traced(&info, &res) != -1 || res != XR_ERROR_EXTENSION_NOT_PRESENT)
      fail("an unsupported extension was not refused (%d)", (int)res);

   /* A layer the environment names: its extensions are listed, the
    * runtime's version of one they share stands, and it is in the
    * chain. */
   set_env("XR_ENABLE_API_LAYERS", LAYER_NAME);
   if (listed(LAYER_EXTENSION, &times) != 3 || times != 1)
      fail("explicit: the layer's extension is not listed at its version");
   if (listed(STUB_EXTENSION, &times) != 1 || times != 1)
      fail("explicit: a shared extension is not listed once at the runtime's version");
   fill_create_info(&info, exts, 2, NULL, 0);
   if ((marks = traced(&info, &res)) != 1)
      fail("explicit by environment: trace %d, result %d", marks, (int)res);

   /* The same layer named by the application alone. */
   set_env("XR_ENABLE_API_LAYERS", NULL);
   if (listed(LAYER_EXTENSION, &times))
      fail("a layer nothing has enabled yet lists its extension");
   fill_create_info(&info, exts, 2, layers, 1);
   if ((marks = traced(&info, &res)) != 1)
      fail("explicit by application: trace %d, result %d", marks, (int)res);

   /* Two named layers: the first named is the first called, and the
    * second negotiates under the name its manifest gives. */
   set_env("XR_ENABLE_API_LAYERS", LAYER_NAME LIST_SEP SECOND_NAME);
   fill_create_info(&info, exts, 2, NULL, 0);
   if ((marks = traced(&info, &res)) != 21)
      fail("two layers in order: trace %d, result %d", marks, (int)res);
   set_env("XR_ENABLE_API_LAYERS", SECOND_NAME LIST_SEP LAYER_NAME);
   if ((marks = traced(&info, &res)) != 12)
      fail("two layers reversed: trace %d, result %d", marks, (int)res);
   /* The application's come after the environment's. */
   set_env("XR_ENABLE_API_LAYERS", SECOND_NAME);
   fill_create_info(&info, exts, 2, layers, 1);
   if ((marks = traced(&info, &res)) != 12)
      fail("environment then application: trace %d, result %d", marks,
            (int)res);

   /* A layer that does not exist, and the loader usable after. */
   set_env("XR_ENABLE_API_LAYERS", "XR_APILAYER_STUB_absent");
   fill_create_info(&info, exts, 1, NULL, 0);
   if (traced(&info, &res) != -1 || res != XR_ERROR_API_LAYER_NOT_PRESENT)
      fail("an absent layer was not refused (%d)", (int)res);
   set_env("XR_ENABLE_API_LAYERS", NULL);
   if ((marks = traced(&info, &res)) != 0)
      fail("after a refusal: trace %d, result %d", marks, (int)res);

#if !defined(_WIN32)
   /* An implicit layer, found without being named and negotiated with
    * under the name its manifest gives; then above the explicit one. */
   set_env(IMPLICIT_DISABLE, NULL);
   if (listed(IMPLICIT_EXTENSION, &times) != 1 || times != 1)
      fail("implicit: the layer's extension is not listed");
   fill_create_info(&info, exts, 1, NULL, 0);
   if ((marks = traced(&info, &res)) != 2)
      fail("implicit: trace %d, result %d", marks, (int)res);
   set_env("XR_ENABLE_API_LAYERS", LAYER_NAME);
   fill_create_info(&info, exts, 2, NULL, 0);
   if ((marks = traced(&info, &res)) != 12)
      fail("implicit above explicit: trace %d, result %d", marks, (int)res);
   set_env("XR_ENABLE_API_LAYERS", NULL);
   set_env(IMPLICIT_DISABLE, "1");
#endif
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
         if (!strcmp(props[i].extensionName, STUB_EXTENSION))
            has_stub  = true;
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
   fill_create_info(&info, exts, 1, NULL, 0);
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

static bool write_file(const char *path, const char *text)
{
   FILE *f = fopen(path, "w");
   if (!f)
      return false;
   fputs(text, f);
   return fclose(f) == 0;
}

/* The runtime's manifest, with a library path relative to it, the two
 * layers' manifests and the directories the loader is pointed at, all
 * under gen/. */
static bool write_manifests(const char *dir)
{
   char path[1200];
   char text[2400];
   if (strlen(dir) > 900)
      return false;

   sprintf(path, "%s/gen/explicit", dir);
   if (!path_mkdir(path))
      return false;
   sprintf(path, "%s/gen/xdg/openxr/1/api_layers/implicit.d", dir);
   if (!path_mkdir(path))
      return false;

   sprintf(path, "%s/gen/stub_runtime.json", dir);
   set_env("XR_RUNTIME_JSON", path);
   if (!write_file(path,
         "{\n"
         "   \"file_format_version\": \"1.0.0\",\n"
         "   \"runtime\": { \"library_path\": \"../" LIB_RUNTIME "\" }\n"
         "}\n"))
      return false;

   /* One extension of its own, and one the runtime has too, at another
    * version and written the older way, as a number. */
   sprintf(path, "%s/gen/explicit/stub_layer.json", dir);
   sprintf(text,
         "{\n"
         "   \"file_format_version\": \"1.0.0\",\n"
         "   \"api_layer\": {\n"
         "      \"name\": \"" LAYER_NAME "\",\n"
         "      \"library_path\": \"%s/" LIB_LAYER "\",\n"
         "      \"api_version\": \"1.0\",\n"
         "      \"implementation_version\": \"1\",\n"
         "      \"description\": \"loader_threads_test\",\n"
         "      \"instance_extensions\": [\n"
         "         { \"name\": \"" LAYER_EXTENSION "\", \"extension_version\": \"3\" },\n"
         "         { \"name\": \"" STUB_EXTENSION "\", \"extension_version\": 7 }\n"
         "      ]\n"
         "   }\n"
         "}\n", dir);
   if (!write_file(path, text))
      return false;
   sprintf(path, "%s/gen/explicit/stub_second.json", dir);
   sprintf(text,
         "{\n"
         "   \"file_format_version\": \"1.0.0\",\n"
         "   \"api_layer\": {\n"
         "      \"name\": \"" SECOND_NAME "\",\n"
         "      \"library_path\": \"%s/" LIB_LAYER2 "\",\n"
         "      \"api_version\": \"1.0\",\n"
         "      \"implementation_version\": \"1\",\n"
         "      \"functions\": {\n"
         "         \"xrNegotiateLoaderApiLayerInterface\": \"stubNegotiateLayer\"\n"
         "      }\n"
         "   }\n"
         "}\n", dir);
   if (!write_file(path, text))
      return false;
   /* A file that is not a manifest is passed over. */
   sprintf(path, "%s/gen/explicit/broken.json", dir);
   if (!write_file(path, "{ \"file_format_version\": "))
      return false;
   sprintf(path, "%s/gen/explicit", dir);
   set_env("XR_API_LAYER_PATH", path);

   sprintf(path,
         "%s/gen/xdg/openxr/1/api_layers/implicit.d/stub_implicit.json", dir);
   sprintf(text,
         "{\n"
         "   \"file_format_version\": \"1.0.0\",\n"
         "   \"api_layer\": {\n"
         "      \"name\": \"" IMPLICIT_NAME "\",\n"
         "      \"library_path\": \"%s/" LIB_LAYER2 "\",\n"
         "      \"api_version\": \"1.0\",\n"
         "      \"implementation_version\": \"1\",\n"
         "      \"disable_environment\": \"" IMPLICIT_DISABLE "\",\n"
         "      \"functions\": {\n"
         "         \"xrNegotiateLoaderApiLayerInterface\": \"stubNegotiateLayer\"\n"
         "      },\n"
         "      \"instance_extensions\": [\n"
         "         { \"name\": \"" IMPLICIT_EXTENSION "\", \"extension_version\": \"1\" }\n"
         "      ]\n"
         "   }\n"
         "}\n", dir);
   if (!write_file(path, text))
      return false;

   /* Only this tree's configuration, not the machine's. */
   sprintf(path, "%s/gen/xdg", dir);
   set_env("XDG_CONFIG_DIRS", path);
   sprintf(path, "%s/gen/none", dir);
   set_env("XDG_CONFIG_HOME", path);
   set_env("XDG_DATA_DIRS", path);
   set_env("XDG_DATA_HOME", path);
   set_env("HOME", path);
   return true;
}

int main(int argc, char *argv[])
{
   unsigned i;
   int rounds;
   const char *exts[1];
   XrInstanceCreateInfo info;
   sthread_t *threads[ENUMERATORS + 2];

   verbose = argc > 2 && !strcmp(argv[2], "-v");
   if (!write_manifests(argc > 1 ? argv[1] : "."))
   {
      fprintf(stderr, "cannot write the manifests\n");
      return 1;
   }

   layer_cases();

   for (i = 0; i < ENUMERATORS; i++)
      threads[i] = sthread_create(enumerator, NULL);
   threads[ENUMERATORS]     = sthread_create(rival, NULL);
   threads[ENUMERATORS + 1] = sthread_create(reinit, NULL);

   exts[0] = STUB_EXTENSION;
   fill_create_info(&info, exts, 1, NULL, 0);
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
   printf("PASS loader_threads_test: layer cases, %d rounds, "
         "%d enumerations, %d rival creates, %d reinits\n", rounds,
         (int)retro_atomic_load_acquire_int(&enumerations),
         (int)retro_atomic_load_acquire_int(&rival_creates),
         (int)retro_atomic_load_acquire_int(&reinits));
   return 0;
}
