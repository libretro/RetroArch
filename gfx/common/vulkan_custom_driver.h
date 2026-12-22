/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
#ifndef VULKAN_CUSTOM_DRIVER_H
#define VULKAN_CUSTOM_DRIVER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
#include <dynamic/dylib.h>
#endif

RETRO_BEGIN_DECLS

#define VULKAN_CUSTOM_DRIVER_VENDOR      "Mesa"
#define VULKAN_CUSTOM_DRIVER_META_MAX    4096
#define VULKAN_CUSTOM_DRIVER_SO_MAX      (64L * 1024 * 1024)
#define VULKAN_CUSTOM_DRIVER_ELF_HEAD    20
#define VULKAN_CUSTOM_DRIVER_LIBRARY_MAX 64
#define VULKAN_CUSTOM_DRIVER_TEXT_MAX    128

struct vulkan_custom_driver_meta
{
   char library_name[VULKAN_CUSTOM_DRIVER_LIBRARY_MAX];
   char vendor[VULKAN_CUSTOM_DRIVER_TEXT_MAX];
   char name[VULKAN_CUSTOM_DRIVER_TEXT_MAX];    /* optional */
   char version[VULKAN_CUSTOM_DRIVER_TEXT_MAX]; /* driverVersion, optional */
   bool mesa;                                   /* vendor is Mesa, any case */
};

/* Package checks. Each returns NULL when the package passes, else the
 * reason, for the log. */
const char *vulkan_custom_driver_parse_meta(const char *buf, size_t len,
      int api_level, struct vulkan_custom_driver_meta *meta);
/* Zero-initialize before visiting the package. library_name borrows the
 * parsed manifest's name through the synchronous archive walk. */
struct vulkan_custom_driver_members
{
   const char *library_name;
   unsigned so_count;
   unsigned library_matches;
   bool has_meta;
   bool has_library;
};

void vulkan_custom_driver_visit_member(const char *name, void *ctx);
const char *vulkan_custom_driver_check_members(
      const struct vulkan_custom_driver_members *members);
const char *vulkan_custom_driver_check_elf(const unsigned char *head,
      size_t len, int64_t size);

/* Desktop: an ICD manifest, the loader's .json for one driver. */
struct vulkan_custom_driver_icd
{
   char library_path[PATH_MAX_LENGTH];             /* as the .json has it */
   char api_version[VULKAN_CUSTOM_DRIVER_TEXT_MAX];
};

/* Desktop: checks an ICD manifest, at most 4 KiB. NULL when it passes,
 * else the reason, for the log. */
const char *vulkan_custom_driver_parse_icd(const char *buf, size_t len,
      struct vulkan_custom_driver_icd *icd);
/* Desktop: the library to open for library_path, from the manifest at
 * json_path: a relative path is the manifest's directory's. NULL when it
 * passes, else the reason; a bare file name means the system's library. */
const char *vulkan_custom_driver_icd_library(const char *json_path,
      const char *library_path, char *out, size_t size);
/* Desktop menu: where a .json came from, short enough for one line. Its
 * install prefix when it sits in share/vulkan/icd.d, else its directory;
 * the last two components after "...", or all of it when shorter. */
size_t vulkan_custom_driver_icd_folder(const char *json_path,
      char *out, size_t size);

/* dlerror() text for a notification: no "dlopen failed: " prefix, no
 * requesting library, cut with "..." to fit len. Kept whole when that
 * leaves nothing. */
void vulkan_custom_driver_trim_dlerror(char *s, size_t len, const char *err);

/* A new zip or .json version gets a new key. On Android it names the
 * extraction dir, as "%08x". */
uint32_t vulkan_custom_driver_key(const char *path,
      int64_t size, int64_t mtime);

/* What the hook saw when the loader opened its HAL */
enum vulkan_custom_driver_hook
{
   VULKAN_CUSTOM_DRIVER_HOOK_NOT_CALLED = 0,
   VULKAN_CUSTOM_DRIVER_HOOK_LOADED,  /* dlopen()ed; the loader may still refuse it */
   VULKAN_CUSTOM_DRIVER_HOOK_FAILED   /* it did not load; the stock HAL did */
};

