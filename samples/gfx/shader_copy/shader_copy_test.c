/* video_shader_copy_for_menu() is a drop-in for the disk re-parse.
 *
 * Links the shipping objects with only main() replaced. A fixture
 * preset chain exercises what the copy replaces: a child preset
 * referencing a parent, whose pass source carries a
 * #pragma parameter, so the parse walks the reference chain and
 * resolves parameters exactly as the driver's own load did.
 *
 * Lanes:
 *  - parse the chain into "driver" and plant heap source strings in
 *    a pass, the way glsl/d3d compilation does;
 *  - copy_for_menu into "menu": every byte equal except the two
 *    driver-owned string pointers, which must be NULL in the copy
 *    while the originals stay intact (freed once at the end - the
 *    run being ASan-clean is the no-aliasing proof);
 *  - the copy is independent: mutating a menu parameter leaves the
 *    driver struct untouched.
 *
 *   ./configure --disable-qt && make
 *   samples/gfx/shader_copy/build.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <streams/file_stream.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../gfx/video_shader_parse.h"
#include "../../sample_fixture.h"

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

static struct video_shader drv;
static struct video_shader menu;

int main(int argc, char *argv[])
{
   char dir[512];
   char child[640];
   char parent[640];
   char slang[640];
   char moved[640];
   FILE *f;

   (void)argc;
   (void)argv;

   if (!sample_fixture_make(dir, sizeof(dir), "shader_copy"))
      return 1;
   snprintf(child,  sizeof(child),  "%s/child.slangp",  dir);
   snprintf(parent, sizeof(parent), "%s/parent.slangp", dir);
   snprintf(slang,  sizeof(slang),  "%s/pass.slang",    dir);
   snprintf(moved,  sizeof(moved),  "%s/moved.slang",   dir);

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();

   if ((f = fopen(slang, "wb")))
   {
      fputs("#version 450\n"
            "#pragma parameter COPY_GAIN \"Gain\" 1.5 0.0 3.0 0.1\n"
            "#pragma stage vertex\nvoid main(){}\n"
            "#pragma stage fragment\nvoid main(){}\n", f);
      fclose(f);
   }
   if ((f = fopen(parent, "wb")))
   {
      fputs("shaders = 1\nshader0 = \"pass.slang\"\n"
            "COPY_GAIN = \"2.5\"\n", f);
      fclose(f);
   }
   if ((f = fopen(child, "wb")))
   {
      fprintf(f, "#reference \"parent.slangp\"\n");
      fclose(f);
   }

   /* The parse the driver would have done. */
   CHECK(video_shader_load_preset_into_shader(child, &drv),
         "fixture: reference-chain parse failed");
   CHECK(drv.passes == 1, "fixture: passes %u", drv.passes);
   CHECK(drv.num_parameters >= 1,
         "fixture: no parameters resolved from the pass source");
   if (drv.num_parameters >= 1)
      CHECK(video_shader_param_get(&drv.parameters[0]) > 2.4f
            && video_shader_param_get(&drv.parameters[0]) < 2.6f,
            "fixture: referenced value not applied (%f)",
            (double)video_shader_param_get(&drv.parameters[0]));

   /* Driver-side compilation state: heap source strings. */
   drv.pass[0].source.string.vertex   = strdup("void main(){}");
   drv.pass[0].source.string.fragment = strdup("void main(){}");

   video_shader_copy_for_menu(&menu, &drv);

   /* Byte parity, modulo the two cleared pointers. */
   CHECK(menu.pass[0].source.string.vertex   == NULL
      && menu.pass[0].source.string.fragment == NULL,
         "copy aliases the driver-owned source strings");
   CHECK(drv.pass[0].source.string.vertex != NULL,
         "copy stole the driver's source strings");
   {
      struct video_shader drv_view = drv;
      drv_view.pass[0].source.string.vertex   = NULL;
      drv_view.pass[0].source.string.fragment = NULL;
      CHECK(memcmp(&drv_view, &menu, sizeof(drv_view)) == 0,
            "copy differs from the parse beyond the cleared strings");
   }

   /* Independence. */
   if (menu.num_parameters >= 1)
   {
      video_shader_param_set(&menu.parameters[0], 0.25f);
      CHECK(video_shader_param_get(&drv.parameters[0]) > 2.4f,
            "menu edit reached the driver struct");
   }

   /* One more chain of the same preset: a copy with the driver's values,
    * its files not opened; of another, or beside none, a parse. */
   video_shader_param_set(&drv.parameters[0], 0.5f);
   CHECK(filestream_rename(slang, moved) == 0, "fixture: pass not moved");
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_beside(child, &menu, &drv, NULL)
         && menu.passes == 1 && menu.num_parameters == drv.num_parameters
         && video_shader_param_get(&menu.parameters[0]) == 0.5f
         && !menu.pass[0].source.string.vertex,
         "a chain beside did not take the preset's copy");
   CHECK(filestream_rename(moved, slang) == 0, "fixture: pass not moved back");
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_beside(parent, &menu, &drv, NULL)
         && !strcmp(menu.loaded_preset_path, parent)
         && video_shader_param_get(&menu.parameters[0]) > 2.4f,
         "another preset was taken for the one beside");
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_beside(child, &menu, NULL, NULL)
         && video_shader_param_get(&menu.parameters[0]) > 2.4f,
         "beside no chain the preset was not parsed");

   free(drv.pass[0].source.string.vertex);
   free(drv.pass[0].source.string.fragment);

   /* Final-pass ownership survives full saves and reference overrides. */
   if ((f = fopen(parent, "ab")))
   {
      fputs("hdr_mode = \"2\"\n", f);
      fclose(f);
   }
   memset(&drv, 0, sizeof(drv));
   CHECK(video_shader_load_preset_into_shader(child, &drv),
         "HDR reference parse failed");
   CHECK(video_shader_get_hdr_mode(&drv) == 2, "HDR reference lost ownership");
   snprintf(child, sizeof(child), "%s/full.slangp", dir);
   CHECK(video_shader_write_preset(child, &drv, false), "HDR full save failed");
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_into_shader(child, &menu), "HDR full reload failed");
   CHECK(video_shader_get_hdr_mode(&menu) == 2, "HDR full save lost ownership");
   drv.hdr_mode = 1;
   snprintf(child, sizeof(child), "%s/sdr.slangp", dir);
   CHECK(video_shader_write_preset(child, &drv, true), "SDR reference save failed");
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_into_shader(child, &menu), "SDR reference reload failed");
   CHECK(video_shader_get_hdr_mode(&menu) == 0, "SDR override lost ownership");
   drv.hdr_mode = 0;
   snprintf(child, sizeof(child), "%s/auto.slangp", dir);
   CHECK(video_shader_write_preset(child, &drv, true), "Auto reference save failed");
   {
      config_file_t *saved = config_file_new_from_path_to_string(child);
      struct config_entry_list *entry = saved ? config_get_entry(saved, "hdr_mode") : NULL;
      CHECK(saved && saved->references, "Auto save flattened the reference");
      CHECK(entry && !strcmp(entry->value, "auto"), "Auto reset was not serialized");
      if (saved)
         config_file_free(saved);
   }
   memset(&menu, 0, sizeof(menu));
   CHECK(video_shader_load_preset_into_shader(child, &menu), "Auto reference reload failed");
   CHECK(video_shader_get_hdr_mode(&menu) == -1, "Auto failed to clear inherited ownership");

   sample_fixture_remove(dir);

   if (failures)
   {
      fprintf(stderr, "FAILURES (%u)\n", failures);
      return 1;
   }
   printf("shader_copy: all lanes passed\n");
   return 0;
}
