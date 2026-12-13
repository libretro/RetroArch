/* string_has_token(): a whole token of a delimited list, as GL, EGL,
 * GLX and WGL extension strings are checked. A bare strstr() let a
 * longer extension answer for a shorter name it starts with
 * (EGL_EXT_device_drm for EGL_EXT_device_drm_render_node). */

#include <stdio.h>

#include <boolean.h>
#include <string/stdstring.h>

static int test_failures = 0;

static void test_expect(const char *list, char delim, const char *token,
      bool want)
{
   bool got = string_has_token(list, delim, token);
   if (got != want)
   {
      printf("[FAIL] \"%s\" in \"%s\": got %d, want %d\n",
            token ? token : "(null)", list ? list : "(null)", got, want);
      test_failures++;
   }
}

int main(void)
{
   const char *egl = "EGL_EXT_device_drm_render_node EGL_KHR_image_base "
                     "EGL_EXT_device_drm EGL_KHR_image";

   /* Longer tokens first must not hide the exact one later on */
   test_expect(egl, ' ', "EGL_EXT_device_drm",             true);
   test_expect(egl, ' ', "EGL_KHR_image",                  true);
   test_expect(egl, ' ', "EGL_EXT_device_drm_render_node", true);

   /* Only the longer one present */
   test_expect("EGL_EXT_device_drm_render_node", ' ',
         "EGL_EXT_device_drm", false);
   test_expect("EGL_KHR_image_base EGL_KHR_image_pixmap", ' ',
         "EGL_KHR_image", false);

   /* Suffixes and inner pieces */
   test_expect("GLX_ARB_create_context_profile", ' ',
         "ARB_create_context_profile", false);
   test_expect("GLX_ARB_create_context_profile", ' ',
         "GLX_ARB_create_context", false);

   /* First, last, only; repeated and trailing delimiters */
   test_expect("A B C", ' ', "A", true);
   test_expect("A B C", ' ', "C", true);
   test_expect("A",     ' ', "A", true);
   test_expect("  A  B  ", ' ', "B", true);
   test_expect("A B C", ' ', "D", false);

   /* Another delimiter */
   test_expect("bin|iso|cue", '|', "iso", true);
   test_expect("bin|iso|cue", '|', "bi",  false);

   /* NULL and empty */
   test_expect(NULL,    ' ', "A",  false);
   test_expect("A B",   ' ', NULL, false);
   test_expect("A B",   ' ', "",   false);
   test_expect("",      ' ', "A",  false);

   if (test_failures)
   {
      printf("%d failure(s)\n", test_failures);
      return 1;
   }
   printf("[pass] string_has_token\n");
   return 0;
}