#define VULKAN_CUSTOM_DRIVER_SLOTS       4
#define VULKAN_CUSTOM_DRIVER_PATHS       8
#define VULKAN_CUSTOM_DRIVER_STATE_MAX   8192
#define VULKAN_CUSTOM_DRIVER_DETAIL_MAX  96

enum vulkan_custom_driver_msg
{
   VULKAN_CUSTOM_DRIVER_MSG_NONE = 0,
   VULKAN_CUSTOM_DRIVER_MSG_FAILED,
   VULKAN_CUSTOM_DRIVER_MSG_CRASHED,
   VULKAN_CUSTOM_DRIVER_MSG_INVALID,       /* detail: the package check's reason */
   VULKAN_CUSTOM_DRIVER_MSG_UNSUPPORTED,
   VULKAN_CUSTOM_DRIVER_MSG_RESTART,
   VULKAN_CUSTOM_DRIVER_MSG_UNTRUSTED,
   VULKAN_CUSTOM_DRIVER_MSG_XR_UNSUPPORTED,  /* desktop FAILED: the headset runtime */
   VULKAN_CUSTOM_DRIVER_MSG_MISSING_FEATURES, /* desktop FAILED: extensions, interface */
   VULKAN_CUSTOM_DRIVER_MSG_QUARANTINED,      /* macOS INVALID: the library is quarantined */
   VULKAN_CUSTOM_DRIVER_MSG_NOT_LOADED,    /* detail: the trimmed dlerror() */
   VULKAN_CUSTOM_DRIVER_MSG_NO_GPU,
   VULKAN_CUSTOM_DRIVER_MSG_NO_GPU_ADRENO,
   VULKAN_CUSTOM_DRIVER_MSG_NO_GPU_MALI,
   VULKAN_CUSTOM_DRIVER_MSG_LOADER,        /* the hook was not called */
   VULKAN_CUSTOM_DRIVER_MSG_NO_START       /* detail: the VkResult's name */
};

/* After vkEnumeratePhysicalDevices on a custom driver: NONE when the
 * hook loaded it and it sees a GPU, else why not. The hook's state comes
 * first: an uncalled hook with no GPU is LOADER. */
enum vulkan_custom_driver_msg vulkan_custom_driver_verdict(
      enum vulkan_custom_driver_hook hook, uint32_t gpus);
/* The VK_ERROR_... name of a VkResult, or "VkResult <n>". */
void vulkan_custom_driver_result_text(char *s, size_t len, int result);
/* NO_GPU, with the GPU named when only one of /dev/kgsl-3d0 (kgsl) and
 * /dev/mali0 (mali) exists. */
enum vulkan_custom_driver_msg vulkan_custom_driver_no_gpu(bool kgsl,
      bool mali);

/* Crash state: one "<core>\t<zip or .json path>\n" line per driver that
 * took the process down in init with that core; the menu's core is "".
 * The crash marker is one such line. A NULL core is the menu's. */
bool vulkan_custom_driver_crash_find(const char *state, size_t len,
      const char *path, const char *core);
/* Returns the new length. The oldest lines go when cap is reached. */
size_t vulkan_custom_driver_crash_add(char *state, size_t len, size_t cap,
      const char *path, const char *core);
/* Drops path's lines for every core. Returns the new length. */
size_t vulkan_custom_driver_crash_clear(char *state, size_t len,
      const char *path);

/* Trust list: one "<key>\t<zip path>\n" line per driver version picked
 * in the menu, the key as "%08x". add returns the new length; the oldest
 * lines go when cap is reached. */
bool vulkan_custom_driver_trust_find(const char *trust, size_t len,
      const char *path, uint32_t key);
size_t vulkan_custom_driver_trust_add(char *trust, size_t len, size_t cap,
      const char *path, uint32_t key);

/* Loads the driver at path, on Android into the extraction dir named by
 * key. Returns its handle with *meta filled in, or NULL with *msg set to
 * VULKAN_CUSTOM_DRIVER_MSG_INVALID (bad package), _QUARANTINED (macOS:
 * off until picked again, as INVALID) or _FAILED, and *reason to why, or
 * NULL. */
typedef void *(*vulkan_custom_driver_load_t)(void *data, const char *path,
      uint32_t key, struct vulkan_custom_driver_meta *meta,
      enum vulkan_custom_driver_msg *msg, const char **reason);

