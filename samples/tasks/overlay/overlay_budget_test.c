/* Oracle for the overlay loader's pacing (tasks/task_overlay.c),
 * compiled from the shipping translation unit.
 *
 * The loader used to chunk by a count derived from the workload
 * itself - half of an overlay's descriptors, a quarter of the
 * overlays - which is not pacing: a bigger overlay just means a
 * bigger chunk, so the whole job always landed in the same two or
 * four handler invocations however long each one took.  With
 * Threaded Tasks off those invocations run on the thread driving the
 * frame loop, and each descriptor item is an image load off disk.
 *
 * What these lanes pin:
 *
 *   completeness - the loader still produces exactly the same
 *                  overlays and descriptors it did before, whatever
 *                  the pacing does: every overlay parsed, every
 *                  descriptor loaded, in order.
 *   pacing       - with a clock that exhausts the shared window
 *                  quickly, the load spreads over many invocations
 *                  and no single invocation swallows the job.
 *   scaling      - the number of items handled per invocation does
 *                  NOT grow with the size of the overlay, which is
 *                  the defect being fixed: doubling the descriptor
 *                  count must not double what one invocation does.
 *   one-item     - a window that is already exhausted still makes
 *                  progress, so the loader cannot stall.
 *   one read     - every image file is read once: an animated one
 *                  keeps the bytes its decode read.
 *   anim off     - with animated images off that file keeps nothing
 *                  and loads as a still.
 *   error        - a load that fails retires, once, with no overlay.
 *   predecode    - with a threaded task queue a pack's distinct
 *                  images are decoded together across the cores before
 *                  the first overlay is parsed, each exactly once, and
 *                  the load produces the same overlays and descriptors.
 *
 * Time is a virtual clock advancing a fixed step per observation, so
 * the assertions are exact rather than scheduler-dependent.  Image
 * loading is faked - what matters here is how many items each
 * invocation takes on, not what an item does. */

#include "../../../input/overlay_v2_art.h"
#include "../../../input/overlay_v2_builtin.h"
#include <stdio.h>
#include <streams/image_texture_file.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>

#include <retro_timers.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>

#include "../../../input/input_overlay.h"
#include "../../../gfx/overlay_rotation.h"
#include "../../../tasks/tasks_internal.h"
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

/* ------------------------------------------------------------------ */
/* Virtual clock                                                       */
/* ------------------------------------------------------------------ */

static retro_time_t clock_now;
static retro_time_t clock_step;

retro_time_t cpu_features_get_time_usec(void)
{
   clock_now += clock_step;
   return clock_now;
}

uint64_t cpu_features_get(void) { return 0; }
unsigned cpu_features_get_core_amount(void) { return 4; }

/* The set's own threads let their read pools go; nothing pooled here */
void data_transfer_pool_flush(void) { }

/* NBIO_XFER_TICK_USEC is 4000; a third of it per observation
 * exhausts the window after a couple of budget checks. */
#define VIRTUAL_CLOCK_STEP 1500

/* ------------------------------------------------------------------ */
/* Stubs                                                               */
/* ------------------------------------------------------------------ */

static unsigned images_loaded;
/* Threads the decodes ran on, for the predecode lane */
#define MAX_DECODE_THREADS 8
static uintptr_t decode_thread[MAX_DECODE_THREADS];
static unsigned  decode_threads;
static slock_t  *decode_lock;

/* The loader deduplicates images by path and then COPIES the
 * texture_image into each consumer, so one allocation is reachable
 * from several structs.  In production the video driver owns that
 * memory; here the test owns it, tracking each allocation once and
 * releasing it after the run.  Freeing per struct would double
 * free - which is exactly what the first version of this stub
 * did. */
#define MAX_TRACKED_IMAGES 64
static uint32_t *tracked_pixels[MAX_TRACKED_IMAGES];
static unsigned  tracked_count;
static bool check_partial_batch;

static unsigned still_opens, anim_opens;

/* What both decodes make: a 4x4 image, counted and tracked */
static bool stub_decode(struct texture_image *img)
{
   if (decode_lock)
   {
      uintptr_t id = sthread_get_current_thread_id();
      unsigned i;
      slock_lock(decode_lock);
      for (i = 0; i < decode_threads; i++)
         if (decode_thread[i] == id)
            break;
      if (i == decode_threads && i < MAX_DECODE_THREADS)
         decode_thread[decode_threads++] = id;
      images_loaded++;
      slock_unlock(decode_lock);
      /* long enough that the set's other threads get a share */
      retro_sleep(2);
   }
   else
      images_loaded++;
   if (img)
   {
      img->width  = 4;
      img->height = 4;
      img->pixels = (uint32_t*)calloc(16, sizeof(uint32_t));
      if (!img->pixels)
         return false;
      if (decode_lock)
         slock_lock(decode_lock);
      if (tracked_count < MAX_TRACKED_IMAGES)
         tracked_pixels[tracked_count++] = img->pixels;
      if (decode_lock)
         slock_unlock(decode_lock);
   }
   return true;
}

/* The decode by path, which reads the file and says whether it is an
 * animated PNG: here, any file named for one. Its read is counted
 * with the VFS opens. */
bool image_texture_load_request_ex(struct texture_image *img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe)
{
   (void)req; (void)should_abort; (void)ud;
   if (png_probe)
      *png_probe = strstr(path, "anim") ? 1 : 0;
   /* The predecode fixture creates files next to its config.
    * A failed read must not pass by falling back to the path stub. */
   if (decode_lock)
      return false;
   if (strstr(path, "still.png"))
      still_opens++;
   if (strstr(path, "anim.png"))
      anim_opens++;
   return stub_decode(img);
}

enum image_type_enum image_texture_get_type(const char *path)
{
   return strstr(path, ".png") ? IMAGE_TYPE_PNG : IMAGE_TYPE_NONE;
}

/* The decode of bytes already read: an animated PNG is one whose
 * bytes after the signature say so */
bool image_texture_load_buffer_probe(struct data_transfer *keep,
      bool *kept, struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *png_probe)
{
   (void)keep; (void)type; (void)req; (void)should_abort; (void)ud;
   if (kept)
      *kept = false;
   if (png_probe)
      *png_probe = len >= 8 && !memcmp((const char*)buf + 4, "anim", 4);
   return stub_decode(img);
}

/* image_texture_set.c's own file set, which the loader does not use */
bool image_texture_load_request(struct texture_image *img,
      const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud)
{
   return image_texture_load_request_ex(img, path, req, should_abort,
         ud, NULL);
}

void image_png_batch_release(struct image_png_batch *batch)
{
   (void)batch;
}

bool image_texture_load_request_sink_batch(struct image_png_batch *batch,
      struct texture_image *img, const char *path, const image_texture_request_t *req,
      bool (*should_abort)(void *ud), void *ud, int *probe,
      unsigned cap, const struct image_row_sink *sink)
{
   (void)batch; (void)probe; (void)cap; (void)sink;
   return image_texture_load_request(img, path, req, should_abort, ud);
}

/* The editor lane uses owned pixels, unlike the loader's shared stubs. */
static bool editor_lane;

void image_texture_free(struct texture_image *img)
{
   if (editor_lane && img)
      free(img->pixels);
   else if (check_partial_batch && img && img->pixels)
   {
      unsigned i;
      for (i = 0; i < tracked_count; i++)
         if (tracked_pixels[i] == img->pixels)
         {
            free(tracked_pixels[i]);
            tracked_pixels[i] = NULL;
            break;
         }
      CHECK(i < tracked_count, "predecoded image released twice");
   }
   if (img)
      img->pixels = NULL;
}

static void release_tracked_images(void)
{
   unsigned i;
   for (i = 0; i < tracked_count; i++)
      free(tracked_pixels[i]);
   tracked_count = 0;
}

unsigned input_config_translate_str_to_bind_id(const char *str)
{
   if (!strcmp(str, "left")) return RETRO_DEVICE_ID_JOYPAD_LEFT;
   if (!strcmp(str, "right")) return RETRO_DEVICE_ID_JOYPAD_RIGHT;
   if (!strcmp(str, "save_state")) return RARCH_SAVE_STATE_KEY;
   if (!strcmp(str, "load_state")) return RARCH_LOAD_STATE_KEY;
   if (!strcmp(str, "toggle_fast_forward")) return RARCH_FAST_FORWARD_KEY;
   if (!strcmp(str, "toggle_slowmotion")) return RARCH_SLOWMOTION_KEY;
   if (!strcmp(str, "hold_fast_forward"))
      return RARCH_FAST_FORWARD_HOLD_KEY;
   if (!strcmp(str, "osk_toggle"))
      return RARCH_OSK;
   if (!strcmp(str, "overlay_next"))
      return RARCH_OVERLAY_NEXT;
   if (!strcmp(str, "a"))
      return RETRO_DEVICE_ID_JOYPAD_A;
   if (!strcmp(str, "b"))
      return RETRO_DEVICE_ID_JOYPAD_B;
   if (!strcmp(str, "start")) return RETRO_DEVICE_ID_JOYPAD_START;
   if (!strcmp(str, "x")) return RETRO_DEVICE_ID_JOYPAD_X;
   if (!strcmp(str, "y")) return RETRO_DEVICE_ID_JOYPAD_Y;
   if (!strcmp(str, "l")) return RETRO_DEVICE_ID_JOYPAD_L;
   if (!strcmp(str, "r")) return RETRO_DEVICE_ID_JOYPAD_R;
   if (!strcmp(str, "l2")) return RETRO_DEVICE_ID_JOYPAD_L2;
   if (!strcmp(str, "r2")) return RETRO_DEVICE_ID_JOYPAD_R2;
   if (!strcmp(str, "l3")) return RETRO_DEVICE_ID_JOYPAD_L3;
   if (!strcmp(str, "r3")) return RETRO_DEVICE_ID_JOYPAD_R3;
   return RARCH_BIND_LIST_END;
}

unsigned input_config_translate_str_to_rk(const char *str, size_t len)
{
   static const struct { const char *name; unsigned key; } key_names[] = {
      { "tab", RETROK_TAB },
      { "up", RETROK_UP }, { "down", RETROK_DOWN },
      { "left", RETROK_LEFT }, { "right", RETROK_RIGHT },
      { "home", RETROK_HOME }, { "end", RETROK_END },
      { "pageup", RETROK_PAGEUP }, { "pagedown", RETROK_PAGEDOWN },
      { "numlock", RETROK_NUMLOCK }, { "kp_enter", RETROK_KP_ENTER },
      { "divide", RETROK_KP_DIVIDE }, { "multiply", RETROK_KP_MULTIPLY },
      { "subtract", RETROK_KP_MINUS }, { "add", RETROK_KP_PLUS },
      { "period", RETROK_PERIOD }, { "comma", RETROK_COMMA },
      { "slash", RETROK_SLASH }, { "quote", RETROK_QUOTE },
      { "minus", RETROK_MINUS }, { "equals", RETROK_EQUALS },
      { "backquote", RETROK_BACKQUOTE }, { "semicolon", RETROK_SEMICOLON },
      { "leftbracket", RETROK_LEFTBRACKET }, { "rightbracket", RETROK_RIGHTBRACKET },
      { "backslash", RETROK_BACKSLASH }
   };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(key_names); i++)
      if (len == strlen(key_names[i].name) && !strncmp(str, key_names[i].name, len))
         return key_names[i].key;
   if (len == 1 && *str >= 'a' && *str <= 'z')
      return RETROK_a + *str - 'a';
   if (len == 4 && !strncmp(str, "num", 3) && str[3] >= '0' && str[3] <= '9')
      return RETROK_0 + str[3] - '0';
   if (len == 7 && !strncmp(str, "keypad", 6) && str[6] >= '0' && str[6] <= '9')
      return RETROK_KP0 + str[6] - '0';
   return len == 5 && !strcmp(str, "space") ? RETROK_SPACE : 0;
}

/* Page entries may share pixels. The image stub tracks the unique
 * allocations and releases each one once after the task completes. */
void input_overlay_free_overlay(struct overlay *overlay)
{
   size_t i;

   if (!overlay)
      return;

   for (i = 0; i < overlay->size; i++)
   {
      if (overlay->descs[i].eightway_config)
         free(overlay->descs[i].eightway_config);
      overlay->descs[i].eightway_config = NULL;
   }

   free(overlay->motions);
   if (overlay->load_images)
      free(overlay->load_images);
   overlay->load_images = NULL;
   if (overlay->descs)
      free(overlay->descs);
   overlay->descs       = NULL;
}

/* The loader asks the frontend where an eight-way area's slopes are
 * kept; zeroes are valid slopes for this test. */
float *input_driver_overlay_eightway_slopes(bool abxy)
{
   static float slopes[2][2];
   return slopes[abxy ? 1 : 0];
}

void ui_companion_driver_notify_refresh(void) { }

/* verbosity.c is not linked: the loader logs, the test does not
 * care what it says. */
void RARCH_LOG(const char *fmt, ...) { }
void RARCH_WARN(const char *fmt, ...) { }
void RARCH_ERR(const char *fmt, ...) { }
void RARCH_DBG(const char *fmt, ...) { }

/* ------------------------------------------------------------------ */
/* Fixture                                                             */
/* ------------------------------------------------------------------ */

static char fixture_dir[256];

static bool check_grip, grip_off;
static bool check_stick;
static bool check_capsule;
static bool check_rim;
static bool check_secondary;
static unsigned keyboard_theme;
static bool disable_motion;
static bool check_eightway;
static bool check_bindings;
static bool check_game_style;
static unsigned game_style;
static const char *layout_token;
static unsigned layout_expected;
static bool check_targets;
static bool missing_target;

/* Writes an overlay config with @overlays overlays of @descs
 * descriptors each, plus the dummy image files they reference. */
