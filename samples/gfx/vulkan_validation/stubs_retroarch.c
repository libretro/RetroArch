/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (stubs_retroarch.c).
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

/* The frontend symbols gfx/common/vulkan_common.c reaches for, plus
 * the logging hook the test scores itself on.
 *
 * vulkan_common.c is built here with -DVULKAN_DEBUG, which is the flag
 * RetroArch already uses to enable VK_LAYER_KHRONOS_validation and
 * VK_EXT_debug_utils and to install vulkan_debug_cb().  That callback
 * formats every message through RARCH_LOG, so counting validation
 * lines here needs no messenger of our own -- the driver's existing
 * debug path is the instrumentation. */

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
int  g_vk_validation_errors;
int  g_vk_validation_warnings;
/* When set, an error line containing it is printed nowhere and counted
 * here instead: for a test whose scenario is itself what the layer
 * objects to, and which must still be clean in every other respect. */
const char *g_vk_validation_expect;
int  g_vk_validation_expected;
static void vk_log(const char *fmt, va_list ap)
{
   char line[4096];
   vsnprintf(line, sizeof(line), fmt, ap);
   /* vulkan_debug_cb() formats as "[Vulkan] <SEVERITY> <TYPE>: ...",
    * so key on the pair.  Matching "WARNING" anywhere in the line
    * instead would score VUID names like WARNING-cache-file-error,
    * which arrive at INFO severity, as warnings. */
   if (strstr(line, "ERROR Validation"))
   {
      if (g_vk_validation_expect && strstr(line, g_vk_validation_expect))
         g_vk_validation_expected++;
      else
      {
         g_vk_validation_errors++;
         fputs(line, stderr);
      }
   }
   else if (strstr(line, "WARNING Validation"))
   {
      g_vk_validation_warnings++;
      fputs(line, stderr);
   }
}
void RARCH_LOG(const char *fmt, ...){va_list a;va_start(a,fmt);vk_log(fmt,a);va_end(a);}
void RARCH_ERR(const char *fmt, ...){va_list a;va_start(a,fmt);vk_log(fmt,a);va_end(a);}
void RARCH_WARN(const char *fmt, ...){va_list a;va_start(a,fmt);vk_log(fmt,a);va_end(a);}
void RARCH_DBG(const char *fmt, ...){(void)fmt;}

/* --- The rest of what vulkan_common.c reaches for --- */
#include <boolean.h>
#include <stddef.h>
#include <stdint.h>

void *XGetXCBConnection(void *dpy) { (void)dpy; return NULL; }

static char s_settings[1 << 18];
void *config_get_ptr(void) { return s_settings; }

void *video_state_get_ptr(void) { static char st[1 << 16]; return st; }

const char *msg_hash_to_str(int e) { (void)e; return "stub"; }
const char *stub_video_ident = "vulkan";
const char *video_driver_get_ident(void) { return stub_video_ident; }

void video_driver_set_gpu_api_devices(int api, void *list) { (void)api; (void)list; }
void video_driver_set_gpu_api_version_string(const char *s) { (void)s; }
void video_driver_cache_context_ack_set(void) { }
uint32_t video_driver_get_disp_flags(void) { return 0; }
/* The emulated mailbox derives its waits from this. */
float video_driver_get_refresh_rate(void) { return 60.0f; }
/* The core's declared rate: what a test says it is */
float stub_core_hz = 0.0f;
float video_driver_get_core_hz(void) { return stub_core_hz; }
void video_driver_modify_disp_flags(uint32_t s, uint32_t c) { (void)s; (void)c; }
/* No display peak known: HDR metadata keeps the driver's own value */
float video_driver_hdr_metadata_peak(float driver_value) { return driver_value; }
/* The main window's HDR values: zero, Off, as s_settings has them */
const void *video_driver_hdr_main(void) { static unsigned v[16]; return v; }
void video_driver_set_hdr_output_mode(unsigned mode) { (void)mode; }
void video_driver_set_hdr_main_serves(unsigned serves) { (void)serves; }
void video_driver_set_hdr_main_outcome(unsigned word) { (void)word; }
/* No devices published here: the index stands and nothing is listed */
int video_driver_gpu_index_resolve(int api, int index, void *list)
{ (void)api; (void)list; return index; }
void *video_driver_get_gpu_api_devices(int api)
{ (void)api; return NULL; }
