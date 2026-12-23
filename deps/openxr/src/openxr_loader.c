/* Copyright (c) 2017-2026 The Khronos Group Inc.
 * Copyright (c) 2017-2019 Valve Corporation
 * Copyright (c) 2017-2019 LunarG, Inc.
 * Copyright (c) 2026 libretro contributors
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 * The OpenXR loader. It finds the active runtime's manifest, loads and
 * negotiates with the runtime, chains the API layers the system and
 * the environment ask for, and creates and destroys the one instance.
 * Every other function is the runtime's (or the top layer's) own,
 * handed back by xrGetInstanceProcAddr, so no call the application
 * makes with an instance passes through here.
 *
 * A loaded runtime is one block, published whole through one pointer:
 * its extensions and the layer manifests found with it are read from
 * that block for as long as it is loaded. Creating, destroying and
 * reinitializing run one at a time under the instance claim, and a
 * caller that cannot take it is refused, never made to wait. A call
 * that reads the runtime without the claim counts its use, and an
 * unloaded runtime waits on the retire stack until no such call runs.
 */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#include <retro_dirent.h>
#include <compat/strl.h>
#include <compat/fopen_utf8.h>
#include <dynamic/dylib.h>
#include <file/file_path.h>
#include <formats/rjson.h>
#include <queues/mpsc_stack.h>

#if defined(_WIN32)
#include <windows.h>
#include <direct.h>
#else
#include <unistd.h>
#endif
#if defined(ANDROID)
#include <jni/rjni.h>
#ifndef XR_USE_PLATFORM_ANDROID
#define XR_USE_PLATFORM_ANDROID
#endif
#endif

#include <openxr/openxr.h>
#if defined(ANDROID)
#include <openxr/openxr_platform.h>
#endif
#include <openxr/openxr_loader_negotiation.h>

#include "../../../verbosity.h"

#if !defined(RETRO_ATOMIC_HAS_PTR)
#error "The OpenXR loader needs pointer atomics (RETRO_ATOMIC_HAS_PTR)."
#endif

#define XRL_PATH_SIZE     1024
#define XRL_SYMBOL_SIZE   128
#define XRL_NAME_SIZE     256
/* A manifest larger than this is not one. */
#define XRL_MANIFEST_MAX  (1 << 20)

/* The directory of this API's major version, under a configuration or
 * data directory. */
#define XRL_API_DIR       "openxr/1"
#define XRL_IMPLICIT_DIR  XRL_API_DIR "/api_layers/implicit.d"
#define XRL_EXPLICIT_DIR  XRL_API_DIR "/api_layers/explicit.d"

#define XRL_RUNTIME_NEGOTIATE "xrNegotiateLoaderRuntimeInterface"
#define XRL_LAYER_NEGOTIATE   "xrNegotiateLoaderApiLayerInterface"
#define XRL_INIT_LOADER       "xrInitializeLoaderKHR"

/* A function with a path buffer of its own keeps it out of its
 * caller's frame. */
#if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define XRL_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define XRL_NOINLINE __declspec(noinline)
#else
#define XRL_NOINLINE
#endif

#if defined(_WIN32)
#define XRL_LIST_SEPARATOR ';'
#else
#define XRL_LIST_SEPARATOR ':'
#endif

/* The ABI in an active runtime's file name, active_runtime.<abi>.json. */
#if defined(__x86_64__) && defined(__ILP32__)
#define XRL_ARCH_ABI "x32"
#elif defined(_M_X64) || defined(__x86_64__)
#define XRL_ARCH_ABI "x86_64"
#elif defined(_M_IX86) || defined(__i386__) || defined(_X86_)
#define XRL_ARCH_ABI "i686"
#elif (defined(__aarch64__) && defined(__LP64__)) || defined(_M_ARM64)
#define XRL_ARCH_ABI "aarch64"
#elif (defined(__ARM_ARCH) && __ARM_ARCH >= 7 && (defined(__ARM_PCS_VFP) || defined(__ANDROID__))) || defined(_M_ARM)
#define XRL_ARCH_ABI "armv7a-vfp"
#elif defined(__ARM_ARCH_5TE__) || (defined(__ARM_ARCH) && __ARM_ARCH > 5)
#define XRL_ARCH_ABI "armv5te"
#elif defined(__mips64)
#define XRL_ARCH_ABI "mips64"
#elif defined(__mips)
#define XRL_ARCH_ABI "mips"
#elif defined(__powerpc64__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define XRL_ARCH_ABI "ppc64"
#elif defined(__powerpc__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define XRL_ARCH_ABI "ppc64el"
#elif defined(__s390x__) || defined(__zarch__)
#define XRL_ARCH_ABI "s390x"
#elif defined(__hppa__)
#define XRL_ARCH_ABI "hppa"
#elif defined(__alpha__)
#define XRL_ARCH_ABI "alpha"
#elif defined(__ia64__) || defined(_M_IA64)
#define XRL_ARCH_ABI "ia64"
#elif defined(__m68k__)
#define XRL_ARCH_ABI "m68k"
#elif defined(__riscv_xlen) && (__riscv_xlen == 64)
#define XRL_ARCH_ABI "riscv64"
#elif defined(__sparc__) && defined(__arch64__)
#define XRL_ARCH_ABI "sparc64"
#elif defined(__loongarch64)
#define XRL_ARCH_ABI "loongarch64"
#else
#error "No architecture ABI candidate is known for this target."
#endif

#if defined(_WIN32)
#ifndef LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 0x00000100
#endif
#ifndef LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
#define LOAD_LIBRARY_SEARCH_DEFAULT_DIRS 0x00001000
#endif
/* TokenIntegrityLevel and the medium integrity level, for SDKs older
 * than the tokens that carry one. */
#define XRL_TOKEN_INTEGRITY_LEVEL 25
#define XRL_MANDATORY_MEDIUM_RID  0x2000
#define XRL_SID_MAX_SIZE          68
#define XRL_REGISTRY_KEY          L"SOFTWARE\\Khronos\\OpenXR\\1"

typedef BOOL (WINAPI *xrl_open_process_token_t)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *xrl_get_token_information_t)(HANDLE, int, LPVOID,
      DWORD, PDWORD);
typedef PUCHAR (WINAPI *xrl_get_sid_sub_authority_count_t)(PSID);
typedef PDWORD (WINAPI *xrl_get_sid_sub_authority_t)(PSID, DWORD);
#endif

/* What a runtime's manifest says. */
typedef struct xrl_manifest
{
   char filename[XRL_PATH_SIZE];
   char library[XRL_PATH_SIZE];
   char negotiate[XRL_SYMBOL_SIZE];
   char init_loader[XRL_SYMBOL_SIZE];
} xrl_manifest_t;

/* An API layer's manifest. Its extensions are ext_count entries of the
 * runtime block's layer_exts, from ext_first. */
typedef struct xrl_layer
{
   uint32_t ext_first;
   uint32_t ext_count;
   char name[XR_MAX_API_LAYER_NAME_SIZE];
   char library[XRL_PATH_SIZE];
   char negotiate[XRL_SYMBOL_SIZE];
   char init_loader[XRL_SYMBOL_SIZE];
   bool implicit;
} xrl_layer_t;

/* A loaded runtime, with the layer manifests found when it was loaded.
 * The retire node is first, so the block is its own retire-stack
 * node; exts follows the struct in the same block. */
typedef struct xrl_runtime
{
   mpsc_stack_node_t retire;
   dylib_t lib;
   PFN_xrGetInstanceProcAddr get_proc;
   XrExtensionProperties *exts;
   xrl_layer_t *layers;
   XrExtensionProperties *layer_exts;
   uint32_t ext_count;
   uint32_t layer_count;
   uint32_t layer_cap;
   uint32_t layer_ext_count;
   uint32_t layer_ext_cap;
} xrl_runtime_t;

/* A layer in an instance's chain. */
typedef struct xrl_link
{
   dylib_t lib;
   PFN_xrGetInstanceProcAddr get_proc;
   PFN_xrCreateApiLayerInstance create;
   const xrl_layer_t *layer;
   XrApiLayerNextInfo next;
} xrl_link_t;

/* The one instance. Written by the holder of the instance claim. */
typedef struct xrl_instance
{
   XrInstance handle;
   PFN_xrGetInstanceProcAddr top;   /* the top of the chain */
   xrl_link_t *links;               /* NULL without layers */
   uint32_t link_count;
} xrl_instance_t;

/* A file's bytes, in a buffer one scan reuses for every manifest. */
typedef struct xrl_scratch
{
   char *data;
   size_t cap;
} xrl_scratch_t;

/* The members of a manifest's "runtime" or "api_layer" object. */
typedef struct xrl_json_body
{
   rjson_span_t library_path;
   rjson_span_t name;
   rjson_span_t api_version;
   rjson_span_t implementation_version;
   rjson_span_t disable_environment;
   rjson_span_t enable_environment;
   rjson_span_t functions;
   rjson_span_t instance_extensions;
} xrl_json_body_t;

typedef struct xrl_json_root
{
   rjson_span_t file_format_version;
   rjson_span_t body;
   const char *body_name;
} xrl_json_root_t;

/* Where a manifest's renamed entry points go. */
typedef struct xrl_json_functions
{
   const char *negotiate_name;
   char *negotiate;
   char *init_loader;
} xrl_json_functions_t;

typedef struct xrl_json_extension
{
   rjson_span_t name;
   rjson_span_t extension_version;
} xrl_json_extension_t;

#if defined(ANDROID)
/* The runtime broker's content provider, as the Java BrokerContract
 * class lays it out. */
typedef struct xrl_broker
{
   jclass uri_builder;
   jclass context;
   jclass resolver;
   jclass cursor;
   jclass string;
   jmethodID builder_init;
   jmethodID scheme;
   jmethodID authority;
   jmethodID append_path;
   jmethodID build;
   jmethodID get_resolver;
   jmethodID query;
   jmethodID count;
   jmethodID move_first;
   jmethodID move_next;
   jmethodID col_index;
   jmethodID get_string;
   jmethodID get_int;
   jmethodID close;
} xrl_broker_t;

#if defined(__arm__)
#define XRL_BROKER_ABI "armeabi-v7l"
#elif defined(__aarch64__)
#define XRL_BROKER_ABI "arm64-v8a"
#elif defined(__i386__)
#define XRL_BROKER_ABI "x86"
#elif defined(__x86_64__)
#define XRL_BROKER_ABI "x86_64"
#else
#error "Unknown ABI!"
#endif

#define XRL_BROKER_AUTHORITY        "org.khronos.openxr.runtime_broker"
#define XRL_BROKER_SYSTEM_AUTHORITY "org.khronos.openxr.system_runtime_broker"

/* Every class global reference and method ID is resolved once per
 * process. */
static rjni_ref xrl_cls_uri_builder;
static rjni_ref xrl_cls_context;
static rjni_ref xrl_cls_resolver;
static rjni_ref xrl_cls_cursor;
static rjni_ref xrl_cls_string;
static rjni_ref xrl_mid_builder_init;
static rjni_ref xrl_mid_scheme;
static rjni_ref xrl_mid_authority;
static rjni_ref xrl_mid_append_path;
static rjni_ref xrl_mid_build;
static rjni_ref xrl_mid_get_resolver;
static rjni_ref xrl_mid_query;
static rjni_ref xrl_mid_count;
static rjni_ref xrl_mid_move_first;
static rjni_ref xrl_mid_move_next;
static rjni_ref xrl_mid_col_index;
static rjni_ref xrl_mid_get_string;
static rjni_ref xrl_mid_get_int;
static rjni_ref xrl_mid_close;

