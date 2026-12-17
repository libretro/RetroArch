/* Exercise PDF graphics state through the standalone libretro core. */
#include <libretro.h>
#include <formats/rpdf.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static int key = -1;
static unsigned frame_count;
static uint32_t frame[32][64];

static bool environment(unsigned cmd, void *data)
{
   (void)data;
   return cmd == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT ||
          cmd == RETRO_ENVIRONMENT_SET_GEOMETRY;
}

static void poll_input(void) {}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
   return port == 0 && device == RETRO_DEVICE_JOYPAD &&
          index == 0 && (int)id == key;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned y;
   if (!data || w != 64 || h != 32 || pitch < sizeof(frame[0]))
      return;
   for (y = 0; y < h; y++)
      memcpy(frame[y], (const char*)data + y*pitch, sizeof(frame[y]));
   frame_count++;
}

static int write_document(const char *path)
{
   const char *objects[] = {
      "<< /Type /Catalog /Outlines 11 0 R /Pages 2 0 R >>",
      "<< /Type /Pages /K#69ds 10% object\n0% generation\rR /Resources << /ColorSpace << /CSp /DeviceRGB >> /Font << /F1 6 0 R >> >> /Count 2 /MediaBox 9 0 R >>",
      "<< /Type /Page /Parent 2 0 R /Contents 8 0 R >>",
      "<< /Type /Page /Parent 2 0 R >>",
      NULL,
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
      /* Split BT across streams; array order differs from object order. */
      "<< /Length 11 /Filter [/ASCII85Decode /ASCIIHexDecode /RunLengthDecode] >>\nstream\n0JG==3&!M~>\nendstream",
      "[7 0 R 5 0 R]",
      "[0 0% lower corner\n64 32% upper corner\r]",
      "[4 0 R 3 0 R]",
      "<< /First 12 0 R >>",
      "<< /Dest [3 0 R /Fit] /Next 13 0 R >>",
      "<< /A << /S /GoTo /D [4 0 R /Fit] >> /Next 12 0 R >>"
   };
   const char content[] =
      "T/F1 10 Tf 2 12 Td% ignored: Q\n<4 1>% ignored: ET\rTj ET\n"
      "q BT 3 Tr 0 24 Td[(hid) -20 (den)]TJ ET Q q 0 0 0 1 k /CSp cs 0 0 0 scn []0 d BT /F1 20 Tf 22 12 Td<4 1>Tj ET Q\n"
      "BT 42 19 Td 3 Ts 10 TL (\\101) ' ET q 1 i% trailing comment";
   enum { object_count = sizeof(objects) / sizeof(objects[0]) };
   long offsets[object_count], xref, revised_kids, revised_xref;
   unsigned i;
   int ok;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 0;
   fputs("%PDF-1.4\n", f);
   for (i = 0; i < object_count; i++)
   {
      offsets[i] = ftell(f);
      fprintf(f, "%u%% object number\n0%% generation\robj%% value\n", i+1);
      if (objects[i])
         fputs(objects[i], f);
      else
         fprintf(f, "<< /Length %u >>\nstream\n%s\nendstream",
               (unsigned)sizeof(content)-1, content);
      fputs("\nendobj\n", f);
   }
   xref = ftell(f);
   fprintf(f, "xref\n0 1\n0000000000 65535 f \n1 %d\n", object_count);
   for (i = 0; i < object_count; i++)
      fprintf(f, "%010ld 00000 n \n", offsets[i]);
   fprintf(f, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%ld\n%%%%EOF\n",
         object_count + 1, xref);
   /* An incremental save moves the drawn page ahead of the blank page.
    * Only Kids changes; all page and stream objects come from the base. */
   revised_kids = ftell(f);
   fputs("10 0 obj\n[3 0 R 4 0 R]\nendobj\n", f);
   revised_xref = ftell(f);
   fprintf(f, "xref\n10 1\n%010ld 00000 n \n", revised_kids);
   fprintf(f, "trailer\n<< /Size %d /Root 1 0 R /Prev %ld >>\n"
         "startxref\n%ld\n%%%%EOF\n", object_count + 1, xref, revised_xref);
   ok = !ferror(f);
   return fclose(f) == 0 && ok;
}

static int check_frame(int blank)
{
   unsigned x, y, ink[3] = {0};
   for (y = 0; y < 32; y++)
      for (x = 0; x < 64; x++)
      {
         if ((frame[y][x] & 0xffffff) != 0xffffff)
            ink[x < 20 ? 0 : x < 40 ? 1 : 2] += 255-(frame[y][x]&255);
         if (x < 20 && frame[y][x] != frame[y][x+40])
            return 0;
      }
   if (blank)
      return !(ink[0] || ink[1] || ink[2]);
   /* Outline coverage at double size varies slightly with antialiasing. */
   return ink[0] && ink[1] > 3*ink[0] && ink[1] < 5*ink[0] && ink[2] == ink[0];
}

int main(int argc, char **argv)
{
   struct retro_game_info game = {0};
   int ok;
   if (argc != 2 || !write_document(argv[1]))
      return 1;
   {
      rpdf_t *p = rpdf_open(argv[1]);
      if (!p || rpdf_chapters(p) != 2 || rpdf_chapter_step(p, 0, 1) != 1 ||
            rpdf_chapter_step(p, 1, 0) != 0 || rpdf_chapter_step(p, 1, 1) != 1)
         return 1;
      rpdf_close(p);
   }
   game.path = argv[1];
   retro_set_environment(environment);
   retro_set_input_poll(poll_input);
   retro_set_input_state(input);
   retro_set_video_refresh(video);
   retro_init();
   if (!retro_load_game(&game))
      return 1;
   retro_run();
   ok = frame_count == 1 && check_frame(0);
   key = RETRO_DEVICE_ID_JOYPAD_RIGHT;
   retro_run();
   ok = ok && frame_count == 2 && check_frame(1);
   key = RETRO_DEVICE_ID_JOYPAD_LEFT;
   retro_run();
   ok = ok && frame_count == 3 && check_frame(0);
   retro_unload_game();
   retro_deinit();
   if (!ok)
      fputs("Unexpected PDF glyph pixels or page navigation\n", stderr);
   return ok ? 0 : 1;
}
