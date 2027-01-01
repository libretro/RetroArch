/* Regression test for which overlay images the overlay LED driver
 * hides: input/input_overlay_alpha.c, built from the tree, and the
 * shipping led/drivers/led_overlay.c in front of it.
 *
 * ledN_map names a slot of whatever page is loaded:
 *
 *   1. the LED driver only reports the core's LEDs, as they come;
 *   2. a map entry reaches the image at its slot whatever that desc
 *      does when pressed - an LED pack may put its lights on keys or
 *      buttons - and an entry off the end of the page, as the config
 *      can say, is never handed to the video driver;
 *   3. a pack that names its LED images (_led) is not mapped at all:
 *      those images, and only those, show their LED's state;
 *   4. with the overlay LED driver off (no map), nothing is hidden.
 *
 * The same file hands each image its alpha at every input poll, and
 * sets only what changed: D3D10/11/12 map the sprite buffer for every
 * set, and the threaded wrapper replays the page's alphas whenever one
 * is set, so a pass that re-sent all of them cost a page of maps per
 * frame for nothing. Pinned here:
 *
 *   5. a pass that changes nothing sets nothing;
 *   6. a press sets its image once, and the release sets it back;
 *   7. after a page load (forget) every image is set again;
 *   8. an image the LED driver hid between passes is not left hidden
 *      when its LED comes back on before the next pass;
 *   9. without the cache block every image is set every pass.
 */

#include <stdio.h>
#include <string.h>

#include <boolean.h>

#include "../../../input/input_overlay.h"
#include "../../../led/led_defines.h"
#include "../../../led/led_driver.h"

static unsigned failures = 0;

static void check(bool cond, const char *what)
{
   if (cond)
      printf("  [pass] %s\n", what);
   else
   {
      printf("  [FAIL] %s\n", what);
      failures++;
   }
}

/* --- the LED driver's side ------------------------------------------- */

static int  enabled   = -1;
static int  last_led  = -2;
static bool last_lit  = false;

void input_overlay_leds_enable(bool enable)
{
   enabled = enable ? 1 : 0;
}

void input_overlay_set_led(int led, bool lit)
{
   last_led = led;
   last_lit = lit;
}

static void test_led_driver(void)
{
   printf("what the overlay LED driver reports\n");

   overlay_led_driver.init();
   check(enabled == 1, "init turns the overlay's LEDs on");

   overlay_led_driver.set_led(2, 1);
   check(last_led == 2 && last_lit, "an LED coming on arrives as it is");
   overlay_led_driver.set_led(500, 0);
   check(last_led == 500 && !last_lit,
         "an LED number off the end arrives unaltered, for the frontend "
         "to bound");

   overlay_led_driver.free();
   check(enabled == 0, "free turns them off");
}

/* --- which images are hidden ----------------------------------------- */

#define IMAGES 5

static float alpha[IMAGES];
static unsigned calls_off_page;
static unsigned calls;

static void stub_set_alpha(void *data, unsigned image, float mod)
{
   (void)data;
   calls++;
   if (image >= IMAGES)
      calls_off_page++;
   else
      alpha[image] = mod;
}

static video_overlay_interface_t stub_iface;

static struct overlay_desc descs[IMAGES];
static float               alpha_block[2 * IMAGES];
static struct overlay      page;
static input_overlay_t     pack;
static unsigned            led_map[MAX_LEDS];

/* A page of IMAGES descs, desc i showing image i; @leds[i] the _led of
 * desc i. */
static void build(const uint8_t *leds)
{
   unsigned i;

   memset(descs, 0, sizeof(descs));
   memset(&page, 0, sizeof(page));
   memset(&pack, 0, sizeof(pack));

   for (i = 0; i < IMAGES; i++)
   {
      descs[i].image_index  = i;
      descs[i].flags |= OVERLAY_DESC_HAS_IMAGE;
      if (leds && leds[i])
      {
         descs[i].led = leds[i];
         pack.flags  |= INPUT_OVERLAY_HAS_LEDS;
      }
   }
   page.descs            = descs;
   page.size             = IMAGES;
   page.load_images_size = IMAGES;

   stub_iface.set_alpha  = stub_set_alpha;
   pack.iface            = &stub_iface;
   pack.active           = &page;

   for (i = 0; i < MAX_LEDS; i++)
      led_map[i] = (unsigned)-1;
   for (i = 0; i < IMAGES; i++)
      alpha[i] = 1.0f;
   calls_off_page = 0;
   calls          = 0;
}

