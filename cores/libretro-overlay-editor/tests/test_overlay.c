#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "libretro.h"
#include "overlay.h"
#include "text.h"

static void write_u32(FILE *f, uint32_t value)
{
   unsigned char bytes[4] = {value >> 24, value >> 16, value >> 8, value};
   assert(fwrite(bytes, 1, 4, f) == 4);
}

static void chunk(FILE *f, const char *type, const unsigned char *data, size_t len)
{
   uLong crc = crc32(0, Z_NULL, 0);
   write_u32(f, (uint32_t)len);
   assert(fwrite(type, 1, 4, f) == 4);
   if (len)
      assert(fwrite(data, 1, len, f) == len);
   crc = crc32(crc, (const Bytef*)type, 4);
   crc = crc32(crc, data, (uInt)len);
   write_u32(f, (uint32_t)crc);
}

static void write_png(const char *path)
{
   static const unsigned char signature[] = {137,80,78,71,13,10,26,10};
   static const unsigned char ihdr[] = {0,0,0,2,0,0,0,1,8,6,0,0,0};
   static const unsigned char raw[] = {0, 255,0,0,128, 0,255,0,255};
   unsigned char compressed[64];
   uLongf len = sizeof(compressed);
   FILE *f = fopen(path, "wb");
   assert(f);
   assert(compress(compressed, &len, raw, sizeof(raw)) == Z_OK);
   assert(fwrite(signature, 1, sizeof(signature), f) == sizeof(signature));
   chunk(f, "IHDR", ihdr, sizeof(ihdr));
   chunk(f, "IDAT", compressed, len);
   chunk(f, "IEND", NULL, 0);
   assert(!fclose(f));
}

static void write_file(const char *path, const char *text)
{
   FILE *f = fopen(path, "wb");
   assert(f);
   assert(fputs(text, f) >= 0);
   assert(!fclose(f));
}

static unsigned width, height, frames, geometry_changes;
static bool right, left, mouse_down;
static int16_t mouse_dx, mouse_dy;
static bool touch_down, second_touch;
static int16_t touch_x, touch_y;
static uint32_t center, probe_before, probe_after, probe_upper, probe_lower;
static uint32_t top_left, bottom_right;
static uint32_t label_pixel;
static char last_message[4096];

static void read_file(const char *path, char *buffer, size_t size)
{
   FILE *f = fopen(path, "rb");
   size_t n;
   assert(f);
   n = fread(buffer, 1, size - 1, f);
   assert(!ferror(f));
   buffer[n] = '\0';
   assert(!fclose(f));
}

static bool environment(unsigned cmd, void *data)
{
   if (cmd == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT)
      return *(enum retro_pixel_format*)data == RETRO_PIXEL_FORMAT_XRGB8888;
   if (cmd == RETRO_ENVIRONMENT_SET_GEOMETRY)
   {
      struct retro_game_geometry *g = (struct retro_game_geometry*)data;
      width = g->base_width;
      height = g->base_height;
      geometry_changes++;
      return true;
   }
   if (cmd == RETRO_ENVIRONMENT_SET_MESSAGE)
   {
      struct retro_message *message = (struct retro_message*)data;
      snprintf(last_message, sizeof(last_message), "%s", message->msg);
      return true;
   }
   return cmd == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const uint32_t *pixels = (const uint32_t*)data;
   assert(data && w == width && h == height && pitch == w * sizeof(uint32_t));
   center = pixels[(size_t)(h / 2) * w + (w / 2 + 20 < w ? w / 2 + 20 : w / 2)];
   top_left = pixels[0];
   bottom_right = pixels[(size_t)w * h - 1];
   if (w == 960 && h == 480)
   {
      probe_before = pixels[(size_t)240 * w + 440];
      probe_after = pixels[(size_t)240 * w + 530];
      probe_upper = pixels[(size_t)220 * w + 530];
      probe_lower = pixels[(size_t)260 * w + 530];
      label_pixel = pixels[(size_t)228 * w + 474];
   }
   frames++;
}