static bool write_fixture(const char *path, unsigned overlays,
      unsigned descs)
{
   unsigned o, d;
   FILE *f = fopen(path, "wb");
   if (!f)
      return false;

   if (check_targets)
      fputs("overlay_format_version = 2\noverlay0_rotation_target = portrait\n"
            "overlay1_rotation_target = missing\noverlay2_rotation_target = landscape\n", f);
   if (check_rim)
      fputs("overlay_format_version = 2\noverlay0_desc1_press_depth = 15\n", f);
   if (check_stick)
      fprintf(f, "overlay_format_version = 2\noverlay0_desc0_group = stick\noverlay0_desc1_group = stick\n"
            "overlay0_desc1_movable = true\noverlay0_desc1_stick_floating = true\n"
            "overlay0_desc1_stick_deadzone = 15\noverlay0_desc1_stick_sensitivity = 150\n"
            "overlay0_desc1_grip_button = %d\noverlay0_desc1_stick_reactive = true\noverlay0_desc1_stick_haptics = true\noverlay0_desc1_stick_spring = 50\noverlay0_desc1_stick_damping = 75\noverlay0_desc1_stick_gate = 2\noverlay0_desc1_stick_travel = 75\noverlay0_desc1_saturate_pct = 1.75\n", grip_off ? OVERLAY_GRIP_OFF : OVERLAY_GRIP_SHOULDER);
   if (check_capsule)
      fputs("overlay_format_version = 2\noverlay0_aspect_ratio = 1\n"
            "overlay0_desc0_visual_scale_x = 3\noverlay0_desc1_visual_scale_y = 3\n"
            "overlay0_desc2_visual_scale_x = 3\noverlay0_desc0_anim_trigger = pulse\noverlay0_desc2_anim_trigger = rainbow\n"
            "overlay0_desc1_fader = true\noverlay0_desc1_hold_position = true\noverlay0_desc1_detents = 4\n"
            "overlay0_desc1_movable = true\noverlay0_desc1_axis = vertical_invert\n"
            "overlay0_desc0_effect_speed = 200\noverlay0_desc2_effect_speed = 25\n", f);
   if (check_secondary)
      fputs("overlay_format_version = 2\noverlay0_display = secondary\n"
            "overlay0_desc0_visual_scale_x = 1.5\n"
            "overlay0_desc0_visual_scale_y = 0.5\n"
            "overlay0_desc0_anim_trigger = press\n"
            "overlay0_desc1_press_depth = 15\n"
            "overlay0_desc1_travel_threshold = 50\n"
            "overlay0_desc0_anim_ms = 80\n"
            "overlay0_desc0_anim_scale = 1.5\n"
            "overlay0_desc0_anim_opacity = 0.5\n", f);
   if (check_game_style)
      fputs("overlay_format_version = 2\n", f);
   if (check_game_style && overlays == 3)
      fputs("overlay0_button_style = nintendo\noverlay2_button_style = invalid\n"
            "overlay0_desc0_button_style = playstation\n"
            "overlay0_desc1_button_style = invalid\n"
            "overlay0_desc2_button_style = xbox\n"
            "overlay0_desc3_button_style = xbox\n", f);
   if (layout_token)
      fprintf(f, "overlay_button_style = %s\n", layout_token);
   fprintf(f, "overlays = %u\n", overlays);
   for (o = 0; o < overlays; o++)
   {
      if (check_targets)
         fprintf(f, "overlay%u_name = %s\n", o,
               o == 0 ? "landscape" : o == 1 ? "middle" : "portrait");
      else
         fprintf(f, "overlay%u_name = ol%u\n", o, o);
      fprintf(f, "overlay%u_full_screen = true\n", o);
      if (check_bindings)
         fprintf(f, "overlay%u_rect = \"0.125,0.25,0.5,0.75\"\n", o);
      else
         fprintf(f, "overlay%u_rect = \"0.0,0.0,1.0,1.0\"\n", o);
      if (check_bindings || check_game_style || !descs)
         fprintf(f, "overlay%u_normalized = true\n", o);
      else
         fprintf(f, "overlay%u_overlay = img.png\n", o);
      fprintf(f, "overlay%u_descs = %u\n", o, descs);
      for (d = 0; d < descs; d++)
      {
         if (check_game_style)
         {
            static const char *const binds[] = {"a", "b", "a|b", "l", "r2", "start"};
            fprintf(f, "overlay%u_desc%u = \"%s,0.5,0.5,rect,0.1,0.1\"\n"
                  "overlay%u_desc%u_overlay = \"@shape/button_b\"\n", o, d, binds[d], o, d);
         }
         else if (check_targets)
         {
            fprintf(f, "overlay%u_desc%u = \"overlay_next,0.5,0.5,rect,0.1,0.1\"\n", o, d);
            if (!d)
               fprintf(f, "overlay%u_desc0_next_target = %s\n", o,
                     missing_target ? "absent" : o ? "landscape" : "portrait");
         }
         else if (check_bindings)
         {
            if (d == 0)
            {
               fprintf(f, "overlay0_viewport = \"0.25, 0.5 0.75,1,extra\"\n");
               fprintf(f, "overlay0_desc0 = \"a_enable|nul|b_enable,0.5,0.5,rect,0.1,0.1\"\n");
            }
            else if (d == 2)
               fputs("overlay0_desc2 = \"x,0.5,0.5,rect,0.1,0.1\"\noverlay0_desc2_hidden = true\n", f);
            else
               fprintf(f, "overlay0_desc1 = \"retrok_space , 0.5,0.5,rect,0.1,0.1\"\n");
         }
         else if (check_stick)
            fprintf(f, "overlay0_desc%u = \"%s,0.5,0.5,radial,0.1,0.1\"\n", d, d ? "analog_left" : "nul");
         else if (check_capsule && d == 1)
            fprintf(f, "overlay0_desc1 = \"analog_r2,0.5,0.5,rect,0.1,0.1\"\n");
         else if (check_eightway)
         {
            fprintf(f, "overlay0_desc0 = \"dpad_area,0.5,0.5,rect,0.1,0.1\"\n");
            fprintf(f, "overlay0_desc0_up = \"a||unknown|b|\"\n");
            fprintf(f, "overlay0_desc0_left = \"\"\n");
         }
         else
            fprintf(f, "overlay%u_desc%u = \"a,0.5,0.5,rect,0.1,0.1\"\n",
                  o, d);
         fprintf(f, "overlay%u_desc%u_overlay = %s\n", o, d,
               check_rim ? "@shape/button_y/282828ce/c0c0c0ff/4/s1" :
               check_grip ? (d ? "@shape/stick-handle" : "@shape/stick-socket") :
               check_stick ? (d ? "@shape/thumb" : "@shape/ring") :
               check_capsule ? "@shape/capsule/282828ff/40bafaff/4/gradient" :
               check_secondary ? "@shape/ring" : "img.png");
      }
   }
   fclose(f);
   return true;
}

static bool write_dummy_image(void)
{
   char path[512];
   FILE *f;
   snprintf(path, sizeof(path), "%s/img.png", fixture_dir);
   if (!(f = fopen(path, "wb")))
      return false;
   fputc(0, f);
   fclose(f);
   return true;
}

/* ------------------------------------------------------------------ */
/* Driving the loader                                                  */
/* ------------------------------------------------------------------ */

static bool any_finder(retro_task_t *task, void *userdata)
{
   return true;
}

static bool queue_busy(void)
{
   task_finder_data_t find_data;
   find_data.func     = any_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}

static unsigned loaded_overlays;
static unsigned loaded_descs;