/* The cache block, as input_overlay_loaded() makes it. */
static void with_cache(void)
{
   pack.alpha_sent = alpha_block;
   pack.alpha_want = alpha_block + IMAGES;
   pack.alpha_cap  = IMAGES;
   input_overlay_alpha_forget(&pack);
}

static unsigned pass(float mod, bool show_input, uint32_t lit,
      const unsigned *map)
{
   unsigned before = calls;
   input_overlay_alpha_pass(&pack, mod, show_input, mod, lit, map);
   return calls - before;
}

static bool hidden(unsigned image, uint32_t lit, const unsigned *map)
{
   return input_overlay_image_hidden(&pack, image, lit, map);
}

static void test_map_reaches_its_slots(void)
{
   printf("ledN_map on a pack that names no LEDs\n");

   /* Slots 1-4 are mapped, slot 0 is not. */
   build(NULL);
   led_map[0] = 1;
   led_map[1] = 2;
   led_map[2] = 3;
   led_map[3] = 4;

   check(!hidden(0, 0, led_map), "an unmapped slot is not hidden");
   check(hidden(1, 0, led_map) && hidden(2, 0, led_map)
         && hidden(3, 0, led_map) && hidden(4, 0, led_map),
         "every mapped slot is hidden while its LED is off");
   check(!hidden(4, 1u << 3, led_map) && hidden(1, 1u << 3, led_map),
         "and shown while its own LED is lit");

   input_overlay_hide_leds(&pack, 1u << 1, led_map);
   check(alpha[0] == 1.0f && alpha[2] == 1.0f,
         "hide_leds leaves the unmapped and the lit slots alone");
   check(alpha[1] == 0.0f && alpha[3] == 0.0f && alpha[4] == 0.0f,
         "hide_leds hides the unlit mapped slots");
}

static void test_map_off_the_page(void)
{
   printf("ledN_map entries the page does not have\n");

   build(NULL);
   led_map[0] = IMAGES;
   led_map[1] = 500;
   led_map[2] = (unsigned)-1;

   input_overlay_hide_leds(&pack, 0, led_map);
   check(calls_off_page == 0,
         "no index off the end of the page reaches set_alpha");
   check(!hidden(0, 0, led_map), "an unmapped image is not hidden");
}

static void test_procedural_dpad(void)
{
   unsigned i;
   build(NULL);
   page.flags = OVERLAY_TAKES_INPUT | OVERLAY_HAS_SHAPES;
   for (i = 0; i < 3; i++)
      led_map[i] = i + 1;
   input_overlay_hide_leds(&pack, 0, led_map);
   check(!calls, "LED changes leave procedural controls visible");
   pass(0.5f, true, 0, led_map);
   for (i = 0; i < 4; i++)
      check(!hidden(i, 0, led_map) && alpha[i] == 0.5f,
            "all four D-pad directions visible without cache");
   with_cache();
   pass(0.5f, true, 0, led_map);
   check(alpha[1] == 0.5f && alpha[2] == 0.5f && alpha[3] == 0.5f,
         "cached D-pad ignores legacy LED slots");
   pack.flags |= INPUT_OVERLAY_HAS_LEDS;
   descs[2].led = 1;
   pass(0.5f, true, 0, led_map);
   check(alpha[2] == 0 && alpha[1] == 0.5f && alpha[3] == 0.5f,
         "explicit LED still controls its own procedural image");
   pack.flags &= ~INPUT_OVERLAY_HAS_LEDS;
   page.flags = OVERLAY_HAS_SHAPES;
   check(hidden(1, 0, led_map), "decoration-only pages retain LED slots");
}

static void test_named_leds(void)
{
   static const uint8_t leds[IMAGES] = { 0, 1, 0, 0, 32 };

   printf("a pack that names its LED images\n");

   /* Image 1 shows LED 1; image 2 is a slot ledN_map points at, which
    * a pack naming its LEDs does not use. */
   build(leds);
   led_map[1] = 2;

   check(hidden(1, 0, led_map), "a desc's image is hidden while its LED "
         "is off");
   check(!hidden(1, 1u << 0, led_map), "and shown while it is lit");
   check(!hidden(2, 0, led_map), "ledN_map is not applied");
   check(hidden(4, 0, led_map) && !hidden(4, 1u << 31, led_map),
         "LED 32 is the last bit");

   input_overlay_hide_leds(&pack, 1u << 31, led_map);
   check(alpha[1] == 0.0f && alpha[2] == 1.0f && alpha[4] == 1.0f,
         "hide_leds hides exactly the unlit LED images");
}