static void poll_input(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)port;
   if (device == RETRO_DEVICE_POINTER)
   {
      if (id == RETRO_DEVICE_ID_POINTER_PRESSED)
         return index == 0 ? touch_down : index == 1 && second_touch;
      if (index != 0)
         return 0;
      if (id == RETRO_DEVICE_ID_POINTER_X) return touch_x;
      if (id == RETRO_DEVICE_ID_POINTER_Y) return touch_y;
      return 0;
   }
   if (device == RETRO_DEVICE_MOUSE)
   {
      if (id == RETRO_DEVICE_ID_MOUSE_X) return mouse_dx;
      if (id == RETRO_DEVICE_ID_MOUSE_Y) return mouse_dy;
      if (id == RETRO_DEVICE_ID_MOUSE_LEFT) return mouse_down;
      return 0;
   }
   if (device != RETRO_DEVICE_JOYPAD)
      return 0;
   return (id == RETRO_DEVICE_ID_JOYPAD_RIGHT && right) ||
      (id == RETRO_DEVICE_ID_JOYPAD_LEFT && left);
}

int main(void)
{
   char dir[] = "/tmp/overlay-test-XXXXXX";
   char cfg[256], included[256], png[256], invalid[256], error[4096];
   char backup1[256], backup2[256], linkpath[256], content[8192], old_content[8192];
   struct overlay_editor_file file = {0};
   struct retro_game_info game = {0};
   struct retro_system_av_info av;
   struct retro_system_info info;
   uint32_t pixels[8];
   unsigned i;
   const char *samples[] = {
      "neo-retropad/neo-retropad.cfg", "neo-retropad/neo-retropad_collapsed.cfg",
      "neo-retropad/neo-retropad-clear.cfg", "neo-retropad/neo-retropad-clear_collapsed.cfg"
   };
   assert(mkdtemp(dir));
   snprintf(cfg, sizeof(cfg), "%s/test.cfg", dir);
   snprintf(included, sizeof(included), "%s/included.cfg", dir);
   snprintf(png, sizeof(png), "%s/image.png", dir);
   snprintf(invalid, sizeof(invalid), "%s/invalid.cfg", dir);
   snprintf(backup1, sizeof(backup1), "%s/backup-test.cfg.1", dir);
   snprintf(backup2, sizeof(backup2), "%s/backup-test.cfg.2", dir);
   snprintf(linkpath, sizeof(linkpath), "%s/link.cfg", dir);
   write_png(png);
   write_file(included, "overlay0_name = \"included\"\n");
   write_file(cfg,
      "overlays = 2\n"
      "overlay0_name = \"landscape\"\n"
      "overlay0_aspect_ratio = 2\n"
      "overlay0_normalized = true\n"
      "overlay0_descs = 1\n"
      "overlay0_desc0 = \"a,0.5,0.5,rect,0.5,0.5\"\n"
      "overlay0_desc0_overlay = \"image.png\"\n"
      "overlay1_name = \"portrait\"\n"
      "overlay1_aspect_ratio = 0.5\n"
      "overlay1_overlay = \"image.png\"\n"
      "overlay1_descs = 1\n"
      "overlay1_desc0 = \"a,1,0.5,rect,1,0.5\"\n"
      "overlay1_desc0_overlay = \"image.png\"\n"
      "#include \"included.cfg\"\n");
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(file.count == 2 && !strcmp(file.layouts[0].name, "landscape"));
   assert(file.layouts[1].buttons[0].x == 0.5);
   assert(file.layouts[1].buttons[0].rx == 0.5);
   assert(!strcmp(file.layouts[0].buttons[0].binding, "a"));
   assert(overlay_editor_button_at(&file.layouts[0], 0.5, 0.5) == &file.layouts[0].buttons[0]);
   overlay_editor_render(&file.layouts[0], pixels, 4, 2);
   assert(pixels[0] == 0x800000 && pixels[3] == 0x00ff00);
   assert(pixels[1] == 0x782800 && pixels[2] == 0x38a700);
   assert(pixels[4] == pixels[0] && pixels[7] == pixels[3]);
   overlay_editor_file_free(&file);

   {
      uint32_t opaque = 0xff00ff00, transparent = 0;
      struct overlay_editor_button buttons[3] = {0};
      struct overlay_editor_layout layout = {0};
      layout.x = 0.25; layout.y = 0.25;
      layout.width = layout.height = 0.5;
      layout.buttons = buttons; layout.count = 3;
      buttons[0].x = buttons[0].y = 0.5;
      buttons[0].rx = buttons[0].ry = 0.25;
      buttons[0].image.pixels = &opaque;
      buttons[0].image.width = buttons[0].image.height = 1;
      buttons[1] = buttons[0];
      buttons[1].image.pixels = &transparent;
      buttons[2] = buttons[0];
      buttons[2].image.pixels = NULL;
      assert(overlay_editor_button_at(&layout, 0.5, 0.5) == &buttons[0]);
      buttons[0].image.pixels = &transparent;
      assert(overlay_editor_button_at(&layout, 0.5, 0.5) == &buttons[2]);
      buttons[0].image.pixels = &opaque;
      buttons[2].rx = 0;
      assert(overlay_editor_button_at(&layout, 0.5, 0.5) == &buttons[0]);
      buttons[1].image.pixels = &opaque;
      assert(overlay_editor_button_at(&layout, 0.5, 0.5) == &buttons[1]);
      assert(!overlay_editor_button_at(&layout, 0.25, 0.25));
   }

   write_file(invalid, "overlays = 1\noverlay0_normalized = true\n"
         "overlay0_rect = \"0.25,0.25,0.5,0.5\"\n"
         "overlay0_descs = 2\n"
         "overlay0_desc0 = \"a,0.5,0.5,rect,0.5,0.5\"\n"
         "overlay0_desc1 = \"  x|y  ,0.5,0.5,radial,0.5,0.5\"\n");
   assert(overlay_editor_load(&file, invalid, error, sizeof(error)));
   {
      uint32_t image[64];
      struct overlay_editor_layout *layout = &file.layouts[0];
      struct overlay_editor_button *rect = &layout->buttons[0];
      struct overlay_editor_button *radial = &layout->buttons[1];
      uint32_t red = 0xffff0000;
      assert(rect->hitbox == OVERLAY_EDITOR_HITBOX_RECT);
      assert(radial->hitbox == OVERLAY_EDITOR_HITBOX_RADIAL);
      assert(!strcmp(radial->binding, "x|y"));
      layout->count = 1;
      overlay_editor_render(layout, image, 8, 8);
      assert(image[0] == 0 && image[2 * 8 + 2] == 0x008000);
      assert(image[5 * 8 + 5] == 0x008000 && image[6 * 8 + 6] == 0);
      assert(overlay_editor_button_at(layout, 2.5 / 8, 2.5 / 8) == rect);
      layout->count = 2;
      overlay_editor_render(layout, image, 8, 8);
      assert(image[2 * 8 + 2] == 0x008000);
      assert(image[3 * 8 + 3] == 0x00c000);
      assert(overlay_editor_button_at(layout, 2.5 / 8, 2.5 / 8) == rect);
      assert(overlay_editor_button_at(layout, 3.5 / 8, 3.5 / 8) == radial);
      layout->background.pixels = &red;
      layout->background.width = layout->background.height = 1;
      layout->count = 1;
      overlay_editor_render(layout, image, 8, 8);
      assert(image[3 * 8 + 3] == 0x7f8000);
      layout->background.pixels = NULL;
      layout->count = 2;
      radial->x = -0.5;
      radial->y = 0.5;
      overlay_editor_render(layout, image, 8, 8);
      assert(image[3 * 8] == 0x008000);
   }
   overlay_editor_file_free(&file);

   {
      uint32_t image[64 * 32] = {0};
      unsigned lit = 0, index;
      overlay_editor_text_draw_centered(image, 64, 32, "x|y");
      for (index = 0; index < 64 * 32; index++)
         lit += image[index] == 0xffffff;
      assert(lit > 0);
      assert(image[0] == 0 && image[64 * 32 - 1] == 0);
      overlay_editor_text_draw_centered(image, 6, 8, "overlay_next|retrok_return");
      overlay_editor_text_draw_centered(image, 1, 1, "a");
   }

   write_file(invalid, "overlays = 1\noverlay0_descs = 1\n"
         "overlay0_desc0 = \"a,0,0,rect,1,1\"\n");
   assert(!overlay_editor_load(&file, invalid, error, sizeof(error)));
   assert(strstr(error, "Pixel coordinates"));
   write_file(invalid, "overlays = 1\noverlay0_normalized = true\n"
         "overlay0_descs = 1\noverlay0_desc0 = \"a,0,0,rect,1,1\"\n"
         "overlay0_desc0_overlay = \"missing.png\"\n");
   assert(!overlay_editor_load(&file, invalid, error, sizeof(error)));
   assert(strstr(error, "missing.png"));

   for (i = 0; i < sizeof(samples) / sizeof(samples[0]); i++)
   {
      uint32_t sample_pixels[320 * 180];
      unsigned layout_index;
      if (access(samples[i], F_OK))
         continue;
      if (!overlay_editor_load(&file, samples[i], error, sizeof(error)))
      {
         fprintf(stderr, "%s: %s\n", samples[i], error);
         return 1;
      }
      assert(file.count >= 8);
      for (layout_index = 0; layout_index < file.count; layout_index++)
      {
         unsigned pixel, visible = 0;
         const struct overlay_editor_layout *layout = &file.layouts[layout_index];
         unsigned w = layout->aspect >= 1 ? 320 : 180;
         unsigned h = layout->aspect >= 1 ? 180 : 320;
         overlay_editor_render(layout, sample_pixels, w, h);
         for (pixel = 0; pixel < w * h; pixel++)
            visible += sample_pixels[pixel] != 0;
         assert(visible > 0);
      }
      overlay_editor_file_free(&file);
   }

   retro_set_environment(environment);
   retro_get_system_info(&info);
   assert(!strcmp(info.library_name, "overlay-editor"));
   retro_set_video_refresh(video);
   retro_set_input_poll(poll_input);
   retro_set_input_state(input);
   retro_init();
   game.path = cfg;
   assert(retro_load_game(&game));
   retro_get_system_av_info(&av);
   assert(av.geometry.base_width == 960 && av.geometry.base_height == 480);
   assert(av.timing.fps == 60.0);
   retro_run();
   assert(frames == 1 && (center & 0x00ff00));
   right = true;
   retro_run();
   assert(width == 480 && height == 960 && geometry_changes == 2);
   retro_run();
   assert(geometry_changes == 2);
   right = false;
   retro_run();
   left = true;
   retro_run();
   assert(width == 960 && height == 480 && geometry_changes == 3);
   retro_unload_game();

   write_file(cfg,
      "overlays = 2\n"
      "overlay0_name = \"drag\"\n"
      "overlay0_aspect_ratio = 2\n"
      "overlay0_rect = \"0.25,0.25,0.5,0.5\"\n"
      "overlay0_normalized = true\n"
      "overlay0_descs = 1\n"
      "overlay0_desc0 = \"a,0.5,0.5,rect,0.1,0.1\"\n"
      "overlay0_desc0_overlay = \"image.png\"\n"
      "overlay1_name = \"empty\"\n"
      "overlay1_aspect_ratio = 2\n"
      "overlay1_normalized = true\n"
      "overlay1_descs = 0\n");
   left = right = false;
   assert(retro_load_game(&game));
   retro_run();
   assert(probe_before && !probe_after);
   assert(label_pixel != 0xffffff);
   mouse_down = true;
   retro_run();
   assert(probe_before && !probe_after);
   assert(label_pixel == 0xffffff);
   mouse_dx = 96;
   retro_run();
   assert(!probe_before && probe_after && probe_upper);
   mouse_dx = 0;
   mouse_dy = 24;
   retro_run();
   assert(!probe_upper && probe_lower);
   mouse_dy = 0;
   mouse_down = false;
   retro_run();
   assert(label_pixel != 0xffffff);
   mouse_dx = -96;
   retro_run();
   assert(!probe_before && probe_after);
   mouse_dx = 0;
   mouse_down = true;
   retro_run();
   mouse_dx = 96;
   retro_run();
   assert(!probe_before && probe_after);
   mouse_dx = 0;
   mouse_down = false;
   retro_run();
   right = true;
   retro_run();
   right = false;
   retro_run();
   left = true;
   retro_run();
   assert(!probe_before && probe_after);
   left = false;
   mouse_down = true;
   retro_run();
   right = true;
   retro_run();
   right = false;
   mouse_dx = -96;
   retro_run();
   mouse_dx = 0;
   left = true;
   retro_run();
   left = false;
   mouse_dx = 96;
   retro_run();
   assert(!probe_before && probe_after && !probe_upper && probe_lower);
   mouse_dx = 0;
   mouse_down = false;
   retro_unload_game();

   write_file(cfg,
      "overlays = 1\noverlay0_name = \"invisible drag\"\n"
      "overlay0_aspect_ratio = 2\n"
      "overlay0_rect = \"0.25,0.25,0.5,0.5\"\n"
      "overlay0_normalized = true\noverlay0_descs = 1\n"
      "overlay0_desc0 = \"a,0.5,0.5,radial,0.1,0.1\"\n");
   assert(retro_load_game(&game));
   retro_run();
   assert(probe_before == 0x008000 && !probe_after);
   mouse_down = true;
   retro_run();
   mouse_dx = 96;
   retro_run();
   assert(!probe_before && probe_after == 0x008000);
   mouse_dx = 0;
   mouse_down = false;
   retro_run();
   retro_unload_game();

   assert(retro_load_game(&game));
   retro_run();
   touch_down = true;
   touch_x = touch_y = 0;
   retro_run();
   assert(probe_before == 0x008000 && !probe_after);
   assert(label_pixel == 0xffffff);
   touch_x = 6553;
   mouse_dx = -100;
   mouse_down = true;
   retro_run();
   assert(!probe_before && probe_after == 0x008000);
   mouse_down = false;
   mouse_dx = 0;
   touch_down = false;
   retro_run();
   touch_down = true;
   touch_x = -32767;
   touch_y = -32767;
   retro_run();
   assert(top_left == 0xffffff);
   touch_x = 32767;
   touch_y = 32767;
   retro_run();
   assert(bottom_right == 0xffffff && probe_after == 0x008000);
   touch_down = false;
   retro_run();
   touch_x = 6553;
   touch_y = 0;
   touch_down = true;
   retro_run();
   second_touch = true;
   touch_x = 0;
   retro_run();
   assert(!probe_before && probe_after == 0x008000);
   assert(label_pixel != 0xffffff);
   second_touch = false;
   retro_run();
   assert(!probe_before && probe_after == 0x008000);
   touch_down = false;
   retro_run();
   touch_x = 6553;
   touch_down = true;
   retro_run();
   touch_x = 0;
   retro_run();
   assert(probe_before == 0x008000 && !probe_after);
   touch_down = false;
   retro_run();
   retro_unload_game();

   assert(retro_load_game(&game));
   retro_run();
   mouse_down = true;
   touch_down = true;
   touch_x = -32767;
   touch_y = -32767;
   retro_run();
   assert(top_left != 0xffffff);
   mouse_dx = 96;
   touch_x = 32767;
   touch_y = 32767;
   retro_run();
   assert(!probe_before && probe_after == 0x008000);
   mouse_dx = 0;
   mouse_down = false;
   touch_down = false;
   retro_run();
   retro_unload_game();

   write_file(cfg,
      "overlays = 2\noverlay0_name = \"touch image\"\n"
      "overlay0_aspect_ratio = 2\n"
      "overlay0_rect = \"0.25,0.25,0.5,0.5\"\n"
      "overlay0_normalized = true\noverlay0_descs = 1\n"
      "overlay0_desc0 = \"a,0.5,0.5,rect,0.1,0.1\"\n"
      "overlay0_desc0_overlay = \"image.png\"\n"
      "overlay1_name = \"portrait\"\n"
      "overlay1_aspect_ratio = 0.5\n"
      "overlay1_normalized = true\noverlay1_descs = 0\n");
   assert(retro_load_game(&game));
   retro_run();
   touch_down = true;
   touch_x = touch_y = 0;
   retro_run();
   touch_x = 6553;
   retro_run();
   assert(!probe_before && probe_after);
   right = true;
   retro_run();
   assert(width == 480 && height == 960);
   right = false;
   touch_x = -32767;
   touch_y = -32767;
   retro_run();
   assert(top_left == 0xffffff);
   left = true;
   retro_run();
   left = false;
   touch_x = -6553;
   touch_y = 0;
   retro_run();
   assert(!probe_before && probe_after);
   touch_down = false;
   retro_run();
   retro_unload_game();

   write_file(included,
      "overlay0_desc0 = \"retrok_a,1,0.5,rect,1,0.5\"\n");
   write_file(cfg,
      "overlays = 2\noverlay0_overlay = \"image.png\"\n"
      "overlay0_descs = 1\n"
      "overlay1_normalized = true\noverlay1_descs = 1\n"
      "overlay1_desc0 = \"x|y,0.2,0.3,rect,0.1,0.1\"\n"
      "#include \"included.cfg\"\n");
   read_file(cfg, old_content, sizeof(old_content));
   assert(!chmod(cfg, 0600));
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(!strcmp(file.layouts[0].buttons[0].binding, "retrok_a"));
   file.layouts[0].buttons[0].x = 0.75;
   file.layouts[0].buttons[0].y = 0.25;
   file.layouts[0].buttons[0].modified = true;
   file.layouts[1].buttons[0].x = 0.4;
   file.layouts[1].buttons[0].modified = true;
   assert(overlay_editor_save(&file, error, sizeof(error)));
   {
      struct stat mode;
      assert(!stat(backup1, &mode) && (mode.st_mode & 0777) == 0600);
      assert(!stat(cfg, &mode) && (mode.st_mode & 0777) == 0600);
   }
   read_file(backup1, content, sizeof(content));
   assert(!strcmp(content, old_content));
   read_file(included, content, sizeof(content));
   assert(strstr(content, "retrok_a,1,0.5"));
   overlay_editor_file_free(&file);
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(file.layouts[0].buttons[0].x == 0.75);
   assert(file.layouts[0].buttons[0].y == 0.25);
   assert(file.layouts[1].buttons[0].x == 0.4);
   assert(!strcmp(file.layouts[1].buttons[0].binding, "x|y"));
   read_file(cfg, old_content, sizeof(old_content));
   file.layouts[0].buttons[0].x = 0.25;
   file.layouts[0].buttons[0].modified = true;
   assert(overlay_editor_save(&file, error, sizeof(error)));
   read_file(backup2, content, sizeof(content));
   assert(!strcmp(content, old_content));
   overlay_editor_file_free(&file);
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(file.layouts[0].buttons[0].x == 0.25);
   write_file(cfg, "# external change\n");
   file.layouts[0].buttons[0].modified = true;
   assert(!overlay_editor_save(&file, error, sizeof(error)));
   assert(strstr(error, "changed on disk"));
   read_file(cfg, content, sizeof(content));
   assert(!strcmp(content, "# external change\n"));
   overlay_editor_file_free(&file);
   assert(!unlink(backup1));
   assert(!unlink(backup2));

   write_file(cfg,
      "overlays = 1\noverlay0_normalized = true\noverlay0_descs = 0\n");
   assert(!symlink(cfg, linkpath));
   assert(overlay_editor_load(&file, linkpath, error, sizeof(error)));
   assert(!overlay_editor_save(&file, error, sizeof(error)));
   assert(strstr(error, "symlink"));
   overlay_editor_file_free(&file);
   assert(!unlink(linkpath));
   write_file(backup1, "existing backup");
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(overlay_editor_save(&file, error, sizeof(error)));
   read_file(backup1, content, sizeof(content));
   assert(!strcmp(content, "existing backup"));
   assert(!access(backup2, F_OK));
   overlay_editor_file_free(&file);
   assert(!unlink(backup1));
   assert(!unlink(backup2));

   write_file(cfg,
      "overlays = 1\noverlay0_name = \"save test\"\n"
      "overlay0_aspect_ratio = 2\noverlay0_normalized = true\n"
      "overlay0_descs = 1\n"
      "overlay0_desc0 = \"a,0.5,0.5,rect,0.05,0.05\"\n");
   read_file(cfg, old_content, sizeof(old_content));
   assert(retro_load_game(&game));
   retro_run();
   touch_down = true;
   touch_x = touch_y = 0;
   retro_run();
   touch_x = 6553;
   retro_run();
   touch_down = false;
   retro_run();
   touch_x = 0;
   touch_y = 10924;
   touch_down = true;
   retro_run();
   assert(access(backup1, F_OK) != 0);
   second_touch = true;
   retro_run();
   second_touch = false;
   touch_down = false;
   retro_run();
   assert(access(backup1, F_OK) != 0);
   touch_down = true;
   retro_run();
   touch_x = 32767;
   retro_run();
   touch_down = false;
   retro_run();
   assert(access(backup1, F_OK) != 0);
   touch_x = 0;
   touch_down = true;
   retro_run();
   touch_down = false;
   retro_run();
   assert(strstr(last_message, "Overlay saved"));
   read_file(backup1, content, sizeof(content));
   assert(!strcmp(content, old_content));
   assert(overlay_editor_load(&file, cfg, error, sizeof(error)));
   assert(file.layouts[0].buttons[0].x > 0.59 &&
         file.layouts[0].buttons[0].x < 0.61);
   overlay_editor_file_free(&file);
   mouse_down = true;
   retro_run();
   mouse_down = false;
   retro_run();
   assert(strstr(last_message, "Overlay saved"));
   assert(!access(backup2, F_OK));
   write_file(cfg, "# externally modified\n");
   mouse_down = true;
   retro_run();
   mouse_down = false;
   retro_run();
   assert(strstr(last_message, "changed on disk"));
   read_file(cfg, content, sizeof(content));
   assert(!strcmp(content, "# externally modified\n"));
   retro_unload_game();
   assert(!unlink(backup1));
   assert(!unlink(backup2));
   retro_deinit();

   assert(!unlink(cfg));
   assert(!unlink(included));
   assert(!unlink(png));
   assert(!unlink(invalid));
   assert(!rmdir(dir));
   puts("overlay tests passed");
   return 0;
}