static void overlay_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   overlay_task_data_t *data = (overlay_task_data_t*)task_data;
   unsigned i;

   if (!data)
      return;

   if (check_game_style && data->size && data->overlays[0].size == 6)
   {
      static const char *const kinds[][6] = {
         {"button_b", "button_b", "button_b", "button_b", "button_b", "button_b"},
         {"button_a", "button_b", "button_b", "button_l", "button_r2", "button_start"},
         {"button_b", "button_a", "button_b", "label_PAD_LB", "label_RT", "label_MENU"},
         {"button_circle", "button_cross", "button_b", "button_l1", "button_r2", "button_start"},
         {"button_a", "button_b", "button_b", "button_l", "label_ZR", "label_ADD"}
      };
      unsigned page;
      CHECK(data->button_style == game_style, "game style lost in task");
      for (page = 0; page < data->size; page++)
      {
         const struct overlay *ol = data->overlays + page;
         unsigned style = layout_expected ? layout_expected : game_style;
         for (i = 0; i < 6; i++)
         {
            struct texture_image expected = {0};
            const struct texture_image *img = &ol->load_images[ol->descs[i].image_index];
            static const unsigned mixed[] = {3, 4, 2, 2, 4, 4};
            unsigned effective = data->size == 3 && !page ? mixed[i] : style;
            expected.supports_rgba = img->supports_rgba;
            CHECK(input_overlay_v2_render_art(&expected, kinds[effective][i])
                  && img->width == expected.width && img->height == expected.height
                  && img->pixels && !memcmp(img->pixels, expected.pixels,
                     img->width * img->height * sizeof(uint32_t)),
                  "wrong gameplay art for style %u control %u", effective, i);
            free(expected.pixels);
         }
      }
   }
   if (overlay_builtin_keyboard_find(data->overlay_path))
   {
      const struct overlay_builtin_keyboard *keyboard = overlay_builtin_keyboard_find(data->overlay_path);
      bool paired = (data->flags & OVERLAY_LOADER_KEY_LEGENDS) != 0;
      static const unsigned displays[][2] = {
         {360, 800}, {390, 844}, {844, 390}, {768, 1024},
         {1024, 768}, {1920, 1080}, {3440, 1440}, {5120, 1440}
      };
      CHECK(((data->flags & OVERLAY_LOADER_THEME_MASK) >> OVERLAY_LOADER_THEME_SHIFT)
            == keyboard_theme, "keyboard theme did not survive the task queue");
      CHECK(data->size == 2 && (data->flags & OVERLAY_LOADER_IS_OSK)
            && data->image_count == (paired ? 105 : 104), "missing keyboard pages or caps");
      for (i = 0; i < data->size; i++)
      {
         struct overlay *ol = data->overlays + i;
         struct overlay_desc *d = ol->descs;
         unsigned j, pairs = 0;
         if (!i && ol->size > 10)
         {
            struct texture_image expected = {0};
            const struct texture_image *cap = &ol->load_images[d[10].image_index];
            expected.supports_rgba = cap->supports_rgba;
            CHECK(input_overlay_v2_render_keyboard(&expected, "1/Q", paired, keyboard_theme)
                  && expected.width == cap->width && expected.height == cap->height
                  && cap->pixels && !memcmp(cap->pixels, expected.pixels,
                     cap->width * cap->height * sizeof(uint32_t)),
                  "loader applied wrong keyboard palette");
            free(expected.pixels);
         }
         CHECK(ol->load_images_size == ol->size + (disable_motion ? 0 : i ? 10 : 36),
               "keyboard preview slots");
         CHECK(ol->size == 56 + i && (ol->flags & OVERLAY_HAS_SHAPES)
               && d[i ? 53 : 51].retro_key_idx == RETROK_SPACE
               && BIT256_GET(d[49].button_mask, RARCH_OVERLAY_NEXT)
               && d[49].next_index == 1 - i && BIT256_GET(d[55 + i].button_mask, RARCH_OSK),
               "keyboard controls missing");
         if (i && ol->size == 57)
         {
            CHECK(d[42].retro_key_idx == RETROK_UP && d[51].retro_key_idx == RETROK_DOWN
                  && d[50].retro_key_idx == RETROK_LEFT && d[52].retro_key_idx == RETROK_RIGHT
                  && d[42].x == d[51].x && d[42].y < d[51].y,
                  "inverted T arrow cluster");
            CHECK(d[21].retro_key_idx == RETROK_HOME && d[31].retro_key_idx == RETROK_END
                  && d[22].retro_key_idx == RETROK_PAGEUP && d[32].retro_key_idx == RETROK_PAGEDOWN
                  && d[21].x == d[31].x && d[22].x == d[32].x,
                  "paired navigation columns");
            CHECK(d[24].retro_key_idx == RETROK_NUMLOCK && d[25].retro_key_idx == RETROK_KP7
                  && d[36].retro_key_idx == RETROK_KP5 && d[47].retro_key_idx == RETROK_KP3
                  && d[54].retro_key_idx == RETROK_KP0 && d[48].retro_key_idx == RETROK_KP_ENTER
                  && d[54].range_x > 1.99f*d[36].range_x && d[48].range_x == d[54].range_x,
                  "number pad and double-width zero and Enter");
            CHECK(d[28].retro_key_idx == RETROK_KP_DIVIDE && d[29].retro_key_idx == RETROK_KP_MULTIPLY
                  && d[38].retro_key_idx == RETROK_KP_MINUS && d[39].retro_key_idx == RETROK_KP_PLUS,
                  "keypad operators retain their own bindings");
         }
         for (j = 0; j < ol->size; j++)
         {
            unsigned k;
            const struct overlay_desc *key = d + j;
            unsigned slot = ol->motions ? ol->motions[j].preview_index : 0;
            if (ol->motions && ol->motions[j].paired_legend)
            {
               const struct texture_image *cap = &ol->load_images[key->image_index];
               pairs++;
               CHECK(cap->width == 128 && cap->height == 256 && cap->pixels
                     && memcmp(cap->pixels, cap->pixels + 128*128, 128*128*sizeof(uint32_t)),
                     "legend states must differ");
            }
            if (slot)
               CHECK(slot >= ol->size && slot < ol->load_images_size
                     && ol->load_images[slot].pixels == ol->load_images[key->image_index].pixels,
                     "preview must borrow its key artwork after the last key");
            CHECK(ol->motions && ol->motions[j].keycap && key->alpha_mod > 1.0f &&
                  ol->motions[j].duration_ms == (disable_motion ? 0 : 90),
                  "keyboard press settings");
            CHECK((key->flags & OVERLAY_DESC_RANGE_MOD_EXCLUSIVE)
                  && fabsf((key->range_mod - 1.0f) * key->range_x
                     * (10 + keyboard->gap) - 0.12f) < 0.0001f,
                  "held key lacks exclusive drift margin");
            if (keyboard->gap)
               CHECK(key->x + key->range_x <= 5.0f / (10 + keyboard->gap) + 0.00001f
                     || key->x - key->range_x >= (5.0f + keyboard->gap) / (10 + keyboard->gap) - 0.00001f,
                     "touch target crosses the split keyboard gap");
            CHECK(key->hitbox == OVERLAY_HITBOX_RECT && key->x >= key->range_x - 0.00001f
                  && key->x + key->range_x <= 1.00001f && key->y >= key->range_y - 0.00001f
                  && key->y + key->range_y <= 1.00001f, "key outside keyboard");
            for (k = 0; k < j; k++)
               CHECK(fabsf(key->x - d[k].x) + 0.000001f >= key->range_x + d[k].range_x
                     || fabsf(key->y - d[k].y) + 0.000001f >= key->range_y + d[k].range_y,
                     "overlapping keys");
         }
         CHECK(pairs == (paired ? (i ? 7 : 40) : 0), "keyboard legend count");
         CHECK((d[5].x - d[4].x > 0.2f) == (keyboard->gap != 0), "keyboard split");
         for (j = 0; j < ARRAY_SIZE(displays); j++)
         {
            float w, h, x, y;
            overlay_builtin_keyboard_size(keyboard,
                  (float)displays[j][0] / displays[j][1], &w, &h);
            x = 2 * d[0].range_x * w * displays[j][0];
            y = 2 * d[0].range_y * h * displays[j][1];
            CHECK(w <= 1 && h <= 0.701f && x >= 0.79f * y && x <= 1.161f * y,
                  "squashed keyboard");
            if (keyboard == overlay_builtin_keyboards)
               CHECK(x >= (displays[j][0] == 360 ? 35 : 38) && y >= 44,
                     "small default key target");
         }
      }
   }
   else if (overlay_builtin_find(data->overlay_path))
   {
      bool neo = !strcmp(data->overlay_path, OVERLAY_V2_BUILTIN_PATH);
      unsigned sticks = overlay_builtin_find(data->overlay_path)->sticks;
      bool c_stick = !strcmp(data->overlay_path, "builtin:gamecube") ||
            !strcmp(data->overlay_path, "builtin:3ds");
      bool hand = !strncmp(data->overlay_path, "builtin:one-handed-", 19);
      bool palm = !strcmp(data->overlay_path, "builtin:palm");
      bool pointer = palm || !strcmp(data->overlay_path, "builtin:scummvm-mouse");
      bool phone = !strcmp(data->overlay_path, "builtin:flip-phone");
      bool panel = !strcmp(data->overlay_path, "builtin:control-panel");
      bool leverless = !strncmp(data->overlay_path, "builtin:leverless", 17);
      bool pro = !strcmp(data->overlay_path, "builtin:leverless-pro");
      bool colored = !strcmp(data->overlay_path, "builtin:leverless-arcade-color");
      bool compact = !strcmp(data->overlay_path, "builtin:leverless-compact");
      bool split = !strcmp(data->overlay_path, "builtin:leverless-split");
      bool digital = !strcmp(data->overlay_path, "builtin:arcade-racing-digital");
      bool left_handed = !strcmp(data->overlay_path, "builtin:gba-left") ||
            !strcmp(data->overlay_path, "builtin:snes-left");
      bool ws = !strcmp(data->overlay_path, "builtin:wswan");
      bool second = ws || !strcmp(data->overlay_path, "builtin:virtual-boy");
      CHECK(neo ? data->size == 12 && data->image_count == 31 :
            hand ? data->size == 8 && data->image_count == 30 :
            pointer ? data->size == 4 && data->image_count == (palm ? 13 : 5) :
            data->size == 2 && data->image_count == (phone ? 15 : panel ? 21 : leverless ? (colored ? 11 : pro ? 7 : 5) :
               data->overlays[0].size - (sticks == 2 ? (c_stick ? 2 : 3) : second ? 2 : 1)),
            "built-in pages or shared shape textures missing");
      CHECK(data->size && (data->overlays[0].flags & OVERLAY_HAS_SHAPES)
            && (data->overlays[0].flags & OVERLAY_TAKES_INPUT),
            "procedural D-pad page missing control flags");
      if (!neo)
         for (i = 0; i < data->size; i++)
         {
            unsigned j;
            struct overlay *ol = data->overlays + i;
            if (hand)
            {
               const struct overlay_desc *d = ol->descs;
               bool left = !strcmp(data->overlay_path, "builtin:one-handed-left");
               unsigned end = i >= 4 ? 25 : 21;
               CHECK(ol->size == end + 4 && ol->rotation_target == (i ^ 1) + 1
                     && BIT256_GET(d[13].button_mask, RARCH_OVERLAY_NEXT)
                     && d[13].next_index == (i + 2) % 8, "one-handed page cycle");
               CHECK((d[7].x + d[8].x < 1.0f) == left && d[1].x < d[2].x
                     && d[3].y < d[4].y && d[0].eightway_config,
                     "one-handed anchor or directions");
               CHECK(BIT256_GET(d[5].button_mask, RARCH_SAVE_STATE_KEY)
                     && BIT256_GET(d[10].button_mask, RARCH_LOAD_STATE_KEY)
                     && BIT256_GET(d[12].button_mask, RARCH_FAST_FORWARD_KEY)
                     && BIT256_GET(d[15].button_mask, RARCH_SLOWMOTION_KEY),
                     "one-handed shortcuts");
               CHECK(d[end + 1].type == OVERLAY_TYPE_ANALOG_LEFT
                     && d[end + 3].type == OVERLAY_TYPE_ANALOG_RIGHT
                     && ((d[end].y < d[0].y) == ((i & 2) != 0)), "one-handed stick placement");
               if (i >= 4)
               {
                  static const unsigned actions[] = { RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
                     RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y };
                  for (j = 0; j < 8; j++)
                  {
                     const struct overlay_desc *key = d + 17 + j;
                     CHECK(BIT256_GET(key->button_mask, actions[j % 4])
                           && !!BIT256_GET(key->button_mask, j < 4 ? RETRO_DEVICE_ID_JOYPAD_LEFT
                              : RETRO_DEVICE_ID_JOYPAD_RIGHT) == (i < 6),
                           "one-handed direction chord or duplicate button");
                  }
               }
            }
            if (pointer)
            {
               bool shown = (i < 2) == palm;
               const struct overlay_desc *d = ol->descs;
               CHECK(ol->size == (shown ? (palm ? 12 : 4) : 1)
                     && ol->rotation_target == (i ^ 1) + 1
                     && BIT256_GET(d[0].button_mask, RARCH_OVERLAY_NEXT)
                     && d[0].next_index == (i ^ 2),
                     "pointer overlay hide, reveal or rotation target");
               if (palm && shown && ol->size == 12)
                  CHECK(BIT256_GET(d[5].button_mask, RETRO_DEVICE_ID_JOYPAD_R)
                        && d[4].x < d[5].x && d[5].x < d[6].x
                        && d[3].y < d[5].y && d[5].y < d[7].y,
                        "Palm center button must be between directions");
            }
            if (!strcmp(data->overlay_path, "builtin:cdi"))
            {
               const struct overlay_desc *d = ol->descs;
               CHECK(ol->size == 11 && d[0].eightway_config
                     && BIT256_GET(d[5].button_mask, RARCH_FAST_FORWARD_HOLD_KEY)
                     && d[8].type == OVERLAY_TYPE_KEYBOARD && d[8].retro_key_idx == RETROK_TAB
                     && d[8].y < d[7].y && d[9].y > d[7].y && d[7].x < d[10].x,
                     "CD-i directions, fast forward and Tab");
            }
            if (panel)
            {
               const struct overlay_desc *d = ol->descs;
               CHECK(ol->size == 19 && d[4].rotation_range == 135 && d[6].detents == 12 &&
                     d[8].track_light && d[10].track_light && d[8].detents == 10 &&
                     ol->motions && ol->motions[10].hold_position && !ol->motions[8].hold_position,
                     "control panel analog settings");
            }
            if (leverless)
            {
               const struct overlay_desc *d = ol->descs;
               CHECK(ol->size >= 13 && d[0].y < d[8].y && d[3].y == d[4].y &&
                     d[5].y > d[4].y && d[6].x > d[5].x && d[6].x < d[compact ? 10 : 11].x &&
                     d[6].y > d[compact ? 10 : 11].y && d[6].range_x > d[5].range_x &&
                     (split ? d[7].x - d[5].x > 3.0f * d[5].range_x :
                        d[7].x - d[5].x < 2.5f * d[5].range_x), "leverless key bank");
            }
            if (left_handed)
            {
               const struct overlay_desc *d = ol->descs;
               CHECK(ol->size >= 12 && d[0].x > 0.5f && d[1].x < d[2].x &&
                     d[8].x < d[9].x && d[9].x < 0.5f &&
                     d[ol->size - 2].x < 0.5f && d[ol->size - 1].x > 0.5f,
                     "left-handed clusters or shoulders reversed");
            }
            if (digital)
            {
               static const unsigned actions[] = {
                  RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A,
                  RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
                  RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y
               };
               CHECK(ol->size == 8 + ARRAY_SIZE(actions) && ol->descs[0].eightway_config,
                     "digital racing D-pad missing");
               for (j = 0; j < ARRAY_SIZE(actions); j++)
               {
                  const struct overlay_desc *d = ol->descs + 8 + j;
                  CHECK(d->type == OVERLAY_TYPE_BUTTONS && d->hitbox == OVERLAY_HITBOX_RECT &&
                        BIT256_GET(d->button_mask, actions[j]), "digital racing binding");
               }
            }
            for (j = 0; j < ol->size; j++)
            {
               const struct overlay_desc *d = ol->descs + j;
               if (hand && d->hitbox != OVERLAY_HITBOX_NONE)
               {
                  unsigned k;
                  for (k = 0; k < j; k++)
                  {
                     const struct overlay_desc *other = ol->descs + k;
                     if (other->hitbox != OVERLAY_HITBOX_NONE)
                        CHECK(fabsf(d->x - other->x) >= d->range_x * d->reach_right
                              + other->range_x * other->reach_right ||
                              fabsf(d->y - other->y) >= d->range_y * d->reach_up
                              + other->range_y * other->reach_up,
                              "one-handed controls %u and %u overlap on page %u", j, k, i);
                  }
               }
               if (phone || pointer)
               {
                  unsigned k;
                  CHECK((!phone || d->hitbox == OVERLAY_HITBOX_RECT) && d->reach_right > 0
                        && (d->flags & OVERLAY_DESC_HAS_IMAGE), "missing touch target");
                  for (k = 0; k < j; k++)
                  {
                     const struct overlay_desc *other = ol->descs + k;
                     CHECK(fabsf(d->x - other->x) >= d->range_x + other->range_x ||
                           fabsf(d->y - other->y) >= d->range_y + other->range_y,
                           "overlapping touch targets");
                  }
               }
               if (leverless && j >= 3)
               {
                  unsigned k;
                  if (colored)
                  {
                     CHECK(ol->motions && ol->motions[j].fixed_rim &&
                           d->image_index == 4 + 2 * (j - 3) && ol->load_images_size == 27,
                           "arcade cap and housing slots");
                     if (d->image_index && d->image_index < ol->load_images_size)
                     {
                        const struct texture_image *cap = &ol->load_images[d->image_index];
                        const struct texture_image *rim = cap - 1;
                        unsigned center = (cap->height / 2) * cap->width + cap->width / 2;
                        unsigned edge = (cap->height / 2) * cap->width + cap->width / 16;
                        CHECK(cap->pixels[center] && !rim->pixels[center] &&
                              !cap->pixels[edge] && rim->pixels[edge], "cap and rim coverage");
                     }
                  }
                  CHECK(d->type == OVERLAY_TYPE_BUTTONS && d->hitbox == OVERLAY_HITBOX_RADIAL
                        && d->reach_right > 0, "leverless button must take direct input");
                  for (k = 0; k < j; k++)
                  {
                     const struct overlay_desc *other = ol->descs + k;
                     CHECK(fabsf(d->x - other->x) >= d->range_x + other->range_x ||
                           fabsf(d->y - other->y) >= d->range_y + other->range_y,
                           "overlapping leverless controls");
                  }
               }
               CHECK(d->x >= d->range_x && d->x + d->range_x <= 1.0f &&
                     d->y >= d->range_y && d->y + d->range_y <= 1.0f,
                     "control outside gamepad bounds");
            }
         }
      if (second)
         for (i = 0; i < data->size; i++)
         {
            struct overlay *ol = data->overlays + i;
            unsigned n = ws ? 7 : 8;
            overlay_eightway_config_t *e = ol->size > n ? ol->descs[n].eightway_config : NULL;
            CHECK(e && BIT256_GET(e->up_left, ws ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2)
                  && BIT256_GET(e->up_left, ws ? RETRO_DEVICE_ID_JOYPAD_L : RETRO_DEVICE_ID_JOYPAD_R2)
                  && BIT256_GET(e->down_right, ws ? RETRO_DEVICE_ID_JOYPAD_L2 : RETRO_DEVICE_ID_JOYPAD_L3)
                  && BIT256_GET(e->down_right, ws ? RETRO_DEVICE_ID_JOYPAD_R : RETRO_DEVICE_ID_JOYPAD_R3)
                  && !BIT256_GET(e->up_left, RETRO_DEVICE_ID_JOYPAD_UP), "secondary pad directions");
         }
      if (!strcmp(data->overlay_path, "builtin:arcade-racing") ||
            !strcmp(data->overlay_path, "builtin:arcade-racing-manual") ||
            !strcmp(data->overlay_path, "builtin:arcade-racing-rally") ||
            !strcmp(data->overlay_path, "builtin:arcade-racing-bike"))
         for (i = 0; i < data->size; i++)
         {
            struct overlay_desc *d = data->overlays[i].descs;
            struct overlay_desc *wheel = d + 10;
            unsigned k;
            float v[8];
            float h = i ? -0.5f : 0.5f;
            /* A clockwise quarter turn sends top-left to top-right.
             * Exercise both viewport Y directions with unequal scales. */
            overlay_rotate_quad(0.25f, 0.5f, 0.25f, h, 1.57079633f,
                  v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
            CHECK(fabsf(v[0] - 0.5f) < 0.00001f && fabsf(v[1] - 0.5f) < 0.00001f &&
                  fabsf(v[2] - 0.5f) < 0.00001f && fabsf(v[3] - 0.5f - h) < 0.00001f &&
                  fabsf(v[4] - 0.25f) < 0.00001f && fabsf(v[5] - 0.5f) < 0.00001f &&
                  fabsf(v[6] - 0.25f) < 0.00001f && fabsf(v[7] - 0.5f - h) < 0.00001f,
                  "wheel rotation changed centre or aspect");
            CHECK(wheel->rotation_range == (!strcmp(data->overlay_path, "builtin:arcade-racing-bike") ? 35 : 125) && !d[11].reach_right &&
                  wheel->type == OVERLAY_TYPE_ANALOG_LEFT &&
                  (wheel->flags & OVERLAY_DESC_HORIZONTAL) &&
                  (wheel->flags & OVERLAY_DESC_RANGE_MOD_EXCLUSIVE) &&
                  !input_overlay_steer(wheel, 0.34f, true) &&
                  input_overlay_steer(wheel, 0.99f, false) == 32767 &&
                  input_overlay_steer(wheel, 0.01f, false) == -32767 &&
                  !input_overlay_steer(wheel, 0.18f, true), "steering capture");
            for (k = 12; k <= 13; k++)
            {
               struct overlay_desc *p = d + k;
               CHECK(p->type == (k == 12 ? OVERLAY_TYPE_ANALOG_L2 : OVERLAY_TYPE_ANALOG_R2)
                     && p->hitbox == OVERLAY_HITBOX_RECT &&
                     input_overlay_pedal(p, 0, p->range_y) == 0 &&
                     input_overlay_pedal(p, 0.3f, 0) == 16383 &&
                     input_overlay_pedal(p, 0, -2 * p->range_y) == 32767,
                     "independent inverted racing pedal");
            }
         }
      if (sticks == 1)
         for (i = 0; i < data->size; i++)
         {
            struct overlay *ol = data->overlays + i;
            CHECK(ol->size >= 2 && ol->descs[ol->size - 1].type == OVERLAY_TYPE_ANALOG_LEFT
                  && (ol->descs[ol->size - 1].flags & OVERLAY_DESC_MOVABLE)
                  && ol->descs[ol->size - 1].reach_right == 1.75f,
                  "missing movable left thumb");
         }
      if (sticks == 2)
         for (i = 0; i < data->size; i++)
         {
            struct overlay *ol = data->overlays + i;
            unsigned n = ol->size;
            CHECK(n >= 4 && ol->descs[n-3].type == OVERLAY_TYPE_ANALOG_LEFT
                  && ol->descs[n-1].type == OVERLAY_TYPE_ANALOG_RIGHT
                  && (ol->descs[n-3].flags & OVERLAY_DESC_MOVABLE)
                  && (ol->descs[n-1].flags & OVERLAY_DESC_MOVABLE)
                  && ol->descs[n-3].reach_right == 1.75f
                  && ol->descs[n-1].reach_up == 1.75f, "invalid stick layout");
         }
   }
   if (overlay_builtin_find(data->overlay_path) || overlay_builtin_keyboard_find(data->overlay_path))
   {
      for (i = 0; i < data->image_count; i++)
      {
         struct texture_image *img = (struct texture_image*)
               data->image_list[i].image;
         CHECK(img->pixels != NULL, "empty built-in shape");
         free(img->pixels);
      }
   }
   if (check_rim && data->size == 1)
   {
      struct overlay *ol = data->overlays;
      unsigned expected = disable_motion ? 2 : 4;
      CHECK(ol->load_images_size == (disable_motion ? 3 : 4) &&
            data->image_count == expected && data->image_list[0].image == ol->load_images,
            "layer allocation must retain the background reference");
      if (data->image_count == expected)
      {
         struct texture_image *whole = &ol->load_images[1];
         if (disable_motion)
            CHECK(whole->pixels == ol->load_images[2].pixels, "disabled depth duplicated artwork");
         else
         {
            unsigned k;
            const uint32_t *rim = ol->load_images[2].pixels;
            const uint32_t *cap = ol->load_images[3].pixels;
            for (k = 0; k < whole->width * whole->height; k++)
               if ((rim[k] && cap[k]) || (rim[k] | cap[k]) != whole->pixels[k])
                  break;
            CHECK(k == whole->width * whole->height, "layered rest image changed");
            free(ol->load_images[2].pixels);
            free(ol->load_images[3].pixels);
         }
         free(whole->pixels);
      }
   }
   if (check_stick && data->size == 1 && data->overlays[0].size == 2)
   {
      struct overlay_desc *d = data->overlays[0].descs;
      if (check_grip)
      {
         CHECK(d[1].stick.grip_button == (grip_off ? OVERLAY_GRIP_OFF : OVERLAY_GRIP_SHOULDER), "loaded grip binding");
         CHECK(d[1].shaft && d[1].grip && d[1].image_index == d[0].image_index+2,
               "shaft inserted behind moving grip");
         if (grip_off)
            CHECK(d[1].image_index + 1 == data->overlays[0].load_images_size,
                  "no indicator for movement-only grip");
         else
            CHECK(d[1].image_index + 1 < data->overlays[0].load_images_size &&
               data->overlays[0].load_images[d[1].image_index + 1].pixels,
               "indicator loaded above moving grip");
         CHECK(overlay_grip_hit(0.007f, -0.051f, 0.1f, 0.1f) &&
               !overlay_grip_hit(0, 0, 0.1f, 0.1f), "grip trigger pickup");
      }
      CHECK(d[1].stick.reactive && d[1].stick.haptics, "loaded feedback options");
      CHECK(d[1].stick.spring == 50 && d[1].stick.damping == 75 &&
            data->overlays[0].motions, "stick return settings");
      CHECK(d[1].stick.gate == OVERLAY_GATE_OCTAGON && d[1].stick.deadzone == 15 && d[1].stick.sensitivity == 150 &&
            d[1].stick.travel == 75 && d[1].analog_saturate_pct == 1.75f &&
            d[1].stick.floating && d[1].floating_ring &&
            (d[0].flags & OVERLAY_DESC_MOVABLE) && (d[1].flags & OVERLAY_DESC_MOVABLE),
            "floating stick settings and grouped ring");
      /* The mock decoder owns the background. The stick layers are
       * rendered directly and may share pixels across image slots. */
      for (i = 0; i < data->image_count; i++)
         if (data->image_list[i].image != data->overlays[0].load_images)
            free(data->image_list[i].image->pixels);
   }
   if (check_capsule && data->size == 1)
   {
      struct overlay *ol = data->overlays;
      CHECK(ol->motions && ol->motions[1].hold_position && !ol->motions[1].duration_ms &&
            (ol->flags & OVERLAY_HAS_TRAVEL) && ol->descs[1].fader,
            "holding a fader requires no animation");
      CHECK(ol->descs[1].detents == 4 &&
            input_overlay_pedal(&ol->descs[1], 0, -0.4f * ol->descs[1].range_y) == 24575 &&
            input_overlay_pedal(&ol->descs[1], 0, 0.1f * ol->descs[1].range_y) == 16383 &&
            input_overlay_pedal(&ol->descs[1], 0, ol->descs[1].range_y) == 0 &&
            input_overlay_pedal(&ol->descs[1], 0, -ol->descs[1].range_y) == 32767,
            "inverted fader snaps across full travel");
      CHECK(ol->motions && ol->motions[0].loop && ol->motions[0].duration_ms == 450 &&
            ol->motions[0].opacity == 0.45f, "pulse preset");
      CHECK(ol->motions && ol->motions[2].rainbow && ol->motions[2].loop &&
            !ol->motions[0].rainbow && ol->motions[2].duration_ms == 12000,
            "rainbow must be independent of other instances of shared art");
      CHECK(ol->load_images_size == 4, "missing capsule controls");
      if (ol->load_images_size == 4)
      {
         struct texture_image *wide = &ol->load_images[1], *tall = &ol->load_images[2];
         CHECK(wide->width > wide->height && tall->width < tall->height &&
               wide->pixels == ol->load_images[3].pixels && wide->pixels != tall->pixels,
               "capsules must share only matching aspect ratios");
         if (wide->pixels != tall->pixels)
            free(tall->pixels);
         free(wide->pixels);
      }
   }
   if (check_secondary && data->size == 1)
   {
      struct overlay *ol = data->overlays;
      CHECK(ol->flags & OVERLAY_SECONDARY_DISPLAY, "missing secondary target");
      CHECK(ol->motions && (ol->flags & OVERLAY_HAS_TRAVEL) &&
            ol->motions[1].threshold == 50, "travel must survive disabled animations");
      CHECK(ol->motions && (disable_motion ?
            (!ol->motions[0].duration_ms && !ol->motions[1].duration_ms) :
            (ol->motions[0].duration_ms == 80 &&
             ol->motions[0].scale == 1.5f && ol->motions[0].opacity == 0.5f &&
             ol->motions[1].depth == 15 && ol->motions[1].duration_ms == 40)),
            "per-instance animation parsing");
      CHECK(ol->load_images_size == 3, "missing generated controls");
      CHECK(ol->size == 2 && ol->descs[0].range_x == ol->descs[1].range_x
            && ol->descs[0].range_y == ol->descs[1].range_y
            && ol->descs[0].visual_range_x == ol->descs[0].range_x * 1.5f
            && ol->descs[0].visual_range_y == ol->descs[0].range_y * 0.5f
            && ol->descs[1].visual_range_x == ol->descs[1].range_x,
            "visual scale must preserve input extent");
      if (ol->load_images_size == 3)
      {
         struct texture_image *ring = &ol->load_images[1];
         CHECK(ring->pixels && ring->pixels == ol->load_images[2].pixels,
               "controls must borrow the same raster");
         CHECK(ring->width == 128 && ring->height == 128
               && ring->pixels[64 * 128 + 64] == 0
               && ring->pixels[64 * 128 + 5] != 0, "ring coverage");
         free(ring->pixels);
      }
   }
   if (check_targets && data->size == 3)
   {
      unsigned target = 99;
      struct overlay page = data->overlays[0];
      unsigned flags = OVERLAY_DESC_TARGET_PORTRAIT | OVERLAY_DESC_TARGET_LANDSCAPE;
      CHECK(data->active == data->overlays, "wrong initial page");
      CHECK(data->overlays[0].rotation_target == 3 && !data->overlays[1].rotation_target &&
            data->overlays[2].rotation_target == 1, "wrong explicit rotation target");
      CHECK(!input_overlay_rotation_destination(&page, OVERLAY_ORIENTATION_LANDSCAPE, &target)
            && target == 99, "rotation should stay on a matching page");
      CHECK(input_overlay_rotation_destination(&data->overlays[2], OVERLAY_ORIENTATION_LANDSCAPE,
            &target) && target == 0, "rotation to first page failed");
      page.rotation_target = 2;
      CHECK(input_overlay_rotation_destination(&page, OVERLAY_ORIENTATION_PORTRAIT, &target)
            && target == 1, "explicit rotation must win over the button");
      page.rotation_target = 0;
      CHECK(input_overlay_rotation_destination(&page, OVERLAY_ORIENTATION_PORTRAIT, &target)
            && target == 2, "default rotation should use the original button");
      CHECK(data->image_count == 1
            && data->image_list[0].image == data->overlays[0].load_images,
            "shared background must use the first page slot");
      for (i = 0; i < 3; i++)
      {
         const struct overlay_desc *d = data->overlays[i].descs;
         CHECK((data->overlays[i].flags & OVERLAY_HAS_BASE_IMAGE)
               && data->overlays[i].load_images_size == 3
               && d[0].image_index == 1 && d[1].image_index == 2,
               "incorrect background or button slots on overlay %u", i);
         CHECK(data->overlays[i].size == 2 && d[0].next_index == (i ? 0 : 2)
               && (d[0].flags & flags) == (i ? OVERLAY_DESC_TARGET_LANDSCAPE
                                              : OVERLAY_DESC_TARGET_PORTRAIT)
               && d[1].next_index == (i + 1) % 3 && !(d[1].flags & flags),
               "incorrect page targets on overlay %u", i);
      }
   }
   if (check_bindings && data->size && data->overlays[0].size == 3)
   {
      const struct overlay *ol = &data->overlays[0];
      CHECK(!(ol->flags & OVERLAY_HAS_BASE_IMAGE)
            && ol->load_images_size == 2 && data->image_count == 1
            && data->image_list[0].image == &ol->load_images[0]
            && ol->load_images[0].pixels == ol->load_images[1].pixels
            && (ol->descs[0].flags & OVERLAY_DESC_HAS_IMAGE)
            && (ol->descs[1].flags & OVERLAY_DESC_HAS_IMAGE)
            && ol->descs[0].image_index == 0 && ol->descs[1].image_index == 1,
            "shared button image did not use the first page slot");
      CHECK(!(ol->descs[2].flags & OVERLAY_DESC_HAS_IMAGE)
            && BIT256_GET(ol->descs[2].button_mask, RETRO_DEVICE_ID_JOYPAD_X),
            "hidden artwork must keep its input binding");
      CHECK(!strcmp(ol->name, "ol0")
            && ol->x == 0.125f && ol->y == 0.25f
            && ol->w == 0.5f && ol->h == 0.75f,
            "overlay name or rectangle lost during viewport parsing");
      CHECK(BIT256_GET(ol->descs[0].button_mask, RETRO_DEVICE_ID_JOYPAD_A)
            && BIT256_GET(ol->descs[0].button_mask, RETRO_DEVICE_ID_JOYPAD_B),
            "legacy button aliases not resolved");
      CHECK(ol->descs[1].retro_key_idx == RETROK_SPACE, "keyboard name length");
      CHECK((ol->flags & OVERLAY_HAS_VIEWPORT)
            && ol->viewport.x == 0.25f && ol->viewport.y == 0.5f
            && ol->viewport.w == 0.75f && ol->viewport.h == 1.0f,
            "viewport field parsing");
   }
   if (check_eightway && data->size && data->overlays[0].size)
   {
      const overlay_eightway_config_t *e = data->overlays[0].descs[0].eightway_config;
      CHECK(e && BIT256_GET(e->up, RETRO_DEVICE_ID_JOYPAD_A)
            && BIT256_GET(e->up, RETRO_DEVICE_ID_JOYPAD_B)
            && !BIT256_GET(e->up, RETRO_DEVICE_ID_JOYPAD_UP)
            && !BIT256_GET(e->left, RETRO_DEVICE_ID_JOYPAD_LEFT)
            && BIT256_GET(e->up_right, RETRO_DEVICE_ID_JOYPAD_A)
            && BIT256_GET(e->up_right, RETRO_DEVICE_ID_JOYPAD_RIGHT),
            "eightway direction overrides or diagonal masks differ");
   }
   config_file_free(data->editable_conf);
   loaded_overlays = (unsigned)data->size;
   loaded_descs    = 0;
   for (i = 0; i < data->size; i++)
      loaded_descs += (unsigned)data->overlays[i].size;

   for (i = 0; i < data->size; i++)
      input_overlay_free_overlay(&data->overlays[i]);
   free(data->overlays);
   free(data->overlay_path);
   /* The real consumer (input_overlay_loaded in
    * input/input_driver.c) releases the image list here: the
    * successful hand-off transfers it, like the overlays and the
    * path above.  The stub used to leave it alone, which is why
    * this oracle could not see a second release of the same list
    * in the loader's cleanup. */
   for (i = 0; i < data->image_count; i++)
   {
      free(data->image_list[i].anim.data);
   }
   free(data->image_list);
   data->image_list = NULL;
   free(data);
}