static void test_driver_off(void)
{
   static const uint8_t leds[IMAGES] = { 0, 1, 0, 0, 0 };

   printf("the overlay LED driver not in use\n");

   build(leds);
   check(!hidden(1, 0, NULL), "nothing is hidden without a map");
   input_overlay_hide_leds(&pack, 0, NULL);
   check(alpha[1] == 1.0f, "hide_leds does nothing without a map");
}

static void test_alpha_cache(void)
{
   unsigned n;

   printf("the alpha pass sets what changed\n");

   build(NULL);
   with_cache();
   descs[2].alpha_mod = 2.0f;

   check(pass(0.7f, true, 0, NULL) == IMAGES,
         "the first pass after a load sets every image");
   check(pass(0.7f, true, 0, NULL) == 0, "the same pass again sets none");

   descs[2].touch_mask = 1;
   n = pass(0.7f, true, 0, NULL);
   check(n == 1 && alpha[2] == 2.0f * 0.7f,
         "a press sets its image once, to alpha_mod * opacity");
   check(pass(0.7f, true, 0, NULL) == 0, "held, nothing more is set");
   descs[2].touch_mask = 0;
   n = pass(0.7f, true, 0, NULL);
   check(n == 1 && alpha[2] == 0.7f, "the release sets it back");

   check(pass(0.5f, false, 0, NULL) == IMAGES,
         "an opacity change sets every image");

   check(pass(0.5f, false, 0, NULL) == 0, "unchanged uniform opacity");
   pack.flags |= INPUT_OVERLAY_STYLUS_HIDDEN;
   check(pass(0.5f, false, 0, NULL) == IMAGES && alpha[0] == 0.0f,
         "soft hiding overrides uniform opacity");
   pack.flags &= ~INPUT_OVERLAY_STYLUS_HIDDEN;
   check(pass(0.5f, false, 0, NULL) == IMAGES && alpha[0] == 0.5f,
         "showing the page restores uniform opacity");
   descs[2].touch_mask = 1;
   pass(0.5f, true, 0, NULL);
   descs[2].touch_mask = 0;
   check(pass(0.5f, false, 0, NULL) == 1 && alpha[2] == 0.5f,
         "idle restores a highlight when the first image did not change");
   led_map[0] = 3;
   input_overlay_hide_leds(&pack, 0, led_map);
   check(pass(0.5f, false, 0, NULL) == 1 && alpha[3] == 0.5f,
         "idle restores an immediately hidden LED after the driver stops");
   pass(0.5f, false, 0, led_map);
   check(pass(0.5f, false, 0, NULL) == 1 && alpha[3] == 0.5f,
         "idle restores an LED masked by the last pass");

   input_overlay_alpha_forget(&pack);
   check(pass(0.5f, false, 0, NULL) == IMAGES,
         "after a page load every image is set again");
}

static void test_alpha_cache_leds(void)
{
   printf("the alpha pass and the LED driver\n");

   /* Image 4 is the LED image at led1_map's slot. */
   build(NULL);
   with_cache();
   led_map[0] = 4;

   pass(1.0f, false, 1u << 0, led_map);
   check(alpha[4] == 1.0f, "lit, the LED image is shown");

   /* The LED goes off and on again between two passes: the hide is
    * immediate, and the pass after must show the image again. */
   input_overlay_hide_leds(&pack, 0, led_map);
   check(alpha[4] == 0.0f, "going out, it is hidden at once");
   pass(1.0f, false, 1u << 0, led_map);
   check(alpha[4] == 1.0f, "lit again before the next pass, it is shown");
}