/* What xrInitializeLoaderKHR was given, handed on to the runtime and
 * the layers. Written under the instance claim. */
static XrLoaderInitInfoAndroidKHR xrl_android;
static retro_atomic_int_t xrl_initialized;
#endif

/* The loaded runtime; the calls using a runtime outside the instance
 * claim; unloaded runtimes not yet freed. */
static retro_atomic_ptr_t xrl_runtime;
static retro_atomic_int_t xrl_runtime_users;
static mpsc_stack_t xrl_runtime_retired;

/* The active instance, published once whole, and the claim on it. */
static xrl_instance_t xrl_instance;
static retro_atomic_ptr_t xrl_active;
static retro_atomic_int_t xrl_claim;

static XRAPI_ATTR XrResult XRAPI_CALL xrl_initialize_loader(
      const XrLoaderInitInfoBaseHeaderKHR *info);

/* ---- environment ---- */

#if defined(ANDROID)

/* Android has no environment to configure the loader with. */
#define xrl_env(name, s, len)        ((void)(s), (void)(len), (const char*)NULL)
#define xrl_env_secure(name, s, len) ((void)(s), (void)(len), (const char*)NULL)
#define xrl_env_is_set(name)         (false)

#elif defined(_WIN32)

/* A process above medium integrity does not act on what a medium
 * integrity one can write: environment variables and the current
 * user's registry hive. */
static XRL_NOINLINE bool xrl_elevated(void)
{
   HANDLE token;
   DWORD size;
   bool elevated                             = false;
   HMODULE advapi                            = GetModuleHandleA("advapi32.dll");
   xrl_open_process_token_t open_token       = NULL;
   xrl_get_token_information_t get_info      = NULL;
   xrl_get_sid_sub_authority_count_t count   = NULL;
   xrl_get_sid_sub_authority_t sub_authority = NULL;
   union
   {
      SID_AND_ATTRIBUTES label;
      unsigned char bytes[XRL_SID_MAX_SIZE + sizeof(SID_AND_ATTRIBUTES)];
   } buf;

   if (!advapi)
      return false;
   open_token    = (xrl_open_process_token_t)(void (*)(void))
      GetProcAddress(advapi, "OpenProcessToken");
   get_info      = (xrl_get_token_information_t)(void (*)(void))
      GetProcAddress(advapi, "GetTokenInformation");
   count         = (xrl_get_sid_sub_authority_count_t)(void (*)(void))
      GetProcAddress(advapi, "GetSidSubAuthorityCount");
   sub_authority = (xrl_get_sid_sub_authority_t)(void (*)(void))
      GetProcAddress(advapi, "GetSidSubAuthority");
   if (!open_token || !get_info || !count || !sub_authority)
      return false;
   if (!open_token(GetCurrentProcess(), TOKEN_QUERY | TOKEN_QUERY_SOURCE,
            &token))
      return false;
   if (     get_info(token, XRL_TOKEN_INTEGRITY_LEVEL, &buf, sizeof(buf),
               &size)
         && buf.label.Sid)
      elevated = *sub_authority(buf.label.Sid,
            (DWORD)(*count(buf.label.Sid) - 1)) > XRL_MANDATORY_MEDIUM_RID;
   CloseHandle(token);
   return elevated;
}

static bool xrl_env_is_set(const char *name)
{
   wchar_t name_w[XRL_NAME_SIZE];
   if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, name_w, XRL_NAME_SIZE))
      return false;
   return GetEnvironmentVariableW(name_w, NULL, 0) != 0;
}

/* The variable's value in s, as UTF-8; NULL when unset, empty or
 * longer than s. */
static XRL_NOINLINE const char *xrl_env(const char *name, char *s, size_t len)
{
   DWORD n;
   wchar_t name_w[XRL_NAME_SIZE];
   wchar_t value_w[XRL_PATH_SIZE];
   if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, name_w, XRL_NAME_SIZE))
      return NULL;
   n = GetEnvironmentVariableW(name_w, value_w, XRL_PATH_SIZE);
   if (!n)
      return NULL;
   if (     n >= XRL_PATH_SIZE
         || !WideCharToMultiByte(CP_UTF8, 0, value_w, -1, s, (int)len,
            NULL, NULL))
   {
      RARCH_WARN("[OpenXR] Loader: %s is too long and is ignored.\n", name);
      return NULL;
   }
   return s;
}

static const char *xrl_env_secure(const char *name, char *s, size_t len)
{
   const char *value = xrl_env(name, s, len);
   if (value && xrl_elevated())
   {
      RARCH_WARN("[OpenXR] Loader: %s is ignored in an elevated process.\n",
            name);
      return NULL;
   }
   return value;
}

#else

#define xrl_env_is_set(name) (getenv(name) != NULL)

/* The variable's value, lent by the environment; NULL when unset or
 * empty. */
static const char *xrl_env(const char *name, char *s, size_t len)
{
   const char *value = getenv(name);
   (void)s;
   (void)len;
   return (value && *value) ? value : NULL;
}

/* A set-user-ID or set-group-ID process takes nothing from its
 * environment. */
static const char *xrl_env_secure(const char *name, char *s, size_t len)
{
   if (geteuid() != getuid() || getegid() != getgid())
      return NULL;
   return xrl_env(name, s, len);
}

#endif

/* The next item of a separated list at or after p, and its length;
 * NULL at the end. Empty items are passed over. */
static const char *xrl_list_next(const char *p, char sep, size_t *len)
{
   const char *end;
   if (!p)
      return NULL;
   while (*p == sep)
      p++;
   if (!*p)
      return NULL;
   for (end = p; *end && *end != sep; end++)
      ;
   *len = (size_t)(end - p);
   return p;
}

static bool xrl_list_has(const char *list, char sep, const char *name)
{
   size_t len;
   size_t name_len = strlen(name);
   while ((list = xrl_list_next(list, sep, &len)))
   {
      if (len == name_len && !memcmp(list, name, len))
         return true;
      list += len;
   }
   return false;
}

/* ---- files and paths ---- */

/* path, from the current directory when it is relative. */
static XRL_NOINLINE void xrl_absolute(char *path, size_t len)
{
   char cwd[XRL_PATH_SIZE];
   if (path_is_absolute(path))
      return;
#if defined(_WIN32)
   if (!_getcwd(cwd, (int)sizeof(cwd)))
      return;
#else
   if (!getcwd(cwd, sizeof(cwd)))
      return;
#endif
   if (strlen(cwd) + strlen(path) + 2 > sizeof(cwd))
      return;
   fill_pathname_join_special(cwd, cwd, path, sizeof(cwd));
   strlcpy(path, cwd, len);
}

/* The file's bytes in the scratch buffer, NUL-terminated. */
static bool xrl_read_file(const char *path, xrl_scratch_t *scratch,
      size_t *len)
{
   long size;
   bool ok    = false;
   FILE *file = (FILE*)fopen_utf8(path, "rb");
   if (!file)
      return false;
   if (     !fseek(file, 0, SEEK_END)
         && (size = ftell(file)) > 0
         && size < XRL_MANIFEST_MAX
         && !fseek(file, 0, SEEK_SET))
   {
      if ((size_t)size + 1 > scratch->cap)
      {
         char *data = (char*)realloc(scratch->data, (size_t)size + 1);
         if (data)
         {
            scratch->data = data;
            scratch->cap  = (size_t)size + 1;
         }
      }
      if (     (size_t)size + 1 <= scratch->cap
            && fread(scratch->data, 1, (size_t)size, file) == (size_t)size)
      {
         scratch->data[size] = '\0';
         *len                = (size_t)size;
         ok                  = true;
      }
   }
   fclose(file);
   return ok;
}

#define XRL_HAS_SLASH(path) (strchr((path), '/') || strchr((path), '\\'))
#define XRL_IS_JSON(path, len) \
   ((len) > 5 && !memcmp((path) + (len) - 5, ".json", 5))

/* ---- manifests ---- */

/* A JSON string value, decoded into s. */
static bool xrl_json_string(const rjson_span_t *span, char *s, size_t len)
{
   return   span->type == RJSON_STRING
         && span->length >= 2
         && span->length - 1 <= len
         && rjson_decode_string(span->data, span->length, s, len, NULL);
}

static bool xrl_json_root_member(void *context, const rjson_span_t *name,
      const rjson_span_t *value)
{
   xrl_json_root_t *root = (xrl_json_root_t*)context;
   if (rjson_string_equal(name->data, name->length, "file_format_version"))
      root->file_format_version = *value;
   else if (rjson_string_equal(name->data, name->length, root->body_name))
      root->body                = *value;
   return true;
}

static bool xrl_json_body_member(void *context, const rjson_span_t *name,
      const rjson_span_t *value)
{
   char key[32];
   xrl_json_body_t *body = (xrl_json_body_t*)context;
   if (!xrl_json_string(name, key, sizeof(key)))
      return true;
   if (!strcmp(key, "library_path"))
      body->library_path           = *value;
   else if (!strcmp(key, "name"))
      body->name                   = *value;
   else if (!strcmp(key, "api_version"))
      body->api_version            = *value;
   else if (!strcmp(key, "implementation_version"))
      body->implementation_version = *value;
   else if (!strcmp(key, "disable_environment"))
      body->disable_environment    = *value;
   else if (!strcmp(key, "enable_environment"))
      body->enable_environment     = *value;
   else if (!strcmp(key, "functions"))
      body->functions              = *value;
   else if (!strcmp(key, "instance_extensions"))
      body->instance_extensions    = *value;
   return true;
}

/* An entry point the manifest gives another name: the loader looks up
 * the negotiation function and xrInitializeLoaderKHR. */
static bool xrl_json_function_member(void *context, const rjson_span_t *name,
      const rjson_span_t *value)
{
   xrl_json_functions_t *functions = (xrl_json_functions_t*)context;
   if (rjson_string_equal(name->data, name->length,
            functions->negotiate_name))
      xrl_json_string(value, functions->negotiate, XRL_SYMBOL_SIZE);
   else if (rjson_string_equal(name->data, name->length, XRL_INIT_LOADER))
      xrl_json_string(value, functions->init_loader, XRL_SYMBOL_SIZE);
   return true;
}

static bool xrl_json_extension_member(void *context,
      const rjson_span_t *name, const rjson_span_t *value)
{
   xrl_json_extension_t *ext = (xrl_json_extension_t*)context;
   if (rjson_string_equal(name->data, name->length, "name"))
      ext->name              = *value;
   else if (rjson_string_equal(name->data, name->length, "extension_version"))
      ext->extension_version = *value;
   return true;
}

/* A manifest's file format version and its "runtime" or "api_layer"
 * object, read in place from the file's bytes. */