struct vulkan_custom_driver_request
{
   int64_t size;      /* of the zip or .json; < 0 when it is missing */
   int64_t mtime;
   const char *path;  /* the setting; empty: the system driver */
   const char *core;  /* the running core; "" or NULL: the menu */
   bool supported;    /* vulkan_custom_driver_supported() */
   bool safe_mode;    /* started with the system driver forced */
   bool trusted;      /* this version was picked in the menu */
};

struct vulkan_custom_driver_slot
{
   void *handle;      /* NULL: free */
   uint32_t key;
   struct vulkan_custom_driver_meta meta;
};

struct vulkan_custom_driver_path
{
   unsigned shown;    /* 1 << msg for each message shown */
   bool failed;       /* failed to start: the system driver all session */
   bool invalid;      /* bad package: the system driver until picked again */
   enum vulkan_custom_driver_msg why; /* it did not load this session, or NONE */
   char detail[VULKAN_CUSTOM_DRIVER_DETAIL_MAX]; /* of why */
   char path[PATH_MAX_LENGTH];
};

typedef struct vulkan_custom_driver_session
{
   vulkan_custom_driver_load_t load;
   void *load_data;
   struct vulkan_custom_driver_path *current;
   size_t state_len;
   struct vulkan_custom_driver_slot slots[VULKAN_CUSTOM_DRIVER_SLOTS];
   unsigned path_count;
   bool pending;      /* a custom driver opened and not started yet */
   bool full;         /* the path opened last found the table or slots full */
   bool full_shown;   /* RESTART shown for a path past a full table */
   bool kept;         /* this init took a kept instance */
   bool restart_shown; /* RESTART shown for a system init on a custom library */
   enum vulkan_custom_driver_msg reason; /* this init's, for session_failed() */
   int result;        /* this init's last VkResult while it starts */
   char detail[VULKAN_CUSTOM_DRIVER_DETAIL_MAX]; /* reason's */
   struct vulkan_custom_driver_path paths[VULKAN_CUSTOM_DRIVER_PATHS];
   char state[VULKAN_CUSTOM_DRIVER_STATE_MAX];
} vulkan_custom_driver_session_t;

/* Starts a session from the crash state file and the crash marker the
 * last process left (either may be empty). state may be s->state, read
 * there in place. Returns true when the marker named a driver: it is now
 * off for its core and the state must be saved. */
bool vulkan_custom_driver_session_init(vulkan_custom_driver_session_t *s,
      vulkan_custom_driver_load_t load, void *load_data,
      const char *state, size_t state_len,
      const char *marker, size_t marker_len);
/* Picks the loader for one Vulkan context init: a custom one, with *meta
 * set, or NULL for the system one. *msg is the message to show, once per
 * path per session. */
void *vulkan_custom_driver_session_open(vulkan_custom_driver_session_t *s,
      const struct vulkan_custom_driver_request *req,
      const struct vulkan_custom_driver_meta **meta,
      enum vulkan_custom_driver_msg *msg);
/* The custom driver opened last failed to start: the system one is used
 * for its path all session. Returns the message to show. */
enum vulkan_custom_driver_msg vulkan_custom_driver_session_failed(
      vulkan_custom_driver_session_t *s);
/* Why the custom driver this init opened is failing: session_failed()
 * returns it in place of FAILED. The first one stands; open() clears it. */
void vulkan_custom_driver_session_reason(vulkan_custom_driver_session_t *s,
      enum vulkan_custom_driver_msg msg, const char *detail);
/* The VkResult of each start step of the driver this init opened; the
 * last one counts. With no reason set, a failed one makes
 * session_failed() return NO_START. */
void vulkan_custom_driver_session_result(vulkan_custom_driver_session_t *s,
      int result);
/* The driver opened last is up, or no longer starting. Returns true when
 * the crash marker is to be deleted. */
bool vulkan_custom_driver_session_started(vulkan_custom_driver_session_t *s);
/* An init took a kept instance and skipped open: the driver opened last
 * is not this init's to drop. */
void vulkan_custom_driver_session_kept(vulkan_custom_driver_session_t *s);
/* True while the custom driver this init opened has not started. */
bool vulkan_custom_driver_session_current(
      const vulkan_custom_driver_session_t *s);
/* Why path did not load this session, with *detail set: INVALID, FAILED
 * or the reason failed() returned. NONE when it loaded or was not tried. */