static void test_pressed_leds(void)
{
   static const uint8_t leds[IMAGES] = { 0, 1, 0, 0, 0 };
   unsigned cached;

   for (cached = 0; cached < 2; cached++)
   {
      build(leds);
      if (cached)
         with_cache();
      descs[1].touch_mask = 1;
      descs[1].alpha_mod  = 2.0f;
      pass(0.5f, true, 0, led_map);
      check(alpha[1] == 0.0f, "a press cannot reveal an unlit named LED");
      pass(0.5f, true, 1, led_map);
      check(alpha[1] == 1.0f, "a lit named LED receives its press highlight");

      build(NULL);
      if (cached)
         with_cache();
      descs[1].touch_mask = 1;
      descs[1].alpha_mod  = 2.0f;
      led_map[0] = led_map[1] = 1;
      led_map[2] = IMAGES;
      pass(0.5f, true, 1, led_map);
      check(alpha[1] == 0.0f && !calls_off_page,
            "one unlit mapping hides a shared pressed image");
      pass(0.5f, true, 3, led_map);
      check(alpha[1] == 1.0f, "all mapped LEDs lit restores the highlight");
   }
}

static void test_alpha_no_cache(void)
{
   printf("the alpha pass without its cache block\n");

   build(NULL);
   check(pass(0.7f, false, 0, NULL) == IMAGES
         && pass(0.7f, false, 0, NULL) == IMAGES,
         "every image is set every pass");
   descs[1].touch_mask = 1;
   descs[1].alpha_mod  = 2.0f;
   pass(0.7f, true, 0, NULL);
   check(alpha[1] == 2.0f * 0.7f, "a press is still lit");
}

static uint32_t last_tint;
static void stub_set_tint(void *data, unsigned image, uint32_t rgb)
{
   check(image == 1, "only the animated face receives tint");
   last_tint = rgb;
}

static unsigned key_moves;
static float key_top;

static void stub_key_geom(void *data, unsigned image,
      float x, float y, float w, float h)
{
   (void)data;
   key_moves++;
   key_top = y;
   check(image == 1 && x == 0.25f && w == 0.5f && y+h == 1.0f,
         "key keeps its width and bottom edge");
}

static unsigned previews;
static float preview_x, preview_y, preview_w, preview_h;

static void stub_preview(void *data, unsigned image,
      float x, float y, float w, float h)
{
   (void)data;
   if (image != 4)
      return;
   previews++;
   preview_x = x;
   preview_y = y;
   preview_w = w;
   preview_h = h;
}

static float legend_row[IMAGES];
static unsigned legend_calls;

static void stub_legend(void *data, unsigned image,
      float x, float y, float w, float h)
{
   (void)data;
   if (image < IMAGES && x == 0 && w == 1 && h == 0.5f)
   {
      legend_row[image] = y;
      legend_calls++;
   }
}

static void test_key_legends(void)
{
   struct overlay_v2_motion m = {0};
   struct overlay_desc *key = &descs[1];
   input_overlay_state_t state = {0};
   build(NULL);
   stub_iface.tex_geom = stub_legend;
   key->retro_key_idx = RETROK_g;
   m.paired_legend = true;
   m.preview_index = 4;
   input_overlay_key_legend(&pack, key, &m, false, true);
   input_overlay_key_legend(&pack, key, &m, false, false);
   check(legend_calls == 2 && !legend_row[1] && !legend_row[4],
         "lowercase key and preview initialized once");
   pack.chord.pending = input_overlay_modifier_bit(RETROK_LSHIFT);
   input_overlay_key_legend(&pack, key, &m,
         input_overlay_shift_active(&pack, &state), false);
   check(legend_calls == 4 && legend_row[1] == 0.5f && legend_row[4] == 0.5f,
         "one-handed Shift changes both legends");
   pack.chord.pending = 0;
   pack.keyboard_locks = RETROKMOD_CAPSLOCK;
   input_overlay_key_legend(&pack, key, &m, false, false);
   check(legend_calls == 4 && m.upper_legend, "Caps keeps uppercase");
   OVERLAY_SET_KEY(&state, RETROK_RSHIFT);
   input_overlay_key_legend(&pack, key, &m,
         input_overlay_shift_active(&pack, &state), false);
   check(legend_calls == 6 && !legend_row[1] && !legend_row[4],
         "Shift plus Caps restores lowercase");
   key->retro_key_idx = RETROK_SLASH;
   m.preview_index = 0;
   input_overlay_key_legend(&pack, key, &m, true, false);
   check(legend_calls == 7 && legend_row[1] == 0.5f,
         "Caps does not invert shifted punctuation");
   stub_iface.tex_geom = NULL;
}