/* Runs a full load, returning how many handler invocations it took.
 * @step is the virtual clock step per observation. */
static unsigned run_load(unsigned overlays, unsigned descs,
      retro_time_t step)
{
   char cfg[512];
   unsigned ticks = 0;

   snprintf(cfg, sizeof(cfg), "%s/ol.cfg", fixture_dir);
   if (!write_fixture(cfg, overlays, descs))
   {
      CHECK(false, "fixture write failed");
      return 0;
   }

   loaded_overlays = 0;
   loaded_descs    = 0;
   images_loaded   = 0;

   task_queue_init(false, NULL);

   clock_now  = 0;
   clock_step = step;

   if (!task_push_overlay_load_default(overlay_cb, cfg,
            (game_style << OVERLAY_LOADER_BUTTON_SHIFT)
            | (disable_motion ? OVERLAY_LOADER_NO_ANIM : 0), NULL))
   {
      CHECK(false, "overlay task push failed");
      task_queue_deinit();
      return 0;
   }

   while (queue_busy() && ticks < 100000)
   {
      task_queue_check();
      ticks++;
   }

   task_queue_deinit();
   release_tracked_images();
   return ticks;
}

/* Reads of the pack's image files: opens through the VFS, and the
 * decode by path's own */
static struct retro_vfs_file_handle *counting_open(const char *path,
      unsigned mode, unsigned hints)
{
   if (strstr(path, "still.png"))
      still_opens++;
   if (strstr(path, "anim.png"))
      anim_opens++;
   return (struct retro_vfs_file_handle*)
      retro_vfs_file_open_impl(path, mode, hints);
}