static bool xrl_manifest_read(const char *filename, const char *data,
      size_t len, const char *body_name, xrl_json_body_t *body)
{
   char version[32];
   rjson_span_t value;
   xrl_json_root_t root;
   unsigned major = 0;
   unsigned minor = 0;
   unsigned patch = 0;

   memset(&root, 0, sizeof(root));
   memset(body, 0, sizeof(*body));
   root.body_name = body_name;

   /* A byte order mark is not JSON. */
   if (len >= 3 && !memcmp(data, "\xEF\xBB\xBF", 3))
   {
      data += 3;
      len  -= 3;
   }
   if (     !rjson_read_span(data, len, &value, xrl_json_root_member, &root)
         || value.type != RJSON_OBJECT)
   {
      RARCH_ERR("[OpenXR] Loader: %s is not a manifest (it does not parse).\n",
            filename);
      return false;
   }
   if (     !xrl_json_string(&root.file_format_version, version,
               sizeof(version))
         || sscanf(version, "%u.%u.%u", &major, &minor, &patch) != 3
         || major != 1 || minor != 0 || patch != 0)
   {
      RARCH_ERR("[OpenXR] Loader: %s has no supported \"file_format_version\".\n",
            filename);
      return false;
   }
   if (     root.body.type != RJSON_OBJECT
         || !rjson_read_span_validated(root.body.data, root.body.length,
               &value, xrl_json_body_member, body)
         || body->library_path.type != RJSON_STRING)
   {
      RARCH_ERR("[OpenXR] Loader: %s is missing required fields.\n", filename);
      return false;
   }
   return true;
}

static void xrl_manifest_functions(const xrl_json_body_t *body,
      const char *negotiate_name, char *negotiate, char *init_loader)
{
   rjson_span_t value;
   xrl_json_functions_t functions;
   functions.negotiate_name = negotiate_name;
   functions.negotiate      = negotiate;
   functions.init_loader    = init_loader;
   strlcpy(negotiate, negotiate_name, XRL_SYMBOL_SIZE);
   strlcpy(init_loader, XRL_INIT_LOADER, XRL_SYMBOL_SIZE);
   if (body->functions.type == RJSON_OBJECT)
      rjson_read_span_validated(body->functions.data, body->functions.length,
            &value, xrl_json_function_member, &functions);
}

/* The library a manifest names, decoded into s. A path with a
 * directory in it is the file itself, from the manifest's directory
 * (behind any symbolic link, for a runtime's) when it is relative; a
 * bare name is left for the system's library search. */
static XRL_NOINLINE bool xrl_manifest_library(const rjson_span_t *span,
      const char *filename, bool real, char *s, size_t len)
{
   size_t n;
   size_t dir_len;
   char dir[XRL_PATH_SIZE];
   if (     span->type != RJSON_STRING
         || span->length < 2
         || span->length - 1 > len
         || !rjson_decode_string(span->data, span->length, s, len, &n))
      return false;
   if (!XRL_HAS_SLASH(s) || path_is_absolute(s))
      return true;
   strlcpy(dir, filename, sizeof(dir));
#if !defined(_WIN32)
   if (real && !path_resolve_realpath(dir, sizeof(dir), true))
      strlcpy(dir, filename, sizeof(dir));
#else
   (void)real;
#endif
   dir_len = fill_pathname_basedir(dir, dir, sizeof(dir));
   if (dir_len + n + 1 > len)
      return false;
   memmove(s + dir_len, s, n + 1);
   memcpy(s, dir, dir_len);
   return true;
}

/* The runtime manifest in filename. */
static XRL_NOINLINE bool xrl_manifest_load(xrl_manifest_t *m,
      xrl_scratch_t *scratch)
{
   size_t len;
   xrl_json_body_t body;

   if (!xrl_read_file(m->filename, scratch, &len))
   {
      RARCH_ERR("[OpenXR] Loader: the runtime manifest %s could not be read.\n",
            m->filename);
      return false;
   }
   if (!xrl_manifest_read(m->filename, scratch->data, len, "runtime", &body))
      return false;
   if (!xrl_manifest_library(&body.library_path, m->filename, true,
            m->library, sizeof(m->library)))
   {
      RARCH_ERR("[OpenXR] Loader: %s names no usable library.\n", m->filename);
      return false;
   }
   xrl_manifest_functions(&body, XRL_RUNTIME_NEGOTIATE, m->negotiate,
         m->init_loader);
   return true;
}

/* ---- layer manifests ---- */

/* One more of a runtime block's layers or layer extensions. */
static void *xrl_grow(void *items, uint32_t count, uint32_t *cap, size_t size)
{
   void *grown;
   uint32_t next = *cap ? *cap * 2 : 8;
   if (count < *cap)
      return items;
   if (!(grown = realloc(items, next * size)))
      return NULL;
   *cap = next;
   return grown;
}

/* The layer's "instance_extensions", appended to the runtime block's
 * layer extensions. */
static void xrl_layer_extensions(xrl_runtime_t *rt, xrl_layer_t *layer,
      const rjson_span_t *list)
{
   size_t i;
   const char *p;
   const char *end;
   layer->ext_first = rt->layer_ext_count;
   layer->ext_count = 0;
   if (list->type != RJSON_ARRAY || list->length < 2)
      return;
   p   = list->data + 1;
   end = list->data + list->length - 1;
   for (i = 0; i < list->count; i++)
   {
      char version[32];
      rjson_span_t value;
      xrl_json_extension_t ext;
      XrExtensionProperties *props;

      while (p < end && (*p == ',' || *p == ' ' || *p == '\t'
               || *p == '\n' || *p == '\r'))
         p++;
      memset(&ext, 0, sizeof(ext));
      if (!rjson_read_span_validated(p, (size_t)(end - p), &value,
               xrl_json_extension_member, &ext))
         break;
      p = value.data + value.length;

      if (!(props = (XrExtensionProperties*)xrl_grow(rt->layer_exts,
                  rt->layer_ext_count, &rt->layer_ext_cap, sizeof(*props))))
         break;
      rt->layer_exts = props;
      props         += rt->layer_ext_count;
      /* The version is a string, or a number in older manifests. */
      if (     value.type != RJSON_OBJECT
            || !xrl_json_string(&ext.name, props->extensionName,
               sizeof(props->extensionName) - 1))
         continue;
      if (xrl_json_string(&ext.extension_version, version, sizeof(version)))
         props->extensionVersion = (uint32_t)strtoul(version, NULL, 10);
      else if (  ext.extension_version.type == RJSON_NUMBER
              && ext.extension_version.data[0] >= '0'
              && ext.extension_version.data[0] <= '9'
              && !memchr(ext.extension_version.data, '.',
                 ext.extension_version.length)
              && !memchr(ext.extension_version.data, 'e',
                 ext.extension_version.length)
              && !memchr(ext.extension_version.data, 'E',
                 ext.extension_version.length))
         props->extensionVersion = (uint32_t)strtoul(
               ext.extension_version.data, NULL, 10);
      else
         continue;
      props->type = XR_TYPE_EXTENSION_PROPERTIES;
      props->next = NULL;
      rt->layer_ext_count++;
      layer->ext_count++;
   }
}

/* The layer manifest in filename, added to the runtime block when it
 * is valid and, for an implicit layer, when its environment variables
 * leave it enabled. */
static XRL_NOINLINE void xrl_layer_add(xrl_runtime_t *rt, bool implicit,
      const char *filename, xrl_scratch_t *scratch)
{
   size_t len;
   char *end;
   xrl_layer_t *layer;
   xrl_json_body_t body;
   char text[XRL_NAME_SIZE];
   unsigned major = 0;
   unsigned minor = 0;

   if (!xrl_read_file(filename, scratch, &len))
   {
      RARCH_ERR("[OpenXR] Loader: the layer manifest %s could not be read.\n",
            filename);
      return;
   }
   if (!xrl_manifest_read(filename, scratch->data, len, "api_layer", &body))
      return;
   if (     body.name.type                   != RJSON_STRING
         || body.api_version.type            != RJSON_STRING
         || body.implementation_version.type != RJSON_STRING)
   {
      RARCH_ERR("[OpenXR] Loader: %s is missing required fields.\n", filename);
      return;
   }

   if (implicit)
   {
      /* An implicit layer names the variable that disables it, and may
       * name one that has to be set for it to load; disabling wins. */
      bool enabled = true;
      if (body.disable_environment.type != RJSON_STRING)
      {
         RARCH_ERR("[OpenXR] Loader: the implicit layer %s is missing \"disable_environment\".\n",
               filename);
         return;
      }
      if (     body.enable_environment.type == RJSON_STRING
            && xrl_json_string(&body.enable_environment, text, sizeof(text) - 1)
            && !xrl_env_is_set(text))
         enabled = false;
      if (     !xrl_json_string(&body.disable_environment, text,
               sizeof(text) - 1)
            || xrl_env_is_set(text))
         enabled = false;
      if (!enabled)
      {
         RARCH_LOG("[OpenXR] Loader: the implicit layer %s is disabled.\n",
               filename);
         return;
      }
   }

   if (     !xrl_json_string(&body.api_version, text, 32)
         || sscanf(text, "%u.%u", &major, &minor) != 2
         || (major == 0 && minor == 0)
         || major > XR_VERSION_MAJOR(XR_CURRENT_API_VERSION))
   {
      RARCH_WARN("[OpenXR] Loader: the layer %s has an invalid API version and is skipped.\n",
            filename);
      return;
   }
   if (     !xrl_json_string(&body.implementation_version, text, 32)
         || (strtoul(text, &end, 10), *end != '\0'))
   {
      RARCH_WARN("[OpenXR] Loader: the layer %s has an invalid implementation version and is skipped.\n",
            filename);
      return;
   }

   if (!(layer = (xrl_layer_t*)xrl_grow(rt->layers, rt->layer_count,
               &rt->layer_cap, sizeof(*layer))))
      return;
   rt->layers = layer;
   layer     += rt->layer_count;

   if (     !xrl_json_string(&body.name, layer->name, sizeof(layer->name) - 1)
         || !xrl_manifest_library(&body.library_path, filename, false,
            layer->library, sizeof(layer->library)))
   {
      RARCH_ERR("[OpenXR] Loader: %s names no usable layer or library.\n",
            filename);
      return;
   }
   if (XRL_HAS_SLASH(layer->library) && !path_is_valid(layer->library))
   {
      RARCH_ERR("[OpenXR] Loader: the library of %s does not appear to exist.\n",
            filename);
      return;
   }

   layer->implicit = implicit;
   xrl_manifest_functions(&body, XRL_LAYER_NEGOTIATE, layer->negotiate,
         layer->init_loader);
   xrl_layer_extensions(rt, layer, &body.instance_extensions);
   rt->layer_count++;
}

/* Every manifest (*.json) in a directory. */
static XRL_NOINLINE void xrl_layer_scan_dir(xrl_runtime_t *rt, bool implicit,
      const char *dir, xrl_scratch_t *scratch)
{
   char file[XRL_PATH_SIZE];
   struct RDIR *entries = retro_opendir(dir);
   if (!entries)
      return;
   while (retro_readdir(entries))
   {
      const char *name = retro_dirent_get_name(entries);
      size_t len       = name ? strlen(name) : 0;
      if (     !XRL_IS_JSON(name, len)
            || strlen(dir) + len + 2 > sizeof(file))
         continue;
      fill_pathname_join_special(file, dir, name, sizeof(file));
      xrl_absolute(file, sizeof(file));
      xrl_layer_add(rt, implicit, file, scratch);
   }
   retro_closedir(entries);
}

/* Each directory of a separated list, with rel below it. The list is
 * walked where it is. */