static void test_key_click(void)
{
   input_overlay_state_t now = {0}, prev = {0};
   const uint32_t highlight = 1u << OVERLAY_MAX_TOUCH;
   struct overlay_desc *key = &descs[1];
   build(NULL);
   key->touch_mask = 1;
   check(input_overlay_key_click(&pack, key), "first touch clicks before key dispatch");
   pack.flags |= INPUT_OVERLAY_BLOCKED;
   check(!input_overlay_key_click(&pack, key), "blocked touch is silent");
   pack.flags &= ~INPUT_OVERLAY_BLOCKED;
   key->old_touch_mask = 1;
   check(!input_overlay_key_click(&pack, key), "hold and editing repeats are silent");
   key->touch_mask = 2 | highlight;
   check(!input_overlay_key_click(&pack, key), "pointer renumbering is silent");
   key->touch_mask = 0;
   check(!input_overlay_key_click(&pack, key), "sliding off a key is silent");
   key->old_touch_mask = 0;
   key->touch_mask = highlight;
   check(!input_overlay_key_click(&pack, key), "synthesized modifier is silent");
   key->old_touch_mask = highlight;
   key->touch_mask = highlight | (1u << (OVERLAY_MAX_TOUCH - 1));
   check(input_overlay_key_click(&pack, key), "highlight does not mask a fresh touch");
   BIT256_SET(now.buttons, RARCH_OVERLAY_NEXT);
   check(input_overlay_keyboard_command_click(&now, &prev), "page switch clicks");
   prev = now;
   check(!input_overlay_keyboard_command_click(&now, &prev), "held page key is silent");
   BIT256_SET(now.buttons, RARCH_OSK);
   check(input_overlay_keyboard_command_click(&now, &prev), "hide key clicks");
   memset(&now, 0, sizeof(now));
   check(!input_overlay_keyboard_command_click(&now, &prev), "command release is silent");
}

static void test_key_preview(void)
{
   struct overlay_v2_motion m = {0};
   struct overlay_desc *key = &descs[1];
   build(NULL);
   stub_iface.vertex_geom = stub_preview;
   m.keycap = true;
   m.duration_ms = 90;
   m.preview_index = 4;
   key->mod_x = 0;
   key->mod_y = 0.6f;
   key->mod_h = key->mod_w = 0.1f;
   key->touch_mask = 1u << OVERLAY_MAX_TOUCH;
   input_overlay_key_feedback(&pack, key, &m, 0, true);
   key->touch_mask = 1;
   input_overlay_key_feedback(&pack, key, &m, 1, false);
   pack.flags |= INPUT_OVERLAY_BLOCKED;
   input_overlay_key_feedback(&pack, key, &m, 2, true);
   pack.flags &= ~INPUT_OVERLAY_BLOCKED;
   check(!previews, "physical, hidden and blocked inputs have no preview");
   input_overlay_key_feedback(&pack, key, &m, 3, true);
   input_overlay_key_feedback(&pack, key, &m, 4, true);
   check(previews == 1 && preview_x == 0 && preview_y + preview_h < key->mod_y
         && preview_h > key->mod_h && preview_w > key->mod_w,
         "enlarged preview stays above the key and inside the left edge");
   key->touch_mask = 0;
   input_overlay_key_feedback(&pack, key, &m, 5, true);
   check(previews == 2 && !preview_w && !preview_h && key->sent_level,
         "preview disappears immediately while key rises");
   key->touch_mask = 1;
   key->mod_x = 0.9f;
   input_overlay_key_feedback(&pack, key, &m, 6, true);
   check(previews == 3 && preview_x + preview_w == 1.0f,
         "right edge preview stays on screen");
   input_overlay_key_feedback(&pack, key, &m, 7, false);
   key->mod_y = 0.05f;
   input_overlay_key_feedback(&pack, key, &m, 8, true);
   check(previews == 4 && !preview_w && !preview_h,
         "hidden feedback clears and insufficient headroom suppresses preview");
   stub_iface.vertex_geom = NULL;
}