static unsigned anim_kept, anim_null;
static void anim_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   overlay_task_data_t *data = (overlay_task_data_t*)task_data;
   unsigned i;
   if (data && data->image_list)
      for (i = 0; i < data->image_count; i++)
      {
         const overlay_anim_src_t *src = &data->image_list[i].anim;
         if (i == 1 && src->data && src->len == 8 &&
               memcmp(src->data, "\x89PNGanim", 8) == 0)
            anim_kept++;
         if (!src->data)
            anim_null++;
      }
   overlay_cb(task, task_data, user_data, err);
}

/* ------------------------------------------------------------------ */
/* Lanes                                                               */
/* ------------------------------------------------------------------ */

/* flags 0: the animated file is read once and its bytes kept.
 * OVERLAY_LOADER_NO_ANIM: it is read once and loads a still. */
static void lane_anim_files(unsigned flags)
{
   bool no_anim = (flags & OVERLAY_LOADER_NO_ANIM) != 0;
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;
   char cfg[512], path[512];
   unsigned had = failures, ticks = 0;
   FILE *f;
   const char *names[2] = { "still.png", "anim.png" };
   const char *bytes[2] = { "\x89PNG", "\x89PNGanim" };
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      snprintf(path, sizeof(path), "%s/%s", fixture_dir, names[i]);
      if ((f = fopen(path, "wb")))
      {
         fwrite(bytes[i], 1, strlen(bytes[i]), f);
         fclose(f);
      }
   }
   snprintf(cfg, sizeof(cfg), "%s/anim.cfg", fixture_dir);
   if (!(f = fopen(cfg, "wb")))
   {
      CHECK(false, "fixture write failed");
      return;
   }
   fprintf(f, "overlays = 1\n");
   fprintf(f, "overlay0_name = ol0\n");
   fprintf(f, "overlay0_full_screen = true\n");
   fprintf(f, "overlay0_rect = \"0.0,0.0,1.0,1.0\"\n");
   fprintf(f, "overlay0_overlay = still.png\n");
   fprintf(f, "overlay0_descs = 2\n");
   fprintf(f, "overlay0_desc0 = \"a,0.5,0.5,rect,0.1,0.1\"\n");
   fprintf(f, "overlay0_desc0_overlay = anim.png\n");
   fprintf(f, "overlay0_desc1 = \"b,0.2,0.2,rect,0.1,0.1\"\n");
   fprintf(f, "overlay0_desc1_overlay = still.png\n");
   fclose(f);

   memset(&iface, 0, sizeof(iface));
   iface.open                       = counting_open;
   info.required_interface_version  = FILESTREAM_REQUIRED_VFS_VERSION;
   info.iface                       = &iface;
   filestream_vfs_init(&info);
   still_opens = anim_opens = anim_kept = anim_null = 0;

   task_queue_init(false, NULL);
   clock_now  = 0;
   clock_step = 0;
   if (task_push_overlay_load_default(anim_cb, cfg, flags, NULL))
      while (queue_busy() && ticks < 100000)
      {
         task_queue_check();
         ticks++;
      }
   task_queue_deinit();
   release_tracked_images();
   info.iface = NULL;
   filestream_vfs_init(&info);

   CHECK(still_opens == 1, "a still was read %u times, wanted 1",
         still_opens);
   CHECK(anim_opens == 1, "an animated file was read %u times, wanted 1",
         anim_opens);
   CHECK(anim_kept == (no_anim ? 0u : 1u)
         && anim_null == (no_anim ? 2u : 1u),
         "the pack kept %u animations and %u stills, wanted %u and %u",
         anim_kept, anim_null, no_anim ? 0 : 1, no_anim ? 2 : 1);

   if (failures == had)
      fprintf(stderr, "[pass] %s lane\n",
            no_anim ? "animations-off" : "one-read");
}

/* A load that fails retires: its callback runs once, with no overlay. */
static unsigned error_cb_calls;
static void error_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   error_cb_calls++;
   overlay_cb(task, task_data, user_data, err);
}

static void lane_error_retires(void)
{
   char     cfg[512];
   unsigned had   = failures;
   unsigned ticks = 0;
   FILE    *f;

   snprintf(cfg, sizeof(cfg), "%s/bad.cfg", fixture_dir);
   if (!(f = fopen(cfg, "wb")))
   {
      CHECK(false, "fixture write failed");
      return;
   }
   /* One descriptor with two of its six fields. */
   fprintf(f, "overlays = 1\n");
   fprintf(f, "overlay0_name = ol0\n");
   fprintf(f, "overlay0_full_screen = true\n");
   fprintf(f, "overlay0_rect = \"0.0,0.0,1.0,1.0\"\n");
   fprintf(f, "overlay0_overlay = img.png\n");
   fprintf(f, "overlay0_descs = 1\n");
   fprintf(f, "overlay0_desc0 = \"a,0.5\"\n");
   fclose(f);

   error_cb_calls  = 0;
   loaded_overlays = 0;
   task_queue_init(false, NULL);
   clock_now  = 0;
   clock_step = 0;
   CHECK(task_push_overlay_load_default(error_cb, cfg, 0, NULL),
         "overlay task push failed");
   while (queue_busy() && ticks < 100000)
   {
      task_queue_check();
      ticks++;
   }
   /* The retire runs on the check after the handler finished. */
   task_queue_check();
   task_queue_deinit();
   release_tracked_images();

   CHECK(ticks < 100000, "a failed load never retired (%u checks)", ticks);
   CHECK(error_cb_calls == 1, "callback ran %u times, wanted 1",
         error_cb_calls);
   CHECK(loaded_overlays == 0, "a failed load handed over %u overlays",
         loaded_overlays);
   if (failures == had)
      fprintf(stderr, "[pass] error lane: a failed load retires (%u checks)\n",
            ticks);
}

static void lane_completeness(void)
{
   unsigned had = failures;

   /* Step 0: a clock that never advances, so the window never
    * expires and the loader runs unpaced - the fast path. */
   run_load(2, 6, 0);

   CHECK(loaded_overlays == 2, "loaded %u overlays, wanted 2",
         loaded_overlays);
   CHECK(loaded_descs == 12, "loaded %u descs, wanted 12",
         loaded_descs);

   if (failures == had)
      fprintf(stderr, "[pass] completeness lane\n");
}

static void lane_paced_matches_unpaced(void)
{
   unsigned had = failures;
   unsigned unpaced_ticks, paced_ticks;
   unsigned unpaced_overlays, unpaced_descs;

   unpaced_ticks    = run_load(3, 8, 0);
   unpaced_overlays = loaded_overlays;
   unpaced_descs    = loaded_descs;

   paced_ticks      = run_load(3, 8, VIRTUAL_CLOCK_STEP);

   CHECK(loaded_overlays == unpaced_overlays
         && loaded_descs == unpaced_descs,
         "paced load produced %u/%u, unpaced produced %u/%u",
         loaded_overlays, loaded_descs,
         unpaced_overlays, unpaced_descs);
   CHECK(paced_ticks > unpaced_ticks,
         "pacing did not spread the work: %u ticks paced vs %u "
         "unpaced", paced_ticks, unpaced_ticks);

   if (failures == had)
      fprintf(stderr,
            "[pass] pacing lane (%u ticks paced vs %u unpaced)\n",
            paced_ticks, unpaced_ticks);
}

static void lane_work_per_tick_does_not_scale(void)
{
   unsigned had = failures;
   unsigned small_ticks, large_ticks;
   unsigned small_descs, large_descs;
   double small_per_tick, large_per_tick;

   small_ticks = run_load(1, 8, VIRTUAL_CLOCK_STEP);
   small_descs = loaded_descs;

   large_ticks = run_load(1, 32, VIRTUAL_CLOCK_STEP);
   large_descs = loaded_descs;

   CHECK(small_descs == 8 && large_descs == 32,
         "fixtures did not load fully (%u, %u)",
         small_descs, large_descs);
   if (!small_ticks || !large_ticks)
   {
      CHECK(false, "no invocations recorded");
      return;
   }

   small_per_tick = (double)small_descs / (double)small_ticks;
   large_per_tick = (double)large_descs / (double)large_ticks;

   /* The defect this replaces chunked by size/2, so descriptors per
    * invocation grew linearly with the overlay: quadrupling the
    * count quadrupled what one invocation did.  Budgeted pacing
    * keeps it flat, so allow only a small margin. */
   CHECK(large_per_tick < small_per_tick * 2.0,
         "work per invocation scales with size: %.2f descs/tick at "
         "8 descs vs %.2f at 32", small_per_tick, large_per_tick);

   if (failures == had)
      fprintf(stderr, "[pass] scaling lane (%.2f vs %.2f descs/tick)\n",
            small_per_tick, large_per_tick);
}

static void lane_exhausted_window_progresses(void)
{
   unsigned had = failures;
   unsigned ticks;

   /* A step far larger than the whole window: every budget check
    * fails immediately, so only the guaranteed item per phase is
    * made.  The load must still complete rather than stall. */
   ticks = run_load(1, 10, 100000);

   CHECK(loaded_descs == 10,
         "exhausted-window load produced %u descs, wanted 10",
         loaded_descs);
   CHECK(ticks > 0 && ticks < 100000, "load did not terminate");

   if (failures == had)
      fprintf(stderr,
            "[pass] exhausted-window lane (%u ticks)\n", ticks);
}

/* A pack of @distinct images over @overlays overlays: each overlay's
 * base and its descs cycle through them, so every image is named more
 * than once */
/* A task can leave the running list before the worker hands its
 * completion to the main thread. Drain through the queue's wait path. */
static bool predecode_wait(void *userdata)
{
   unsigned *ticks = (unsigned*)userdata;
   return ++*ticks < 1000000;
}

static void lane_predecode(void)
{
   char cfg[512], path[512];
   unsigned had = failures, ticks = 0, o, d, i;
   unsigned distinct = 6, overlays = 2, descs = 8, unthreaded_loaded;
   FILE *f;

   for (i = 0; i < distinct; i++)
   {
      snprintf(path, sizeof(path), "%s/p%u.png", fixture_dir, i);
      if ((f = fopen(path, "wb")))
      {
         fputc(0, f);
         fclose(f);
      }
   }
   snprintf(cfg, sizeof(cfg), "%s/pre.cfg", fixture_dir);
   if (!(f = fopen(cfg, "wb")))
   {
      CHECK(false, "fixture write failed");
      return;
   }
   fprintf(f, "overlays = %u\n", overlays);
   for (o = 0; o < overlays; o++)
   {
      fprintf(f, "overlay%u_name = ol%u\n", o, o);
      fprintf(f, "overlay%u_full_screen = true\n", o);
      fprintf(f, "overlay%u_rect = \"0.0,0.0,1.0,1.0\"\n", o);
      fprintf(f, "overlay%u_overlay = p%u.png\n", o, o % distinct);
      fprintf(f, "overlay%u_descs = %u\n", o, descs);
      for (d = 0; d < descs; d++)
      {
         fprintf(f, "overlay%u_desc%u = \"a,0.5,0.5,rect,0.1,0.1\"\n",
               o, d);
         fprintf(f, "overlay%u_desc%u_overlay = p%u.png\n", o, d,
               (o + d) % distinct);
      }
   }
   fclose(f);

   for (i = 0; i < 2; i++)
   {
      bool threaded = i == 1;
      loaded_overlays = loaded_descs = images_loaded = 0;
      decode_threads  = 0;
      ticks           = 0;
      task_queue_init(threaded, NULL);
      clock_now  = 0;
      clock_step = 0;
      if (task_push_overlay_load_default(overlay_cb, cfg, 0, NULL))
         task_queue_wait(predecode_wait, &ticks);
      task_queue_deinit();
      release_tracked_images();
      CHECK(loaded_overlays == overlays && loaded_descs == overlays * descs,
            "%s load produced %u overlays and %u descs",
            threaded ? "a threaded" : "an unthreaded",
            loaded_overlays, loaded_descs);
      CHECK(images_loaded == distinct,
            "%s load decoded %u images for %u distinct",
            threaded ? "a threaded" : "an unthreaded",
            images_loaded, distinct);
      if (!threaded)
         unthreaded_loaded = images_loaded;
      else
         CHECK(decode_threads > 1,
               "a threaded load decoded its pack on %u thread(s)",
               decode_threads);
   }
   (void)unthreaded_loaded;

   /* The background transfers to the page before the bad rectangle
    * stops loading. The other image still belongs to the batch. */
   if (!(f = fopen(cfg, "wb")))
   {
      CHECK(false, "partial batch fixture write failed");
      return;
   }
   fputs("overlays = 1\noverlay0_overlay = p0.png\noverlay0_descs = 1\n"
         "overlay0_desc0_overlay = p1.png\noverlay0_rect = \"0,0\"\n", f);
   fclose(f);
   check_partial_batch = true;
   ticks = loaded_overlays = images_loaded = 0;
   task_queue_init(true, NULL);
   if (task_push_overlay_load_default(overlay_cb, cfg, 0, NULL))
      task_queue_wait(predecode_wait, &ticks);
   task_queue_deinit();
   check_partial_batch = false;
   CHECK(ticks < 1000000 && !loaded_overlays && images_loaded == 2,
         "partial batch failed to retire after decoding both images");
   CHECK(tracked_count == 2 && !tracked_pixels[0] && !tracked_pixels[1],
         "partial batch retained pixels");
   release_tracked_images();

   if (failures == had)
      fprintf(stderr, "[pass] predecode lane (%u threads)\n",
            decode_threads);
}