enum vulkan_custom_driver_msg vulkan_custom_driver_session_why(
      const vulkan_custom_driver_session_t *s, const char *path,
      const char **detail);
/* The user picked path again: its crash state goes for every core, and a
 * bad package loses its reason and is tried again. Returns RESTART when
 * path failed to start this session, as it may still be mapped, or has no
 * room in the table. */
enum vulkan_custom_driver_msg vulkan_custom_driver_session_picked(
      vulkan_custom_driver_session_t *s, const char *path);

/* Desktop: the module a new device's vkQueueSubmit is in. */
enum vulkan_custom_driver_module
{
   VULKAN_CUSTOM_DRIVER_MODULE_UNKNOWN = 0, /* a layer in front, or none */
   VULKAN_CUSTOM_DRIVER_MODULE_SYSTEM,      /* a driver not opened as custom */
   VULKAN_CUSTOM_DRIVER_MODULE_CURRENT,     /* the custom driver this init opened */
   VULKAN_CUSTOM_DRIVER_MODULE_OTHER        /* a custom driver still mapped */
};

/* Desktop: the custom driver opened last failed and its library is
 * closed: its slot is free again. False when no slot holds handle. */
bool vulkan_custom_driver_session_drop(vulkan_custom_driver_session_t *s,
      const void *handle);
/* Desktop: judges a new device by module. False when the custom driver
 * this init opened did not take effect: the init fails over to the
 * system driver. *msg is RESTART, once a session, when a system init runs
 * on a custom driver's library. A kept device is not judged. */
bool vulkan_custom_driver_session_device(vulkan_custom_driver_session_t *s,
      enum vulkan_custom_driver_module module,
      enum vulkan_custom_driver_msg *msg);

#define VULKAN_CUSTOM_DRIVER_EXT_NAME_MAX 256 /* VK_MAX_EXTENSION_NAME_SIZE */
#define VULKAN_CUSTOM_DRIVER_LOADER_EXTS  4

/* Desktop: an instance whose only driver is the custom one has that
 * driver's instance extensions and the loader's own. names holds count
 * extension names in records of stride bytes (a VkExtensionProperties
 * array); the loader's names not among them are appended, zero-filled,
 * up to cap records. Returns the new count. */
size_t vulkan_custom_driver_loader_exts(char *names, size_t stride,
      size_t count, size_t cap);

/* Overwrites the start of an ELF64 file's DT_SONAME with patch, up to the
 * shorter of the two. False, with elf untouched, when elf is not a
 * little-endian ELF64 with a DT_SONAME inside len. */
bool vulkan_custom_driver_patch_soname(uint8_t *elf, size_t len,
      const char *patch);

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
#define VULKAN_CUSTOM_DRIVER_WHY_MAX     192 /* the gist of why it did not load */

/* Glue: vulkan_custom_driver_glue.c with vulkan_custom_driver_android.c,
 * or _desktop.c on Linux, Windows and macOS. Context init and surface
 * creation call open, kept, answered and result (Android), failed,
 * started and current; the menu and the frontend call the rest. */
/* Desktop: returns the ICD library, after the loader's global symbols
 * load; macOS: through open_no_loader(), before any Vulkan library. */
dylib_t vulkan_custom_driver_open(void);                /* NULL: the system driver */
/* Desktop: closes the ICD library, so instance and device are destroyed first. */
void    vulkan_custom_driver_failed(void);              /* current custom driver failed */
void    vulkan_custom_driver_started(void);             /* first surface up */
void    vulkan_custom_driver_kept(void);                /* a kept instance is used, open skipped */
bool    vulkan_custom_driver_current(void);             /* this init opened a custom driver, not started yet */
bool    vulkan_custom_driver_answered(uint32_t gpus);   /* after vkEnumeratePhysicalDevices; false: failed() says why */
void    vulkan_custom_driver_result(int result);        /* a VkResult of this init's start, for failed() */
/* Desktop: valid only during Vulkan init. */
bool    vulkan_custom_driver_supported(void);           /* API >= 28; desktop: the loader loads drivers directly; macOS: open_no_loader()'s answer */
bool    vulkan_custom_driver_crashed(const char *path); /* off for the running core after a crash */
bool    vulkan_custom_driver_why(const char *path, char *s, size_t len); /* why path did not load this session; s NULL: only ask */
void    vulkan_custom_driver_picked(const char *path);  /* trusts path; clears its crash state and INVALID mark */
void    vulkan_custom_driver_set_safe_mode(bool safe_mode); /* true: system driver until the process ends */
bool    vulkan_custom_driver_safe_mode(void);           /* Safe start: system driver for this process */
#ifndef ANDROID
/* Desktop: device creation passes the new device's vkQueueSubmit. False
 * when the custom driver this init opened did not take effect. */