static void test_key_feedback(void)
{
   struct overlay_v2_motion m = {0};
   struct overlay_desc *key = &descs[1];
   build(NULL);
   stub_iface.set_tint = stub_set_tint;
   stub_iface.vertex_geom = stub_key_geom;
   key->mod_x = 0.25f;
   key->mod_y = key->mod_h = key->mod_w = 0.5f;
   key->y_hitbox = 0.75f;
   m.keycap = true;
   m.duration_ms = 90;
   key->touch_mask = 1;
   input_overlay_key_feedback(&pack, key, &m, 0, false);
   pack.flags |= INPUT_OVERLAY_BLOCKED;
   input_overlay_key_feedback(&pack, key, &m, 1, true);
   check(!key_moves && !key->sent_level, "hidden and blocked keys stay at rest");
   pack.flags &= ~INPUT_OVERLAY_BLOCKED;
   input_overlay_key_feedback(&pack, key, &m, 1000, true);
   check(key_moves == 1 && key_top == 0.55f && last_tint == 0x67e7ff,
         "immediate press feedback");
   input_overlay_key_feedback(&pack, key, &m, 2000, true);
   check(key_moves == 1, "holding a key does not resubmit geometry");
   key->touch_mask = 0;
   input_overlay_key_feedback(&pack, key, &m, 47000, true);
   check(key_top > 0.5f && key_top < 0.55f && key->y_hitbox == 0.75f,
         "release eases without moving the hitbox");
   input_overlay_key_feedback(&pack, key, &m, 92000, true);
   check(key_top == 0.5f && last_tint == 0xffffff, "release restores the key");
   m.duration_ms = 0;
   key->touch_mask = 1;
   input_overlay_key_feedback(&pack, key, &m, 93000, true);
   check(last_tint == 0x67e7ff && key_moves == 3, "static highlight with motion off");
   key->touch_mask = 0;
   input_overlay_key_feedback(&pack, key, &m, 94000, true);
   check(last_tint == 0xffffff && key_moves == 3, "static highlight clears immediately");
   stub_iface.set_tint = NULL;
   stub_iface.vertex_geom = NULL;
}

static input_overlay_state_t *type_keys(unsigned first, unsigned second)
{
   input_overlay_state_t *prev = INPUT_OVERLAY_ST(&pack);
   input_overlay_state_t *now;
   pack.state_cur ^= 1;
   now = INPUT_OVERLAY_ST(&pack);
   memset(now, 0, sizeof(*now));
   if (first)
      OVERLAY_SET_KEY(now, first);
   if (second)
      OVERLAY_SET_KEY(now, second);
   input_overlay_one_handed(&pack.chord, now, prev);
   return now;
}

static void test_one_handed(void)
{
   struct overlay_v2_motion motions[IMAGES] = {{0}};
   input_overlay_state_t *keys;
   unsigned k;
   build(NULL);
   pack.one_handed = true;
   page.motions = motions;
   motions[1].keycap = true;
   descs[1].type = OVERLAY_TYPE_KEYBOARD;
   descs[1].retro_key_idx = RETROK_LSHIFT;
   descs[1].alpha_mod = 1.5f;
   for (k = RETROK_RSHIFT; k <= RETROK_LALT; k++)
   {
      keys = type_keys(k, 0);
      check(!OVERLAY_GET_KEY(keys, k), "modifier tap is local");
      keys = type_keys(0, 0);
      check(!OVERLAY_GET_KEY(keys, k) && pack.chord.pending == input_overlay_modifier_bit(k),
            "waiting for a key leaves the core idle");
      if (k == RETROK_LSHIFT)
      {
         input_overlay_key_feedback(&pack, &descs[1], &motions[1], 0, true);
         pass(0.5f, false, 0, NULL);
         check(alpha[1] == 0.75f, "selected Shift stays visible without a finger or motion");
      }
      keys = type_keys(RETROK_a, 0);
      check(OVERLAY_GET_KEY(keys, k) && OVERLAY_GET_KEY(keys, RETROK_a), "modifier joins letter");
      keys = type_keys(RETROK_a, 0);
      check(OVERLAY_GET_KEY(keys, k), "modifier lasts through key repeat");
      keys = type_keys(RETROK_b, 0);
      check(!OVERLAY_GET_KEY(keys, k), "sliding to another key consumes the modifier");
      type_keys(0, 0);
   }
   type_keys(RETROK_LSHIFT, 0);
   type_keys(0, 0);
   type_keys(RETROK_LSHIFT, 0);
   type_keys(0, 0);
   check(!pack.chord.pending, "a second Shift tap cancels selection");
   type_keys(RETROK_LCTRL, 0);
   type_keys(0, 0);
   type_keys(RETROK_LALT, 0);
   type_keys(0, 0);
   keys = type_keys(RETROK_DELETE, 0);
   check(OVERLAY_GET_KEY(keys, RETROK_LCTRL) && OVERLAY_GET_KEY(keys, RETROK_LALT)
         && OVERLAY_GET_KEY(keys, RETROK_DELETE), "sequential Ctrl Alt Delete");
   keys = type_keys(0, 0);
   check(!OVERLAY_GET_KEY(keys, RETROK_LCTRL) && !OVERLAY_GET_KEY(keys, RETROK_LALT),
         "chord releases together");
   type_keys(RETROK_LSHIFT, 0);
   keys = type_keys(RETROK_LSHIFT, RETROK_a);
   check(OVERLAY_GET_KEY(keys, RETROK_LSHIFT), "two-finger Shift chord");
   keys = type_keys(RETROK_LSHIFT, 0);
   check(OVERLAY_GET_KEY(keys, RETROK_LSHIFT), "held Shift stays down between letters");
   type_keys(0, 0);
   check(!pack.chord.pending, "releasing a held chord does not arm Shift");
   page.motions = NULL;
}