static void lane_motion_time(void)
{
   struct overlay_v2_motion m;
   memset(&m, 0, sizeof(m));
   {
      input_overlay_state_t state, old;
      struct overlay page;
      uint32_t released = 1u << RETRO_DEVICE_ID_JOYPAD_R2;
      memset(&page, 0, sizeof(page));
      page.flags = OVERLAY_HAS_TRAVEL;
      page.size = 1;
      page.motions = &m;
      memset(&state, 0, sizeof(state));
      m.digital_threshold = 90;
      m.travel = state.triggers[1] = 16383;
      input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_R2);
      CHECK(!BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_R2) &&
            state.triggers[1] == 16383, "half travel must stay analog");
      m.travel = state.triggers[1] = 30000;
      input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_R2);
      CHECK(BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_R2) &&
            !BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_L2) &&
            state.triggers[1] == 30000, "digital click changed pressure");
      BIT256_CLEAR_ALL(state.buttons);
      m.travel = 27000;
      CHECK(!input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_R2),
            "held trigger repeated click");
      CHECK(BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_R2), "trigger chatter");
      old = state;
      BIT256_CLEAR_ALL(state.buttons);
      m.travel = 25000;
      input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_R2);
      CHECK(!BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_R2), "trigger release");
      CHECK(!input_overlay_feedback_changed(&state, &old, released, NULL),
            "trigger release vibrated");
      BIT256_SET(state.buttons, RETRO_DEVICE_ID_JOYPAD_X);
      CHECK(input_overlay_feedback_changed(&state, &old, released, NULL),
            "handbrake click lost on trigger release");
      BIT256_CLEAR_ALL(state.buttons);
      BIT256_SET(state.buttons, 33);
      CHECK(input_overlay_feedback_changed(&state, &old, released, NULL),
            "command lost on trigger release");
      BIT256_CLEAR_ALL(state.buttons);
      {
         struct overlay_desc slide;
         input_bits_t mask;
         memset(&slide, 0, sizeof(slide));
         slide.y_hitbox = 0.625f;
         slide.range_y_hitbox = 0.25f;
         CHECK(input_overlay_slide_travel(&slide, 0.875f) == 0 &&
               input_overlay_slide_travel(&slide, 0.625f) == 16383 &&
               input_overlay_slide_travel(&slide, 0.375f) == 32767 &&
               input_overlay_slide_travel(&slide, 0.125f) == 32767,
               "slide ignores adjusted touch bounds");
         BIT256_CLEAR_ALL(mask);
         BIT256_SET(mask, RETRO_DEVICE_ID_JOYPAD_A);
         BIT256_SET(mask, 33);
         BIT256_SET(old.buttons, RETRO_DEVICE_ID_JOYPAD_A);
         BIT256_SET(old.buttons, 33);
         CHECK(!input_overlay_feedback_changed(&state, &old, released, &mask),
               "slide chord release vibrated");
         BIT256_SET(state.buttons, 34);
         CHECK(input_overlay_feedback_changed(&state, &old, released, &mask),
               "slide release swallowed another click");
         BIT256_CLEAR_ALL(state.buttons);
      }
      m.digital_threshold = 100;
      m.travel = 32767;
      input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_L2);
      CHECK(BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_L2), "left trigger full lock");
      m.latched = m.toggle_down = true;
      m.held_travel = 16383;
      m.depth = 15;
      m.visual_scale = 0.85f;
      input_overlay_reset_travel(&page);
      CHECK(!m.latched && !m.toggle_down && !m.held_travel && !m.digital_pressed && !m.travel &&
            m.visual_scale == 1.0f && m.digital_threshold == 100,
            "cached page retained a pressed trigger");
      m.travel = 31000;
      BIT256_CLEAR_ALL(state.buttons);
      input_overlay_trigger_click(&state, &m, OVERLAY_TYPE_ANALOG_L2);
      CHECK(!BIT256_GET(state.buttons, RETRO_DEVICE_ID_JOYPAD_L2),
            "new touch inherited the previous trigger latch");
   }
   m.threshold = 50;
   m.travel = 15000;
   CHECK(!overlay_v2_detent(&m) && !m.latched, "early threshold");
   m.travel = 16383;
   CHECK(overlay_v2_detent(&m) && m.latched, "half travel");
   m.travel = 15000;
   CHECK(!overlay_v2_detent(&m) && m.latched, "threshold chatter");
   m.travel = 32767;
   CHECK(!overlay_v2_detent(&m) && m.latched, "duplicate tick");
   m.travel = 12000;
   CHECK(!overlay_v2_detent(&m) && !m.latched, "release threshold");
   m.travel = 32767;
   CHECK(overlay_v2_detent(&m), "detent must re-arm");
   m.travel = 0;
   CHECK(!overlay_v2_detent(&m) && !m.latched, "lift");
   m.duration_ms = 80;
   m.scale = 1.5f;
   m.opacity = 0.5f;
   overlay_v2_motion_sample(&m, 1000000, true);
   CHECK(m.visual_scale == 1.0f && m.visual_opacity == 1.0f, "press starts at rest");
   overlay_v2_motion_sample(&m, 1040000, false);
   CHECK(m.visual_scale == 1.25f && m.visual_opacity == 0.75f, "midpress reversal");
   overlay_v2_motion_sample(&m, 1060000, true);
   CHECK(m.visual_scale == 1.125f && m.visual_opacity == 0.875f, "midrelease reversal");
   overlay_v2_motion_sample(&m, 1200000, true);
   CHECK(m.visual_scale == 1.5f && m.visual_opacity == 0.5f, "held animation limit");
   m.loop = true;
   m.started = false;
   m.phase_us = 0;
   overlay_v2_motion_sample(&m, 0, false);
   overlay_v2_motion_sample(&m, 120000, false);
   CHECK(m.visual_scale == 1.25f, "loop reverse leg");
   CHECK(overlay_v2_effect_speed("201") == 100 && overlay_v2_effect_speed("25x") == 100 &&
         overlay_v2_effect_speed(NULL) == 100, "invalid speed");
   CHECK(overlay_v2_rainbow_rgb(8000000, 12000) == 0x40ff40 &&
         overlay_v2_rainbow_rgb(2000000, 1500) == 0x4040ff &&
         overlay_v2_rainbow_rgb(0, 3000) == 0xff4040 &&
         overlay_v2_rainbow_rgb(2000000, 3000) == 0x40ff40 &&
         overlay_v2_rainbow_rgb(4000000, 3000) == 0x4040ff &&
         overlay_v2_rainbow_rgb(5999999, 3000) == 0xff4041, "hue cycle");
   overlay_v2_motion_sample(&m, (int64_t)172800 * 1000000, false);
   CHECK(m.visual_scale == 1.0f, "loop long pause");
}

static void lane_preferred_gamepad(void)
{
   static const char sega[] = "Sega - Master System - Mark III|Sega - Mega Drive - Genesis";
   static const char gb[] = "Nintendo - Game Boy|Nintendo - Game Boy Color";
   static const char snes[] = "Nintendo - Super Nintendo Entertainment System|Nintendo - Sufami Turbo|Nintendo - Satellaview";
   static const char *const cases[][4] = {
      { "Nintendo - Game Boy Color.lpl", sega, "md", "builtin:game-boy" },
      { "Sony - PlayStation", NULL, "bin", "builtin:playstation" },
      { NULL, "Atari - 8-bit", "bin", "builtin:computer" },
      { NULL, "Atari - Jaguar", "bin", "builtin:jaguar" },
      { NULL, "Casio - Loopy", "bin", "builtin:loopy" },
      { NULL, "Cave Story", "bin", "builtin:cave-story" },
      { NULL, "Hartung - Game Master", "bin", "builtin:game-master" },
      { NULL, "Sega - SG-1000", "bin", "builtin:sg1000" },
      { NULL, "Vircon32", "bin", "builtin:vircon32" },
      { NULL, "Philips - CD-i", "chd", "builtin:cdi" },
      { NULL, "Nintendo - Wii", "bin", "builtin:wii" },
      { NULL, "Sony - PlayStation 2", "bin", "builtin:playstation" },
      { NULL, "Nintendo - Wii U", "bin", "builtin:dual-analog" },
      { NULL, "retropad", "bin", "builtin:neo-retropad" },
      { NULL, "Nintendo - GameCube|Nintendo - Wii", "wbfs", "builtin:wii" },
      { NULL, gb, "zip", "builtin:game-boy" },
      { NULL, snes, NULL, "builtin:snes" },
      { "Custom.lpl", sega, "MD", "builtin:genesis" },
      { NULL, sega, "sms", "builtin:sms" },
      { NULL, sega, "bin", OVERLAY_V2_BUILTIN_PATH },
      { NULL, sega, "gbc", OVERLAY_V2_BUILTIN_PATH },
      { NULL, "Unknown|Nintendo - Game Boy", "zip", OVERLAY_V2_BUILTIN_PATH },
      { NULL, "Nintendo - Game Boy|Nintendo - Game Boy Advance", "gba", "builtin:gba" },
      { "Nintendo - Family Computer Disk System.lpl", NULL, "fds", "builtin:nes" },
      { NULL, "Nintendo - Nintendo Entertainment System", "zip", "builtin:nes" },
      { NULL, "Sega - Game Gear", "gg", "builtin:sms" },
      { NULL, "NEC - PC Engine SuperGrafx|NEC - PC Engine - TurboGrafx 16|NEC - PC Engine CD - TurboGrafx-CD", "chd", "builtin:pce" },
      { NULL, "SNK - Neo Geo Pocket|SNK - Neo Geo Pocket Color", "zip", "builtin:ngp" },
      { "Atari - Lynx.lpl", NULL, "lnx", "builtin:lynx" },
      { "FBNeo - Arcade Games.lpl", NULL, "zip", "builtin:arcade-6" },
      { NULL, "MAME 2003-Plus", "zip", "builtin:arcade-6" },
      { NULL, "MAME - Software List", "zip", OVERLAY_V2_BUILTIN_PATH },
      { NULL, "Nintendo - Nintendo 64|Nintendo - Nintendo 64DD", "zip", "builtin:n64" },
      { NULL, "Sega - Dreamcast|Sega - Naomi", "gdi", "builtin:dreamcast" },
      { NULL, "Sega - Dreamcast|Sega - Naomi", "chd", OVERLAY_V2_BUILTIN_PATH },
      { "Sega - Dreamcast.lpl", "Sega - Dreamcast|Sega - Naomi", "chd", "builtin:dreamcast" },
      { NULL, "Sega - Saturn", "chd", "builtin:saturn" },
      { NULL, "Sony - PlayStation Portable", "iso", "builtin:psp" },
      { NULL, "Nintendo - GameCube|Nintendo - Wii", "gcm", "builtin:gamecube" },
      { NULL, "Nintendo - GameCube|Nintendo - Wii", "iso", OVERLAY_V2_BUILTIN_PATH },
      { "Nintendo - GameCube.lpl", "Nintendo - GameCube|Nintendo - Wii", "rvz", "builtin:gamecube" },
      { NULL, "Nintendo - Nintendo DS|Nintendo - Nintendo DS (Download Play)|Nintendo - Nintendo DSi|Nintendo - Nintendo DSi Decrypted|Nintendo - Nintendo DSi (Digital)", "zip", "builtin:ds" },
      { NULL, "Nintendo - Nintendo 3DS", "3ds", "builtin:3ds" },
      { "Atari - 2600.lpl", NULL, "bin", "builtin:2600" },
      { NULL, "Atari - 7800", "a78", "builtin:7800" },
      { NULL, "GCE - Vectrex", "vec", "builtin:vectrex" },
      { NULL, "Bandai - WonderSwan|Bandai - WonderSwan Color", "zip", "builtin:wswan" },
      { NULL, "Nintendo - Virtual Boy", "vb", "builtin:virtual-boy" },
      { "Nintendo - Pokemon Mini.lpl", NULL, "min", "builtin:pokemini" },
      { "SNK - Neo Geo.lpl", "FBNeo - Arcade Games", "zip", "builtin:neogeo" },
      { NULL, "SNK - Neo Geo CD", "chd", "builtin:neogeo" },
      { NULL, "NEC - PC-FX", "cue", "builtin:pcfx" },
      { NULL, "The 3DO Company - 3DO", "iso", "builtin:3do" },
      { NULL, "GamePark - GP32", "fxe", "builtin:gp32" },
      { NULL, NULL, NULL, OVERLAY_V2_BUILTIN_PATH }
   };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      const char *path = overlay_builtin_preferred(OVERLAY_V2_BUILTIN_PATH,
            cases[i][0], cases[i][1], cases[i][2]);
      CHECK(path && overlay_builtin_find(path) && !strcmp(path, cases[i][3]),
            "incorrect automatic gamepad");
   }
   {
      char archive[320], member[384];
      FILE *file;
      snprintf(archive, sizeof(archive), "%s/overlays.zip", fixture_dir);
      snprintf(member, sizeof(member), "%s#gamepads/neo-retropad/neo-retropad.cfg", archive);
      CHECK(!strcmp(overlay_builtin_resolve(member, false), OVERLAY_V2_BUILTIN_PATH),
            "missing legacy gamepad archive");
      snprintf(member, sizeof(member), "%s#gamepads/flip_phone/flip_phone.cfg", archive);
      CHECK(!strcmp(overlay_builtin_resolve(member, false), "builtin:flip-phone"),
            "missing Flip Phone archive");
      CHECK(!strcmp(overlay_builtin_resolve("missing\\gamepads\\cdi_anim_portrait\\cdi.cfg",
                  false), "builtin:cdi"), "missing CD-i preset");
      CHECK(!overlay_builtin_stand_in(member, true)
            && !overlay_builtin_stand_in("customgamepads/flip_phone/flip_phone.cfg", false),
            "legacy preset matched outside its directory or category");
      CHECK(!strcmp(overlay_builtin_resolve("missing.zip#gamepads/flat/palm.cfg", false),
               "builtin:palm"), "missing Palm archive");
      CHECK(!strcmp(overlay_builtin_resolve("missing\\gamepads\\scummvm\\scummvm_mousemode.cfg",
                  false), "builtin:scummvm-mouse"), "missing ScummVM preset");
      CHECK(!strcmp(overlay_builtin_resolve("missing.zip#gamepads/flat/one-handed-v2.cfg", false),
               "builtin:one-handed-right"), "missing right hand preset");
      CHECK(!strcmp(overlay_builtin_resolve("missing\\gamepads\\flat\\one-handed-v2-left.cfg", false),
               "builtin:one-handed-left"), "missing left hand preset");
      CHECK(!overlay_builtin_stand_in("gamepads/flat/one-handed-v1.cfg", false),
            "different v1 shortcuts must not be remapped");
      /* Resolution only probes the container. Member reads belong to the loader. */
      file = fopen(archive, "wb");
      CHECK(file != NULL, "archive fixture unavailable");
      if (file)
      {
         fclose(file);
         CHECK(overlay_builtin_resolve(member, false) == member,
               "installed Flip Phone archive was replaced");
         snprintf(member, sizeof(member), "%s#gamepads/neo-retropad/neo-retropad.cfg", archive);
         CHECK(overlay_builtin_resolve(member, false) == member,
               "installed archive was replaced");
         remove(archive);
      }
   }
   CHECK(!strcmp(overlay_builtin_resolve("missing\\keyboards\\US-101\\US-101.cfg", true),
            OVERLAY_V2_OSK_PATH), "missing legacy keyboard");
   CHECK(!strcmp(overlay_builtin_resolve("custom.zip#keyboard.cfg", true),
            "custom.zip#keyboard.cfg"), "custom keyboard replaced");
   CHECK(!overlay_builtin_preferred("custom.cfg", NULL, gb, "gb"),
         "file preset lost named overlay lookup");
   CHECK(!strcmp(overlay_builtin_preferred("builtin:dual-analog", NULL, gb, "gb"),
            "builtin:dual-analog"), "explicit built-in gamepad was replaced");
}

