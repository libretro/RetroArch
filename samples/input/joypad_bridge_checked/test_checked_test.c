/* The test joypad driver, held to what the snapshot bridge assumes of
 * a driver it serves (see bridge_view.h). The driver source is included
 * for its pad table. Its pads are pressed as a test run presses them:
 * by a script of steps, written to a file and read by the driver's own
 * init, and taken one frame at a time by its poll. */
#include <stdio.h>
#include <unistd.h>

/* answered here, where stubs.c answers them for the other tests */
#define filestream_read_file             test_filestream_read_file
#define input_autoconfigure_connect_uniq test_autoconfigure_connect_uniq

#include "../../../input/drivers_joypad/test_joypad.c"
#include "../../../input/drivers/test_input.c"

#include "bridge_view.h"

#define FRAMES 2000

static char     script_path[64];
static uint64_t frame_now;
static unsigned plugged;
static unsigned named;

const char *input_config_get_test_input_file(bool joypad)
{
   (void)joypad;
   return script_path;
}

uint64_t video_driver_get_frame_count(void) { return frame_now; }

bool input_autoconfigure_connect_uniq(const char *name,
      const char *display_name, const char *phys, const char *uniq,
      const char *driver, unsigned port, unsigned vid, unsigned pid)
{
   (void)display_name;
   if (name && !strcmp(name, "Twin") && vid == 0x1234 && pid == 0xabcd
         && phys && !strcmp(phys, "usb") && uniq && !strcmp(uniq, "42"))
      named |= 1u << port;
   (void)driver;
   plugged |= 1u << port;
   return true;
}

bool input_autoconfigure_pending(void) { return false; }

/* the script, read whole as the driver reads it */
int64_t filestream_read_file(const char *path, void **buf, int64_t *len)
{
   long n;
   FILE *fp = fopen(path, "rb");
   *buf     = NULL;
   *len     = 0;
   if (!fp)
      return 0;
   fseek(fp, 0, SEEK_END);
   n = ftell(fp);
   fseek(fp, 0, SEEK_SET);
   if (n < 0 || !(*buf = malloc((size_t)n + 1)))
   {
      fclose(fp);
      return 0;
   }
   *len = (int64_t)fread(*buf, 1, (size_t)n, fp);
   ((char*)*buf)[*len] = '\0';
   fclose(fp);
   return 1;
}

bool path_is_valid(const char *path) { return access(path, F_OK) == 0; }

void input_driver_platform_request(enum input_platform_request req)
{
   (void)req;
}

/* what the script has done to each pad by each frame */
static uint32_t want_buttons[FRAMES][DEFAULT_MAX_PADS];
static int16_t  want_axes[FRAMES][DEFAULT_MAX_PADS][TEST_JOYPAD_AXES];

/* Writes a script: pads plugged into ports 0 and 1, and into ports past
 * the driver's, which it skips; then a press, release or axis move a
 * frame on a random pad. */
static int write_script(void)
{
   unsigned f, p, a;
   uint32_t buttons[DEFAULT_MAX_PADS];
   int16_t  axes[DEFAULT_MAX_PADS][TEST_JOYPAD_AXES];
   FILE *fp = fopen(script_path, "w");

   if (!fp)
      return 0;
   memset(buttons, 0, sizeof(buttons));
   memset(axes, 0, sizeof(axes));
   fprintf(fp, "[\n"
         "{\"frame\":0,\"action\":1,\"param_num\":0,\"param_str\":\"(1111:0001) Red\"},\n"
         "{\"frame\":0,\"action\":1,\"param_num\":%u,\"param_str\":\"Nowhere\"},\n"
         "{\"frame\":0,\"action\":1,\"param_num\":4000000,\"param_str\":\"Far\"},\n"
         "{\"frame\":0,\"action\":1,\"param_num\":1,\"param_str\":\"Blue\"},\n"
         "{\"frame\":1,\"action\":2,\"param_num\":%u}",
         (unsigned)MAX_USERS + 3, (unsigned)DEFAULT_MAX_PADS);
   for (f = 1; f < FRAMES; f++)
   {
      if (f < MAX_TEST_STEPS - 6)
      {
         unsigned r = bv_rand() % 3;
         p          = bv_rand() % DEFAULT_MAX_PADS;
         if (r == 0)
         {
            uint32_t m  = bv_rand();
            buttons[p] |= m;
            fprintf(fp, ",\n{\"frame\":%u,\"action\":%u,\"param_num\":%u}",
                  f, JOYPAD_TEST_COMMAND_BUTTON_PRESS_FIRST + p, m);
         }
         else if (r == 1)
         {
            uint32_t m  = bv_rand();
            buttons[p] &= ~m;
            fprintf(fp, ",\n{\"frame\":%u,\"action\":%u,\"param_num\":%u}",
                  f, JOYPAD_TEST_COMMAND_BUTTON_RELEASE_FIRST + p, m);
         }
         else
         {
            int16_t v  = bv_rand_axis();
            a          = bv_rand() % TEST_JOYPAD_AXES;
            axes[p][a] = v;
            fprintf(fp, ",\n{\"frame\":%u,\"action\":%u,\"param_num\":%u}",
                  f, JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST
                     + p * TEST_JOYPAD_AXES + a, (unsigned)(uint16_t)v);
         }
      }
      memcpy(want_buttons[f], buttons, sizeof(buttons));
      memcpy(want_axes[f], axes, sizeof(axes));
   }
   fprintf(fp, "\n]\n");
   fclose(fp);
   return 1;
}