static XRL_NOINLINE void xrl_layer_scan_list(xrl_runtime_t *rt, bool implicit,
      const char *list, const char *rel, xrl_scratch_t *scratch)
{
   size_t len;
   char dir[XRL_PATH_SIZE];
   size_t rel_len = strlen(rel);
   while ((list = xrl_list_next(list, XRL_LIST_SEPARATOR, &len)))
   {
      if (len + rel_len + 2 <= sizeof(dir))
      {
         size_t dir_len = len;
         memcpy(dir, list, len);
         if (rel_len && dir[len - 1] != '/' && dir[len - 1] != '\\')
            dir[dir_len++] = PATH_DEFAULT_SLASH_C();
         memcpy(dir + dir_len, rel, rel_len + 1);
         xrl_layer_scan_dir(rt, implicit, dir, scratch);
      }
      list += len;
   }
}

#if defined(_WIN32)
/* The manifests one registry hive enables: each value's name is a
 * manifest's path, and a value of zero enables it. */
static XRL_NOINLINE bool xrl_layer_scan_hive(xrl_runtime_t *rt,
      bool implicit, HKEY hive, xrl_scratch_t *scratch)
{
   HKEY key;
   DWORD value;
   DWORD value_size;
   DWORD name_size;
   DWORD index = 0;
   wchar_t name_w[XRL_PATH_SIZE];
   char file[XRL_PATH_SIZE];

   if (RegOpenKeyExW(hive, implicit
            ? XRL_REGISTRY_KEY L"\\ApiLayers\\Implicit"
            : XRL_REGISTRY_KEY L"\\ApiLayers\\Explicit",
            0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
      return false;
   for (;;)
   {
      size_t len;
      name_size  = XRL_PATH_SIZE - 1;
      value_size = sizeof(value);
      if (RegEnumValueW(key, index++, name_w, &name_size, NULL, NULL,
               (LPBYTE)&value, &value_size) != ERROR_SUCCESS)
         break;
      if (value_size != sizeof(value) || value != 0)
         continue;
      name_w[name_size] = L'\0';
      if (!WideCharToMultiByte(CP_UTF8, 0, name_w, -1, file, sizeof(file),
               NULL, NULL))
         continue;
      len = strlen(file);
      if (!XRL_IS_JSON(file, len) || !path_is_valid(file))
         continue;
      xrl_absolute(file, sizeof(file));
      xrl_layer_add(rt, implicit, file, scratch);
   }
   RegCloseKey(key);
   return true;
}
#endif

/* The implicit or the explicit layer manifests of this system.
 * XR_API_LAYER_PATH replaces where explicit ones are looked for. */
static XRL_NOINLINE void xrl_layer_scan(xrl_runtime_t *rt, bool implicit,
      xrl_scratch_t *scratch)
{
   char value[XRL_PATH_SIZE];
   const char *rel  = implicit ? XRL_IMPLICIT_DIR : XRL_EXPLICIT_DIR;
   const char *list = implicit ? NULL
      : xrl_env_secure("XR_API_LAYER_PATH", value, sizeof(value));

   if (list)
   {
      xrl_layer_scan_list(rt, implicit, list, "", scratch);
      return;
   }
#if defined(_WIN32)
   {
      bool user  = !xrl_elevated();
      bool found = xrl_layer_scan_hive(rt, implicit, HKEY_LOCAL_MACHINE,
            scratch);
      if (user && xrl_layer_scan_hive(rt, implicit, HKEY_CURRENT_USER,
               scratch))
         found   = true;
      if (!found)
         RARCH_DBG("[OpenXR] Loader: the registry lists no %s layers.\n",
               implicit ? "implicit" : "explicit");
   }
   (void)rel;
   (void)value;
#elif defined(ANDROID)
   xrl_layer_scan_list(rt, implicit,
         "/product/etc:/odm/etc:/oem/etc:/vendor/etc:/system/etc", rel,
         scratch);
   (void)value;
#else
   /* Configuration directories, then data directories, then the
    * user's own data directory. */
   list = xrl_env_secure("XDG_CONFIG_DIRS", value, sizeof(value));
   xrl_layer_scan_list(rt, implicit, list ? list : "/etc/xdg", rel, scratch);
   xrl_layer_scan_list(rt, implicit, "/etc", rel, scratch);
   list = xrl_env_secure("XDG_DATA_DIRS", value, sizeof(value));
   xrl_layer_scan_list(rt, implicit,
         list ? list : "/usr/local/share:/usr/share", rel, scratch);
   if ((list = xrl_env_secure("XDG_DATA_HOME", value, sizeof(value))))
      xrl_layer_scan_list(rt, implicit, list, rel, scratch);
   else if ((list = xrl_env_secure("HOME", value, sizeof(value))))
      xrl_layer_scan_list(rt, implicit, list, implicit
            ? ".local/share/" XRL_IMPLICIT_DIR
            : ".local/share/" XRL_EXPLICIT_DIR, scratch);
#endif
}

/* An implicit layer is in every instance, an explicit one the
 * environment's list names in every instance too. */
#define XRL_LAYER_ENABLED(layer, env_list) \
   (  (layer)->implicit \
   || ((env_list) && xrl_list_has((env_list), XRL_LIST_SEPARATOR, (layer)->name)))

/* ---- the runtime's manifest ---- */

#if defined(ANDROID)

/* builder = builder.<method>(string). */
static bool xrl_broker_append(JNIEnv *env, jobject builder, jmethodID method,
      const char *arg)
{
   jobject ret;
   jstring jarg = (*env)->NewStringUTF(env, arg);
   if (!jarg)
   {
      rjni_exception_clear(env);
      return false;
   }
   ret = (*env)->CallObjectMethod(env, builder, method, jarg);
   (*env)->DeleteLocalRef(env, jarg);
   if (rjni_exception_clear(env))
      return false;
   /* Uri.Builder returns itself. */
   if (ret)
      (*env)->DeleteLocalRef(env, ret);
   return true;
}

/* content://<broker>/openxr/1/abi/<abi>/runtimes[/package]/<table>: a
 * local reference, or NULL. */
static jobject xrl_broker_uri(JNIEnv *env, const xrl_broker_t *ids,
      bool system, const char *package, const char *table)
{
   jobject uri     = NULL;
   jobject builder = (*env)->NewObject(env, ids->uri_builder,
         ids->builder_init);
   if (rjni_exception_clear(env) || !builder)
      return NULL;
   if (     xrl_broker_append(env, builder, ids->scheme, "content")
         && xrl_broker_append(env, builder, ids->authority, system
            ? XRL_BROKER_SYSTEM_AUTHORITY : XRL_BROKER_AUTHORITY)
         && xrl_broker_append(env, builder, ids->append_path, "openxr")
         && xrl_broker_append(env, builder, ids->append_path, "1")
         && xrl_broker_append(env, builder, ids->append_path, "abi")
         && xrl_broker_append(env, builder, ids->append_path, XRL_BROKER_ABI)
         && xrl_broker_append(env, builder, ids->append_path, "runtimes")
         && (  !package
            || xrl_broker_append(env, builder, ids->append_path, package))
         && xrl_broker_append(env, builder, ids->append_path, table))
   {
      uri = (*env)->CallObjectMethod(env, builder, ids->build);
      if (rjni_exception_clear(env))
         uri = NULL;
   }
   (*env)->DeleteLocalRef(env, builder);
   return uri;
}

/* A String[] of n names: a local reference, or NULL. */
static jobjectArray xrl_broker_projection(JNIEnv *env,
      const xrl_broker_t *ids, const char *const *names, int n)
{
   int i;
   jobjectArray names_array = (*env)->NewObjectArray(env, n, ids->string,
         NULL);
   if (rjni_exception_clear(env) || !names_array)
      return NULL;
   for (i = 0; i < n; i++)
   {
      jstring name = (*env)->NewStringUTF(env, names[i]);
      if (!name)
      {
         rjni_exception_clear(env);
         (*env)->DeleteLocalRef(env, names_array);
         return NULL;
      }
      (*env)->SetObjectArrayElement(env, names_array, i, name);
      (*env)->DeleteLocalRef(env, name);
   }
   return names_array;
}

/* The named column of the cursor's row, as text in s. */
static bool xrl_broker_string(JNIEnv *env, const xrl_broker_t *ids,
      jobject cursor, const char *column, char *s, size_t len)
{
   jint index;
   jstring value;
   const char *chars;
   jstring name = (*env)->NewStringUTF(env, column);
   s[0]         = '\0';
   if (!name)
   {
      rjni_exception_clear(env);
      return false;
   }
   index = (*env)->CallIntMethod(env, cursor, ids->col_index, name);
   (*env)->DeleteLocalRef(env, name);
   if (rjni_exception_clear(env))
      return false;
   value = (jstring)(*env)->CallObjectMethod(env, cursor, ids->get_string,
         index);
   if (rjni_exception_clear(env) || !value)
      return false;
   if ((chars = (*env)->GetStringUTFChars(env, value, NULL)))
   {
      strlcpy(s, chars, len);
      (*env)->ReleaseStringUTFChars(env, value, chars);
   }
   (*env)->DeleteLocalRef(env, value);
   return chars != NULL;
}

static void xrl_broker_close(JNIEnv *env, const xrl_broker_t *ids,
      jobject cursor)
{
   (*env)->CallVoidMethod(env, cursor, ids->close);
   rjni_exception_clear(env);
   (*env)->DeleteLocalRef(env, cursor);
}

/* A cursor on a broker table with at least one row: a local
 * reference, or NULL. Takes the uri. */
static jobject xrl_broker_query(JNIEnv *env, const xrl_broker_t *ids,
      jobject context, jobjectArray projection, jobject uri)
{
   jint count;
   jobject cursor;
   jobject resolver;
   if (!uri)
      return NULL;
   resolver = (*env)->CallObjectMethod(env, context, ids->get_resolver);
   if (rjni_exception_clear(env) || !resolver)
   {
      (*env)->DeleteLocalRef(env, uri);
      return NULL;
   }
   cursor = (*env)->CallObjectMethod(env, resolver, ids->query, uri,
         projection, (jobject)NULL, (jobject)NULL, (jobject)NULL);
   (*env)->DeleteLocalRef(env, resolver);
   (*env)->DeleteLocalRef(env, uri);
   if (rjni_exception_clear(env))
   {
      if (cursor)
         (*env)->DeleteLocalRef(env, cursor);
      return NULL;
   }
   if (!cursor)
      return NULL;
   count = (*env)->CallIntMethod(env, cursor, ids->count);
   if (rjni_exception_clear(env) || count < 1)
   {
      xrl_broker_close(env, ids, cursor);
      return NULL;
   }
   return cursor;
}

/* The entry points a runtime package gives other names, from its
 * functions table. */
static bool xrl_broker_functions(JNIEnv *env, const xrl_broker_t *ids,
      jobject context, bool system, const char *package, xrl_manifest_t *m)
{
   jobject cursor;
   char function[XRL_SYMBOL_SIZE];
   char symbol[XRL_SYMBOL_SIZE];
   static const char *const names[2] = { "function_name", "symbol_name" };
   jobjectArray projection           = xrl_broker_projection(env, ids,
         names, 2);
   if (!projection)
      return false;
   cursor = xrl_broker_query(env, ids, context, projection,
         xrl_broker_uri(env, ids, system, package, "functions"));
   (*env)->DeleteLocalRef(env, projection);
   if (!cursor)
      return false;
   while (  (*env)->CallBooleanMethod(env, cursor, ids->move_next)
         && !rjni_exception_clear(env))
   {
      if (     !xrl_broker_string(env, ids, cursor, "function_name",
               function, sizeof(function))
            || !xrl_broker_string(env, ids, cursor, "symbol_name",
               symbol, sizeof(symbol))
            || !symbol[0])
         continue;
      if (!strcmp(function, XRL_RUNTIME_NEGOTIATE))
         strlcpy(m->negotiate, symbol, sizeof(m->negotiate));
      else if (!strcmp(function, XRL_INIT_LOADER))
         strlcpy(m->init_loader, symbol, sizeof(m->init_loader));
   }
   rjni_exception_clear(env);
   xrl_broker_close(env, ids, cursor);
   return true;
}

/* The active runtime the installable broker names, or else the system
 * broker: the first of its rows whose library can be opened. */
static XRL_NOINLINE bool xrl_broker_runtime(xrl_manifest_t *m)
{
   jobject cursor;
   jobjectArray projection;
   xrl_broker_t ids;
   char package[XRL_NAME_SIZE];
   char filename[XRL_NAME_SIZE];
   static const char *const names[4] = {
      "package_name", "native_lib_dir", "so_filename", "has_functions" };
   bool found      = false;
   bool system     = false;
   jobject context = (jobject)xrl_android.applicationContext;
   JNIEnv *env     = rjni_env();

   if (!env || !context)
      return false;
   if (     !(ids.uri_builder = rjni_class(&xrl_cls_uri_builder, env,
               "android/net/Uri$Builder"))
         || !(ids.context     = rjni_class(&xrl_cls_context, env,
               "android/content/Context"))
         || !(ids.resolver    = rjni_class(&xrl_cls_resolver, env,
               "android/content/ContentResolver"))
         || !(ids.cursor      = rjni_class(&xrl_cls_cursor, env,
               "android/database/Cursor"))
         || !(ids.string      = rjni_class(&xrl_cls_string, env,
               "java/lang/String")))
      return false;
   ids.builder_init = rjni_method(&xrl_mid_builder_init, env,
         ids.uri_builder, "<init>", "()V");
   ids.scheme       = rjni_method(&xrl_mid_scheme, env, ids.uri_builder,
         "scheme", "(Ljava/lang/String;)Landroid/net/Uri$Builder;");
   ids.authority    = rjni_method(&xrl_mid_authority, env, ids.uri_builder,
         "authority", "(Ljava/lang/String;)Landroid/net/Uri$Builder;");
   ids.append_path  = rjni_method(&xrl_mid_append_path, env, ids.uri_builder,
         "appendPath", "(Ljava/lang/String;)Landroid/net/Uri$Builder;");
   ids.build        = rjni_method(&xrl_mid_build, env, ids.uri_builder,
         "build", "()Landroid/net/Uri;");
   ids.get_resolver = rjni_method(&xrl_mid_get_resolver, env, ids.context,
         "getContentResolver", "()Landroid/content/ContentResolver;");
   ids.query        = rjni_method(&xrl_mid_query, env, ids.resolver, "query",
         "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;"
         "[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;");
   ids.count        = rjni_method(&xrl_mid_count, env, ids.cursor,
         "getCount", "()I");
   ids.move_first   = rjni_method(&xrl_mid_move_first, env, ids.cursor,
         "moveToFirst", "()Z");
   ids.move_next    = rjni_method(&xrl_mid_move_next, env, ids.cursor,
         "moveToNext", "()Z");
   ids.col_index    = rjni_method(&xrl_mid_col_index, env, ids.cursor,
         "getColumnIndex", "(Ljava/lang/String;)I");
   ids.get_string   = rjni_method(&xrl_mid_get_string, env, ids.cursor,
         "getString", "(I)Ljava/lang/String;");
   ids.get_int      = rjni_method(&xrl_mid_get_int, env, ids.cursor,
         "getInt", "(I)I");
   ids.close        = rjni_method(&xrl_mid_close, env, ids.cursor,
         "close", "()V");
   if (     !ids.builder_init || !ids.scheme || !ids.authority
         || !ids.append_path || !ids.build || !ids.get_resolver
         || !ids.query || !ids.count || !ids.move_first || !ids.move_next
         || !ids.col_index || !ids.get_string || !ids.get_int || !ids.close)
      return false;

   if (!(projection = xrl_broker_projection(env, &ids, names, 4)))
      return false;
   if (!(cursor = xrl_broker_query(env, &ids, context, projection,
               xrl_broker_uri(env, &ids, false, NULL, "active"))))
   {
      system = true;
      cursor = xrl_broker_query(env, &ids, context, projection,
            xrl_broker_uri(env, &ids, true, NULL, "active"));
   }
   (*env)->DeleteLocalRef(env, projection);
   if (!cursor)
   {
      RARCH_LOG("[OpenXR] Loader: neither the installable nor the system runtime broker answered.\n");
      return false;
   }

   (*env)->CallBooleanMethod(env, cursor, ids.move_first);
   if (!rjni_exception_clear(env))
   {
      do
      {
         jint index;
         dylib_t lib;
         jstring column;
         bool has_functions;

         xrl_broker_string(env, &ids, cursor, "so_filename", filename,
               sizeof(filename));
         xrl_broker_string(env, &ids, cursor, "native_lib_dir", m->library,
               sizeof(m->library));
         xrl_broker_string(env, &ids, cursor, "package_name", package,
               sizeof(package));
         if (!(column = (*env)->NewStringUTF(env, "has_functions")))
         {
            rjni_exception_clear(env);
            break;
         }
         index         = (*env)->CallIntMethod(env, cursor, ids.col_index,
               column);
         (*env)->DeleteLocalRef(env, column);
         if (rjni_exception_clear(env))
            break;
         has_functions = (*env)->CallIntMethod(env, cursor, ids.get_int,
               index) == 1;
         if (rjni_exception_clear(env))
            break;

         if (     strlcat(m->library, "/", sizeof(m->library))
               >= sizeof(m->library)
               || strlcat(m->library, filename, sizeof(m->library))
               >= sizeof(m->library))
            continue;
         if (!(lib = dylib_load(m->library)))
            continue;
         dylib_close(lib);

         strlcpy(m->negotiate, XRL_RUNTIME_NEGOTIATE, sizeof(m->negotiate));
         strlcpy(m->init_loader, XRL_INIT_LOADER, sizeof(m->init_loader));
         if (     has_functions
               && !xrl_broker_functions(env, &ids, context, system, package,
                  m))
         {
            RARCH_WARN("[OpenXR] Loader: the functions of the runtime %s could not be read.\n",
                  m->library);
            continue;
         }
         RARCH_LOG("[OpenXR] Loader: the %s broker names the runtime %s (%s).\n",
               system ? "system" : "installable", m->library, package);
         found = true;
         break;
      } while ((*env)->CallBooleanMethod(env, cursor, ids.move_next)
            && !rjni_exception_clear(env));
      rjni_exception_clear(env);
   }
   xrl_broker_close(env, &ids, cursor);
   if (!found)
      RARCH_WARN("[OpenXR] Loader: none of the runtimes the broker names could be opened.\n");
   return found;
}

#endif

#if defined(_WIN32)
/* A registry string with its environment variables expanded, as UTF-8
 * in s. */
static XRL_NOINLINE void xrl_registry_expand(const wchar_t *value, char *s,
      size_t len)
{
   wchar_t expanded_w[XRL_PATH_SIZE];
   DWORD n = ExpandEnvironmentStringsW(value, expanded_w, XRL_PATH_SIZE);
   if (n && n <= XRL_PATH_SIZE)
      WideCharToMultiByte(CP_UTF8, 0, expanded_w, -1, s, (int)len, NULL,
            NULL);
}

/* The ActiveRuntime value of the machine's OpenXR key: the active
 * runtime's manifest. */
static XRL_NOINLINE void xrl_registry_runtime(char *s, size_t len)
{
   HKEY key;
   DWORD type;
   wchar_t path_w[XRL_PATH_SIZE];
   DWORD size = sizeof(path_w) - sizeof(path_w[0]);
   if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, XRL_REGISTRY_KEY, 0,
            KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
      return;
   if (     RegQueryValueExW(key, L"ActiveRuntime", NULL, &type,
            (LPBYTE)path_w, &size) == ERROR_SUCCESS
         && (type == REG_SZ || type == REG_EXPAND_SZ))
   {
      path_w[size / sizeof(path_w[0])] = L'\0';
      if (type == REG_EXPAND_SZ)
         xrl_registry_expand(path_w, s, len);
      else
         WideCharToMultiByte(CP_UTF8, 0, path_w, -1, s, (int)len, NULL,
               NULL);
   }
   RegCloseKey(key);
}
#endif

#if !defined(_WIN32)
/* active_runtime.<abi>.json or active_runtime.json under a directory's
 * openxr/1, in s. */
static bool xrl_active_runtime_in(char *s, size_t len, const char *dir,
      size_t dir_len, const char *sub)
{
   if (dir_len + strlen(sub) + sizeof("/" XRL_API_DIR
            "/active_runtime." XRL_ARCH_ABI ".json") > len)
      return false;
   memcpy(s, dir, dir_len);
   strlcpy(s + dir_len, sub, len - dir_len);
   dir_len += strlen(sub);
   strlcpy(s + dir_len,
         "/" XRL_API_DIR "/active_runtime." XRL_ARCH_ABI ".json",
         len - dir_len);
   if (path_is_valid(s))
      return true;
   strlcpy(s + dir_len, "/" XRL_API_DIR "/active_runtime.json",
         len - dir_len);
   return path_is_valid(s);
}
#endif

/* The active runtime's manifest: the one XR_RUNTIME_JSON names, or
 * else the system's. */
static XRL_NOINLINE XrResult xrl_manifest_find(xrl_manifest_t *m,
      xrl_scratch_t *scratch)
{
   char value[XRL_PATH_SIZE];
   const char *env = xrl_env_secure("XR_RUNTIME_JSON", value, sizeof(value));

   m->filename[0] = '\0';
   if (env)
      strlcpy(m->filename, env, sizeof(m->filename));
   else
   {
#if defined(_WIN32)
      xrl_registry_runtime(m->filename, sizeof(m->filename));
      (void)value;
#else
#if defined(ANDROID)
      static const char *const dirs[5] = {
         "/product", "/odm", "/oem", "/vendor", "/system" };
      size_t i;
      (void)value;
      if (xrl_broker_runtime(m))
         return XR_SUCCESS;
      /* Without a broker, the device's own configuration. */
      for (i = 0; i < 5; i++)
         if (xrl_active_runtime_in(m->filename, sizeof(m->filename),
                  dirs[i], strlen(dirs[i]), "/etc"))
            break;
      if (i == 5)
         m->filename[0] = '\0';
#else
      /* The user's configuration directory, then the system's, in the
       * order the XDG base directory specification gives them. */
      size_t len;
      bool found       = false;
      const char *list = xrl_env_secure("XDG_CONFIG_HOME", value,
            sizeof(value));
      if (list)
         found = xrl_active_runtime_in(m->filename, sizeof(m->filename),
               list, strlen(list), "");
      else if ((list = xrl_env_secure("HOME", value, sizeof(value))))
         found = xrl_active_runtime_in(m->filename, sizeof(m->filename),
               list, strlen(list), "/.config");
      if (!found)
      {
         list = xrl_env_secure("XDG_CONFIG_DIRS", value, sizeof(value));
         if (!list)
            list = "/etc/xdg";
         while (  !found
               && (list = xrl_list_next(list, XRL_LIST_SEPARATOR, &len)))
         {
            found = xrl_active_runtime_in(m->filename, sizeof(m->filename),
                  list, len, "");
            list += len;
         }
      }
      if (!found)
         found = xrl_active_runtime_in(m->filename, sizeof(m->filename),
               "/etc", 4, "");
      if (!found)
         m->filename[0] = '\0';
#endif
#endif
   }

   if (!m->filename[0])
   {
      RARCH_LOG("[OpenXR] Loader: this system names no active runtime.\n");
      return XR_ERROR_RUNTIME_UNAVAILABLE;
   }
   RARCH_LOG("[OpenXR] Loader: the runtime manifest is %s.\n", m->filename);
   if (!xrl_manifest_load(m, scratch))
      return XR_ERROR_RUNTIME_UNAVAILABLE;
   return XR_SUCCESS;
}

/* ---- libraries ---- */

/* A runtime or a layer. On Windows a library whose own directory holds
 * what it depends on is opened again with that directory searched. */
static XRL_NOINLINE dylib_t xrl_library_open(const char *path)
{
   dylib_t lib = dylib_load(path);
#if defined(_WIN32) && !defined(__WINRT__)
   if (!lib && path_is_valid(path))
   {
      wchar_t path_w[XRL_PATH_SIZE];
      if (MultiByteToWideChar(CP_UTF8, 0, path, -1, path_w, XRL_PATH_SIZE))
         lib = (dylib_t)LoadLibraryExW(path_w, NULL,
                 LOAD_LIBRARY_SEARCH_DEFAULT_DIRS
               | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
   }
#endif
   return lib;
}

#if defined(ANDROID)
/* What the loader was started with goes on to a runtime or a layer
 * that exports xrInitializeLoaderKHR, before it is negotiated with. */
static XrResult xrl_forward_init_export(dylib_t lib, const char *symbol,
      bool *forwarded)
{
   PFN_xrInitializeLoaderKHR init = (PFN_xrInitializeLoaderKHR)
      dylib_proc(lib, symbol);
   *forwarded                     = false;
   if (!init)
      return XR_SUCCESS;
   *forwarded                     = true;
   return init((const XrLoaderInitInfoBaseHeaderKHR*)&xrl_android);
}

/* And to one that only hands it out by name, after. */
static XrResult xrl_forward_init_proc(PFN_xrGetInstanceProcAddr get_proc)
{
   PFN_xrVoidFunction init = NULL;
   if (XR_FAILED(get_proc(XR_NULL_HANDLE, XRL_INIT_LOADER, &init)))
      return XR_SUCCESS;
   if (!init)
      return XR_ERROR_RUNTIME_FAILURE;
   return ((PFN_xrInitializeLoaderKHR)init)(
         (const XrLoaderInitInfoBaseHeaderKHR*)&xrl_android);
}
#endif

/* ---- the runtime ---- */

static void xrl_runtime_free(xrl_runtime_t *rt)
{
   if (rt->lib)
      dylib_close(rt->lib);
   free(rt->layers);
   free(rt->layer_exts);
   free(rt);
}

/* Frees the retired runtimes once no call outside the instance claim
 * is running. The caller published its retirement before this: a call
 * that begins after the fence finds the runtime gone and loads its
 * own, and one that began before it is counted here, so the runtime
 * it holds stays. */
static void xrl_runtime_free_retired(void)
{
   mpsc_stack_node_t *node;
   retro_atomic_thread_fence_seq_cst();
   if (retro_atomic_load_acquire_int(&xrl_runtime_users) != 0)
      return;
   node = mpsc_stack_drain(&xrl_runtime_retired);
   while (node)
   {
      xrl_runtime_t *rt = (xrl_runtime_t*)node;
      node              = node->next;
      xrl_runtime_free(rt);
   }
}

/* Only for the holder of the instance claim. This unloads the
 * library; it does not shut the runtime down. */
static void xrl_runtime_unload(void)
{
   xrl_runtime_t *rt = (xrl_runtime_t*)
      retro_atomic_exchange_ptr(&xrl_runtime, NULL);
   if (!rt)
      return;
   mpsc_stack_push(&xrl_runtime_retired, &rt->retire);
   xrl_runtime_free_retired();
}

/* The runtime a manifest names, loaded, negotiated with and built
 * whole: its extensions, and the layer manifests of this system. */
static XRL_NOINLINE XrResult xrl_runtime_open(const xrl_manifest_t *m,
      xrl_scratch_t *scratch, xrl_runtime_t **out)
{
   uint32_t i;
   xrl_runtime_t *rt;
   XrNegotiateLoaderInfo loader_info;
   XrNegotiateRuntimeRequest request;
   PFN_xrNegotiateLoaderRuntimeInterface negotiate;
   PFN_xrEnumerateInstanceExtensionProperties enumerate = NULL;
   XrResult res   = XR_ERROR_RUNTIME_FAILURE;
   uint32_t count = 0;
#if defined(ANDROID)
   bool forwarded = false;
#endif
   dylib_t lib    = xrl_library_open(m->library);

   if (!lib)
   {
      const char *error = dylib_error();
      RARCH_ERR("[OpenXR] Loader: the runtime %s could not be loaded (%s).\n",
            m->library, error ? error : "no error given");
      return XR_ERROR_FILE_ACCESS_ERROR;
   }

#if defined(ANDROID)
   if (XR_FAILED(res = xrl_forward_init_export(lib, m->init_loader,
               &forwarded)))
   {
      RARCH_ERR("[OpenXR] Loader: the runtime refused xrInitializeLoaderKHR (%d).\n",
            (int)res);
      dylib_close(lib);
      return res;
   }
   res = XR_ERROR_RUNTIME_FAILURE;
#endif

   loader_info.structType          = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
   loader_info.structVersion       = XR_LOADER_INFO_STRUCT_VERSION;
   loader_info.structSize          = sizeof(loader_info);
   loader_info.minInterfaceVersion = 1;
   loader_info.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
   loader_info.minApiVersion       = XR_MAKE_VERSION(1, 0, 0);
   /* The last version of this major version. */
   loader_info.maxApiVersion       = XR_MAKE_VERSION(1, 0x3ff, 0xfff);

   request.structType              = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST;
   request.structVersion           = XR_RUNTIME_INFO_STRUCT_VERSION;
   request.structSize              = sizeof(request);
   request.runtimeInterfaceVersion = 0;
   request.runtimeApiVersion       = 0;
   request.getInstanceProcAddr     = NULL;

   if ((negotiate = (PFN_xrNegotiateLoaderRuntimeInterface)
            dylib_proc(lib, m->negotiate)))
      res = negotiate(&loader_info, &request);
   else
      RARCH_ERR("[OpenXR] Loader: the runtime %s has no %s.\n", m->library,
            m->negotiate);

   if (XR_SUCCEEDED(res))
   {
      if (!request.getInstanceProcAddr)
         res = XR_ERROR_FILE_CONTENTS_INVALID;
      else if (  request.runtimeInterfaceVersion == 0
              || request.runtimeInterfaceVersion
               > XR_CURRENT_LOADER_RUNTIME_VERSION)
         res = XR_ERROR_FILE_CONTENTS_INVALID;
      else if (  XR_VERSION_MAJOR(request.runtimeApiVersion)
               != XR_VERSION_MAJOR(XR_CURRENT_API_VERSION)
              || (  XR_VERSION_MAJOR(request.runtimeApiVersion) == 0
                 && XR_VERSION_MINOR(request.runtimeApiVersion) == 0))
         res = XR_ERROR_FILE_CONTENTS_INVALID;
   }
#if defined(ANDROID)
   if (XR_SUCCEEDED(res) && !forwarded)
      res = xrl_forward_init_proc(request.getInstanceProcAddr);
#endif
   if (XR_SUCCEEDED(res))
   {
      request.getInstanceProcAddr(XR_NULL_HANDLE,
            "xrEnumerateInstanceExtensionProperties",
            (PFN_xrVoidFunction*)&enumerate);
      if (!enumerate || XR_FAILED(enumerate(NULL, 0, &count, NULL)))
         res = XR_ERROR_RUNTIME_FAILURE;
   }
   if (XR_FAILED(res))
   {
      RARCH_ERR("[OpenXR] Loader: negotiation with the runtime %s failed (%d).\n",
            m->library, (int)res);
      dylib_close(lib);
      return res;
   }

   if (!(rt = (xrl_runtime_t*)calloc(1, sizeof(*rt)
               + count * sizeof(XrExtensionProperties))))
   {
      dylib_close(lib);
      return XR_ERROR_OUT_OF_MEMORY;
   }
   rt->lib       = lib;
   rt->get_proc  = request.getInstanceProcAddr;
   rt->exts      = (XrExtensionProperties*)(rt + 1);
   rt->ext_count = count;
   for (i = 0; i < count; i++)
      rt->exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
   if (count && XR_FAILED(enumerate(NULL, count, &rt->ext_count, rt->exts)))
      rt->ext_count = 0;
   if (rt->ext_count > count)
      rt->ext_count = count;

   xrl_layer_scan(rt, true, scratch);
   xrl_layer_scan(rt, false, scratch);

   RARCH_LOG("[OpenXR] Loader: runtime %s, interface version %u, OpenXR %u.%u, %u extensions, %u layer manifests.\n",
         m->library, (unsigned)request.runtimeInterfaceVersion,
         (unsigned)XR_VERSION_MAJOR(request.runtimeApiVersion),
         (unsigned)XR_VERSION_MINOR(request.runtimeApiVersion),
         (unsigned)rt->ext_count, (unsigned)rt->layer_count);
   *out = rt;
   return XR_SUCCESS;
}

/* The loaded runtime, loading it when there is none. A call outside
 * the instance claim counts its use around this and what it reads. */
static XrResult xrl_runtime_load(xrl_runtime_t **out)
{
   XrResult res;
   xrl_manifest_t m;
   xrl_scratch_t scratch;
   xrl_runtime_t *rt = (xrl_runtime_t*)
      retro_atomic_load_acquire_ptr(&xrl_runtime);

   if ((*out = rt))
      return XR_SUCCESS;
#if defined(ANDROID)
   if (!retro_atomic_load_acquire_int(&xrl_initialized))
   {
      RARCH_ERR("[OpenXR] Loader: xrInitializeLoaderKHR has not been called.\n");
      return XR_ERROR_INITIALIZATION_FAILED;
   }
#endif

   scratch.data = NULL;
   scratch.cap  = 0;
   if (XR_SUCCEEDED(res = xrl_manifest_find(&m, &scratch)))
      res = xrl_runtime_open(&m, &scratch, &rt);
   free(scratch.data);
   if (XR_FAILED(res))
      return XR_ERROR_RUNTIME_UNAVAILABLE;

   /* A call that loaded one first wins; this one was never seen. */
   for (;;)
   {
      xrl_runtime_t *published;
      if (retro_atomic_cas_ptr(&xrl_runtime, NULL, rt))
         break;
      if ((published = (xrl_runtime_t*)
               retro_atomic_load_acquire_ptr(&xrl_runtime)))
      {
         xrl_runtime_free(rt);
         rt = published;
         break;
      }
   }
   *out = rt;
   return XR_SUCCESS;
}

static bool xrl_exts_have(const XrExtensionProperties *exts, uint32_t count,
      const char *name)
{
   uint32_t i;
   for (i = 0; i < count; i++)
      if (!strcmp(exts[i].extensionName, name))
         return true;
   return false;
}

/* ---- the instance ---- */

static void xrl_links_unload(xrl_link_t *links, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
      dylib_close(links[i].lib);
   free(links);
}

/* Adds the first manifest of a name to an instance's layers, unless
 * the name is among them already: the count of them after. */
static uint32_t xrl_link_select(xrl_link_t *links, uint32_t selected,
      const xrl_runtime_t *rt, const char *name, size_t len)
{
   uint32_t i;
   for (i = 0; i < selected; i++)
      if (     strlen(links[i].layer->name) == len
            && !memcmp(links[i].layer->name, name, len))
         return selected;
   for (i = 0; i < rt->layer_count; i++)
      if (     strlen(rt->layers[i].name) == len
            && !memcmp(rt->layers[i].name, name, len))
      {
         links[selected++].layer = &rt->layers[i];
         break;
      }
   return selected;
}

/* Loads and negotiates with the layers an instance gets: the implicit
 * ones, then the explicit ones the environment and the application
 * name, in that order. A layer that will not load is passed over; a
 * named layer that does not exist fails the instance. */
static XRL_NOINLINE XrResult xrl_links_load(const xrl_runtime_t *rt,
      const XrInstanceCreateInfo *info, xrl_link_t **out,
      uint32_t *out_count)
{
   uint32_t i;
   uint32_t j;
   size_t len;
   xrl_link_t *links;
   char value[XRL_PATH_SIZE];
   uint32_t selected    = 0;
   uint32_t loaded      = 0;
   bool found_all       = true;
   XrResult last_error  = XR_SUCCESS;
   const char *env_list = xrl_env("XR_ENABLE_API_LAYERS", value,
         sizeof(value));
   const char *list     = env_list;

   *out       = NULL;
   *out_count = 0;
   if (info->enabledApiLayerCount && !info->enabledApiLayerNames)
      return XR_ERROR_VALIDATION_FAILURE;

   /* A name no manifest answers to. */
   while ((list = xrl_list_next(list, XRL_LIST_SEPARATOR, &len)))
   {
      for (i = 0; i < rt->layer_count; i++)
         if (     strlen(rt->layers[i].name) == len
               && !memcmp(rt->layers[i].name, list, len))
            break;
      if (i == rt->layer_count)
      {
         RARCH_ERR("[OpenXR] Loader: the layer %.*s was not found.\n",
               (int)len, list);
         found_all = false;
      }
      list += len;
   }
   for (j = 0; j < info->enabledApiLayerCount; j++)
   {
      for (i = 0; i < rt->layer_count; i++)
         if (!strcmp(rt->layers[i].name, info->enabledApiLayerNames[j]))
            break;
      if (i == rt->layer_count)
      {
         RARCH_ERR("[OpenXR] Loader: the layer %s was not found.\n",
               info->enabledApiLayerNames[j]);
         found_all = false;
      }
   }
   if (!found_all)
      return XR_ERROR_API_LAYER_NOT_PRESENT;
   if (!rt->layer_count)
      return XR_SUCCESS;

   if (!(links = (xrl_link_t*)malloc(rt->layer_count * sizeof(*links))))
      return XR_ERROR_OUT_OF_MEMORY;

   /* Implicit layers in the order they were found, then the explicit
    * ones in the order the environment and then the application name
    * them; the first manifest of a name is the layer. */
   for (i = 0; i < rt->layer_count; i++)
      if (rt->layers[i].implicit)
         selected = xrl_link_select(links, selected, rt, rt->layers[i].name,
               strlen(rt->layers[i].name));
   list = env_list;
   while ((list = xrl_list_next(list, XRL_LIST_SEPARATOR, &len)))
   {
      selected = xrl_link_select(links, selected, rt, list, len);
      list    += len;
   }
   for (j = 0; j < info->enabledApiLayerCount; j++)
      selected = xrl_link_select(links, selected, rt,
            info->enabledApiLayerNames[j],
            strlen(info->enabledApiLayerNames[j]));

   for (i = 0; i < selected; i++)
   {
      XrNegotiateLoaderInfo loader_info;
      XrNegotiateApiLayerRequest request;
      PFN_xrNegotiateLoaderApiLayerInterface negotiate;
      const xrl_layer_t *layer = links[i].layer;
      XrResult res             = XR_SUCCESS;
#if defined(ANDROID)
      bool forwarded           = false;
#endif
      dylib_t lib              = xrl_library_open(layer->library);

      if (!lib)
      {
         const char *error = dylib_error();
         if (!loaded)
            last_error = XR_ERROR_FILE_ACCESS_ERROR;
         RARCH_WARN("[OpenXR] Loader: the layer %s could not be loaded (%s) and is passed over.\n",
               layer->name, error ? error : "no error given");
         continue;
      }
#if defined(ANDROID)
      if (XR_FAILED(res = xrl_forward_init_export(lib, layer->init_loader,
                  &forwarded)))
      {
         dylib_close(lib);
         xrl_links_unload(links, loaded);
         return res;
      }
#endif
      if (!(negotiate = (PFN_xrNegotiateLoaderApiLayerInterface)
               dylib_proc(lib, layer->negotiate)))
      {
         RARCH_ERR("[OpenXR] Loader: the layer %s has no %s and is passed over.\n",
               layer->name, layer->negotiate);
         dylib_close(lib);
         last_error = XR_ERROR_API_LAYER_NOT_PRESENT;
         continue;
      }

      loader_info.structType          = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
      loader_info.structVersion       = XR_LOADER_INFO_STRUCT_VERSION;
      loader_info.structSize          = sizeof(loader_info);
      loader_info.minInterfaceVersion = 1;
      loader_info.maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
      loader_info.minApiVersion       = XR_MAKE_VERSION(1, 0, 0);
      loader_info.maxApiVersion       = XR_MAKE_VERSION(1, 0x3ff, 0xfff);

      request.structType              = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
      request.structVersion           = XR_API_LAYER_INFO_STRUCT_VERSION;
      request.structSize              = sizeof(request);
      request.layerInterfaceVersion   = 0;
      request.layerApiVersion         = 0;
      request.getInstanceProcAddr     = NULL;
      request.createApiLayerInstance  = NULL;

      res = negotiate(&loader_info, layer->name, &request);
      if (     XR_SUCCEEDED(res)
            && (!request.getInstanceProcAddr || !request.createApiLayerInstance))
         res = XR_ERROR_FILE_CONTENTS_INVALID;
#if defined(ANDROID)
      if (XR_SUCCEEDED(res) && !forwarded)
         res = xrl_forward_init_proc(request.getInstanceProcAddr);
#endif
      if (XR_FAILED(res))
      {
         if (!loaded)
            last_error = res;
         RARCH_WARN("[OpenXR] Loader: negotiation with the layer %s failed (%d); it is passed over.\n",
               layer->name, (int)res);
         dylib_close(lib);
         continue;
      }

      RARCH_LOG("[OpenXR] Loader: layer %s, interface version %u, OpenXR %u.%u.\n",
            layer->name, (unsigned)request.layerInterfaceVersion,
            (unsigned)XR_VERSION_MAJOR(request.layerApiVersion),
            (unsigned)XR_VERSION_MINOR(request.layerApiVersion));
      links[loaded].layer    = layer;
      links[loaded].lib      = lib;
      links[loaded].get_proc = request.getInstanceProcAddr;
      links[loaded].create   = request.createApiLayerInstance;
      loaded++;
      last_error             = XR_SUCCESS;
   }

   if (XR_FAILED(last_error) || !loaded)
   {
      xrl_links_unload(links, loaded);
      return last_error;
   }
   *out       = links;
   *out_count = loaded;
   return XR_SUCCESS;
}

/* The bottom of the chain: the runtime's xrCreateInstance, behind a
 * check of what it is given. */
static XRAPI_ATTR XrResult XRAPI_CALL xrl_term_create_instance(
      const XrInstanceCreateInfo *info, XrInstance *instance)
{
   PFN_xrCreateInstance create = NULL;
   const xrl_runtime_t *rt     = (const xrl_runtime_t*)
      retro_atomic_load_acquire_ptr(&xrl_runtime);

   if (     info->type != XR_TYPE_INSTANCE_CREATE_INFO
         || info->createFlags != 0
         || (info->enabledExtensionCount && !info->enabledExtensionNames))
      return XR_ERROR_VALIDATION_FAILURE;
   if (     !memchr(info->applicationInfo.applicationName, '\0',
               XR_MAX_APPLICATION_NAME_SIZE)
         || !memchr(info->applicationInfo.engineName, '\0',
               XR_MAX_ENGINE_NAME_SIZE)
         || !info->applicationInfo.applicationName[0])
      return XR_ERROR_NAME_INVALID;

   rt->get_proc(XR_NULL_HANDLE, "xrCreateInstance",
         (PFN_xrVoidFunction*)&create);
   if (!create)
      return XR_ERROR_RUNTIME_FAILURE;
   return create(info, instance);
}

static XRAPI_ATTR XrResult XRAPI_CALL xrl_term_create_api_layer_instance(
      const XrInstanceCreateInfo *info,
      const struct XrApiLayerCreateInfo *layer_info, XrInstance *instance)
{
   (void)layer_info;
   return xrl_term_create_instance(info, instance);
}

/* What the lowest layer asks for by name: the bottom of the chain for
 * creating an instance, and the runtime's own for everything else. */
static XRAPI_ATTR XrResult XRAPI_CALL xrl_term_get_instance_proc_addr(
      XrInstance instance, const char *name, PFN_xrVoidFunction *function)
{
   const xrl_runtime_t *rt = (const xrl_runtime_t*)
      retro_atomic_load_acquire_ptr(&xrl_runtime);
   if (!strcmp(name, "xrGetInstanceProcAddr"))
      *function = (PFN_xrVoidFunction)xrl_term_get_instance_proc_addr;
   else if (!strcmp(name, "xrCreateInstance"))
      *function = (PFN_xrVoidFunction)xrl_term_create_instance;
   else if (!strcmp(name, "xrCreateApiLayerInstance"))
      *function = (PFN_xrVoidFunction)xrl_term_create_api_layer_instance;
   else
      return rt->get_proc(instance, name, function);
   return XR_SUCCESS;
}

/* ---- the loader's own functions ---- */

static XRAPI_ATTR XrResult XRAPI_CALL xrl_initialize_loader(
      const XrLoaderInitInfoBaseHeaderKHR *info)
{
   XrResult res = XR_SUCCESS;
   if (!retro_atomic_cas_int(&xrl_claim, 0, 1))
   {
      RARCH_ERR("[OpenXR] Loader: xrInitializeLoaderKHR was called while an instance exists.\n");
      return XR_ERROR_INITIALIZATION_FAILED;
   }
   xrl_runtime_unload();
#if defined(ANDROID)
   /* The first Android init structure of the chain. */
   res = XR_ERROR_VALIDATION_FAILURE;
   for (; info; info = (const XrLoaderInitInfoBaseHeaderKHR*)info->next)
   {
      const XrLoaderInitInfoAndroidKHR *android =
         (const XrLoaderInitInfoAndroidKHR*)info;
      if (info->type != XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR)
         continue;
      if (!android->applicationVM || !android->applicationContext)
         break;
      /* The chain it came in is the caller's to free. */
      xrl_android.type               = XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR;
      xrl_android.next               = NULL;
      xrl_android.applicationVM      = android->applicationVM;
      xrl_android.applicationContext = android->applicationContext;
      rjni_set_vm((JavaVM*)xrl_android.applicationVM);
      if (rjni_env())
      {
         retro_atomic_store_release_int(&xrl_initialized, 1);
         res = XR_SUCCESS;
      }
      else
         res = XR_ERROR_INITIALIZATION_FAILED;
      break;
   }
#else
   (void)info;
#endif
   retro_atomic_store_release_int(&xrl_claim, 0);
   return res;
}

/* The extensions an instance can enable: those of the layers every
 * instance gets, then the runtime's. The runtime's version of an
 * extension stands when a layer names it too. */
XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateInstanceExtensionProperties(
      const char *layer_name, uint32_t capacity, uint32_t *count,
      XrExtensionProperties *properties)
{
   uint32_t i;
   uint32_t j;
   uint32_t k;
   uint32_t n;
   XrResult res;
   int pass;
   xrl_runtime_t *rt;
   char value[XRL_PATH_SIZE];
   const char *env_list;

   if (!count)
      return XR_ERROR_VALIDATION_FAILURE;
   /* The extensions of one named layer are not offered. */
   if (layer_name && *layer_name)
      return XR_ERROR_API_LAYER_NOT_PRESENT;

   retro_atomic_fetch_add_int(&xrl_runtime_users, 1);
   retro_atomic_thread_fence_seq_cst();
   if (XR_FAILED(res = xrl_runtime_load(&rt)))
   {
      retro_atomic_fetch_sub_int(&xrl_runtime_users, 1);
      return res;
   }
   env_list = xrl_env("XR_ENABLE_API_LAYERS", value, sizeof(value));

   /* Counted, then written into the caller's array. */
   res = XR_SUCCESS;
   for (pass = 0; pass < 2; pass++)
   {
      n = 0;
      for (i = 0; i < rt->layer_count; i++)
      {
         const xrl_layer_t *layer = &rt->layers[i];
         if (!XRL_LAYER_ENABLED(layer, env_list))
            continue;
         for (j = 0; j < layer->ext_count; j++)
         {
            const XrExtensionProperties *ext =
               &rt->layer_exts[layer->ext_first + j];
            uint32_t version                 = ext->extensionVersion;
            bool seen                        = false;
            /* Once for all the layers that name it, at the newest of
             * their versions. */
            for (k = 0; k < rt->layer_ext_count; k++)
            {
               const xrl_layer_t *other = NULL;
               uint32_t l;
               if (strcmp(rt->layer_exts[k].extensionName,
                        ext->extensionName))
                  continue;
               for (l = 0; l < rt->layer_count; l++)
                  if (     k >= rt->layers[l].ext_first
                        && k <  rt->layers[l].ext_first
                              + rt->layers[l].ext_count)
                     other = &rt->layers[l];
               if (!other || !XRL_LAYER_ENABLED(other, env_list))
                  continue;
               if (k < layer->ext_first + j)
                  seen = true;
               if (rt->layer_exts[k].extensionVersion > version)
                  version = rt->layer_exts[k].extensionVersion;
            }
            if (seen)
               continue;
            if (pass)
            {
               for (k = 0; k < rt->ext_count; k++)
                  if (!strcmp(rt->exts[k].extensionName, ext->extensionName))
                     version = rt->exts[k].extensionVersion;
               strlcpy(properties[n].extensionName, ext->extensionName,
                     sizeof(properties[n].extensionName));
               properties[n].extensionVersion = version;
            }
            n++;
         }
      }
      for (i = 0; i < rt->ext_count; i++)
      {
         bool in_layer = false;
         for (j = 0; j < rt->layer_count && !in_layer; j++)
            if (XRL_LAYER_ENABLED(&rt->layers[j], env_list))
               in_layer = xrl_exts_have(
                     rt->layer_exts + rt->layers[j].ext_first,
                     rt->layers[j].ext_count, rt->exts[i].extensionName);
         if (in_layer)
            continue;
         if (pass)
         {
            strlcpy(properties[n].extensionName, rt->exts[i].extensionName,
                  sizeof(properties[n].extensionName));
            properties[n].extensionVersion = rt->exts[i].extensionVersion;
         }
         n++;
      }

      if (pass)
         break;
      *count = n;
      if (!capacity)
         break;
      if (!properties)
         res = XR_ERROR_VALIDATION_FAILURE;
      else if (capacity < n)
         res = XR_ERROR_SIZE_INSUFFICIENT;
      else
         for (i = 0; i < n; i++)
            if (properties[i].type != XR_TYPE_EXTENSION_PROPERTIES)
               res = XR_ERROR_VALIDATION_FAILURE;
      if (XR_FAILED(res))
         break;
   }

   retro_atomic_fetch_sub_int(&xrl_runtime_users, 1);
   return res;
}

XRAPI_ATTR XrResult XRAPI_CALL xrCreateInstance(
      const XrInstanceCreateInfo *info, XrInstance *instance)
{
   uint32_t i;
   uint32_t j;
   XrResult res;
   xrl_runtime_t *rt;
   xrl_link_t *links                 = NULL;
   uint32_t link_count               = 0;
   XrInstance handle                 = XR_NULL_HANDLE;
   PFN_xrGetInstanceProcAddr top     = xrl_term_get_instance_proc_addr;

   if (!info || !instance)
      return XR_ERROR_VALIDATION_FAILURE;
   /* An application written for a later OpenXR than this loader. */
   if (     XR_VERSION_MAJOR(info->applicationInfo.apiVersion)
          > XR_VERSION_MAJOR(XR_CURRENT_API_VERSION)
         || (  XR_VERSION_MAJOR(info->applicationInfo.apiVersion)
            == XR_VERSION_MAJOR(XR_CURRENT_API_VERSION)
            && XR_VERSION_MINOR(info->applicationInfo.apiVersion)
             > XR_VERSION_MINOR(XR_CURRENT_API_VERSION)))
      return XR_ERROR_API_VERSION_UNSUPPORTED;

   /* The loader has one instance: an application may use functions of
    * a later OpenXR through xrGetInstanceProcAddr, whose handles the
    * loader could not tell apart. */
   if (!retro_atomic_cas_int(&xrl_claim, 0, 1))
      return XR_ERROR_LIMIT_REACHED;

   if (XR_SUCCEEDED(res = xrl_runtime_load(&rt)))
      res = xrl_links_load(rt, info, &links, &link_count);

   /* Every extension asked for is the runtime's or a loaded layer's. */
   for (i = 0; XR_SUCCEEDED(res) && i < info->enabledExtensionCount; i++)
   {
      const char *name = info->enabledExtensionNames[i];
      bool found       = xrl_exts_have(rt->exts, rt->ext_count, name);
      for (j = 0; j < link_count && !found; j++)
         found = xrl_exts_have(rt->layer_exts + links[j].layer->ext_first,
               links[j].layer->ext_count, name);
      if (!found)
      {
         RARCH_ERR("[OpenXR] Loader: nothing supports the extension %s.\n",
               name);
         res = XR_ERROR_EXTENSION_NOT_PRESENT;
      }
   }

   if (XR_SUCCEEDED(res))
   {
      if (link_count)
      {
         /* Each layer is told the one below it, the lowest the bottom
          * of the chain, and the top one creates the instance. */
         XrApiLayerCreateInfo create_info;
         PFN_xrCreateApiLayerInstance create =
            xrl_term_create_api_layer_instance;
         XrApiLayerNextInfo *next            = NULL;
         for (i = link_count; i-- > 0;)
         {
            xrl_link_t *link                      = &links[i];
            link->next.structType                 =
               XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
            link->next.structVersion              =
               XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
            link->next.structSize                 = sizeof(link->next);
            strlcpy(link->next.layerName, link->layer->name,
                  sizeof(link->next.layerName));
            link->next.nextGetInstanceProcAddr    = top;
            link->next.nextCreateApiLayerInstance = create;
            link->next.next                       = next;
            next                                  = &link->next;
            top                                   = link->get_proc;
            create                                = link->create;
         }
         create_info.structType                 =
            XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
         create_info.structVersion              =
            XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
         create_info.structSize                 = sizeof(create_info);
         create_info.loaderInstance             = NULL;
         create_info.settings_file_location[0]  = '\0';
         create_info.nextInfo                   = next;
         res = create(info, &create_info, &handle);
      }
      else
         res = xrl_term_create_instance(info, &handle);
   }

   if (XR_FAILED(res))
   {
      RARCH_ERR("[OpenXR] Loader: xrCreateInstance failed (%d).\n", (int)res);
      xrl_links_unload(links, link_count);
      xrl_runtime_unload();
      retro_atomic_store_release_int(&xrl_claim, 0);
      return res;
   }

   xrl_instance.handle     = handle;
   xrl_instance.top        = top;
   xrl_instance.links      = links;
   xrl_instance.link_count = link_count;
   retro_atomic_store_release_ptr(&xrl_active, &xrl_instance);
   RARCH_LOG("[OpenXR] Loader: instance created through %u layers.\n",
         (unsigned)link_count);
   *instance = handle;
   return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyInstance(XrInstance instance)
{
   PFN_xrVoidFunction destroy = NULL;
   xrl_instance_t *active     = (xrl_instance_t*)
      retro_atomic_load_acquire_ptr(&xrl_active);

   if (instance == XR_NULL_HANDLE || !active)
      return XR_ERROR_HANDLE_INVALID;

   /* Through the top of the chain. */
   if (     XR_FAILED(active->top(active->handle, "xrDestroyInstance",
               &destroy))
         || !destroy
         || XR_FAILED(((PFN_xrDestroyInstance)destroy)(instance)))
      RARCH_ERR("[OpenXR] Loader: the instance was not destroyed cleanly.\n");

   /* The instance goes, then its layers and the runtime, and with
    * the claim given back another can be created. */
   retro_atomic_store_release_ptr(&xrl_active, NULL);
   xrl_links_unload(active->links, active->link_count);
   active->links      = NULL;
   active->link_count = 0;
   xrl_runtime_unload();
   retro_atomic_store_release_int(&xrl_claim, 0);
   return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance instance,
      const char *name, PFN_xrVoidFunction *function)
{
   xrl_instance_t *active = NULL;

   if (!function || !name)
      return XR_ERROR_VALIDATION_FAILURE;
   *function = NULL;

   /* An instance handle is the active instance's. */
   if (instance != XR_NULL_HANDLE)
   {
      active = (xrl_instance_t*)retro_atomic_load_acquire_ptr(&xrl_active);
      if (!active || active->handle != instance)
         return XR_ERROR_HANDLE_INVALID;
   }

   /* The functions there are before an instance. */
   if (!strcmp(name, XRL_INIT_LOADER))
      *function = (PFN_xrVoidFunction)xrl_initialize_loader;
   else if (!strcmp(name, "xrEnumerateInstanceExtensionProperties"))
      *function = (PFN_xrVoidFunction)xrEnumerateInstanceExtensionProperties;
   else if (!strcmp(name, "xrCreateInstance"))
      *function = (PFN_xrVoidFunction)xrCreateInstance;
   else if (!active)
      return XR_ERROR_HANDLE_INVALID;
   /* The loader's own, with an instance. */
   else if (!strcmp(name, "xrGetInstanceProcAddr"))
      *function = (PFN_xrVoidFunction)xrGetInstanceProcAddr;
   else if (!strcmp(name, "xrDestroyInstance"))
      *function = (PFN_xrVoidFunction)xrDestroyInstance;
   /* Everything else is the top layer's or the runtime's. */
   else
      return active->top(active->handle, name, function);
   return XR_SUCCESS;
}