static void lane_shape_style(void)
{
   const char *ref = "@shape/rounded-rect/e12f5780/192736ff/6";
   struct texture_image image;
   struct overlay_v2_style style;
   char round_trip[64];
   unsigned i;
   memset(&image, 0, sizeof(image));
   {
      struct texture_image a = {0}, b = {0};
      b.supports_rgba = true;
      CHECK(!input_overlay_v2_render_art(&a, "keyboard/0/A")
            && !input_overlay_v2_render_art(&a, "keyboard/4/A")
            && !input_overlay_v2_render_art(&a, "keyboard/1/")
            && !input_overlay_v2_render_art(&a, "keyboard/1/shift/")
            && !input_overlay_v2_render_art(&a, "keyboard/1/shift/11")
            && !input_overlay_v2_render_art(&a, "keyboard/1/shift/A")
            && !input_overlay_v2_render_art(&a, "keyboard/2/A?"),
            "invalid keyboard artwork accepted");
      CHECK(input_overlay_v2_render_art(&a, "keyboard/2/RET")
            && input_overlay_v2_render_art(&b, "keyboard/2/RET"),
            "wide Return key missing");
      if (a.pixels && b.pixels)
      {
         CHECK(a.width == 2 * a.height && a.width == b.width && a.height == b.height
               && !a.pixels[0] && (a.pixels[a.width * (a.height / 2) + a.width / 2] >> 24) == 255,
               "keycap size or coverage");
         for (i = 0; i < a.width * a.height; i++)
         {
            uint32_t c = a.pixels[i];
            if (b.pixels[i] != ((c & 0xff00ff00u) | ((c & 255) << 16) | ((c >> 16) & 255)))
               break;
         }
         CHECK(i == a.width * a.height, "keyboard channel order");
      }
      free(a.pixels);
      free(b.pixels);
   }
   for (i = 0; i < 10; i++)
   {
      struct texture_image a = {0}, b = {0};
      char shifted[32], plain[32];
      snprintf(shifted, sizeof(shifted), "keyboard/1/shift/%u", i);
      snprintf(plain, sizeof(plain), "keyboard/1/%u", i);
      CHECK(input_overlay_v2_render_art(&a, shifted)
            && input_overlay_v2_render_art(&b, plain)
            && a.width == b.width && a.height == b.height
            && memcmp(a.pixels, b.pixels, a.width * a.height * sizeof(uint32_t)),
            "number row and keypad must have distinct legends");
      free(a.pixels);
      free(b.pixels);
   }
   {
      uint32_t faces[OVERLAY_KEYBOARD_THEME_COUNT];
      for (i = 0; i < OVERLAY_KEYBOARD_THEME_COUNT; i++)
      {
         struct texture_image cap = {0};
         unsigned j;
         CHECK(input_overlay_v2_render_keyboard(&cap, "1/I", true, i),
               "theme render failed");
         if (!cap.pixels)
            break;
         faces[i] = cap.pixels[64*128 + 24];
         for (j = 0; j < i; j++)
            CHECK(faces[i] != faces[j], "duplicate keyboard palette");
         CHECK(!cap.pixels[0] && (cap.pixels[(128 + 64)*128 + 64] >> 24) == 255,
               "opaque legend and clear corners");
         CHECK(((faces[i] >> 24) < 255) == (i == OVERLAY_KEYBOARD_TRANSLUCENT),
               "only translucent key faces should show the background");
         free(cap.pixels);
      }
   }
   CHECK(input_overlay_v2_style_parse(ref, &style)
         && input_overlay_v2_style_format(&style, round_trip, sizeof(round_trip))
         && !strcmp(ref, round_trip), "style round trip failed");
   CHECK(style.radius == 27 && !style.gradient, "legacy radius changed");
   {
      struct texture_image a = {0}, b = {0};
      CHECK(input_overlay_v2_render_art_sized(&a, "capsule/161c32ff/ff7182ff/3", 160, 64)
            && input_overlay_v2_render_art_sized(&b, "capsule/161c32ff/ff7182ff/3/gradient", 160, 64),
            "capsule rendering failed");
      if (a.pixels && b.pixels)
      {
         CHECK(!a.pixels[0] && a.pixels[3 * 160 + 32] && a.pixels[32 * 160 + 3]
               && !a.pixels[8 * 160 + 8], "capsule end contour");
         CHECK(a.pixels[32 * 160 + 80] == b.pixels[32 * 160 + 80] &&
               a.pixels[8 * 160 + 80] != b.pixels[8 * 160 + 80], "gradient coverage");
         for (i = 0; i < 160 * 64; i++)
            CHECK((a.pixels[i] >> 24) == (b.pixels[i] >> 24), "gradient changed alpha");
         {
            unsigned mode;
            struct overlay_v2_style grad;
            char ref[80];
            CHECK(!input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/gradient/9/50", &grad)
                  && !input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/gradient/1/101", &grad),
                  "invalid gradient accepted");
            CHECK(!input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/s9", &grad)
                  && !input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/s1/s2", &grad),
                  "invalid finish accepted");
            CHECK(!input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/s1.101.30", &grad)
                  && !input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/s1.70.", &grad)
                  && !input_overlay_v2_style_parse("circle/161c32ff/ff7182ff/3/s1.70.101", &grad),
                  "invalid lighting accepted");
            {
               uint32_t base[32 * 32], lit[32 * 32];
               CHECK(input_overlay_v2_render_tile(base, "circle/161c32a0/ff7182ff/3/s1") &&
                     input_overlay_v2_render_tile(lit, "circle/161c32a0/ff7182ff/3/s1.50.0") &&
                     !memcmp(base, lit, sizeof(base)), "default lighting changed legacy pixels");
               CHECK(input_overlay_v2_render_tile(lit, "circle/161c32a0/ff7182ff/3/s1.100.0") &&
                     memcmp(base, lit, sizeof(base)), "missing gloss");
               CHECK(input_overlay_v2_render_tile(lit, "circle/161c32a0/ff7182ff/3/s1.50.100") &&
                     lit[16*32+16] > base[16*32+16], "missing illumination");
               for (i = 0; i < 32 * 32; i++)
                  if ((lit[i] >> 24) != (base[i] >> 24))
                     break;
               CHECK(i == 32 * 32, "lighting changed opacity");
            }
            for (mode = 1; mode < OVERLAY_FINISH_COUNT; mode++)
            {
               struct texture_image image = {0};
               CHECK(input_overlay_v2_style_parse("capsule/161c32ff/ff7182ff/3", &grad), "finish base");
               grad.finish = mode;
               CHECK(input_overlay_v2_style_format(&grad, ref, sizeof(ref)) &&
                     input_overlay_v2_style_parse(ref, &grad) &&
                     grad.finish == mode, "finish round trip");
               CHECK(input_overlay_v2_render_art_sized(&image, ref + 7, 160, 64), "finish rendering");
               if (image.pixels)
               {
                  CHECK(memcmp(image.pixels, a.pixels, 160 * 64 * sizeof(uint32_t)), "finish missing");
                  for (i = 0; i < 160 * 64; i++)
                     if ((image.pixels[i] >> 24) != (a.pixels[i] >> 24))
                        break;
                  CHECK(i == 160 * 64, "finish changed alpha");
                  free(image.pixels);
               }
            }
            for (mode = 1; mode < OVERLAY_GRADIENT_COUNT; mode++)
            {
               struct texture_image image = {0};
               image.supports_rgba = mode & 1;
               CHECK(input_overlay_v2_style_parse("capsule/161c32ff/ff7182ff/3", &grad), "gradient base");
               grad.gradient = mode;
               grad.strength = 70;
               CHECK(input_overlay_v2_style_format(&grad, ref, sizeof(ref)) &&
                     input_overlay_v2_style_parse(ref, &grad) &&
                     grad.gradient == mode && grad.strength == 70, "gradient round trip");
               CHECK(input_overlay_v2_render_art_sized(&image, ref + 7, 160, 64), "gradient rendering");
               if (image.pixels)
               {
                  for (i = 0; i < 160 * 64; i++)
                     if ((image.pixels[i] >> 24) != (a.pixels[i] >> 24))
                        break;
                  CHECK(i == 160 * 64, "directional gradient changed alpha");
                  free(image.pixels);
               }
            }
         }
      }
      free(a.pixels);
      free(b.pixels);
      memset(&a, 0, sizeof(a));
      CHECK(input_overlay_v2_render_art_sized(&a, "capsule", 3100, 3100)
            && !a.pixels[0] && a.pixels[1550 * 3100 + 1550], "large capsule coverage");
      free(a.pixels);
   }
   style.radius = 75;
   CHECK(input_overlay_v2_style_format(&style, round_trip, sizeof(round_trip))
         && input_overlay_v2_style_parse(round_trip, &style) && style.radius == 75,
         "radius round trip failed");
   CHECK(!input_overlay_v2_style_parse("rounded-rect/ffffffff/00ff00ff/4/101", &style)
         && !input_overlay_v2_style_parse("rounded-rect/ffffffff/00ff00ff/4/", &style)
         && !input_overlay_v2_style_parse("circle/ffffffff/00ff00ff/4/50", &style)
         && !input_overlay_v2_style_parse("@shape/square/1234", &style)
         && !input_overlay_v2_style_parse("circle/ffffffff/00ff00ff/101", &style),
         "malformed styles accepted");
   for (i = 0; i < 2; i++)
   {
      uint32_t center = i ? 0x80572fe1u : 0x80e12f57u;
      uint32_t stroke = i ? 0xff362719u : 0xff192736u;
      image.supports_rgba = (bool)i;
      CHECK(input_overlay_v2_render_art(&image, ref), "styled texture missing");
      if (image.pixels)
      {
         CHECK(image.pixels[64 * 128 + 64] == center
               && image.pixels[64 * 128 + 5] == stroke && !image.pixels[0],
               "style changed alpha, channel order, or contour");
         free(image.pixels);
         image.pixels = NULL;
      }
   }
}

bool overlay_editor_test(const char *dir);
bool overlay_editor_round_trip(const char *dir);
bool overlay_editor_include(const char *dir);

