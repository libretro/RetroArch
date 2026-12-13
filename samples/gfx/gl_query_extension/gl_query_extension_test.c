/* gl_query_extension() against stubbed extension lists, both the
 * compatibility-profile GL_EXTENSIONS string and the core-profile
 * glGetStringi() list. It used to match with strstr(), so a longer
 * extension answered for a shorter name it contains (EXT_sRGB for
 * GL_EXT_sRGB_write_control). Links the real gl_capabilities.c. */

#include <stdio.h>
#include <stddef.h>

#include <boolean.h>
#include <gfx/gl_capabilities.h>

#define TEST_GL_VERSION        0x1F02
#define TEST_GL_EXTENSIONS     0x1F03
#define TEST_GL_NUM_EXTENSIONS 0x821D

static const char *test_ext_string = NULL;
static const char *const *test_ext_list = NULL;
static int test_ext_count = 0;
static int test_failures  = 0;

/* What gl_capabilities.c links against, from libGL and rglgen */
const unsigned char *glGetString(unsigned name)
{
   if (name == TEST_GL_VERSION)
      return (const unsigned char*)"2.1";
   if (name == TEST_GL_EXTENSIONS)
      return (const unsigned char*)test_ext_string;
   return NULL;
}

void glGetIntegerv(unsigned name, int *data)
{
   *data = (name == TEST_GL_NUM_EXTENSIONS) ? test_ext_count : 0;
}

unsigned glGetError(void) { return 0; }

static const unsigned char *test_get_stringi(unsigned name, unsigned i)
{
   if (name != TEST_GL_EXTENSIONS || (int)i >= test_ext_count)
      return NULL;
   return (const unsigned char*)test_ext_list[i];
}

const unsigned char *(*__rglgen_glGetStringi)(unsigned, unsigned)
   = test_get_stringi;
void *__rglgen_glBindVertexArray   = NULL;
void *__rglgen_glClientWaitSync    = NULL;
void *__rglgen_glDeleteSync        = NULL;
void *__rglgen_glDeleteVertexArrays= NULL;
void *__rglgen_glFenceSync         = NULL;
void *__rglgen_glGenVertexArrays   = NULL;
void *__rglgen_glGetProgramivARB   = NULL;

static void test_expect(const char *what, const char *ext, bool want)
{
   bool got = gl_query_extension(ext);
   if (got != want)
   {
      printf("[FAIL] %s: \"%s\" gave %d, want %d\n", what, ext, got, want);
      test_failures++;
   }
}

static const char *const test_core_list[] = {
   "GL_EXT_sRGB_write_control",
   "GL_EXT_texture_sRGB_decode",
   "GL_EXT_texture_compression_s3tc_srgb",
   "GL_ARB_sync",
   "GL_ARB_framebuffer_object"
};

int main(void)
{
   /* Compatibility profile: one space-separated string */
   gl_query_core_context_set(false);
   test_ext_string = "GL_EXT_sRGB_write_control GL_EXT_texture_sRGB_decode "
      "GL_EXT_texture_compression_s3tc_srgb GL_ARB_sync GL_ARB_framebuffer_object";
   test_expect("compat", "EXT_sRGB",                     false);
   test_expect("compat", "EXT_texture_sRGB",             false);
   test_expect("compat", "EXT_texture_compression_s3tc", false);
   test_expect("compat", "ARB_sync",                     true);
   test_expect("compat", "GL_ARB_sync",                  true);
   test_expect("compat", "ARB_framebuffer_object",       true);
   test_expect("compat", "EXT_sRGB_write_control",       true);
   test_expect("compat", "sync",                         false);
   test_expect("compat", "",                             false);
   if (gl_check_capability(GL_CAPS_TEX_BC1))
   {
      printf("[FAIL] compat: BC1 from the s3tc_srgb variant alone\n");
      test_failures++;
   }

   /* Last token, no trailing space; and a prefix of the last token */
   test_ext_string = "GL_ARB_sync GL_EXT_texture_compression_dxt1";
   test_expect("compat tail", "EXT_texture_compression_dxt1", true);
   test_expect("compat tail", "EXT_texture_compression_dxt",  false);
   if (     !gl_check_capability(GL_CAPS_TEX_BC1)
         ||  gl_check_capability(GL_CAPS_TEX_BC2)
         ||  gl_check_capability(GL_CAPS_TEX_BC3))
   {
      printf("[FAIL] compat: dxt1 must give BC1 only\n");
      test_failures++;
   }

   test_ext_string = NULL;
   test_expect("compat none", "ARB_sync", false);

   /* Core profile: glGetStringi */
   gl_query_core_context_set(true);
   test_ext_list  = test_core_list;
   test_ext_count = (int)(sizeof(test_core_list) / sizeof(test_core_list[0]));
   test_expect("core", "EXT_sRGB",                     false);
   test_expect("core", "EXT_texture_sRGB",             false);
   test_expect("core", "EXT_texture_compression_s3tc", false);
   test_expect("core", "ARB_sync",                     true);
   test_expect("core", "GL_ARB_framebuffer_object",    true);

   if (test_failures)
   {
      printf("%d failure(s)\n", test_failures);
      return 1;
   }
   printf("[pass] gl_query_extension\n");
   return 0;
}
