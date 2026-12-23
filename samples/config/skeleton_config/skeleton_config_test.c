/* The first start without a retroarch.cfg makes one from the global
 * config (/etc/retroarch.cfg), which a distribution's RetroArch package
 * installs with its own folders. An AppImage must not take those over:
 * APPDIR names its folder. A RetroArch that an AppImage only starts
 * inherits APPDIR, but is not inside of it and still uses the file. */
#include "../../../configuration.c"
#include "../../../gfx/video_views.c"
#include "../../../libretro-common/compat/compat_strl.c"

#include <stdio.h>

struct defaults g_defaults;
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }

static const char   *app_path;
static config_file_t skeleton, empty;

size_t fill_pathname_application_path(char *s, size_t len)
{ return strlcpy(s, app_path, len); }
bool fill_pathname_application_data(char *s, size_t len)
{ return strlcpy(s, "/home/user/.config/retroarch", len) > 0; }
size_t fill_pathname_join(char *out, const char *dir, const char *path, size_t size)
{ return (size_t)snprintf(out, size, "%s/%s", dir, path); }
size_t fill_pathname_basedir(char *s, const char *in_path, size_t len)
{ return strlcpy(s, in_path, len); }
bool path_mkdir(const char *dir) { (void)dir; return true; }
bool path_set(enum rarch_path_type type, const char *path)
{ (void)type; (void)path; return true; }

/* Only the global config exists */
config_file_t *config_file_new_from_path_to_string(const char *path)
{ return strcmp(path, "/etc/retroarch.cfg") ? NULL : &skeleton; }
config_file_t *config_file_new_alloc(void) { return &empty; }
void config_file_free(config_file_t *conf) { (void)conf; }
bool config_file_write(config_file_t *conf, const char *path, bool val)
{ (void)conf; (void)path; (void)val; return true; }
void config_set_string(config_file_t *conf, const char *entry, const char *val)
{ (void)conf; (void)entry; (void)val; }

static int fails;

static void expect(const char *what, const char *appdir, const char *binary, bool global)
{
   bool used;
   if (appdir)
      setenv("APPDIR", appdir, 1);
   else
      unsetenv("APPDIR");
   app_path = binary;
   used     = open_default_config_file() == &skeleton;
   if (used != global)
      fails++;
   printf("%s: %s\n", used == global ? "ok" : "FAIL", what);
}

int main(void)
{
   /* APPDIR has to exist: /usr and /usr/bin stand for its folder */
   expect("installed, uses the global config",     NULL,       "/usr/bin/retroarch", true);
   expect("empty APPDIR, uses the global config",  "",         "/usr/bin/retroarch", true);
   expect("AppImage, does not",                    "/usr",     "/usr/bin/retroarch", false);
   expect("AppImage, APPDIR ends with a slash",    "/usr/",    "/usr/bin/retroarch", false);
   expect("started by another AppImage, uses it",  "/usr/bin", "/opt/ra/retroarch",  true);
   expect("folder that only starts the same",      "/usr",     "/usr2/retroarch",    true);
   expect("APPDIR that is gone, uses it",          "/gone",    "/gone2/retroarch",   true);
   return fails ? 1 : 0;
}