int main(void)
{

   if (!sample_fixture_make(fixture_dir, sizeof(fixture_dir), "overlay_fixture"))
   {
      fprintf(stderr, "fixture mkdir failed\n");
      return 1;
   }
   if (!write_dummy_image())
   {
      fprintf(stderr, "dummy image write failed\n");
      return 1;
   }

   check_game_style = true;
   for (game_style = 0; game_style <= 4; game_style++)
   {
      run_load(1, 6, 0);
      CHECK(loaded_descs == 6, "game style fixture failed to load");
   }
   game_style = 0;
   layout_token = "playstation";
   layout_expected = 3;
   run_load(1, 6, 0);
   CHECK(loaded_descs == 6, "explicit layout with global styling off");
   game_style = 2;
   run_load(1, 6, 0);
   CHECK(loaded_descs == 6, "explicit layout with conflicting global style");
   run_load(3, 6, 0);
   CHECK(loaded_descs == 18, "page override and inheritance");
   layout_expected = 0;
   layout_token = "unknown";
   run_load(1, 6, 0);
   CHECK(loaded_descs == 6, "unknown layout style must inherit");
   layout_token = NULL;
   game_style = 0;
   check_game_style = false;
   lane_preferred_gamepad();
   lane_shape_style();
   lane_motion_time();
   run_load(2, 0, 0);
   CHECK(loaded_overlays == 2 && !loaded_descs && !images_loaded,
         "blank pages must load without controls or artwork");
   check_bindings = true;
   run_load(1, 3, 0);
   CHECK(loaded_descs == 3, "binding descriptors missing");
   check_bindings = false;
   check_eightway = true;
   run_load(1, 1, 0);
   CHECK(loaded_descs == 1, "eightway descriptor missing");
   check_eightway = false;
   lane_completeness();
   lane_paced_matches_unpaced();
   lane_work_per_tick_does_not_scale();
   lane_exhausted_window_progresses();
   lane_anim_files(0);
   lane_anim_files(OVERLAY_LOADER_NO_ANIM);
   lane_error_retires();
   decode_lock = slock_new();
   lane_predecode();
   slock_free(decode_lock);
   decode_lock = NULL;

   check_targets = true;
   run_load(3, 2, 100000);
   CHECK(loaded_overlays == 3 && loaded_descs == 6, "page target load failed");
   missing_target = true;
   CHECK(run_load(3, 2, 0) < 100000 && !loaded_overlays,
         "missing target did not retire the task");
   missing_target = false;
   check_targets = false;

   check_rim = true;
   run_load(1, 2, 0);
   disable_motion = true;
   run_load(1, 2, 0);
   disable_motion = false;
   check_rim = false;
   check_stick = true;
   run_load(1, 2, 0);
   CHECK(loaded_descs == 2, "stick page missing");
   check_grip = true;
   run_load(1, 2, 0);
   grip_off = true;
   run_load(1, 2, 0);
   grip_off = false;
   check_grip = false;
   check_stick = false;
   check_capsule = true;
   run_load(1, 3, 0);
   check_capsule = false;
   check_secondary = true;
   run_load(1, 2, 0);
   CHECK(loaded_descs == 2, "secondary page missing");
   disable_motion = true;
   run_load(1, 2, 0);
   CHECK(loaded_descs == 2, "motion-off static page missing");
   disable_motion = false;
   check_secondary = false;
   loaded_overlays = loaded_descs = images_loaded = 0;
   task_queue_init(false, NULL);
   CHECK(task_push_overlay_load_default(overlay_cb, OVERLAY_V2_BUILTIN_PATH,
            0, NULL), "built-in preset unavailable");
   while (queue_busy())
      task_queue_check();
   task_queue_deinit();
   CHECK(loaded_overlays == 12 && loaded_descs == 304 && !images_loaded,
         "built-in controls incomplete or required external images");
   {
      /* No share is within reach here. Its config is the task's to read,
       * and only the default has something to stand in for it. */
      static const char *const paths[] = {
         "smb://nas/overlays/gamepads/neo-retropad/neo-retropad.cfg",
         "smb://nas/overlays/gamepads/other/other.cfg"
      };
      unsigned j;
      for (j = 0; j < ARRAY_SIZE(paths); j++)
      {
         CHECK(overlay_builtin_resolve(paths[j], false) == paths[j],
               "a share was asked for its overlay");
         loaded_overlays = loaded_descs = images_loaded = 0;
         task_queue_init(false, NULL);
         CHECK(task_push_overlay_load_default(overlay_cb, paths[j], 0, NULL),
               "config of a share was read before its task");
         while (queue_busy())
            task_queue_check();
         task_queue_deinit();
         CHECK(loaded_overlays == (j ? 0 : 12), "wrong stand-in");
      }
   }
   {
      static const unsigned expected[] = {304, 20, 28, 28, 28, 28, 20, 44, 44, 24, 20, 18, 20, 18, 20, 36, 32, 30, 32, 40, 30, 40, 34, 22, 20, 28, 34, 22, 24, 28, 26, 24, 28, 32, 34, 32, 30, 34, 34, 26, 30, 28, 24, 28, 30, 38, 48, 46, 24, 28, 20, 20, 26, 44, 22, 30, 26, 10, 216, 216};
      unsigned pad;
      CHECK(ARRAY_SIZE(expected) == ARRAY_SIZE(overlay_builtin_pads), "missing built-in counts");
      for (pad = 1; pad < ARRAY_SIZE(overlay_builtin_pads) && pad < ARRAY_SIZE(expected); pad++)
      {
         loaded_overlays = loaded_descs = images_loaded = 0;
         task_queue_init(false, NULL);
         CHECK(task_push_overlay_load_default(overlay_cb, overlay_builtin_pads[pad].path,
                  0, NULL), "built-in gamepad unavailable");
         while (queue_busy())
            task_queue_check();
         task_queue_deinit();
         CHECK(loaded_overlays == (!strncmp(overlay_builtin_pads[pad].path, "builtin:one-handed-", 19)
                  ? 8 : (!strcmp(overlay_builtin_pads[pad].path, "builtin:palm")
                  || !strcmp(overlay_builtin_pads[pad].path, "builtin:scummvm-mouse")) ? 4 : 2)
               && loaded_descs == expected[pad]
               && !images_loaded, "%s pages incomplete or required external images",
               overlay_builtin_pads[pad].path);
      }
   }
   {
      unsigned key;
      for (key = 0; key <= ARRAY_SIZE(overlay_builtin_keyboards) + 1; key++)
      {
         keyboard_theme = key % OVERLAY_KEYBOARD_THEME_COUNT;
         disable_motion = key == ARRAY_SIZE(overlay_builtin_keyboards);
         loaded_overlays = loaded_descs = images_loaded = 0;
         task_queue_init(false, NULL);
         CHECK(task_push_overlay_load_default(overlay_cb,
                  overlay_builtin_keyboards[key % ARRAY_SIZE(overlay_builtin_keyboards)].path,
                  OVERLAY_LOADER_IS_OSK | (disable_motion ? OVERLAY_LOADER_NO_ANIM : 0)
                  | (keyboard_theme << OVERLAY_LOADER_THEME_SHIFT)
                  | (key <= ARRAY_SIZE(overlay_builtin_keyboards) ? OVERLAY_LOADER_KEY_LEGENDS : 0),
                  NULL), "built-in keyboard unavailable");
         while (queue_busy())
            task_queue_check();
         task_queue_deinit();
         CHECK(loaded_overlays == 2 && loaded_descs == 113 && !images_loaded,
               "keyboard incomplete or required external images");
      }
   }
   disable_motion = false;
   editor_lane = true;
   {
      uint8_t state = 0;
      CHECK(overlay_stick_level(OVERLAY_GATE_CIRCLE, .6f, -.8f) == 255, "circle rim");
      CHECK(overlay_stick_level(OVERLAY_GATE_OCTAGON, .707f, .707f) == 255, "octagon rim");
      CHECK(overlay_stick_tint(0xffffffu, 0) == 0x808080u, "idle brightness");
      CHECK(overlay_stick_tint(0xab1234u, 255) == 0xab1234u, "full brightness preserves hue");
      CHECK(overlay_stick_gate_step(&state, OVERLAY_GATE_SQUARE, 255, 1, 0), "enter rim");
      CHECK(!overlay_stick_gate_step(&state, OVERLAY_GATE_SQUARE, 235, .92f, 0), "stay above release threshold");
      CHECK(!overlay_stick_gate_step(&state, OVERLAY_GATE_SQUARE, 255, 1, 0), "held rim");
      CHECK(!overlay_stick_gate_step(&state, OVERLAY_GATE_SQUARE, 0, 0, 0), "silent release");
      CHECK(overlay_stick_gate_step(&state, OVERLAY_GATE_EIGHT, 255, 1, 0), "enter direction");
      CHECK(!overlay_stick_gate_step(&state, OVERLAY_GATE_EIGHT, 255, 1, 0), "held direction");
      CHECK(overlay_stick_gate_step(&state, OVERLAY_GATE_EIGHT, 255, 1, -1), "change to diagonal");
   }
   {
      struct overlay_stick_settings s = {0};
      struct overlay_stick_return state = {0};
      float x = 1, y = -0.5f;
      s.spring = 50;
      overlay_stick_spring(&s, &state, 1000, true, &x, &y);
      overlay_stick_spring(&s, &state, 85000, false, &x, &y);
      CHECK(x < 0 && y == -0.5f*x, "light damping overshoots along the release axis");
      s.damping = 100;
      overlay_stick_spring(&s, &state, 86000, false, &x, &y);
      CHECK(x > 0 && x < 1, "critical damping stays on the release side");
      x = 0;
      y = 0.75f;
      overlay_stick_spring(&s, &state, 87000, true, &x, &y);
      overlay_stick_spring(&s, &state, 97000, false, &x, &y);
      CHECK(!x && y > 0 && y < 0.75f, "re-grab replaces the previous return");
      overlay_stick_spring(&s, &state, 1087000, false, &x, &y);
      CHECK(!x && !y && !state.x && !state.y, "settles exactly at rest");
   }
   {
      float x = 2, y = -1;
      overlay_stick_limit(OVERLAY_GATE_SQUARE, &x, &y);
      CHECK(x == 1 && y == -1, "legacy diagonal");
      x = 2;
      overlay_stick_limit(OVERLAY_GATE_CIRCLE, &x, &y);
      CHECK(fabs(x*x+y*y-1) < 0.00001 && x == -2*y, "circle preserves heading");
      x = 1;
      y = -0.5f;
      overlay_stick_limit(OVERLAY_GATE_OCTAGON, &x, &y);
      CHECK(fabs(x-y-1.414214) < 0.00001 && x == -2*y, "octagon corner");
      overlay_stick_limit(OVERLAY_GATE_FOUR, &x, &y);
      CHECK(x == 1 && !y, "four way excludes diagonals");
      x = -0.6f;
      y = 0.45f;
      overlay_stick_limit(OVERLAY_GATE_EIGHT, &x, &y);
      CHECK(fabs(x+0.75f) < 0.00001 && y == -x, "eight way partial diagonal");
   }
   {
      float ox, oy;
      overlay_stick_origin(50, 0.65f, 0.9f, 0.5f, 0.5f, 0.25f, 0.5f, &ox, &oy);
      CHECK(fabsf(ox - 0.575f) < 0.00001f && fabsf(oy - 0.7f) < 0.00001f,
            "partial recenter follows the elliptical zone perimeter");
      overlay_stick_origin(50, 0.6f, 0.5f, 0.5f, 0.5f, 0.25f, 0.5f, &ox, &oy);
      CHECK(ox == 0.6f && oy == 0.5f, "touch inside recenter zone starts neutral");
      overlay_stick_origin(100, 0.9f, 0.5f, 0.5f, 0.5f, 0.25f, 0.5f, &ox, &oy);
      CHECK(ox == 0.9f && oy == 0.5f, "floating origin includes extended reach");
   }
   {
      struct overlay_desc cap = {0};
      struct overlay_v2_motion m = {0};
      input_overlay_state_t state = {0};
      cap.range_x = 0.25f;
      cap.touch_mask = 1;
      m.toggle = 2;
      CHECK(input_overlay_toggle(&m, &cap, 1, false) && m.latched &&
            cap.delta_x > 0, "switch on");
      cap.touch_mask = 3;
      CHECK(!input_overlay_toggle(&m, &cap, 1, false) && m.latched,
            "second finger must not toggle again");
      cap.touch_mask = 0;
      CHECK(!input_overlay_toggle(&m, &cap, 1, false) && m.latched,
            "switch remains on after release");
      cap.touch_mask = 1;
      CHECK(input_overlay_toggle(&m, &cap, 1, false) && !m.latched &&
            cap.delta_x < 0, "switch off");
      m.toggle = 1;
      m.latched = true;
      CHECK(!input_overlay_toggle(&m, &cap, 1, true) && !m.latched &&
            !input_overlay_toggle(&m, &cap, 1, false), "blocked latch");
      m.toggle = 0;
      cap.type = OVERLAY_TYPE_ANALOG_RIGHT;
      cap.analog_saturate_pct = 1;
      cap.detents = 4;
      CHECK(!input_overlay_selector(&cap, &m, 0.5f, true), "selector starts centered");
      m.travel = input_overlay_selector(&cap, &m, 0.625f, false);
      input_overlay_hold_selector(&state, &cap, &m, 1, false);
      cap.touch_mask = 0;
      state.analog[2] = 0;
      input_overlay_hold_selector(&state, &cap, &m, 1, false);
      CHECK(state.analog[2] == 16383 && !state.analog[0] &&
            input_overlay_selector(&cap, &m, 0.3f, true) == 16383 &&
            !input_overlay_selector(&cap, &m, 0.175f, false), "selector resumes at stop");
   }
   {
      struct overlay_desc knob = {0};
      struct overlay_v2_style style;
      struct texture_image dial = {0};
      knob.range_x = knob.analog_saturate_pct = 1.0f;
      knob.detents = 4;
      knob.flags = OVERLAY_DESC_HORIZONTAL;
      CHECK(input_overlay_step_changed(&knob, 1, 1) &&
            !input_overlay_step_changed(&knob, 1, 1), "stable dial stop");
      knob.delta_x = 0.5f;
      CHECK(input_overlay_step_changed(&knob, 1, 1) &&
            !input_overlay_step_changed(&knob, 1, 1), "one click per detent change");
      CHECK(overlay_v2_track_tint(-1) == 0x373737 &&
            overlay_v2_track_tint(0) == 0x9b9b9b &&
            overlay_v2_track_tint(1) == 0xffffff, "rail brightness follows travel");
      CHECK(!input_overlay_steer(&knob, 0.15f, false) &&
            input_overlay_steer(&knob, 0.35f, false) == 16383 &&
            input_overlay_steer(&knob, -0.35f, false) == -16383 &&
            input_overlay_steer(&knob, 1.2f, false) == 32767,
            "knob preserves neutral and full lock with detents");
      CHECK(!input_overlay_v2_style_parse("dial-361-4", &style) &&
            !input_overlay_v2_style_parse("dial-135-3", &style) &&
            !input_overlay_v2_style_parse("dial-90-0", &style),
            "reject malformed dial scales");
      CHECK(input_overlay_v2_render_layer(&dial, "dial-180-12", 128, 128, OVERLAY_ART_WHOLE) &&
            dial.pixels[4 * 128 + 64] && dial.pixels[123 * 128 + 64] &&
            !dial.pixels[64 * 128 + 64], "dial keeps coincident endpoints and open center");
      free(dial.pixels);
   }
   {
      struct overlay_desc fader = {0};
      struct overlay_v2_motion motion = {0};
      input_overlay_state_t state = {0};
      fader.type = OVERLAY_TYPE_ANALOG_R2;
      fader.flags = OVERLAY_DESC_INVERT;
      fader.range_y = 0.25f;
      fader.touch_mask = 1;
      motion.travel = 32767;
      input_overlay_hold_fader(&state, &fader, &motion, 1, 1, false);
      fader.touch_mask = motion.travel = state.triggers[1] = 0;
      input_overlay_hold_fader(&state, &fader, &motion, 1, 1, false);
      CHECK(state.triggers[1] == 32767 && !state.triggers[0] && fader.delta_y == -0.25f,
            "released vertical fader holds position and output");
      fader.touch_mask = 1;
      motion.travel = 8192;
      input_overlay_hold_fader(&state, &fader, &motion, 1, 1, false);
      CHECK(state.triggers[1] == 32767 && motion.held_travel == 8192,
            "lowering fader preserves stronger simultaneous trigger");
      state.triggers[1] = 0;
      input_overlay_hold_fader(&state, &fader, &motion, 1, 1, true);
      CHECK(!motion.held_travel && !state.triggers[1] && fader.delta_y == 0.25f,
            "blocking input resets held fader");
   }
   CHECK(overlay_editor_test(fixture_dir), "editor round trip");
   CHECK(overlay_editor_round_trip(fixture_dir), "every value after a save");
   CHECK(overlay_editor_include(fixture_dir), "a preset with an include after a save");
   editor_lane = false;
   sample_fixture_remove(fixture_dir);

   if (failures)
   {
      fprintf(stderr, "FAIL overlay_budget_test: %u failures\n",
            failures);
      return 1;
   }
   fprintf(stderr, "PASS overlay_budget_test\n");
   return 0;
}