static void test_keyboard_repeat(void)
{
   input_overlay_state_t *prev, *now;
   build(NULL);
   prev = &pack.overlay_states[0];
   now  = &pack.overlay_states[1];
   now->touch_count = 1;
   OVERLAY_SET_KEY(now, RETROK_BACKSPACE);
   check(!input_overlay_edit_repeat(&pack, now, prev, false, 0),
         "initial Backspace does not double");
   *prev = *now;
   check(!input_overlay_edit_repeat(&pack, now, prev, false, 399999)
         && input_overlay_edit_repeat(&pack, now, prev, false, 400000) == RETROK_BACKSPACE
         && !input_overlay_edit_repeat(&pack, now, prev, false, 459999)
         && input_overlay_edit_repeat(&pack, now, prev, false, 460000) == RETROK_BACKSPACE,
         "Backspace repeat delay and cadence");
   check(input_overlay_edit_repeat(&pack, now, prev, false, 900000) == RETROK_BACKSPACE
         && !input_overlay_edit_repeat(&pack, now, prev, false, 900001),
         "no repeat burst after a stall");
   now->touch_count = 2;
   input_overlay_edit_repeat(&pack, now, prev, false, 960000);
   now->touch_count = 1;
   check(!input_overlay_edit_repeat(&pack, now, prev, false, 1500000),
         "second touch cancels repeat until release");
   memset(prev, 0, sizeof(*prev));
   OVERLAY_SET_KEY(now, RETROK_LCTRL);
   input_overlay_edit_repeat(&pack, now, prev, true, 0);
   check(!pack.edit_repeat_key, "latched modifier blocks repeat");
   memset(now, 0, sizeof(*now));
   now->touch_count = 1;
   OVERLAY_SET_KEY(now, RETROK_LEFT);
   input_overlay_edit_repeat(&pack, now, prev, true, 0);
   *prev = *now;
   check(input_overlay_edit_repeat(&pack, now, prev, true, 400000) == RETROK_LEFT
         && !input_overlay_edit_repeat(&pack, now, prev, false, 500000)
         && !input_overlay_edit_repeat(&pack, now, prev, true, 1000000),
         "cursor repeat stops on focus loss");
   memset(now, 0, sizeof(*now));
   now->touch_count = 1;
   OVERLAY_SET_KEY(now, RETROK_RIGHT);
   input_overlay_edit_repeat(&pack, now, prev, true, 0);
   *prev = *now;
   memset(now, 0, sizeof(*now));
   check(pack.edit_repeat_key == RETROK_RIGHT
         && !input_overlay_edit_repeat(&pack, now, prev, true, 400000)
         && !pack.edit_repeat_key, "release cancels pending repeat");
}