bool    vulkan_custom_driver_device(function_t queue_submit);
/* Desktop: why this init's custom driver is failing; failed() shows it
 * in place of FAILED. */
void    vulkan_custom_driver_reason(enum vulkan_custom_driver_msg msg);
#ifdef __APPLE__
/* macOS: open() before any Vulkan library, the driver to run in
 * MoltenVK's place, loader or not. supported is supported()'s answer:
 * false refuses the driver as unsupported. */
dylib_t vulkan_custom_driver_open_no_loader(bool supported);
#endif
#endif
/* Between the glue files. vulkan_custom_driver_glue.c holds the state
 * both platforms share; its crash state and marker are in
 * <dir>/vulkan_drivers/. */
struct vulkan_custom_driver_glue
{
   vulkan_custom_driver_session_t session;
   char base[PATH_MAX_LENGTH];   /* <dir>/vulkan_drivers/ */
   char marker[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   const char *core;             /* of the open() in progress */
   bool ready;
   bool safe_mode;
   bool safe_mode_msg;
};
struct vulkan_custom_driver_glue *vulkan_custom_driver_glue_get_ptr(void);
void vulkan_custom_driver_glue_msg(enum vulkan_custom_driver_msg msg,
      const char *detail);
/* A whole small file, NUL-terminated; NULL with *len 0 when missing. */
char *vulkan_custom_driver_glue_read(const char *path, int64_t *len);
/* Up to cap bytes of a file straight into buf, not NUL-terminated: the
 * count read, 0 when missing, -1 when there but not readable. */
int64_t vulkan_custom_driver_glue_read_into(const char *path, char *buf,
      size_t cap);
/* The crash marker: written before driver code runs, deleted once it is
 * up or failed. */
void vulkan_custom_driver_glue_mark(const char *path, const char *core);
/* open() without the platform's log lines. NULL: the system driver.
 * *req is set unless the platform's dir is not known yet or, on
 * desktop, no driver path is set and none was before. */
void *vulkan_custom_driver_glue_open(struct vulkan_custom_driver_request *req,
      const struct vulkan_custom_driver_meta **meta,
      enum vulkan_custom_driver_msg *msg);
/* failed() without closing a library. True when a custom driver was
 * the current one. */
bool vulkan_custom_driver_glue_failed(void);
/* Each platform's glue: the dir vulkan_drivers/ goes in (false while it
 * is not known), its part of init once base is set, its
 * vulkan_custom_driver_load_t, whether the driver at path may load, and
 * its part of vulkan_custom_driver_picked(). */
bool vulkan_custom_driver_platform_dir(char *s, size_t len);
void vulkan_custom_driver_platform_init(void);
void *vulkan_custom_driver_platform_load(void *data, const char *path,
      uint32_t key, struct vulkan_custom_driver_meta *meta,
      enum vulkan_custom_driver_msg *msg, const char **reason);
bool vulkan_custom_driver_platform_trusted(const char *path, int64_t size,
      int64_t mtime);
void vulkan_custom_driver_platform_picked(const char *path);
/* vulkan_custom_driver_linker.c: a private copy of the system Vulkan
 * loader whose HAL is driver_dir/driver_name. hook_dir holds
 * libvulkan_driver_hook.so; below API 29 the copy is written to tmp_dir.
 * Directories end in a slash. NULL, with *reason set, on failure. */
void *vulkan_custom_driver_linker_open(const char *hook_dir,
      const char *driver_dir, const char *driver_name, const char *tmp_dir,
      int flags, const char **reason);
/* The hook state of a loader from linker_open(); when FAILED, *error is
 * the dlerror() text. Read it on the thread that called the loader,
 * after vkCreateInstance. */
enum vulkan_custom_driver_hook vulkan_custom_driver_linker_hook(
      const void *loader, const char **error);
#endif

RETRO_END_DECLS

#endif