/* Runs the script frame by frame. Returns the number of disagreements. */
static unsigned run_script(void)
{
   unsigned f, p, i, bad = 0;

   plugged   = 0;
   frame_now = 0;
   if (!test_joypad.init(NULL))
      return 1;
   if (plugged != 3)
      bad++;
   for (f = 1; f < FRAMES; f++)
   {
      /* a step is taken on the first poll past its frame */
      frame_now = f + 1;
      test_joypad.poll();
      for (p = 0; p < DEFAULT_MAX_PADS; p++)
      {
         for (i = 0; i < 32; i++)
            if (     (test_joypad.button(p, (uint16_t)i) != 0)
                  != (((want_buttons[f][p] >> i) & 1) != 0))
               bad++;
         for (i = 0; i < TEST_JOYPAD_AXES; i++)
            if ((int16_t)(test_joypad.axis(p, AXIS_POS(i))
                     + test_joypad.axis(p, AXIS_NEG(i)))
                  != want_axes[f][p][i])
               bad++;
         if (f % 50 == 0)
         {
            bad += bv_compare(&test_joypad, p);
            bad += bv_compare_view(&test_joypad, p);
         }
      }
   }
   return bad;
}

static unsigned key_events;

void input_keyboard_event(bool down, unsigned code, uint32_t character,
      uint16_t mod, unsigned device)
{
   if (code == RETROK_LAST - 1 && device == RETRO_DEVICE_KEYBOARD)
      key_events++;
}

/* Load a second script while the pads still borrow the first one's names. */
static unsigned check_keys(void)
{
   const uint16_t keys[] = { RETROK_LAST - 1, RETROK_LAST, 0 };
   uint32_t mask = 0;
   unsigned bad = 0;
   FILE *fp = fopen(script_path, "w");
   if (!fp)
      return 1;
   fprintf(fp, "[{\"frame\":10,\"action\":2,\"param_num\":%u},"
         "{\"frame\":2,\"action\":1,\"param_num\":%u,\"param_str\":\"label\"}]",
         (unsigned)RETROK_LAST - 1, (unsigned)RETROK_LAST - 1);
   fclose(fp);
   if (!test_input_init(NULL))
      return 1;
   frame_now = 2;
   test_input_poll(NULL);
   if (key_events)
      bad++;
   frame_now = 3;
   test_input_poll(NULL);
   test_input_poll(NULL);
   test_keys_down(NULL, 0, keys, NULL, 3, &mask);
   if (key_events != 1 || mask != 1)
      bad++;
   frame_now = 11;
   test_input_poll(NULL);
   mask = 0;
   test_keys_down(NULL, 0, keys, NULL, 3, &mask);
   if (key_events != 2 || mask)
      bad++;
   test_input_free_input(NULL);
   return bad;
}

/* The second plug inherits the first descriptor but runs first. */
static unsigned check_names(void)
{
   unsigned bad = 0;
   FILE *fp = fopen(script_path, "w");
   if (!fp)
      return 1;
   fputs("[{\"frame\":8,\"action\":1,\"param_num\":0,"
         "\"param_str\":\"(1234:abcd) Twin@@usb@@42\"},"
         "{\"frame\":0,\"action\":1,\"param_num\":1},"
         "{\"frame\":2,\"action\":16,\"param_num\":1}]", fp);
   fclose(fp);
   if (!test_joypad.init(NULL))
      return 1;
   if (named != 2 || test_joypad.name(0))
      bad++;
   frame_now = 3;
   test_joypad.poll();
   if (!test_joypad.button(0, 0) || named != 2)
      bad++;
   frame_now = 9;
   test_joypad.poll();
   bad += check_keys();
   if (named != 3 || !test_joypad.name(1) || strcmp(test_joypad.name(1), "Twin"))
      bad++;
   test_joypad.destroy();

   if (!(fp = fopen(script_path, "w")))
      return 1;
   fputs("[]", fp);
   fclose(fp);
   if (!test_joypad.init(NULL))
      return 1;
   test_joypad.poll();
   if (!test_input_init(NULL))
      return 1;
   test_input_poll(NULL);
   test_input_free_input(NULL);
   if (key_events != 2 || last_test_step || test_joypad.name(0) || test_joypad.button(0, 0))
      bad++;
   test_joypad.destroy();
   return bad;
}

int main(void)
{
   unsigned bad = 0, p;
   int fd;

   strcpy(script_path, "/tmp/test_checked_XXXXXX");
   if ((fd = mkstemp(script_path)) < 0)
      return 1;
   close(fd);
   if (!write_script())
      return 1;

   bad += run_script();

   /* gone with the driver: the pads, and their names with the steps */
   test_joypad.destroy();
   for (p = 0; p < DEFAULT_MAX_PADS; p++)
      if (     test_joypad.name(p)
            || test_joypad.button(p, 0) || test_joypad.button(p, 1)
            || test_joypad.axis(p, AXIS_POS(0)) || test_joypad.axis(p, AXIS_NEG(0)))
         bad++;

   /* and an init after plays the script again from its start */
   bad += run_script();
   test_joypad.destroy();
   bad += check_names();
   remove(script_path);

   if (bad)
   {
      printf("FAIL test_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS test_checked_test: a %u-frame script, twice; the pads are"
         " what it pressed, and what the bridge would read is what the"
         " driver says\n", FRAMES);
   return 0;
}