static void test_keyboard_locks(void)
{
   struct overlay_v2_motion motions[IMAGES] = {{0}};
   input_overlay_state_t *prev, *now;
   unsigned all = RETROKMOD_CAPSLOCK | RETROKMOD_NUMLOCK | RETROKMOD_SCROLLOCK;
   build(NULL);
   pack.builtin_keyboard = true;
   pack.keyboard_locks = RETROKMOD_NUMLOCK;
   page.motions = motions;
   motions[1].keycap = true;
   descs[1].type = OVERLAY_TYPE_KEYBOARD;
   descs[1].retro_key_idx = RETROK_CAPSLOCK;
   descs[1].alpha_mod = 1.5f;
   prev = &pack.overlay_states[0];
   now = &pack.overlay_states[1];
   OVERLAY_SET_KEY(now, RETROK_CAPSLOCK);
   OVERLAY_SET_KEY(now, RETROK_SCROLLOCK);
   input_overlay_update_locks(&pack, now, prev);
   check(pack.keyboard_locks == all, "independent lock presses combine");
   input_overlay_update_locks(&pack, now, now);
   input_overlay_update_locks(&pack, prev, now);
   check(pack.keyboard_locks == all && OVERLAY_GET_KEY(now, RETROK_CAPSLOCK),
         "holding and releasing locks preserves state and raw keys");
   input_overlay_key_feedback(&pack, &descs[1], &motions[1], 0, true);
   pass(0.5f, false, 0, NULL);
   check(alpha[1] == 0.75f, "Caps Lock stays lit between taps without motion");
   OVERLAY_SET_KEY(now, RETROK_NUMLOCK);
   input_overlay_update_locks(&pack, now, prev);
   input_overlay_key_feedback(&pack, &descs[1], &motions[1], 1, true);
   pass(0.5f, false, 0, NULL);
   check(!pack.keyboard_locks && alpha[1] == 0.5f, "second tap clears locks and lighting");
   page.motions = NULL;
}

static void test_fixed_rim(void)
{
   struct overlay_v2_motion motions[IMAGES] = {{0}};
   unsigned cached;
   for (cached = 0; cached < 2; cached++)
   {
      build(NULL);
      if (cached)
         with_cache();
      page.motions = motions;
      stub_iface.set_tint = stub_set_tint;
      motions[1].visual_scale = 0.9f;
      motions[1].fixed_rim = true;
      motions[1].duration_ms = 40;
      motions[1].visual_opacity = 1.0f;
      descs[1].touch_mask = 1;
      descs[1].alpha_mod = 1.5f;
      pass(0.5f, true, 0, NULL);
      check(last_tint == 0xe6e6e6, "half travel shades the cap");
      motions[1].visual_scale = 0.8f;
      pass(0.5f, true, 0, NULL);
      check(last_tint == 0xcccccc, "full travel deepens cap shadow");
      motions[1].visual_scale = 1.0f;
      check(alpha[0] == 0.75f && alpha[1] == alpha[0], "rim matches pressed cap");
      pass(0.5f, false, 0, NULL);
      check(last_tint == 0xffffff, "release restores cap lighting");
      stub_iface.set_tint = NULL;
      check(alpha[0] == 0.5f && alpha[1] == alpha[0], "rim matches resting cap");
      motions[1].fixed_rim = false;
      descs[1].shaft = descs[1].grip = true;
      pass(0.5f, true, 0, NULL);
      check(alpha[2] == 0.75f && alpha[2] == alpha[1], "grip light follows pressed handle");
      descs[1].stick.grip_button = OVERLAY_GRIP_OFF;
      pass(0.5f, true, 0, NULL);
      check(alpha[2] == 0.5f, "movement-only grip leaves next image alone");
   }
   page.motions = NULL;
}

static void test_rainbow(void)
{
   struct overlay_v2_motion motions[IMAGES] = {{0}};
   build(NULL);
   with_cache();
   page.motions = motions;
   motions[1].duration_ms = overlay_v2_effect_ms(true, 100);
   motions[1].rainbow = true;
   motions[1].visual_opacity = 1.0f;
   led_map[0] = 1;
   pass(0.5f, false, 1, led_map);
   check(alpha[1] == 0.5f, "untinted fallback preserves opacity");
   stub_iface.set_tint = stub_set_tint;
   check(!pass(0.5f, false, 1, led_map) && last_tint == 0xff4040,
         "color updates independently of cached opacity");
   motions[1].phase_us = 2000000;
   pass(0.5f, false, 0, led_map);
   check(last_tint == 0x40ff40 && !alpha[1], "tint leaves LED visibility intact");
   stub_iface.set_tint = NULL;
   page.motions = NULL;
}

int main(void)
{
   test_led_driver();
   test_map_reaches_its_slots();
   test_map_off_the_page();
   test_named_leds();
   test_procedural_dpad();
   test_driver_off();
   test_alpha_cache();
   test_alpha_cache_leds();
   test_pressed_leds();
   test_alpha_no_cache();
   test_key_feedback();
   test_key_preview();
   test_key_click();
   test_key_legends();
   test_one_handed();
   test_keyboard_repeat();
   test_keyboard_locks();
   test_fixed_rim();
   test_rainbow();

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("overlay LED images hold\n");
   return 0;
}
