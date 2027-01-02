/* Exercises the shipping footer layout and pointer dispatch.
 * Build RetroArch without Qt, then run ./build.sh from this directory. */
#define menu_displaylist_staged_pending ozone_test_rows_pending
#include "../../../menu/drivers/ozone.c"
#undef menu_displaylist_staged_pending

static bool ozone_test_preview;
bool ozone_test_rows_pending(void)
{
   return ozone_test_preview;
}

#ifdef HAVE_REMOTE_RETROPAD
#include "../../../menu/drivers/menu_pad_raster.h"
#include "../../../menu/menu_cbs.h"
#endif
#include "../../../input/input_keymaps.h"
#include "../../../runloop.h"

#include <stdio.h>
#include <stdlib.h>

static unsigned failures;
static bool metadata_prefix_drawn;
static unsigned metadata_draw_count;
static unsigned footer_width_calls;
static int footer_width_unit;

static int check_footer_message_width(void *data, const char *text,
      size_t len, float scale)
{
   (void)data;
   (void)text;
   (void)scale;
   footer_width_calls++;
   return (int)len * footer_width_unit;
}

static void check_metadata_draw(void *data, const char *text, size_t text_len,
      const struct font_params *params, void *font)
{
   (void)data;
   (void)text_len;
   (void)params;
   (void)font;
   metadata_draw_count++;
   metadata_prefix_drawn = string_is_equal(text, "Core:\nDemo Emulator");
}

#define CHECK(condition, message) \
   do { \
      if (!(condition)) \
      { \
         fprintf(stderr, "FAIL line %u: %s\n", __LINE__, message); \
         failures++; \
      } \
   } while (0)

static void check_reduced_masks(void)
{
   unsigned i;
   uint32_t *full = (uint32_t*)malloc(OZONE_ICON_SIZE * OZONE_ICON_SIZE * sizeof(*full));
   uint32_t *reduced = (uint32_t*)malloc(OZONE_ICON_SIZE * OZONE_ICON_SIZE * sizeof(*reduced));
   CHECK(full && reduced, "mask allocation");
   for (i = 0; full && reduced && i < OZ_HOME_COUNT + MENU_GLYPH_COUNT; i++)
   {
      unsigned step;
      if (i < OZ_HOME_COUNT)
      {
         unsigned slot = ozone_home_icon_slot(i);
         CHECK(slot <= i && ozone_home_style[slot].shape == ozone_home_style[i].shape,
               "Home mask owner has the same shape");
      }
      for (step = 2; step <= 4; step *= 2)
      {
         unsigned side = OZONE_ICON_SIZE / step;
         unsigned x, y, j = 0;
         if (i < OZ_HOME_COUNT)
         {
            unsigned icon = ozone_home_style[i].shape;
            CHECK(ozone_sidebar_mask(full, icon, OZONE_ICON_SIZE) == OZONE_ICON_SIZE,
                  "native Home mask size");
            CHECK(ozone_sidebar_mask(reduced, icon, side) == side,
                  "reduced Home mask size");
         }
         else
         {
            unsigned glyph = i - OZ_HOME_COUNT;
            CHECK(menu_settings_icon_render(full, glyph, OZONE_ICON_SIZE) == OZONE_ICON_SIZE,
                  "native settings mask size");
            CHECK(menu_settings_icon_render(reduced, glyph, side) == side,
                  "reduced settings mask size");
         }
         for (y = 0; y < OZONE_ICON_SIZE; y += step)
            for (x = 0; x < OZONE_ICON_SIZE; x += step)
            {
               unsigned dx, dy, sum = 0;
               unsigned count = step * step;
               for (dy = 0; dy < step; dy++)
                  for (dx = 0; dx < step; dx++)
                     sum += full[(y + dy) * OZONE_ICON_SIZE + x + dx] >> 24;
               full[j++] = 0xffffffu | (((sum + count / 2) / count) << 24);
            }
         CHECK(!memcmp(full, reduced, j * sizeof(*reduced)),
               "mask reduction matches full coverage");
      }
   }
   CHECK(ozone_home_icon_slot(OZ_HOME_MENU) == OZ_HOME_RECENT
         && ozone_home_icon_slot(OZ_HOME_COLLECTION) == OZ_HOME_LIBRARY,
         "duplicate Home masks share one owner");
   free(reduced);
   free(full);
}

static void check_icon_masks(void)
{
   unsigned side = MAX(OZONE_ICON_SIZE, MENU_POINTER_SIZE);
   uint32_t *buffer = (uint32_t*)calloc(side * side + 2, sizeof(*buffer));
   unsigned i, previous_fill = 0;
   CHECK(ozone_entry_shape(OZONE_ENTRIES_ICONS_TEXTURE_MUSIC) == OZONE_TAB_TEXTURE_MUSIC,
         "music header uses the sidebar note");
#ifdef HAVE_RQR
   /* QR artwork comes from the shared generator. Check the slot mapping. */
   {
      uintptr_t icons[OZONE_ENTRIES_ICONS_TEXTURE_LAST] = {0};
      for (i = 0; i < MENU_QR_ICON_COUNT; i++)
      {
         icons[OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST + i] = 100 + i;
         CHECK(ozone_entries_icon_get_texture(NULL, icons, MSG_UNKNOWN, "", "",
               MENU_SETTING_QR_SHARE + i, false) == 100 + i, "shared QR action icon");
      }
#ifdef HAVE_REMOTE_RETROPAD
      {
         menu_file_list_cbs_t scan = {0}, show = {0}, profile = {0};
         scan.enum_idx = MSG_REMOTE_PAD_SCAN;
         show.enum_idx = MSG_REMOTE_PAD_SHOW;
         profile.enum_idx = MSG_PROFILE_QR_SCAN;
         CHECK(!menu_cbs_init_bind_ok(&scan, "", "remote_pad_scan", MENU_SETTING_QR_SCAN, 0, "", 0)
               && !menu_cbs_init_bind_ok(&show, "", "127.0.0.1:1234", MENU_SETTING_QR_SHARE, 0, "", 0)
               && !menu_cbs_init_bind_ok(&profile, "", "", MENU_SETTING_QR_SCAN, 0, "", 0)
               && scan.action_ok != show.action_ok && scan.action_ok != profile.action_ok
               && show.action_ok != profile.action_ok, "receiver QR icons keep pairing actions");
      }
#endif
   }
#endif
   for (i = 0; i < OZONE_ENTRIES_ICONS_TEXTURE_QR_FIRST; i++)
   {
      if (i == OZONE_ENTRIES_ICONS_TEXTURE_POINTER)
         continue;
#ifdef HAVE_LAKKA
      if (i == OZONE_ENTRIES_ICONS_TEXTURE_MAIN_MENU)
         continue;
#endif
      CHECK(ozone_entry_shape(i) != OZONE_SHAPE_LAST, "default entry has a procedural texture");
   }
   CHECK(buffer, "icon mask allocation");
   if (!buffer)
      return;
   for (i = 0; i < OZONE_SHAPE_LAST; i++)
   {
      unsigned j;
      bool solid = false, partial = false, clear = false, white = true;
      memset(buffer + 1, 0, OZONE_ICON_SIZE * OZONE_ICON_SIZE * sizeof(*buffer));
      ozone_sidebar_mask(buffer + 1, i, OZONE_ICON_SIZE);
      for (j = 1; j <= OZONE_ICON_SIZE * OZONE_ICON_SIZE; j++)
      {
         unsigned alpha = buffer[j] >> 24;
         if ((buffer[j] & 0xffffffu) != 0xffffffu)
            white = false;
         if (alpha == 0)
            clear = true;
         else if (alpha == 255)
            solid = true;
         else
            partial = true;
      }
      CHECK(white && clear && solid && partial, "complete antialiased icon mask");
      CHECK(!buffer[0] && !buffer[OZONE_ICON_SIZE * OZONE_ICON_SIZE + 1], "icon mask bounds");
   }
   /* The header uses padded status textures alongside the time. */
   CHECK(ozone_core_shape("Arcade (FB Alpha 2012 CPS-2)") == OZ_SYS_CPS2
         && ozone_core_shape("Arcade (FinalBurn Neo) (Neo-Geo)") == OZ_SYS_NEOGEO,
         "arcade variants resolve before the generic arcade platform");
   CHECK(ozone_core_shape("Mega Duck / Cougar Boy (SameDuck)") == OZ_SYS_DUCK
         && ozone_core_shape("TestAudio Callback") == OZ_SYS_F_AUDIO
         && ozone_core_shape("Multi (jgenesis)") == OZ_SYS_F_MULTI,
         "handheld aliases and core family drawings resolve");
   CHECK(ozone_core_shape("Multi (Unrecognized)") == OZONE_SHAPE_LAST,
         "unknown implementations retain their default icon");
   CHECK(ozone_core_shape("Nintendo - SNES / SFC (Snes9x)") == OZ_SYS_SNES
         && ozone_core_shape("Sony - PlayStation 2 (LRPS2)") == OZ_SYS_PS2
         && ozone_core_shape("Sega - MS/GG/MD/CD (Genesis Plus GX)") == OZ_SYS_GENESIS,
         "core platform names select system artwork");
   CHECK(ozone_core_shape("DOS (DOSBox-Pure)") == OZ_SYS_DOS
         && ozone_core_shape("Commodore - Amiga (PUAE 2021)") == OZ_SYS_AMIGA
         && ozone_core_shape("Funtech - Super A'Can (Funacan)") == OZ_SYS_ACAN,
         "computer and console display names match the corresponding artwork");
   CHECK(menu_system_platform("Sony - PlayStation (PocketStation)") == MENU_PLATFORM_POCKETSTATION
         && ozone_core_shape("Sony - PocketStation (Pokket)") == OZ_SYS_POCKETSTATION,
         "PocketStation and PlayStation use distinct artwork");
   CHECK(ozone_core_shape(NULL) == OZONE_SHAPE_LAST
         && ozone_core_shape("Sony - PlayStation Plus (Unknown)") == OZONE_SHAPE_LAST,
         "missing and partial core platform names keep the fallback");
   CHECK(ozone_system_shape("SEGA - NAOMI 2") == OZ_SYS_NAOMI2,
         "system names are case insensitive");
   CHECK(menu_system_platform("Sony - PlayStation Vita (PSN)") == MENU_PLATFORM_VITA
         && menu_system_platform("Nintendo - Nintendo 3DS (Digital)") == MENU_PLATFORM_N3DS,
         "digital playlists use the matching hardware");
   for (i = 0; i < menu_system_icon_count; i++)
      CHECK(menu_system_platform(menu_system_icons[i].name) == menu_system_icons[i].shape,
            "system alias resolves to its intended icon");
   CHECK(menu_system_platform("Sega - Dreamcast (Visual Memory Unit)") == MENU_PLATFORM_VMU,
         "VMU playlist uses the handheld instead of the Dreamcast pad");
   CHECK(ozone_system_shape("Sega - Naomi") == OZ_SYS_NAOMI
         && ozone_system_shape("Nintendo - Family Computer") == OZ_SYS_FAMICOM
         && ozone_system_shape("Nintendo - Family Computer Disk System") == OZ_SYS_FDS,
         "related playlist names select their own hardware");
   CHECK(ozone_system_shape("Sony - PlayStation Vita (PSN)") > OZONE_SHAPE_LAST
         && ozone_system_shape("Nintendo - Nintendo 3DS (Digital)") > OZONE_SHAPE_LAST
         && ozone_system_shape("Sega - Dreamcast (Visual Memory Unit)") > OZONE_SHAPE_LAST,
         "playlist variants with their own contours bypass the shared platform cache");
   CHECK(ozone_system_shape("Custom - PlayStation") == OZONE_SHAPE_LAST,
         "unknown playlists retain their own artwork");
   for (i = OZ_SYS_CPC; i < OZONE_SHAPE_LAST; i++)
   {
      unsigned j;
      for (j = 0; j < menu_system_icon_count; j++)
         if (menu_system_platform(menu_system_icons[j].name) == i - OZ_SYS_CPC + 1)
            break;
      CHECK(j < menu_system_icon_count, "system artwork is reachable");
   }
   for (i = 1; i < MENU_PLATFORM_COUNT; i++)
   {
      unsigned style, count = 0;
      CHECK(menu_system_contour(i, &count) && count,
            "each platform has a Monochrome contour");
      CHECK(menu_system_platform(menu_platform_names[i]) == i,
            "canonical platform names resolve to their own artwork");
      for (style = MENU_ART_SILVER; style <= MENU_ART_SPRITE; style++)
      {
         unsigned j;
         bool clear = false, solid = false, color = false;
         menu_system_icon_render(buffer + 1, i, (enum menu_art_style)style);
         for (j = 1; j <= MENU_ART_SIZE * MENU_ART_SIZE; j++)
         {
            uint32_t c = buffer[j];
            clear |= !(c >> 24);
            solid |= (c >> 24) == 255;
            color |= (c >> 24) && (c & 255) != ((c >> 16) & 255);
         }
         CHECK(clear && solid && (style == MENU_ART_SILVER || color),
               "driver artwork has a visible silhouette and transparent margin");
      }
   }
   {
      unsigned step = 256 / OZONE_ICON_SIZE;
      unsigned edge;
      unsigned pad = 1 + (132 / step) * OZONE_ICON_SIZE;
      ozone_sidebar_mask(buffer + 1, OZ_SYS_GENESIS, OZONE_ICON_SIZE);
      CHECK((buffer[pad + 60 / step] >> 24) == 255
            && !(buffer[pad + 72 / step] >> 24)
            && !(buffer[pad + 84 / step] >> 24)
            && (buffer[pad + 86 / step] >> 24) > 180
            && !(buffer[pad + 88 / step] >> 24)
            && !(buffer[pad + 94 / step] >> 24),
            "Genesis pad has a dimple, cross, direction markers and rim");
      CHECK(!(buffer[1 + (144 / step) * OZONE_ICON_SIZE + 72 / step] >> 24)
            && !(buffer[1 + (118 / step) * OZONE_ICON_SIZE + 72 / step] >> 24)
            && !(buffer[1 + (144 / step) * OZONE_ICON_SIZE + 46 / step] >> 24)
            && !(buffer[1 + (118 / step) * OZONE_ICON_SIZE + 46 / step] >> 24),
            "Genesis rocker has four diagonal arrows");
      edge = buffer[1 + (140 / step) * OZONE_ICON_SIZE + 68 / step] >> 24;
      CHECK(edge > 100 && edge < 200, "Genesis rocker has a shaded face");
      ozone_sidebar_mask(buffer + 1, OZ_SYS_S32X, OZONE_ICON_SIZE);
      CHECK(!(buffer[pad + 60 / step] >> 24)
            && (buffer[pad + 90 / step] >> 24) == 255,
            "32X retains its original controller mask");
      ozone_sidebar_mask(buffer + 1, OZ_SYS_X360, OZONE_ICON_SIZE);
      pad = 1 + (52 / step) * OZONE_ICON_SIZE;
      edge = buffer[pad + 66 / step] >> 24;
      CHECK(edge > 160 && edge < 240 && (buffer[pad + 188 / step] >> 24) == edge
            && !(buffer[1 + (58 / step) * OZONE_ICON_SIZE + 66 / step] >> 24)
            && !(buffer[1 + (68 / step) * OZONE_ICON_SIZE + 194 / step] >> 24),
            "Xbox 360 shoulders have distinct seams and preserve the top face button");
      pad = 1 + (130 / step) * OZONE_ICON_SIZE;
      edge = buffer[pad + 92 / step] >> 24;
      CHECK(edge > 0 && edge < (buffer[pad + 104 / step + (12 / step) * OZONE_ICON_SIZE] >> 24)
            && !(buffer[pad + 112 / step] >> 24),
            "Xbox 360 D-pad sits on a shaded circular rocker");
      CHECK((buffer[pad + 160 / step] >> 24) > 0
            && !(buffer[pad + 174 / step] >> 24)
            && !(buffer[1 + (86 / step) * OZONE_ICON_SIZE + 128 / step] >> 24)
            && (buffer[1 + (92 / step) * OZONE_ICON_SIZE + 128 / step] >> 24) > 180,
            "Xbox 360 stick rim and Guide emblem remain distinct");
      CHECK((buffer[1 + (78 / step) * OZONE_ICON_SIZE + 128 / step] >> 24) > 160
            && (buffer[1 + (92 / step) * OZONE_ICON_SIZE + 140 / step] >> 24) > 160
            && (buffer[1 + (104 / step) * OZONE_ICON_SIZE + 128 / step] >> 24) > 160
            && (buffer[1 + (92 / step) * OZONE_ICON_SIZE + 114 / step] >> 24) > 160
            && (buffer[1 + (80 / step) * OZONE_ICON_SIZE + 136 / step] >> 24) < 64,
            "Xbox 360 Guide ring separates the four player indicators");
      ozone_sidebar_mask(buffer + 1, OZ_SYS_SATURN, OZONE_ICON_SIZE);
      pad = 1 + (136 / step) * OZONE_ICON_SIZE;
      CHECK((buffer[pad + 62 / step] >> 24) > 160
            && (buffer[pad + 74 / step] >> 24) < 64
            && !(buffer[pad + 88 / step] >> 24),
            "Saturn rocker has a recessed centre, cross and rim");
      CHECK(!(buffer[1 + (158 / step) * OZONE_ICON_SIZE + 128 / step] >> 24)
            && !(buffer[1 + (118 / step) * OZONE_ICON_SIZE + 184 / step] >> 24)
            && !(buffer[1 + (142 / step) * OZONE_ICON_SIZE + 195 / step] >> 24),
            "Saturn Start and staggered button rows follow the Japanese pad");
      ozone_sidebar_mask(buffer + 1, OZ_SYS_XBOX, OZONE_ICON_SIZE);
      CHECK((buffer[1 + (108 / step) * OZONE_ICON_SIZE + 74 / step] >> 24) < 64
            && (buffer[1 + (110 / step) * OZONE_ICON_SIZE + 106 / step] >> 24) < 64,
            "Controller S stick and D-pad retain their circular rims");
      CHECK((buffer[1 + (138 / step) * OZONE_ICON_SIZE + 194 / step] >> 24) > 200
            && (buffer[1 + (122 / step) * OZONE_ICON_SIZE + 210 / step] >> 24) < 80,
            "Controller S distinguishes the white and black buttons");
      pad = 1 + (154 / step) * OZONE_ICON_SIZE;
      edge = buffer[pad + 58 / step] >> 24;
      CHECK(edge > 108 && edge < 185
            && edge == (buffer[pad + OZONE_ICON_SIZE - 1 - 58 / step] >> 24),
            "Controller S grip seams blend symmetrically");
      ozone_sidebar_mask(buffer + 1, OZ_SYS_C128, OZONE_ICON_SIZE);
      CHECK((buffer[1 + (150 / step) * OZONE_ICON_SIZE + 10 / step] >> 24) == 128,
            "Commodore 128 case has a half-opacity rim");
      ozone_sidebar_mask(buffer + 1, ozone_system_shape("Atari - ST (Tapes)"), OZONE_ICON_SIZE);
      edge = buffer[1 + (132 / step) * OZONE_ICON_SIZE + 24 / step] >> 24;
      CHECK(edge > 0 && edge < 64, "Atari ST tape keyboard softens the key edges");
   }
   ozone_switch_mask(buffer + 1);
#define SWITCH_ALPHA(x,y) (buffer[1 + ((y) * OZONE_ICON_SIZE + (x)) * (OZONE_ICON_SIZE / 64)] >> 24)
   CHECK(!SWITCH_ALPHA(0,0) && SWITCH_ALPHA(32,2) == 255
         && !SWITCH_ALPHA(32,14) && SWITCH_ALPHA(32,26) == 255
         && !SWITCH_ALPHA(32,28), "Switch rounded body and open screen");
   CHECK(!SWITCH_ALPHA(6,6) && !SWITCH_ALPHA(58,18)
         && SWITCH_ALPHA(6,16) == 255 && SWITCH_ALPHA(58,8) == 255,
         "Switch staggered sticks and button centres");
   for (i = 0; i < 4; i++)
   {
      int x = i == 0 ? -3 : i == 1 ? 3 : 0;
      int y = i == 2 ? -3 : i == 3 ? 3 : 0;
      CHECK(!SWITCH_ALPHA(6+x,16+y) && !SWITCH_ALPHA(58+x,8+y),
            "Switch button cutouts");
   }
#undef SWITCH_ALPHA
   ozone_sidebar_mask(buffer + 1, OZONE_SHAPE_BORDER, OZONE_ICON_SIZE);
   CHECK(buffer[1 + OZONE_ICON_SIZE / 2] == 0xffffffu
         && buffer[1 + OZONE_ICON_SIZE * (OZONE_ICON_SIZE / 8) + OZONE_ICON_SIZE / 2] == 0xffffffffu
         && buffer[1 + OZONE_ICON_SIZE * (OZONE_ICON_SIZE / 2)] == 0xffffffu,
         "selection outline preserves padding and a transparent centre");

   ozone_sidebar_mask(buffer + 1, OZONE_SHAPE_DIALOG, OZONE_ICON_SIZE);
   CHECK(buffer[1] == 0xffffffu && buffer[1 + OZONE_ICON_SIZE / 16] == 0xffffffffu
         && buffer[1 + OZONE_ICON_SIZE * (OZONE_ICON_SIZE / 2)] == 0xffffffffu,
         "dialog corners end at the slice boundary");

   ozone_sidebar_mask(buffer + 1, ozone_entry_shape(OZONE_ENTRIES_ICONS_TEXTURE_CLOCK), OZONE_ICON_SIZE);
   {
      unsigned unit = OZONE_ICON_SIZE / 64;
      unsigned left = OZONE_ICON_SIZE, top = OZONE_ICON_SIZE, right = 0, bottom = 0;
      for (i = 0; i < OZONE_ICON_SIZE * OZONE_ICON_SIZE; i++)
         if (buffer[1 + i] >> 24)
         {
            unsigned x = i % OZONE_ICON_SIZE;
            unsigned y = i / OZONE_ICON_SIZE;
            left = MIN(left, x);
            right = MAX(right, x);
            top = MIN(top, y);
            bottom = MAX(bottom, y);
         }
      CHECK(left == 49 * unit / 2 && right + 1 == 77 * unit / 2
            && top == 45 * unit / 2 && bottom + 1 == 73 * unit / 2,
            "clock fits the status row beside the time");
   }
   for (i = 0; i < 5; i++)
   {
      unsigned j, fill = 0;
      unsigned id = i == 4 ? OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_FULL
         : OZONE_ENTRIES_ICONS_TEXTURE_BATTERY_20 - i;
      ozone_sidebar_mask(buffer + 1, ozone_entry_shape(id), OZONE_ICON_SIZE);
      for (j = 1; j <= OZONE_ICON_SIZE * OZONE_ICON_SIZE; j++)
         fill += buffer[j] >> 24;
      CHECK(fill > previous_fill, "battery fill increases with charge");
      previous_fill = fill;
   }
   /* Probe the four directions independently of the shape transform. */
   for (i = 0; i < 12; i++)
   {
      static const unsigned controls[] = {
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_U,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_U,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_D,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_L,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_STCK_R,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_D,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L,
         OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_R
      };
      static const unsigned centres[][2] = {{32,17},{32,47},{17,32},{47,32}};
      unsigned j;
      ozone_sidebar_mask(buffer + 1, ozone_entry_shape(controls[i]), OZONE_ICON_SIZE);
      for (j = 0; j < 4; j++)
      {
         unsigned x = centres[j][0] * OZONE_ICON_SIZE / 64;
         unsigned y = centres[j][1] * OZONE_ICON_SIZE / 64;
         CHECK((buffer[1 + y * OZONE_ICON_SIZE + x] >> 24) == (i % 4 == j ? 255u : 0u),
               "direction highlight follows binding");
      }
   }
   buffer[MENU_POINTER_SIZE * MENU_POINTER_SIZE + 1] = 0;
   menu_pointer_render(buffer + 1);
   CHECK(!buffer[0] && !buffer[MENU_POINTER_SIZE * MENU_POINTER_SIZE + 1], "pointer bounds");
   CHECK(buffer[1 + 96 * MENU_POINTER_SIZE + 96] == 0xff000000u
         && buffer[1 + 132 * MENU_POINTER_SIZE + 108] == 0xffffffffu && !buffer[1],
         "pointer has a black tip, white fill and transparent padding");
   free(buffer);
}

static int check_short_header(const char *path, const char *label,
      unsigned type, char *text, size_t size)
{
   (void)path;
   (void)label;
   (void)type;
   strlcpy(text, "Short", size);
   return 0;
}

static void check_unicode_headers(ozone_handle_t *ozone)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *saved_list = menu_st->entries.list;
   settings_t *saved_settings = config_get_ptr();
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
   menu_search_terms_t *search = (menu_search_terms_t*)calloc(1, sizeof(*search));
   menu_list_t lists;
   menu_rows_t stack;
   menu_rows_t *stack_ptr = &stack;
   struct menu_row stack_item;
   struct menu_row category_item;
   ozone_node_t node;
   char source[NAME_MAX_LENGTH * 2];
   char title[32];
   unsigned saved_icon;
   size_t i;
   CHECK(cbs && search, "cannot allocate Unicode title fixture");
   if (!cbs || !search)
   {
      free(cbs);
      free(search);
      return;
   }
   memset(ozone, 0, sizeof(*ozone));
   memset(&lists, 0, sizeof(lists));
   memset(&stack, 0, sizeof(stack));
   memset(&stack_item, 0, sizeof(stack_item));
   memset(&category_item, 0, sizeof(category_item));
   memset(&node, 0, sizeof(node));
   for (i = 0; i + 2 < sizeof(source); i += 2)
   {
      source[i] = (char)0xc3;
      source[i + 1] = (char)0xa9;
   }
   source[i] = '\0';
   {
      menu_rows_t names = {0};
      char clipped[NAME_MAX_LENGTH + 4];
      CHECK(menu_rows_set_strings(&names, 0), "playlist string store");
      menu_rows_append(&names, source, "", 0, 0, 0);
      menu_rows_append(&names, "Vendor.System.lpl", "", 0, 0, 0);
      menu_rows_append(&names, "Vendor - System - Model.lpl", "", 0, 0, 0);
      menu_displaylist_set_playlist_name(&names, 0, false, true);
      menu_displaylist_set_playlist_name(&names, 1, false, true);
      menu_displaylist_set_playlist_name(&names, 2, true, true);
      CHECK(strlen(names.list[0].alt) == NAME_MAX_LENGTH - 2,
            "bounded sidebar playlist name splits a UTF-8 character");
      CHECK(string_is_equal(names.list[1].alt, "Vendor.System"),
            "playlist stem removes an internal dot");
      CHECK(string_is_equal(names.list[2].alt, "System - Model")
            && menu_string_store_has(names.strings, names.list[2].alt),
            "truncated playlist name keeps the second separator in list storage");
      /* XMB clips first, hiding the final dot at the buffer boundary. */
      memset(clipped, 'x', NAME_MAX_LENGTH - 1);
      clipped[1] = '.';
      memcpy(clipped + NAME_MAX_LENGTH - 1, ".lpl", sizeof(".lpl"));
      menu_rows_append(&names, clipped, "", 0, 0, 0);
      menu_displaylist_set_playlist_name(&names, 3, false, false);
      CHECK(string_is_equal(names.list[3].alt, "x"),
            "XMB strips the last visible extension after clipping");
      menu_rows_deinitialize(&names);
   }
   {
      static const char *const paths[] = {
         "Microsoft - Xbox.lpl", "Commodore - 64.lpl", "Atari - ST.lpl",
         "Nintendo - Wii.lpl", "Nintendo - Nintendo Entertainment System.lpl",
         "Nintendo - Super Nintendo Entertainment System.lpl",
         "Sega - Mega Drive - Genesis.lpl"
      };
      static const char *const sorted[] = {
         "64", "Mega Drive - Genesis", "Nintendo Entertainment System",
         "ST", "Super Nintendo Entertainment System", "Wii", "Xbox"
      };
      unsigned mode;
      for (mode = 0; mode < 2; mode++)
      {
         menu_rows_t names = {0};
         for (i = 0; i < ARRAY_SIZE(paths); i++)
         {
            menu_rows_append(&names, paths[i], "", 0, 0, 0);
            menu_displaylist_set_playlist_name(&names, i, true, mode != 0);
         }
         menu_rows_sort_on_alt(&names);
         for (i = 0; i < ARRAY_SIZE(sorted); i++)
            CHECK(string_is_equal(names.list[i].alt, sorted[i]),
                  "playlist truncation removes only the prefix and sorts by visible text");
         menu_rows_deinitialize(&names);
      }
   }
   lists.menu_stack = &stack_ptr;
   lists.menu_stack_size = 1;
   stack.list = &stack_item;
   stack.size = 1;
   stack_item.actiondata = cbs;
   cbs->data.search = search;
   cbs->action_get_title = check_short_header;
   menu_st->entries.list = &lists;
   retroarch_config_init();
   saved_icon = config_get_ptr()->uints.menu_ozone_header_icon;
   config_get_ptr()->uints.menu_ozone_header_icon = OZONE_HEADER_ICON_NONE;
   node.console_name = source;
   category_item.userdata = &node;
   ozone->horizontal_list.list = &category_item;
   ozone->horizontal_list.size = 1;
   ozone->categories_selection_ptr = 1;
   ozone->depth = 1;
   ozone_set_header(ozone);
   CHECK(strlen(ozone->title) == sizeof(ozone->title) - 2,
         "bounded playlist header splits a UTF-8 character");
   ozone->depth = 2;
   ozone_set_header(ozone);
   CHECK(string_is_equal(ozone->title, "Short"),
         "nested header shows only the current title");
   search->size = 1;
   menu_search_set_term(search, 0, source);
   strlcpy(title, "Title", sizeof(title));
   menu_entries_search_append_terms_string(title, sizeof(title));
   CHECK(strlen(title) == sizeof(title) - 2
         && (unsigned char)title[strlen(title) - 1] == 0xa9,
         "bounded search header splits a UTF-8 character");
   config_get_ptr()->uints.menu_ozone_header_icon = saved_icon;
   if (!saved_settings)
      retroarch_config_deinit();
   menu_st->entries.list = saved_list;
   memset(&ozone->horizontal_list, 0, sizeof(ozone->horizontal_list));
   free(search);
   free(cbs);
}

static unsigned browser_sublabel_calls;

static int browser_sublabel(menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
   (void)list; (void)type; (void)i; (void)label; (void)path;
   browser_sublabel_calls++;
   strlcpy(s, "Details", len);
   return 0;
}

static void check_playlist_header_icon(ozone_handle_t *ozone)
{
   static const char *paths[] = {
      "/playlists/NES.lpl", "/playlists/Super NES.lpl", "Super NES.lpl",
      "/playlists/Hidden.lpl", "/playlists/View.lvw", "", NULL,
      "/playlists/nes.lpl"
   };
   static const uintptr_t expected[] = {1, 2, 2, 3, 3, 3, 3, 3};
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *saved_list = menu_st->entries.list;
   menu_list_t lists;
   menu_rows_t stack;
   menu_rows_t *stack_ptr = &stack;
   struct menu_row item;
   struct menu_row categories[2];
   menu_file_list_cbs_t *cbs;
   ozone_node_t nodes[2];
   gfx_surface_t surfaces[3];
   size_t i;
   memset(ozone, 0, sizeof(*ozone));
   memset(&lists, 0, sizeof(lists));
   memset(&stack, 0, sizeof(stack));
   memset(&item, 0, sizeof(item));
   memset(categories, 0, sizeof(categories));
   memset(nodes, 0, sizeof(nodes));
   memset(surfaces, 0, sizeof(surfaces));
   lists.menu_stack = &stack_ptr;
   lists.menu_stack_size = 1;
   stack.list = &item;
   stack.size = 1;
   item.type = FILE_TYPE_PLAYLIST_COLLECTION;
   menu_st->entries.list = &lists;
   ozone->depth = 2;
   ozone->categories_selection_ptr = OZONE_SYSTEM_TAB_MAIN;
   ozone->horizontal_list.list = categories;
   ozone->horizontal_list.size = ARRAY_SIZE(categories);
   menu_playlist_index_begin(&ozone->playlist_node_index, ARRAY_SIZE(categories));
   categories[0].path = "NES.lpl";
   categories[1].path = "Super NES.lpl";
   for (i = 0; i < ARRAY_SIZE(nodes); i++)
   {
      surfaces[i].handle = i + 1;
      nodes[i].icon = &surfaces[i];
      categories[i].userdata = &nodes[i];
      menu_playlist_index_add(&ozone->playlist_node_index, &ozone->horizontal_list, i);
   }
   surfaces[2].handle = 3;
   ozone->textures[OZONE_TEXTURE_RETROARCH] = &surfaces[2];
   for (i = 0; i < ARRAY_SIZE(paths); i++)
   {
      item.path = (char*)paths[i];
      ozone->header_icon = 0;
      ozone_set_header_icon(ozone, OZONE_HEADER_ICON_DYNAMIC);
      CHECK(ozone->header_icon == expected[i],
            "playlist header does not resolve its exact basename or fallback");
   }
   nodes[0].icon = NULL;
   item.path = "/playlists/NES.lpl";
   ozone->header_icon = 0;
   ozone_set_header_icon(ozone, OZONE_HEADER_ICON_DYNAMIC);
   CHECK(ozone->header_icon == 3, "missing playlist texture loses fallback");
   menu_playlist_index_free(&ozone->playlist_node_index);
   ozone->header_icon = 0;
   ozone_set_header_icon(ozone, OZONE_HEADER_ICON_DYNAMIC);
   CHECK(ozone->header_icon == 3 && !ozone->playlist_node_index.count,
         "empty sidebar lookup loses fallback or allocates a map");
   cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
   CHECK(cbs != NULL, "cannot allocate playlist snapshot fixture");
   if (cbs)
   {
      char icon_id[] = "player_joypad_index";
      categories[0].label = icon_id;
      categories[0].type = FILE_TYPE_PLAYLIST_COLLECTION;
      categories[0].path = "/playlists/Vendor - NES.lpl";
      categories[1].type = MENU_SETTING_ACTION;
      categories[1].path = "/playlists/Vendor - Super NES.lpl";
      categories[1].actiondata = cbs;
      cbs->enum_idx = MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS;
      cbs->action_label = browser_sublabel;
      cbs->action_sublabel = browser_sublabel;
      ozone_snapshot_visible(ozone, &ozone->horizontal_list, 0, 1);
      icon_id[0] = 0;
      categories[0].label = NULL;
      categories[0].path = categories[1].path = NULL;
      CHECK(ozone->entries_old_size == 2,
            "playlist transition snapshot has the wrong size");
      if (ozone->entries_old_size == 2)
      {
         CHECK(!ozone->entries_old[0].entry.rich_label
               && !ozone->entries_old[0].entry.sublabel_buffer,
               "plain transition row reserves generated text");
         CHECK(string_is_equal(ozone->entries_old[1].entry.rich_label, "Details")
               && string_is_equal(ozone->entries_old[1].entry.sublabel, "Details"),
               "transition loses generated title or help");
         CHECK(string_is_equal(ozone->entries_old[0].entry.label, "player_joypad_index"),
               "transition loses the identifier used for its icon");
         CHECK(string_is_equal(ozone->entries_old[0].entry.path, "Vendor - NES.lpl"),
               "playlist transition loses the filename used for its icon");
         CHECK(string_is_equal(ozone->entries_old[1].entry.path, "Vendor - Super NES.lpl"),
               "playlist manager transition loses the filename used for its icon");
      }
      free(ozone->entries_old);
      free(cbs);
   }
   menu_st->entries.list = saved_list;
   memset(ozone, 0, sizeof(*ozone));
}

static void check_sidebar_name_borrow(ozone_handle_t *ozone)
{
   uint32_t *scratch = NULL;
   struct menu_row item;
   ozone_node_t node;
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   task_queue_init(false, NULL);
   memset(ozone, 0, sizeof(*ozone));
   memset(&item, 0, sizeof(item));
   memset(&node, 0, sizeof(node));
   item.path = "Example.lpl";
   item.alt = "Example";
   item.userdata = &node;
   ozone->horizontal_list.list = &item;
   ozone->horizontal_list.size = 1;
   strlcpy_lit(ozone->icons_path, "/nonexistent/ozone-name-borrow", sizeof(ozone->icons_path));
   strlcpy_lit(ozone->icons_path_default, "/nonexistent/ozone-name-borrow/default",
         sizeof(ozone->icons_path_default));
   ozone_context_reset_horizontal_list(ozone, &scratch);
   CHECK(node.console_name == item.alt, "sidebar duplicates its list-owned name");
   item.alt = "Renamed Example";
   ozone_context_reset_horizontal_list(ozone, &scratch);
   CHECK(node.console_name == item.alt, "sidebar reset does not borrow the updated name");
   item.alt = NULL;
   ozone_context_reset_horizontal_list(ozone, &scratch);
   CHECK(node.console_name == item.path, "sidebar path fallback is copied");
   if (node.console_name != item.path && node.console_name != item.alt)
      free(node.console_name);
   menu_playlist_index_free(&ozone->playlist_node_index);
   ozone_free_context_textures(ozone);
   task_queue_deinit();
   if (init)
      retroarch_config_deinit();
   memset(ozone, 0, sizeof(*ozone));
   free(scratch);
}

static void check_core_icons(ozone_handle_t *ozone)
{
   uint32_t *scratch = NULL;
   menu_rows_t list;
   struct menu_row rows[5];
   ozone_node_t nodes[5];
   gfx_surface_t snes, psx;
   unsigned i;
   memset(&list, 0, sizeof(list));
   memset(rows, 0, sizeof(rows));
   memset(nodes, 0, sizeof(nodes));
   memset(&snes, 0, sizeof(snes));
   memset(&psx, 0, sizeof(psx));
   snes.handle = 1;
   psx.handle = 2;
   ozone->system_icons[OZ_SYS_SNES - OZ_SYS_CPC] = &snes;
   ozone->system_icons[OZ_SYS_PSX - OZ_SYS_CPC] = &psx;
   list.list = rows;
   list.size = ARRAY_SIZE(rows);
   for (i = 0; i < list.size; i++)
      rows[i].userdata = &nodes[i];
   rows[0].type = FILE_TYPE_CORE;
   rows[0].alt = "Nintendo - SNES / SFC (Snes9x)";
   rows[1].type = FILE_TYPE_DOWNLOAD_CORE;
   rows[1].alt = "Nintendo - SNES / SFC (bsnes (Accuracy))";
   rows[2].type = MENU_SETTING_ACTION_CORE_MANAGER_OPTIONS;
   rows[2].alt = "Sony - PlayStation (PCSX ReARMed)";
   rows[3].type = FILE_TYPE_DOWNLOAD_CORE;
   rows[3].alt = "unknown_libretro.dll.zip";
   rows[4].type = FILE_TYPE_DIRECTORY;
   rows[4].alt = rows[0].alt;
   ozone_bind_core_icons(ozone, &list, &scratch);
   CHECK(nodes[0].icon == &snes && nodes[1].icon == &snes
         && (nodes[1].attr & OZONE_NODE_SHARED_ICON_BIT),
         "load core and updater share one platform surface");
   CHECK(nodes[2].icon == &psx && !nodes[3].icon && !nodes[4].icon,
         "manager binds known cores and leaves unknown cores and folders alone");
   rows[1].alt = NULL;
   ozone_bind_core_icons(ozone, &list, &scratch);
   CHECK(!nodes[1].icon, "rebinding a row drops obsolete platform artwork");
   ozone->system_icons[OZ_SYS_SNES - OZ_SYS_CPC] = NULL;
   ozone->system_icons[OZ_SYS_PSX - OZ_SYS_CPC] = NULL;
   free(scratch);
}

static void check_shared_icons(ozone_handle_t *ozone)
{
   gfx_surface_t tab = {0}, play = {0}, other = {0}, folder = {0};
   uint32_t *scratch = NULL;
   unsigned i;
   memset(ozone, 0, sizeof(*ozone));
   tab.handle = 1;
   play.inflight = 1;
   folder.handle = 3;
   ozone->home.icons[OZ_HOME_LOAD] = &folder;
   other.handle = 2;
   for (i = 0; i < OZONE_ENTRIES_ICONS_TEXTURE_LAST; i++)
      ozone->icons_textures[i] = &other;
   ozone->tab_textures[OZONE_TAB_TEXTURE_HISTORY] = &tab;
   ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_RUN] = &play;
   for (i = 0; i < 2; i++)
   {
      ozone->home.icons[OZ_HOME_HISTORY] = &tab;
      ozone->borrowed_home[OZ_HOME_HISTORY] = true;
      ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER] = NULL;
      ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_HISTORY] = NULL;
      ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_RESUME] = NULL;
      ozone_generate_icons(ozone->icons_textures, OZONE_ENTRIES_ICONS_TEXTURE_LAST,
            false, false, &scratch, ozone, NULL);
      CHECK(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER] == &folder,
            "entry uses the generated Home folder");
      CHECK(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_HISTORY] == &tab &&
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_RESUME] == &play,
            "built-in shapes reuse sidebar and pending entry uploads");
      ozone->tab_textures[OZONE_TAB_TEXTURE_MAIN_MENU] = &tab;
      ozone->textures[OZONE_TEXTURE_RETROARCH] = i ? &other : &tab;
      ozone_detach_icons(ozone);
      CHECK(ozone->tab_textures[OZONE_TAB_TEXTURE_MAIN_MENU] == &tab &&
            ozone->textures[OZONE_TEXTURE_RETROARCH] == (i ? &other : NULL),
            "detach a borrowed logo and preserve a separate custom logo");
      CHECK(!ozone->home.icons[OZ_HOME_HISTORY] &&
            !ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FOLDER] &&
            ozone->home.icons[OZ_HOME_LOAD] == &folder &&
            !ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_HISTORY] &&
            !ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_RESUME] &&
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_RUN] == &play &&
            ozone->tab_textures[OZONE_TAB_TEXTURE_HISTORY] == &tab,
            "reset detaches only borrowed surfaces");
   }
   free(scratch);
   memset(ozone, 0, sizeof(*ozone));
}

static void check_playlist_category_icons(ozone_handle_t *ozone)
{
   uintptr_t icons[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
   size_t i;
   memset(ozone, 0, sizeof(*ozone));
   memset(icons, 0, sizeof(icons));
   icons[OZONE_ENTRIES_ICONS_TEXTURE_FILE] = 1;
   icons[OZONE_ENTRIES_ICONS_TEXTURE_IMAGE] = 2;
   icons[OZONE_ENTRIES_ICONS_TEXTURE_MUSIC] = 3;
   icons[OZONE_ENTRIES_ICONS_TEXTURE_MOVIE] = 4;
#ifdef HAVE_PYROWAVE
   icons[OZONE_ENTRIES_ICONS_TEXTURE_STREAM] = 6;
   CHECK(ozone_entries_icon_get_texture(ozone, icons,
            MENU_ENUM_LABEL_PYROWAVE_DEVICES, "", "",
            MENU_SETTING_ACTION, true) == 6 &&
         ozone_entries_icon_get_texture(ozone, icons,
            MENU_ENUM_LABEL_PYROWAVE_SEND, "", "",
            MENU_SETTING_ACTION, false) == 6,
         "PyroWave Devices and send targets use the broadcast icon");
#endif
   icons[OZONE_ENTRIES_ICONS_TEXTURE_NETWORK] = 5;
   CHECK(ozone_entries_icon_get_texture(ozone, icons,
            MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM, "", "",
            MENU_SETTINGS_NETPLAY_ROOMS_START, false) == 5 &&
         ozone_entries_icon_get_texture(ozone, icons,
            MENU_ENUM_LABEL_CONNECT_NETPLAY_ROOM, "", "",
            MENU_SETTINGS_NETPLAY_ROOMS_START + 7, true) == 5,
         "Netplay room icon missing on first or selected host");
   for (i = 1; i <= 1024; i++)
   {
      ozone->categories_selection_ptr = i;
      CHECK(ozone_entries_icon_get_texture(ozone, icons, MSG_UNKNOWN,
               "", "", FILE_TYPE_RPL_ENTRY, false) == 1,
            "playlist category reads a system-tab icon");
      CHECK(ozone_entries_icon_get_texture(ozone, icons, MSG_UNKNOWN,
               "", "", FILE_TYPE_PLAYLIST_COLLECTION, false) == 1,
            "playlist collection reads a system-tab icon");
   }
   ozone->system_tab_end = 1;
   ozone->tabs[1] = OZONE_SYSTEM_TAB_MUSIC;
   ozone->categories_selection_ptr = 1;
   CHECK(ozone_entries_icon_get_texture(ozone, icons, MSG_UNKNOWN,
            "", "", FILE_TYPE_RPL_ENTRY, false) == 3,
         "guarded category lookup loses the Music tab icon");
}

static unsigned glyph_draws, glyph_count;
static gfx_display_mesh_vertex_t glyph_vertices[256 * MENU_BUTTON_STROKE_VERTICES + 1];

static unsigned glyph_blend_changes;

static void check_glyph_blend(void *data)
{
   glyph_blend_changes++;
}

static bool check_glyph_mesh(void *data, unsigned dims,
      const struct gfx_display_mesh *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   const gfx_display_mesh_stream_t *stream =
         (const gfx_display_mesh_stream_t*)mesh->vertices;
   (void)data;
   (void)dims;
   (void)mvp;
   (void)texture;
   (void)tint;
   glyph_draws++;
   CHECK(!mesh->id && mesh->vertex_count < ARRAY_SIZE(glyph_vertices),
         "footer lends a bounded vertex stream");
   if (mesh->id || mesh->vertex_count >= ARRAY_SIZE(glyph_vertices))
      return false;
   glyph_vertices[mesh->vertex_count].rgba[3] = 37;
   glyph_count = stream->write(stream->user, glyph_vertices);
   CHECK(glyph_count == mesh->vertex_count && glyph_vertices[glyph_count].rgba[3] == 37,
         "the writer fills exactly the promised lend");
   return true;
}

static void check_glyph_quad(gfx_display_ctx_draw_t *draw, void *data, unsigned dims)
{
   unsigned *quads = (unsigned*)data;
   (void)dims;
   CHECK(VIDEO_SCALE_W(draw->dims) && VIDEO_SCALE_H(draw->dims),
         "fallback mask has visible pixels");
   (*quads)++;
}

static void check_control_blending(ozone_handle_t *ozone)
{
   gfx_display_t *disp = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = disp->dispctx;
   gfx_display_ctx_driver_t ctx = {0};
   gfx_surface_t mask = {0};
   ozone_theme_t *saved_theme = ozone->theme;
   ozone_theme_t theme = *saved_theme;
   float scale = ozone->last_scale_factor;
   math_matrix_4x4 mat = {0};
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   unsigned i, quads = 0;

   ctx.draw = check_glyph_quad;
   ctx.blend_begin = ctx.blend_end = check_glyph_blend;
   disp->dispctx = &ctx;
   mask.handle = 1;
   theme.textures[OZONE_THEME_TEXTURE_CURSOR_NO_BORDER] = &mask;
   theme.textures[OZONE_THEME_TEXTURE_CHECK] = &mask;
   ozone->theme = &theme;
   ozone->last_scale_factor = 1.0f;
   for (i = 0; i < 2; i++)
   {
      float color[16] = {0};
      unsigned changes = i ? 0 : 2;
      if (i)
         gfx_display_blend_begin(&ctx, &quads);
      glyph_blend_changes = quads = 0;
      gfx_display_draw_quad(disp, &quads, dims, 0, 0,
            VIDEO_SCALE_PACK(20, 10), dims, color, NULL);
      CHECK(quads == 1 && glyph_blend_changes == changes,
            "immediate quad respects the caller's blend group");
      glyph_blend_changes = quads = 0;
      gfx_display_draw_cursor(disp, &quads, dims, true,
            color, 16.0f, 1, 80, 80);
      CHECK(quads == 1 && glyph_blend_changes == changes,
            "mouse cursor respects the caller's blend group");
      glyph_blend_changes = quads = 0;
      ozone_draw_cursor_slice(ozone, disp, &quads, dims,
            40, 120, 52, 40, 1.0f, &mat);
      CHECK(quads && disp->blend_on == (i != 0)
            && glyph_blend_changes == changes,
            "cursor preserves the caller's blend state");
      glyph_blend_changes = quads = 0;
      ozone_draw_checkmark(ozone, disp, &quads, dims, 80, 80, &mat);
      CHECK(quads && disp->blend_on == (i != 0)
            && glyph_blend_changes == changes,
            "checkmark preserves the caller's blend state");
      if (i)
         gfx_display_blend_end(&ctx, &quads);
   }
   ozone->last_scale_factor = scale;
   ozone->theme = saved_theme;
   disp->dispctx = saved;
}

static void check_thumbnail_blending(void)
{
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   gfx_display_ctx_driver_t ctx = {0};
   gfx_thumbnail_t thumb = {0};
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   unsigned quads = 0;
   ctx.draw = check_glyph_quad;
   ctx.blend_begin = ctx.blend_end = check_glyph_blend;
   display->dispctx = &ctx;
   thumb.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   thumb.texture = 1;
   thumb.alpha = 1.0f;
   thumb.dims = VIDEO_SCALE_PACK(48, 48);
   gfx_display_blend_begin(&ctx, &quads);
   glyph_blend_changes = 0;
   gfx_thumbnail_draw_rounded(&quads, dims, &thumb, 0, 0, thumb.dims, 4);
   CHECK(display->blend_on && !glyph_blend_changes,
         "tile thumbnail leaves blending active for the next icon");
   gfx_display_blend_end(&ctx, &quads);
   glyph_blend_changes = 0;
   gfx_thumbnail_draw(&quads, dims, &thumb, 0, 0, thumb.dims,
         GFX_THUMBNAIL_ALIGN_CENTRE, 1.0f, 1.0f, NULL);
   CHECK(!display->blend_on && glyph_blend_changes == 2 && quads >= 2,
         "standalone thumbnail balances its blend group");
   display->dispctx = saved;
}

static void check_face_glyphs(ozone_handle_t *ozone)
{
   static const enum menu_action actions[] = {
      MENU_ACTION_SCAN, MENU_ACTION_SEARCH, MENU_ACTION_OK, MENU_ACTION_CANCEL
   };
   static const unsigned ids[] = {
      RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X,
      RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A
   };
   struct retro_keybind saved[4];
   static gfx_display_t display;
   static gfx_display_ctx_driver_t ctx;
   struct menu_state *menu = menu_state_get_ptr();
   settings_t *settings = config_get_ptr();
   bool swap = settings->bools.input_menu_swap_ok_cancel_buttons;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   unsigned i, j, quads = 0;
   menu_button_batch_t batch;
   for (i = 0; i < ARRAY_SIZE(ids); i++)
   {
      struct retro_keybind *bind = input_config_bind_edit(0, ids[i]);
      saved[i] = *bind;
      bind->joykey = NO_BTN;
      bind->joyaxis = AXIS_NONE;
   }
   ctx.mesh_draw = check_glyph_mesh;
   display.dispctx = &ctx;
   settings->bools.input_menu_swap_ok_cancel_buttons = true;
   batch.count = batch.vertices = 0;
   for (i = 0; i < ARRAY_SIZE(actions); i++)
      ozone_button_icon(ozone, &batch, &display, NULL, 10, actions[i],
            dims, 40, 40 * i, 40);
   /* Square, triangle, cross and circle have 4, 3, 3 and 48 strokes. */
   CHECK(batch.count == 4 && batch.vertices == 58 * MENU_BUTTON_STROKE_VERTICES
         && !glyph_draws,
         "four PlayStation shapes queue together");
   menu_button_batch_flush(&batch, &display, NULL, dims);
   CHECK(glyph_draws == 1 && glyph_count == 58 * MENU_BUTTON_STROKE_VERTICES
         && !batch.count && !batch.vertices,
         "one submission for the four face buttons");
   for (i = 0; i < glyph_count; i++)
   {
      /* Two triangles per band, with transparent outer edges. */
      static const unsigned char opaque[] = {
         0,0,1,1,0,1, 1,1,1,1,1,1, 1,1,0,0,1,0
      };
      unsigned stroke = i / MENU_BUTTON_STROKE_VERTICES;
      unsigned slot = stroke < 4 ? 0 : stroke < 7 ? 1 : stroke < 10 ? 2 : 3;
      float x = (glyph_vertices[i].x + 1) * 320 - slot * 40;
      float y = (1 - glyph_vertices[i].y) * 240 - 10;
      float inset = opaque[i % ARRAY_SIZE(opaque)] ? 5.0f : 4.0f;
      CHECK(x > inset && x < 40 - inset && y > inset && y < 40 - inset,
            "each glyph stays inset in its own icon slot");
      CHECK(glyph_vertices[i].rgba[0] == FONT_COLOR_GET_RED(ozone->theme->text_rgba)
            && glyph_vertices[i].rgba[3] == (opaque[i % ARRAY_SIZE(opaque)]
               ? FONT_COLOR_GET_ALPHA(ozone->theme->text_rgba) : 0),
            "glyph keeps the footer tint");
   }
   for (j = MENU_BUTTONS_NINTENDO; j <= MENU_BUTTONS_XBOX; j++)
   {
      menu->legend_family = j;
      for (i = 0; i < ARRAY_SIZE(actions); i++)
         ozone_button_icon(ozone, &batch, &display, NULL, 10, actions[i],
               dims, 40, 40 * i, 40);
      CHECK(batch.count == 4 && batch.glyphs[0].ring && batch.glyphs[1].ring
            && batch.glyphs[2].ring && batch.glyphs[3].ring,
            "lettered controllers use four circled face buttons");
      menu_button_batch_flush(&batch, &display, NULL, dims);
   }
   ctx.mesh_draw = NULL;
   footer_width_unit = 200;
   ctx.draw = check_glyph_quad;
   menu->legend_family = MENU_BUTTONS_PLAYSTATION;
   ozone_button_icon(ozone, &batch, &display, &quads, 10, MENU_ACTION_SCAN,
         dims, 40, 0, 40);
   menu_button_batch_flush(&batch, &display, &quads, dims);
   CHECK(quads == 4 && !batch.count, "quad-only footer draws the square in four runs");
   CHECK(!footer_width_calls, "face symbols skip text measurement");
   menu->legend_keyboard = true;
   {
      static const char *keys[] = {
         "/", "Enter", "Bksp", "Left", "Right", "Up", "Down", "Space",
         "Del", "PgUp", "PgDn", "RShift"
      };
      for (i = 0; i < ARRAY_SIZE(keys); i++)
         CHECK(menu_button_draw(NULL, &display, &quads, ozone->fonts.footer.font,
               keys[i], 10, 0, 40, 16, dims, 0xffffffff), "keycap span fallback");
      CHECK(quads > 4 && !footer_width_calls, "keycaps skip font measurement");
      ctx.mesh_draw = check_glyph_mesh;
      ctx.draw = NULL;
      for (i = 0; i < ARRAY_SIZE(keys); i++)
      {
         unsigned slot = batch.count;
         CHECK(menu_button_draw(&batch, &display, NULL, ozone->fonts.footer.font,
               keys[i], 10, 40 * i, 40, 40, dims, 0xffffffff)
               && batch.glyphs[slot].id == MENU_SYMBOL_KEY_SLASH + i,
               "keyboard shortcut selects its own keycap");
      }
      menu_button_batch_flush(&batch, &display, NULL, dims);
      CHECK(!footer_width_calls && menu_key_symbol_id("Return") == MENU_SYMBOL_KEY_ENTER
            && menu_key_symbol_id("Backspace") == MENU_SYMBOL_KEY_BACKSPACE,
            "unified names share the same keycaps");
   }
   {
      static const char keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
      char key[2] = {0};
      ctx.mesh_draw = NULL;
      ctx.draw = check_glyph_quad;
      for (i = 0; i < sizeof(keys) - 1; i++)
      {
         unsigned before = quads;
         key[0] = keys[i];
         CHECK(menu_button_draw(NULL, &display, &quads, ozone->fonts.footer.font,
               key, 10, 0, 40, 16, dims, 0xffffffff) && quads > before + 4,
               "fixed blitter draws both the frame and the character");
      }
      ctx.mesh_draw = check_glyph_mesh;
      ctx.draw = NULL;
      for (i = 0; i < sizeof(keys) - 1; i++)
      {
         unsigned slot = batch.count;
         key[0] = keys[i];
         CHECK(menu_button_draw(&batch, &display, NULL, ozone->fonts.footer.font,
               key, 10, slot * 40, 40, 40, dims, 0xffffffff)
               && batch.glyphs[slot].id == MENU_SYMBOL_KEY_A + i
               && menu_button_pixels((enum menu_button_symbol)batch.glyphs[slot].id),
               "bound letters and digits use keyboard shapes, including A/B/X/Y");
      }
      menu_button_batch_flush(&batch, &display, NULL, dims);
      CHECK(!footer_width_calls, "alphanumeric keys skip text measurement");
   }
   {
      unsigned draws = glyph_draws;
      unsigned before = quads;
      menu->legend_keyboard = false;
      for (i = 0; input_config_key_map[i].str[0]; i++)
      {
         unsigned key = input_config_key_map[i].key;
         unsigned id = menu_bind_key_symbol(key);
         uint64_t rows[10];
         unsigned width;
         if (key == RETROK_UNKNOWN)
            continue;
         CHECK(id && id < MENU_SYMBOL_MOUSE_1, "every configurable key has an icon");
         if (!id)
            continue;
         width = menu_bind_key_pixels(id, rows);
         CHECK(width == menu_bind_key_width(id) && rows[8] == (1u << width) - 1,
               "key fits the software value column");
         menu_bind_key_draw(&display, NULL, dims, id, 20, 40, 30, 0x11ffffcc);
         draws++;
         CHECK(glyph_draws == draws && glyph_count > 8 * MENU_BUTTON_STROKE_VERTICES,
               "binding draws its frame and legend together in pad mode");
      }
      for (i = MENU_SYMBOL_MOUSE_1; i <= MENU_SYMBOL_MOUSE_5; i++)
      {
         uint64_t rows[10];
         unsigned pair = (i << 8) | MENU_SYMBOL_KEY_LCTRL;
         unsigned width = menu_bind_key_pixels(pair, rows);
         CHECK(width == menu_bind_key_width(pair) && width == 42
               && (rows[5] >> 30) && (rows[5] & 1), "mouse and Ctrl fit the software row");
         menu_bind_key_draw(&display, NULL, dims, pair, 20, 40, 30, 0x11ffffcc);
         draws++;
         CHECK(glyph_draws == draws, "mixed mouse and key icons share a mesh submission");
      }
      {
         uint64_t rows[10];
         CHECK(menu_bind_key_pixels(MENU_SYMBOL_INSTALLED, rows) == 10
               && (rows[6] & 0x20), "installed check fits the software value column");
         /* XMB draws the whole list in one blend group. */
         ctx.blend_begin = ctx.blend_end = check_glyph_blend;
         gfx_display_blend_begin(&ctx, NULL);
         glyph_blend_changes = 0;
         menu_bind_key_draw(&display, NULL, dims, MENU_SYMBOL_INSTALLED,
               20, 40, 30, 0x11ffffcc);
         draws++;
         CHECK(glyph_draws == draws, "installed check and ring share one draw");
         CHECK(!glyph_blend_changes && disp_get_ptr()->blend_on,
               "installed badge preserves blending for subsequent core icons");
         gfx_display_blend_end(&ctx, NULL);
         glyph_blend_changes = 0;
         menu_bind_key_draw(&display, NULL, dims, MENU_SYMBOL_INSTALLED,
               20, 40, 30, 0x11ffffcc);
         draws++;
         CHECK(glyph_blend_changes == 2 && !disp_get_ptr()->blend_on,
               "standalone badge opens and closes its own blend group");
         ctx.blend_begin = ctx.blend_end = NULL;
      }
      for (i = MENU_SYMBOL_AXIS_L_RIGHT; i <= MENU_SYMBOL_AXIS_GENERIC; i++)
      {
         uint64_t rows[10];
         unsigned combo = (i << 16) | (MENU_SYMBOL_MOUSE_1 << 8) | MENU_SYMBOL_KEY_LCTRL;
         unsigned width = menu_bind_key_pixels(combo, rows);
         CHECK(width == menu_bind_key_width(combo) && width <= 64 && (rows[4] >> 42),
               "axis, mouse and modifier fit the software row");
         menu_bind_key_draw(&display, NULL, dims, combo, 20, 40, 30, 0x11ffffcc);
         CHECK(glyph_draws > draws, "mixed axis binding emits a mesh");
         draws = glyph_draws;
      }
      ctx.mesh_draw = NULL;
      ctx.draw = check_glyph_quad;
      menu_bind_key_draw(&display, &quads, dims, (MENU_SYMBOL_AXIS_R_UP << 16)
            | (MENU_SYMBOL_MOUSE_1 << 8)
            | MENU_SYMBOL_KEY_F1, 20, 40, 16, 0xffffffff);
      CHECK(quads > before, "named binding has a fixed blitter fallback");
      menu->legend_keyboard = true;
   }
   footer_width_unit = 200;
   CHECK(!menu_button_draw(&batch, &display, NULL, ozone->fonts.footer.font,
         "Keypad 0", 10, 0, 40, 40, dims, 0xffffffff) && !batch.count
         && footer_width_calls == 1, "an unsupported key name retains the text fallback");
   footer_width_unit = 10;
   menu->legend_keyboard = false;
   for (i = 0; i < ARRAY_SIZE(ids); i++)
      *input_config_bind_edit(0, ids[i]) = saved[i];
   settings->bools.input_menu_swap_ok_cancel_buttons = swap;
   menu->legend_family = MENU_BUTTONS_PLAYSTATION;
}

static void check_button_icons(ozone_handle_t *ozone)
{
   struct menu_state *menu = menu_state_get_ptr();
   font_renderer_t renderer = {0};
   font_data_t font = {0};
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   unsigned search = RETRO_DEVICE_ID_JOYPAD_X;
   unsigned left = RETRO_DEVICE_ID_JOYPAD_Y;
   struct input_bind_label names = {0};
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   ozone->theme = &ozone_theme_dark;
   renderer.get_message_width = check_footer_message_width;
   font.renderer = &renderer;
   ozone->fonts.footer.font = &font;
   footer_width_unit = 10;
   menu->legend_profile = 1;
   menu->legend_pad = menu->legend_port = 0;
   menu->legend_keyboard = menu->legend_pointer = false;
   menu->legend_family = MENU_BUTTONS_PLAYSTATION;
   footer_width_calls = 0;
   check_control_blending(ozone);
   check_thumbnail_blending();
   check_face_glyphs(ozone);
   input_autoconf_bind_edit(0, left)->joykey = 42;
   input_config_bind_edit(0, search)->joykey = 42;
   names.joykey = strdup("Action Button Left (42)");
   input_autoconf_bind_names_take(0, left, &names);
   footer_width_calls = 0;
   CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_SEARCH, dims, 20, 0, 40)
         == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L,
         "a long profile label falls back to the remapped face");
   CHECK(footer_width_calls == 1, "measure a profile label once");
   menu->legend_pointer = true;
   CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_SEARCH, dims, 20, 0, 40)
         == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_U && footer_width_calls == 1,
         "pointer mode keeps the native search icon without measuring text");
   menu->legend_pointer = false;
   {
      struct retro_keybind *direction = input_config_bind_edit(0,
            RETRO_DEVICE_ID_JOYPAD_RIGHT);
      unsigned saved = direction->joykey;
      unsigned key = RETRO_KEYBIND_KEY(direction);
      bool unified = config_get_ptr()->bools.menu_unified_controls;
      direction->joykey = 42;
      CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_RIGHT, dims, 20, 0, 40)
            == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_BTN_L,
            "a remapped page direction uses its physical face");
      direction->joykey = HAT_MAP(0, HAT_LEFT_MASK);
      CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_RIGHT, dims, 20, 0, 40)
            == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_L,
            "a reversed direction follows the primary hat");
      menu->legend_pointer = true;
      CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_RIGHT, dims, 20, 0, 40)
            == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_R,
            "pointer mode keeps the native direction");
      menu->legend_pointer = false;
      menu->legend_keyboard = true;
      config_get_ptr()->bools.menu_unified_controls = false;
      CHECK(string_is_equal(menu_button_label(MENU_ACTION_LEFT), "Left")
            && string_is_equal(menu_button_label(MENU_ACTION_RIGHT), "Right"),
            "menu arrow keys follow the fixed keyboard shortcuts");
      config_get_ptr()->bools.menu_unified_controls = true;
      RETRO_KEYBIND_SET_KEY(direction, RETROK_d);
      CHECK(string_is_equal(menu_button_label(MENU_ACTION_RIGHT), "D"),
            "a unified directional binding follows its key");
      CHECK(!ozone_footer_needs_key_text(),
            "procedural letter keycaps retain compact footer spacing");
      RETRO_KEYBIND_SET_KEY(direction, RETROK_F1);
      CHECK(ozone_footer_needs_key_text(),
            "a remapped text key reserves the wider footer column");
      RETRO_KEYBIND_SET_KEY(direction, key);
      direction->joykey = saved;
      config_get_ptr()->bools.menu_unified_controls = unified;
      menu->legend_keyboard = false;
   }
   input_config_bind_edit(0, search)->joykey = HAT_MAP(0, HAT_DOWN_MASK);
   CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_SEARCH, dims, 8, 0, 40)
         == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D,
         "a primary hat uses its own direction");
   names.joykey = strdup("Custom direction");
   input_config_bind_names_take(0, search, &names);
   CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_SEARCH, dims, 8, 0, 40)
         == OZONE_ENTRIES_ICONS_TEXTURE_INPUT_DPAD_D,
         "a custom hat name keeps the same positional fallback");
   input_config_bind_names_drop(0, search);
   menu->legend_keyboard = true;
   CHECK(ozone_button_icon(ozone, NULL, NULL, NULL, 0, MENU_ACTION_START, dims, 8, 0, 40)
         == OZONE_ENTRIES_ICONS_TEXTURE_LAST,
         "a keyboard shortcut must not turn into a controller icon");
   input_config_bind_edit(0, search)->joykey = NO_BTN;
   input_autoconf_bind_edit(0, left)->joykey = NO_BTN;
   input_autoconf_bind_names_free(0);
   menu->legend_keyboard = false;
   menu->legend_profile = 0;
   if (init)
      retroarch_config_deinit();
}

static void check_footer_font_refresh(ozone_handle_t *ozone)
{
   font_renderer_t renderer;
   font_data_t font;
   int original_width;
   const char *original_label;
   memset(ozone, 0, sizeof(*ozone));
   memset(&renderer, 0, sizeof(renderer));
   memset(&font, 0, sizeof(font));
   renderer.get_message_width = check_footer_message_width;
   font.renderer = &renderer;
   ozone->fonts.footer.font = &font;
   footer_width_unit = 8;
   ozone_cache_footer_labels(ozone);
   CHECK(ozone->footer_labels.key_width == 5 * footer_width_unit,
         "keyboard legends use the footer font for their column");
   CHECK(!strstr(ozone->footer_labels.page_navigation.str, "Left/Right"),
         "page caption leaves the controls to the active bindings");
   ozone->depth = 2;
   ozone->footer_labels.pad_find.x = 130 + ozone->footer_labels.page_navigation.width;
   CHECK(ozone->footer_labels.resume.width > 0 && ozone->footer_labels.resume.str
         == ozone->footer_labels.confirm[OZONE_CONFIRM_RESUME].str,
         "Resume icon has a measured caption");
   CHECK(!ozone_footer_pages_fit(ozone, 40, 35, 1.6f, 8, false),
         "disabled quick scroll hides the page controls");
   CHECK(ozone_footer_pages_fit(ozone, 40, 35, 1.6f, 8, true),
         "two navigation controls and caption fit with one pixel to spare");
   ozone->footer_labels.pad_find.x -= 2;
   CHECK(!ozone_footer_pages_fit(ozone, 40, 35, 1.6f, 8, true),
         "drop both controls with the caption before they overlap Press to Find");
   ozone->depth = 0;
   original_width = ozone->footer_labels.back.width;
   original_label = ozone->footer_labels.back.str;
   footer_width_calls = 0;
   ozone->more_items[0].label = "Fullscreen thumbnails";
   ozone->more_items[1].label = "Sort";
   ozone->more_count = 2;
   ozone->more_selection = 1;
   ozone->more_label_width = (int)strlen(ozone->more_items[0].label) * footer_width_unit;
   ozone->more_open = true;
   ozone_refresh_footer_labels(ozone);
   CHECK(!footer_width_calls && ozone->more_open,
         "unchanged footer metrics remeasure labels or dismiss More");
   /* A video-thread rebuild can finish after the language was cached. */
   footer_width_unit = 16;
   ozone->footer_labels_font_generation = font_driver_get_generation() - 1;
   ozone_refresh_footer_labels(ozone);
   CHECK(ozone->footer_labels.key_width == 5 * footer_width_unit,
         "rebuilt footer font retains stale keyboard width");
   CHECK(footer_width_calls && original_width
         && ozone->footer_labels.back.width == original_width * 2,
         "rebuilt footer font retains stale label widths");
   CHECK(ozone->more_open && ozone->more_count == 2 && ozone->more_selection == 1,
         "rebuilt footer font loses the focused More action");
   CHECK(ozone->more_label_width == (int)strlen(ozone->more_items[0].label) * footer_width_unit,
         "rebuilt footer font retains More's old label width");
   CHECK(original_label && ozone->footer_labels.back.str == original_label,
         "footer font refresh does not borrow the cached translation");
   footer_width_calls = 0;
   ozone->more_open = true;
   ozone_refresh_footer_labels(ozone);
   CHECK(!footer_width_calls && ozone->more_open,
         "footer font refresh does not acknowledge the rebuilt generation");
   ozone->more_open = false;
   ozone->fonts.footer.font = NULL;
}

static void check_compact_reset(ozone_handle_t *ozone)
{
   ozone_footer_label_t *reset = &ozone->footer_labels.reset_to_default;
   ozone->last_scale_factor = 1.0f;
   ozone->footer_labels.confirm[OZONE_CONFIRM_OK].width = ozone->footer_labels.back.width = 30;
   ozone->footer_labels.reset_short.width = 45;
   reset->width = 210;
   reset->show = true;
   ozone_layout_footer(ozone, 320, 10, 35, 1.6f, 51, false, false);
   CHECK(ozone->footer_labels.compact_reset && reset->show && !ozone->footer_labels.more.show,
         "short Reset should keep Start visible");
   CHECK(ozone_footer_action(ozone, (unsigned)(reset->x + 80)) == MENU_ACTION_START &&
         ozone_footer_action(ozone, (unsigned)(reset->x + 83)) != MENU_ACTION_START,
         "short Reset hit area must end with its label");
   ozone_layout_footer(ozone, 640, 10, 35, 1.6f, 51, false, false);
   CHECK(!ozone->footer_labels.compact_reset && reset->show && reset->width == 210,
         "wider layout should restore the full Reset label");
   memset(&ozone->footer_labels, 0, sizeof(ozone->footer_labels));
}

static void check_footer(ozone_handle_t *ozone, unsigned width,
      float scale, bool swap)
{
   ozone_footer_label_t *labels[] = {
      &ozone->footer_labels.ok, &ozone->footer_labels.back,
      &ozone->footer_labels.resume, &ozone->footer_labels.search,
      &ozone->footer_labels.cycle_thumbnails,
      &ozone->footer_labels.random_select,
      &ozone->footer_labels.clear_setting,
      &ozone->footer_labels.delete_state, &ozone->footer_labels.scan,
      &ozone->footer_labels.combo_right, &ozone->footer_labels.combo_left,
      &ozone->footer_labels.reset_to_default, &ozone->footer_labels.help,
      &ozone->footer_labels.fullscreen_thumbnails,
      &ozone->footer_labels.manage, &ozone->footer_labels.metadata_override
   };
   const enum menu_action actions[] = {
      MENU_ACTION_OK, MENU_ACTION_CANCEL, MENU_ACTION_RESUME,
      MENU_ACTION_SEARCH, MENU_ACTION_SEARCH, MENU_ACTION_SCAN,
      MENU_ACTION_SCAN, MENU_ACTION_SCAN, MENU_ACTION_SCAN,
      MENU_ACTION_RIGHT, MENU_ACTION_LEFT, MENU_ACTION_START,
      MENU_ACTION_INFO, MENU_ACTION_START, MENU_ACTION_START, MENU_ACTION_INFO
   };
   float ok_x, back_x;
   size_t i, j;

   ozone->last_scale_factor = scale;
   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      labels[i]->width = (i == 2) ? 0 : (int)(60 * scale);
      labels[i]->show = true;
   }
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap, false);
   ok_x   = ozone->footer_labels.ok.x;
   back_x = ozone->footer_labels.back.x;

   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      float end;
      if (!labels[i]->show)
         continue;
      end = labels[i]->x + (i < 2
            ? MIN(labels[i]->width, ozone->footer_labels.primary_width)
            : labels[i]->width) + 36.6f * scale;
      CHECK(labels[i]->x >= 40 * scale, "hint extends past left margin");
      CHECK(end <= width - 40 * scale + 0.1f,
            "hint extends past right margin");
      CHECK(ozone_footer_action(ozone, (unsigned)(labels[i]->x + 5 * scale))
            == actions[i], "visible hint dispatches the wrong action");
      for (j = i + 1; j < ARRAY_SIZE(labels); j++)
         if (labels[j]->show)
            CHECK(end <= labels[j]->x || labels[j]->x
                  + (j < 2 ? MIN(labels[j]->width, ozone->footer_labels.primary_width)
                        : labels[j]->width) + 36.6f * scale <= labels[i]->x,
                  "visible hints overlap");
   }
   if (ozone->footer_labels.fullscreen_thumbnails.show)
   {
      /* A path can change between drawing the footer and release. */
      ozone->savestate_thumbnail_file_path[0] = 'x';
      CHECK(ozone_footer_action(ozone,
            (unsigned)(ozone->footer_labels.fullscreen_thumbnails.x + 5 * scale))
            == MENU_ACTION_START, "dispatch the action shown at layout");
      ozone->savestate_thumbnail_file_path[0] = 0;
   }
   CHECK(ozone->footer_labels.combo_left.show
         == ozone->footer_labels.combo_right.show,
         "combination controls are only partly visible");
   CHECK(ozone_footer_action(ozone, 0) == MENU_ACTION_NOOP,
         "left margin triggers an action");
   CHECK(ozone_footer_action(ozone, width - 1) == MENU_ACTION_NOOP,
         "right margin triggers an action");
   CHECK(ozone_footer_action(ozone, (unsigned)(ok_x - 2 * scale))
         == MENU_ACTION_NOOP, "gap beside OK triggers an action");

   ozone->footer_labels.resume.show = false;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap, false);
   CHECK(ozone->footer_labels.ok.x == ok_x,
         "OK moves when Resume disappears");
   CHECK(ozone->footer_labels.back.x == back_x,
         "Back moves when Resume disappears");
   CHECK(swap ? back_x > ok_x : ok_x > back_x,
         "OK/Back swap preference is ignored");

   /* Metadata remains independently clickable if its thumbnail hint
    * is absent. Hidden labels must never expand hit areas. */
   for (i = 2; i < ARRAY_SIZE(labels); i++)
      labels[i]->show = false;
   ozone->footer_labels.metadata_override.show = true;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap, false);
   if (ozone->footer_labels.metadata_override.show)
      CHECK(ozone_footer_action(ozone, (unsigned)
               (ozone->footer_labels.metadata_override.x + 5 * scale))
            == MENU_ACTION_INFO, "metadata depends on thumbnail hint");

   /* A long translation is omitted without moving primary controls. */
   ozone->footer_labels.search.show = true;
   ozone->footer_labels.search.width = (int)width;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap, false);
   CHECK(!ozone->footer_labels.search.show, "overwide hint is still drawn");
   CHECK(ozone->footer_labels.ok.x == ok_x,
         "long translation moves OK");
   CHECK(ozone->footer_labels.back.x == back_x,
         "long translation moves Back");
}

static void check_cover_details(ozone_handle_t *ozone)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   gfx_thumbnail_path_data_t *saved_path = menu_st->thumbnail_path_data;
   settings_t *saved_settings = config_get_ptr();
   gfx_thumbnail_path_data_t *path = gfx_thumbnail_path_init();
   CHECK(path != NULL, "cannot allocate cover details fixture");
   if (!path)
      return;
   if (!saved_settings)
      retroarch_config_init();
   menu_st->thumbnail_path_data = path;
   path->playlist_left_mode = PLAYLIST_THUMBNAIL_MODE_OFF;
   path->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_OFF;
   memset(ozone, 0, sizeof(*ozone));
   ozone->depth = 1;
   ozone->categories_selection_ptr = 1;
   ozone->flags = OZONE_FLAG_IS_PLAYLIST;
   ozone->cover_list = true;
   ozone->dimensions.thumbnail_bar_width = 377;
   CHECK(ozone_cover_details_available(ozone),
         "metadata-only cover rows have no Details action");
   CHECK(!ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "disabled artwork offers fullscreen");
   ozone->cover_details_open = true;
   ozone_entries_update_thumbnail_bar(ozone, false, true, false);
   CHECK(ozone->show_thumbnail_bar
         && ozone->animations.thumbnail_bar_position == 377,
         "opening metadata-only Details does not reserve the pane");
   ozone->cover_details_open = false;
   ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR
         | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE;
   path->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_BOXARTS;
   ozone_entries_update_thumbnail_bar(ozone, false, true, false);
   CHECK(!ozone->show_thumbnail_bar && !ozone->animations.thumbnail_bar_position
         && ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "closed Details must leave the list wide and fullscreen reachable");
   path->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_OFF;
   path->playlist_left_mode = PLAYLIST_THUMBNAIL_MODE_BOXARTS;
   CHECK(ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "closed Details loses fullscreen for left-only artwork");
   ozone->hide_thumbnail_bar = true;
   CHECK(!ozone_cover_details_available(ozone)
         && ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "narrow layouts must keep fullscreen available without offering a pane");
   ozone->hide_thumbnail_bar = false;
   ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(!ozone_cover_details_available(ozone)
         && !ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "sidebar offers actions for an unfocused cover");
   ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone->cover_list = false;
   CHECK(ozone_thumbnail_bar_wanted(ozone),
         "closed Details suppresses the ordinary list's thumbnail bar");
   menu_st->thumbnail_path_data = saved_path;
   free(path);
   if (!saved_settings)
      retroarch_config_deinit();
}

static void check_cover_footer(ozone_handle_t *ozone)
{
   memset(ozone, 0, sizeof(*ozone));
   ozone->cover_list = true;
   ozone->show_sidebar = true;
   ozone->depth = 1;
   ozone->categories_selection_ptr = 1;
   ozone->flags = OZONE_FLAG_IS_PLAYLIST;
   ozone->footer_labels.search.show = true;
   ozone->footer_labels.random_select.show = true;
   ozone->footer_labels.fullscreen_thumbnails.show = true;
   ozone->footer_labels.metadata_override.show = true;
   ozone_layout_footer(ozone, 3840, 40, 35, 1.6f, 51, false, false);
   CHECK(ozone->footer_labels.search.show && ozone->footer_labels.more.show
         && !ozone->footer_labels.random_select.show
         && !ozone->footer_labels.fullscreen_thumbnails.show
         && !ozone->footer_labels.metadata_override.show,
         "wide cover footer does not group secondary game actions");
   CHECK(ozone->more_count == 3
         && ozone->more_items[0].action == MENU_ACTION_SCAN
         && ozone->more_items[1].action == MENU_ACTION_START
         && ozone->more_items[2].action == MENU_ACTION_INFO,
         "secondary game actions lose their bindings in More");
   ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone->footer_labels.random_select.show = true;
   ozone->footer_labels.manage.show = true;
   ozone_layout_footer(ozone, 3840, 40, 35, 1.6f, 51, false, false);
   CHECK(ozone->footer_labels.manage.show
         && ozone->footer_labels.random_select.show && !ozone->more_count,
         "sidebar playlist actions are grouped like game actions");
}

static void check_columns(ozone_handle_t *ozone)
{
   ozone->fonts.sidebar.line_height = 24;
   ozone->dimensions.sidebar_entry_height = 44;
   ozone->fonts.title.line_height = 24;
   ozone->dimensions.header_height = 44;
   ozone->fonts.entries_label.glyph_width = 18;
   ozone->dimensions.entry_padding_horizontal_half = 40;
   ozone->dimensions.entry_icon_size = 46;
   ozone->dimensions.entry_icon_padding = 15;
   ozone->dimensions.sidebar_entry_icon_padding = 15;
   ozone->dimensions.sidebar_width_normal = 408;
   ozone->dimensions.sidebar_width_collapsed = 156;
   ozone->dimensions.thumbnail_bar_width = 377;
   ozone_fit_columns(ozone, 1280);
   CHECK(!ozone->compact_sidebar, "wide window unnecessarily collapses sidebar");
   CHECK(!ozone->hide_thumbnail_bar, "wide window loses artwork");
   CHECK(ozone->dimensions.sidebar_entry_height == 44,
         "normal sidebar text changes the standard row spacing");
   CHECK(ozone->dimensions.header_height == 44,
         "normal title text changes the standard header height");
   ozone_fit_columns(ozone, 720);
   CHECK(ozone->compact_sidebar, "narrow window keeps oversized sidebar");
   CHECK(720 - 156 - ozone->dimensions.thumbnail_bar_width >= 429,
         "artwork squeezes the minimum readable list width");
   CHECK(!ozone->hide_thumbnail_bar, "usable narrow artwork is hidden");
   ozone->fonts.entries_label.glyph_width = 36;
   ozone->fonts.entries_label.line_height = 56;
   ozone->fonts.sidebar.line_height = 56;
   ozone->fonts.title.line_height = 56;
   ozone->dimensions.spacer_5px = 5;
   ozone_fit_columns(ozone, 720);
   CHECK(ozone->hide_thumbnail_bar, "large type leaves an unusable artwork sliver");
   CHECK(ozone->dimensions.entry_height >= 66,
         "large type overlaps adjacent rows");
   CHECK(ozone->dimensions.sidebar_entry_height >= 66,
         "large sidebar type overlaps adjacent categories");
   CHECK(ozone->dimensions.header_height >= 66,
         "large title text exceeds the header bounds");
   ozone->flags = 0;
   CHECK(ozone_want_collapse(ozone, false, false),
         "compact navigation does not collapse the sidebar");
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(!ozone_want_collapse(ozone, false, false),
         "sidebar labels remain hidden while choosing a category");
   ozone->fonts.entries_label.glyph_width = 18;
   ozone->dimensions.thumbnail_bar_width = 377;
   ozone_fit_columns(ozone, 1280);
   CHECK(!ozone->hide_thumbnail_bar && !ozone->compact_sidebar,
         "wide layout does not recover after resizing");
}

static void check_motion(ozone_handle_t *ozone)
{
   ozone->reduce_motion = true;
   ozone->theme = &ozone_theme_dark;
   ozone_restart_cursor_animation(ozone);
   CHECK(ozone->theme_dynamic.cursor_border[0]
         == ozone->theme->cursor_border_0[0], "static focus color is lost");
   ozone->flags2 = 0;
   ozone_start_cursor_wiggle(ozone, MENU_ACTION_DOWN);
   CHECK(!(ozone->flags2 & OZONE_FLAG2_CURSOR_WIGGLING),
         "reduced motion starts a boundary wiggle");
   ozone->animations.list_alpha = 0.0f;
   ozone->flags |= OZONE_FLAG_DRAW_OLD_LIST;
   ozone_animation_list_alpha(ozone, true);
   CHECK(ozone->animations.list_alpha == 1.0f,
         "reduced motion queues a list fade");
   CHECK(!(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST),
         "instant navigation retains the outgoing list");
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "instant navigation hides focus");
}

static void check_confirmation(ozone_handle_t *ozone)
{
   menu_rows_t list;
   struct menu_row item;
   menu_file_list_cbs_t cbs;
   unsigned swap, kind;
   float ok_x, back_x;
   memset(&list, 0, sizeof(list));
   memset(&item, 0, sizeof(item));
   memset(&cbs, 0, sizeof(cbs));
   list.list = &item;
   list.size = 1;
   item.actiondata = &cbs;
   ozone->flags = 0;
   ozone->flags2 = 0;
   CHECK(ozone_confirm_for_selection(ozone, NULL, 0, OZONE_CONFIRM_OPTIONS, false)
         == OZONE_CONFIRM_OK, "empty selection has a misleading verb");
   item.type = FILE_TYPE_DIRECTORY;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_OPTIONS, false)
         == OZONE_CONFIRM_OPEN, "directory confirmation does not say Open");
   item.type = FILE_TYPE_RPL_ENTRY;
   ozone->flags = OZONE_FLAG_IS_PLAYLIST;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_OPTIONS, false)
         == OZONE_CONFIRM_OPTIONS, "playlist options are presented as launch");
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RUN, false)
         == OZONE_CONFIRM_RUN, "single-click launch does not say Run");
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RESUME, false)
         == OZONE_CONFIRM_RESUME, "current content is presented as a fresh launch");
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RUN, true)
         == OZONE_CONFIRM_OPEN, "media preview is presented as game launch");
   ozone->flags2 = OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RUN, false)
         == OZONE_CONFIRM_OK, "fullscreen viewer advertises game launch");
   ozone->flags2 = 0;
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RUN, false)
         == OZONE_CONFIRM_OPEN, "category confirmation is presented as launch");
   ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_RUN, false)
         == OZONE_CONFIRM_OK, "empty category advertises an unavailable action");
   ozone->flags = 0;
   item.type = FILE_TYPE_PLAIN;
   cbs.enum_idx = MENU_ENUM_LABEL_RESUME_CONTENT;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, OZONE_CONFIRM_OPTIONS, false)
         == OZONE_CONFIRM_RESUME, "Resume entry has the wrong confirmation");
   CHECK(ozone_confirm_for_selection(ozone, &list, 2, OZONE_CONFIRM_OPTIONS, false)
         == OZONE_CONFIRM_OK, "stale selection reads an entry past the list");

   ozone->last_scale_factor = 1.0f;
   ozone->footer_labels.back.width = 60;
   for (kind = 0; kind < OZONE_CONFIRM_LAST; kind++)
      ozone->footer_labels.confirm[kind].width = 20 + kind * 20;
   for (swap = 0; swap < 2; swap++)
   {
      for (kind = 0; kind < OZONE_CONFIRM_LAST; kind++)
      {
         ozone->confirm_action = (enum ozone_confirm_action)kind;
         ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0, false);
         ok_x = ozone->footer_labels.ok.x;
         back_x = ozone->footer_labels.back.x;
         CHECK((swap ? back_x - ok_x : ok_x - back_x) ==
               51 + (swap ? ozone->footer_labels.confirm[kind].width : 60),
               "primary controls reserve space for a hidden verb");
         CHECK(ozone_footer_action(ozone, (unsigned)(ok_x + 5)) == MENU_ACTION_OK,
               "changing the action verb changes pointer dispatch");
      }
      ozone->confirm_action = OZONE_CONFIRM_OK;
      ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0, false);
      ok_x = ozone->footer_labels.ok.x;
      CHECK(ozone_footer_action(ozone, (unsigned)(ok_x + 62)) == MENU_ACTION_NOOP,
            "reserved space beyond a short label triggers confirmation");
      ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0, true);
      CHECK(!ozone->footer_labels.ok.show && ozone->footer_labels.back.show,
            "empty browser offers a confirm action or loses Back");
      ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR | OZONE_FLAG_EMPTY_PLAYLIST;
      ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0, false);
      CHECK(!ozone->footer_labels.ok.show && ozone->footer_labels.back.show,
            "empty sidebar offers a confirm action");
      CHECK(ozone_footer_action(ozone, (unsigned)ozone->footer_labels.back.x + 5)
            == MENU_ACTION_CANCEL, "empty sidebar loses the Back target");
      ozone->flags = 0;
   }
}

static void check_cover_sublabel(void)
{
   ozone_cover_t cover;
   struct playlist_entry entry;
   char long_name[384];
   memset(&cover, 0, sizeof(cover));
   memset(&entry, 0, sizeof(entry));
   entry.db_name = (char*)"Nintendo - Test.lpl";
   entry.core_name = (char*)"DETECT";
   entry.core_path = (char*)"DETECT";
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(string_is_equal(cover.sublabel, "Nintendo - Test"),
         "system subtitle exposes the playlist extension or autodetect marker");
   ozone_cover_sublabel(&cover, &entry, true, "/cores/default.so", "Playlist Core");
   CHECK(strstr(cover.sublabel, "Playlist Core") != NULL,
         "inherited playlist core is missing from the subtitle");
   CHECK(ozone_count_lines(cover.sublabel) == 2,
         "inherited core displaces the system subtitle");
   ozone_cover_sublabel(&cover, &entry, true, "DETECT", "Playlist Core");
   CHECK(string_is_equal(cover.sublabel, "Nintendo - Test"),
         "unresolved default core is advertised as assigned");
   ozone_cover_sublabel(&cover, &entry, true, "/cores/default.so", "DETECT");
   CHECK(string_is_equal(cover.sublabel, "Nintendo - Test"),
         "default core name exposes the autodetect marker");
   entry.core_name = (char*)"Fixture Core";
   entry.core_path = (char*)"/cores/fixture.so";
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(strstr(cover.sublabel, "Fixture Core") != NULL,
         "assigned core is missing from the subtitle");
   CHECK(ozone_count_lines(cover.sublabel) == 2,
         "system and core do not have separate lines");
   ozone_cover_sublabel(&cover, &entry, true, "/cores/default.so", "Playlist Core");
   CHECK(strstr(cover.sublabel, "Fixture Core") != NULL
         && strstr(cover.sublabel, "Playlist Core") == NULL,
         "playlist default overrides an explicit game core");
   ozone_cover_sublabel(&cover, &entry, false, "/cores/default.so", "Playlist Core");
   CHECK(!*cover.sublabel, "disabled sublabels retain cached text");
   ozone_cover_sublabel(&cover, NULL, true, NULL, NULL);
   CHECK(!*cover.sublabel, "missing playlist entry retains cached text");
   entry.db_name = NULL;
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(*cover.sublabel && *cover.sublabel != '\n',
         "core-only subtitle has an empty first line");
   memset(long_name, 'A', sizeof(long_name) - 1);
   long_name[sizeof(long_name) - 1] = '\0';
   entry.core_name = long_name;
   entry.db_name = (char*)"Nintendo - Test.lpl";
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(strstr(cover.sublabel, "\nNintendo - Test") != NULL,
         "a long core name displaces the system metadata line");
   {
      size_t i;
      const char *line;
      for (i = 0; i + 2 < sizeof(long_name); i += 2)
      {
         long_name[i] = '\xc3';
         long_name[i + 1] = '\xa9';
      }
      long_name[i] = '\0';
      ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
      line = strchr(cover.sublabel, '\n');
      CHECK(line && line > cover.sublabel + 1
            && (unsigned char)line[-2] == 0xc3 && (unsigned char)line[-1] == 0xa9,
            "bounded core metadata splits a UTF-8 character");
   }
   entry.db_name = long_name;
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(strlen(cover.sublabel) < sizeof(cover.sublabel),
         "long playlist metadata is not bounded");
   memset(long_name, 'A', sizeof(long_name) - 1);
   memcpy(long_name, "Nintendo.Test ", 14);
   strlcpy(long_name + sizeof(long_name) - 5, ".lpl", 5);
   entry.core_name = (char*)"Fixture Core";
   ozone_cover_sublabel(&cover, &entry, true, NULL, NULL);
   CHECK(strstr(cover.sublabel, "\nNintendo.Test ") != NULL,
         "truncating a long system name removes its internal punctuation");
}

static void check_cover_wrap(ozone_handle_t *ozone)
{
   unsigned lines;
   ozone->word_wrap = word_wrap;
   ozone->fonts.entries_sublabel.glyph_width = 10;
   ozone->fonts.entries_sublabel.wideglyph_width = 100;
   lines = ozone_cover_wrap_sublabel(ozone,
         "Core: An Emulator With a Long Descriptive Name\nLong System Name", 80);
   CHECK(lines <= 2 && ozone_count_lines(ozone->draw_entry.wrapped_sublabel_str) <= 2,
         "embedded newlines exceed the metadata line limit");
   CHECK(strstr(ozone->draw_entry.wrapped_sublabel_str, "\nLong System Name") != NULL,
         "wrapping the core consumes the system metadata line");
   CHECK(strncmp(ozone->draw_entry.wrapped_sublabel_str, "Core:", 5) == 0,
         "wrapping discards the associated core first");
   lines = ozone_cover_wrap_sublabel(ozone,
         "Core: An Emulator With a Long Descriptive Name", 80);
   CHECK(lines <= 2 && strstr(ozone->draw_entry.wrapped_sublabel_str, "...") != NULL,
         "a single metadata field no longer wraps with a continuation marker");
   CHECK(ozone_cover_wrap_sublabel(ozone, "Core: Test", 5) == 0,
         "metadata is shown when a glyph cannot fit");
   CHECK(!*ozone->draw_entry.wrapped_sublabel_str,
         "narrow metadata retains an old wrapped block");
   ozone->fonts.entries_sublabel.glyph_width = 0;
   CHECK(ozone_cover_wrap_sublabel(ozone, "Core: Test", 80) == 0,
         "missing glyph metrics enter the wrapping path");
}

static void check_metadata_clip(ozone_handle_t *ozone)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_poke_interface_t *saved_poke = video_st->poke;
   video_poke_interface_t poke;
   char text[] = "Core:\nDemo Emulator\nMore Details\nFinal Line";
   unsigned y = 100;
   memset(ozone, 0, sizeof(*ozone));
   memset(&poke, 0, sizeof(poke));
   poke.set_osd_msg = check_metadata_draw;
   video_st->poke = &poke;
   ozone->fonts.footer.line_height = 20;
   ozone->dimensions.footer_height = 20;
   metadata_prefix_drawn = false;
   metadata_draw_count = 0;
   ozone_content_metadata_line(VIDEO_SCALE_PACK(320, 160), ozone,
         &y, 10, text, 0xffffffff, 4);
   CHECK(metadata_prefix_drawn, "an oversized metadata block hides lines that fit");
   CHECK(string_is_equal(text, "Core:\nDemo Emulator\nMore Details\nFinal Line"),
         "metadata clipping changes its cached source text");
   CHECK(y == 150, "clipped metadata does not advance past its visible lines");
   metadata_prefix_drawn = false;
   ozone_content_metadata_line(VIDEO_SCALE_PACK(320, 160), ozone,
         &y, 10, text, 0xffffffff, 4);
   CHECK(!metadata_prefix_drawn && metadata_draw_count == 1 && y == 150,
         "metadata extends into the footer after its visible lines");
   y = 100;
   ozone_content_metadata_line(VIDEO_SCALE_PACK(320, 240), ozone,
         &y, 10, text, 0xffffffff, 4);
   CHECK(metadata_draw_count == 2 && y == 190,
         "metadata that fits changes its normal spacing");
   y = 0;
   ozone_content_metadata_line(VIDEO_SCALE_PACK(320, 10), ozone,
         &y, 10, text, 0xffffffff, 4);
   CHECK(metadata_draw_count == 2 && !y,
         "a footer taller than the window exposes metadata outside the panel");
   video_st->poke = saved_poke;
}

static void check_more(ozone_handle_t *ozone)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   size_t i;
   memset(ozone, 0, sizeof(*ozone));
   ozone->last_scale_factor = 1;
   ozone->last_dims = VIDEO_SCALE_PACK(640, 480);
   ozone->dimensions.header_height = 80;
   ozone->dimensions.footer_height = 80;
   ozone->dimensions.entry_icon_padding = 15;
   ozone->fonts.footer.line_height = 30;
   ozone->fonts.entries_label.line_height = 30;
   ozone->footer_labels.confirm[OZONE_CONFIRM_OK].width = 60;
   ozone->footer_labels.back.width = 60;
   ozone->footer_labels.more.width = 60;
   ozone->footer_labels.search.show = true;
   ozone->footer_labels.search.width = 1000;
   ozone->footer_labels.search.str = "Search";
   ozone->footer_labels.help.show = true;
   ozone->footer_labels.help.width = 1000;
   ozone->footer_labels.help.str = "Info";
   ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, false, false);
   CHECK(ozone->footer_labels.more.show && ozone->more_count == 2,
         "overflow actions are not reachable through More");
   CHECK(ozone->more_items[0].action == MENU_ACTION_SEARCH
         && ozone->more_items[1].action == MENU_ACTION_INFO,
         "overflow actions do not retain their bindings");
   CHECK(ozone_more_geometry(ozone, ozone->last_dims)
         && ozone->more_width == 610,
         "long overflow labels do not use the available window width");
   CHECK(ozone_more_geometry(ozone, VIDEO_SCALE_PACK(1920, 480))
         && ozone->more_width == 1030,
         "overflow panel does not fit its labels within their padding");
   CHECK(ozone->footer_labels.more.x + 96.6f <= ozone->footer_labels.back.x,
         "More overlaps Back");
   ozone->more_count = 14;
   ozone->more_selection = 13;
   CHECK(ozone_more_geometry(ozone, ozone->last_dims), "panel does not fit");
   CHECK(ozone->more_first + ozone->more_rows == 14,
         "selected last action is outside the viewport");
   CHECK(ozone->more_y >= 80 && ozone->more_y + ozone->more_height <= 400,
         "panel extends over header or footer");
   CHECK(ozone_more_pointer_index(ozone, ozone->more_x + 20,
            ozone->more_y + ozone->more_header_height + 1) == ozone->more_first,
         "pointer ignores the scrolled first action");
   CHECK(ozone_more_pointer_index(ozone, ozone->more_x + 20,
            ozone->more_y + 1) == OZONE_ENTRY_NONE,
         "panel title dispatches an action");
   CHECK(ozone_more_geometry(ozone, VIDEO_SCALE_PACK(640, 720)),
         "growing panel does not fit");
   CHECK(ozone->more_first + ozone->more_rows == ozone->more_count,
         "growing viewport leaves blank rows below the last action");
   CHECK(ozone_more_geometry(ozone, ozone->last_dims), "shrinking panel does not fit");
   ozone->more_open = true;
   ozone->flags2 |= OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   CHECK(ozone_wheel_scroll(ozone, -2147483647) && !ozone->more_selection,
         "fullscreen wheel bypasses panel or fails to clamp");
   CHECK(ozone_wheel_scroll(ozone, 2147483647) && ozone->more_selection == 13,
         "large wheel movement fails to clamp");
   CHECK(!ozone->wheel_notches, "panel scroll reaches underlying list");
   ozone->more_count = 0;
   CHECK(ozone_wheel_scroll(ozone, 1) && !ozone->more_open,
         "empty panel scroll underflows");
   /* Missing/changing menu context must consume confirmation. */
   ozone->more_open = true;
   CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_OK) == MENU_ACTION_NOOP
         && !ozone->more_open, "stale context dispatches an action");
   ozone->more_count = 14;
   ozone->last_dims = VIDEO_SCALE_PACK(320, 160);
   CHECK(ozone_more_geometry(ozone, ozone->last_dims),
         "header and footer reservations block a panel that fits the window");
   CHECK(ozone->more_rows == 1 && ozone->more_y >= 15
         && ozone->more_y + ozone->more_height <= 145,
         "short-window panel is not fully visible with its margins");
   CHECK(ozone_more_pointer_index(ozone, ozone->more_x + 20,
            ozone->more_y + ozone->more_header_height + 1) == ozone->more_selection,
         "short-window pointer does not reach the visible selected action");
   CHECK(!ozone_more_geometry(ozone, VIDEO_SCALE_PACK(320, 100)),
         "panel opens without room for one row");
   for (i = 0; i < 14; i++)
      ozone->more_items[i].label = NULL;
}

static void check_header_ticker(ozone_handle_t *ozone)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   uint64_t saved_idx = p_anim->ticker_idx;
   uint64_t saved_pixel_idx = p_anim->ticker_pixel_idx;
   gfx_animation_ctx_ticker_t plain;
   char source[NAME_MAX_LENGTH] = "Home Console Games and Extended Library";
   char text[64];
   memset(ozone, 0, sizeof(*ozone));
   ozone->fonts.title.glyph_width = 8;
   p_anim->ticker_idx = 1000;
   p_anim->ticker_pixel_idx = 10000;
   plain.idx = ozone_header_ticker_index(ozone, p_anim, source, 80, false);
   plain.type_enum = TICKER_TYPE_LOOP;
   plain.spacer = NULL;
   plain.selected = true;
   plain.len = 10;
   plain.str = source;
   plain.s = text;
   plain.s_len = sizeof(text);
   gfx_animation_ticker(&plain);
   CHECK(strncmp(text, "Home Conso", 10) == 0,
         "new header text does not start at its beginning");
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 80, true),
         "new header pixel ticker retains a shared scroll phase");
   p_anim->ticker_idx++;
   p_anim->ticker_pixel_idx += 8;
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 80, false)
         && !ozone_header_ticker_index(ozone, p_anim, source, 80, true),
         "new header text moves before its beginning can be read");
   p_anim->ticker_idx += 3;
   p_anim->ticker_pixel_idx += 24;
   CHECK(ozone_header_ticker_index(ozone, p_anim, source, 80, false) == 2
         && ozone_header_ticker_index(ozone, p_anim, source, 80, true) == 16,
         "unchanged header text does not continue scrolling");
   strlcpy(source, "Other Console Games and Extended Library", sizeof(source));
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 80, false)
         && !ozone_header_ticker_index(ozone, p_anim, source, 80, true),
         "rewriting the same title buffer keeps its previous scroll phase");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 96, false),
         "changing header width keeps an old scroll phase");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   ozone->fonts.title.glyph_width = 12;
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 96, true),
         "changing header font size keeps an old scroll phase");
   ozone->header_ticker.valid = false;
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 48;
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 96, false),
         "revealing a covered header keeps its previous scroll phase");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 48;
   ozone->context_generation++;
   CHECK(!ozone_header_ticker_index(ozone, p_anim, source, 96, false)
         && !ozone_header_ticker_index(ozone, p_anim, source, 96, true),
         "a restored video context keeps an old header scroll phase");
   CHECK(p_anim->ticker_idx == 1020 && p_anim->ticker_pixel_idx == 10192,
         "header text resets shared ticker counters");
   p_anim->ticker_idx = saved_idx;
   p_anim->ticker_pixel_idx = saved_pixel_idx;
}

static void check_sidebar_label_collision(void)
{
   struct menu_row entries[2] = {{0}};
   ozone_node_t nodes[2] = {{0}};
   menu_rows_t list = {0};
   char text[64] = "PlayStation Por...";
   list.list = entries;
   list.size = 2;
   entries[0].userdata = &nodes[0];
   entries[1].userdata = &nodes[1];
   nodes[0].attr = nodes[1].attr = OZONE_NODE_BORROWED_NAME_BIT;
   nodes[0].console_name = "PlayStation Portable";
   nodes[1].console_name = "PlayStation Portable - Minis";
   ozone_sidebar_distinguish_name(&list, 1, text, sizeof(text), NULL, 0);
   CHECK(strstr(text, "Minis") && strlen(text) == strlen("PlayStation Por..."),
         "clipped sidebar label lost the distinguishing suffix");
   nodes[0].console_name = "Game Boy";
   strlcpy_lit(text, "PlayStation Por...", sizeof(text));
   ozone_sidebar_distinguish_name(&list, 1, text, sizeof(text), NULL, 0);
   CHECK(!strcmp(text, "PlayStation Por..."), "unrelated neighbour changed sidebar text");
   nodes[0].console_name = "Console Edition Alpha";
   nodes[1].console_name = "Console Edition Caf\xc3\xa9";
   strlcpy_lit(text, "Console Ed...", sizeof(text));
   ozone_sidebar_distinguish_name(&list, 1, text, sizeof(text), NULL, 0);
   CHECK(strstr(text, "Caf\xc3\xa9") && utf8len(text) == 13,
         "middle ellipsis split a multibyte playlist name");
}

static void check_sidebar_ticker(ozone_handle_t *ozone)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   uint64_t saved_idx = p_anim->ticker_idx;
   uint64_t saved_pixel_idx = p_anim->ticker_pixel_idx;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   gfx_animation_ctx_ticker_t plain;
   char text[64];
   memset(ozone, 0, sizeof(*ozone));
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone->fonts.sidebar.glyph_width = 8;
   p_anim->ticker_idx = 1000;
   p_anim->ticker_pixel_idx = 10000;
   plain.idx = ozone_sidebar_ticker_index(ozone, p_anim, dims, false);
   plain.type_enum = TICKER_TYPE_LOOP;
   plain.spacer = NULL;
   plain.selected = true;
   plain.len = 8;
   plain.str = "Home Console Games and Extended Library";
   plain.s = text;
   plain.s_len = sizeof(text);
   gfx_animation_ticker(&plain);
   CHECK(strncmp(text, "Home Con", 8) == 0,
         "new sidebar focus does not start at the label beginning");
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, true),
         "new sidebar pixel ticker retains a shared scroll phase");
   p_anim->ticker_idx++;
   p_anim->ticker_pixel_idx += 8;
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, false)
         && !ozone_sidebar_ticker_index(ozone, p_anim, dims, true),
         "sidebar label moves before its beginning can be read");
   p_anim->ticker_idx += 3;
   p_anim->ticker_pixel_idx += 24;
   CHECK(ozone_sidebar_ticker_index(ozone, p_anim, dims, false) == 2
         && ozone_sidebar_ticker_index(ozone, p_anim, dims, true) == 16,
         "stable sidebar focus does not continue scrolling");
   ozone->categories_selection_ptr++;
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, false),
         "changing sidebar category keeps an old scroll position");
   ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone_sidebar_ticker_index(ozone, p_anim, dims, false);
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, false)
         && !ozone_sidebar_ticker_index(ozone, p_anim, dims, true),
         "returning to the sidebar keeps an old scroll position");
   CHECK(p_anim->ticker_idx == 1008 && p_anim->ticker_pixel_idx == 10064,
         "sidebar focus resets shared ticker counters");
   ozone->more_open = true;
   ozone_sidebar_ticker_index(ozone, p_anim, dims, false);
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   ozone->more_open = false;
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, false),
         "closing More keeps a sidebar label's covered scroll phase");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   dims = VIDEO_SCALE_PACK(700, 480);
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, true),
         "resizing the sidebar keeps an old label scroll phase");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   ozone->fonts.sidebar.glyph_width = 12;
   CHECK(!ozone_sidebar_ticker_index(ozone, p_anim, dims, false),
         "changing sidebar font size keeps an old label scroll phase");
   p_anim->ticker_idx = saved_idx;
   p_anim->ticker_pixel_idx = saved_pixel_idx;
}

static void check_more_ticker(ozone_handle_t *ozone)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   uint64_t saved_idx = p_anim->ticker_idx;
   uint64_t saved_pixel_idx = p_anim->ticker_pixel_idx;
   gfx_animation_ctx_ticker_t plain;
   gfx_animation_ctx_ticker_smooth_t smooth;
   char text[64];
   unsigned offset = 0;
   memset(ozone, 0, sizeof(*ozone));
   ozone->more_ticker_selection = OZONE_ENTRY_NONE;
   ozone->fonts.footer.glyph_width = 8;
   p_anim->ticker_idx = 1000;
   p_anim->ticker_pixel_idx = 10000;
   plain.idx = ozone_more_ticker_index(ozone, p_anim, false);
   plain.type_enum = TICKER_TYPE_LOOP;
   plain.spacer = NULL;
   plain.selected = true;
   plain.len = 10;
   plain.str = "Fullscreen thumbnails";
   plain.s = text;
   plain.s_len = sizeof(text);
   gfx_animation_ticker(&plain);
   CHECK(strncmp(text, "Fullscreen", 10) == 0,
         "new More focus starts the character ticker inside its label");
   smooth.idx = ozone_more_ticker_index(ozone, p_anim, true);
   smooth.font = NULL;
   smooth.font_scale = 1.0f;
   smooth.glyph_width = 8;
   smooth.type_enum = TICKER_TYPE_LOOP;
   smooth.spacer = NULL;
   smooth.selected = true;
   smooth.field_width = 80;
   smooth.src_str = plain.str;
   smooth.dst_str = text;
   smooth.dst_str_len = sizeof(text);
   smooth.x_offset = &offset;
   smooth.dst_str_width = NULL;
   gfx_animation_ticker_smooth(&smooth);
   CHECK(strncmp(text, "Fullscreen", 10) == 0 && !offset,
         "new More focus starts the pixel ticker inside its label");
   p_anim->ticker_idx++;
   p_anim->ticker_pixel_idx += 8;
   CHECK(!ozone_more_ticker_index(ozone, p_anim, false)
         && !ozone_more_ticker_index(ozone, p_anim, true),
         "new labels move before their beginning can be read");
   p_anim->ticker_idx += 3;
   p_anim->ticker_pixel_idx += 24;
   CHECK(ozone_more_ticker_index(ozone, p_anim, false) == 2
         && ozone_more_ticker_index(ozone, p_anim, true) == 16,
         "unchanged focus restarts the label on every frame");
   ozone->more_selection = 1;
   CHECK(!ozone_more_ticker_index(ozone, p_anim, false)
         && !ozone_more_ticker_index(ozone, p_anim, true),
         "moving focus does not restart both ticker modes");
   CHECK(p_anim->ticker_idx == 1004 && p_anim->ticker_pixel_idx == 10032,
         "More focus resets tickers in the covered menu");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   ozone->last_scale_factor = 1;
   ozone->more_open = false;
   ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, false, false);
   ozone->more_open = true;
   CHECK(!ozone_more_ticker_index(ozone, p_anim, false)
         && !ozone_more_ticker_index(ozone, p_anim, true),
         "reopening More keeps a previous label's scroll position");
   p_anim->ticker_idx = saved_idx;
   p_anim->ticker_pixel_idx = saved_pixel_idx;
}

static void check_cover_ticker(void)
{
   gfx_animation_t *p_anim = anim_get_ptr();
   uint64_t saved_idx = p_anim->ticker_idx;
   uint64_t saved_pixel_idx = p_anim->ticker_pixel_idx;
   ozone_cover_t *cover = (ozone_cover_t*)calloc(1, sizeof(*cover));
   gfx_animation_ctx_ticker_t plain;
   char text[64];
   CHECK(cover != NULL, "cover ticker fixture allocation failed");
   if (!cover)
      return;
   p_anim->ticker_idx = 1000;
   p_anim->ticker_pixel_idx = 10000;
   plain.idx = ozone_cover_ticker_index(cover, p_anim, 8, 80, true, false);
   plain.type_enum = TICKER_TYPE_LOOP;
   plain.spacer = NULL;
   plain.selected = true;
   plain.len = 10;
   plain.str = "Chapter 02 - A Long Adventure Through the Distant Stars";
   plain.s = text;
   plain.s_len = sizeof(text);
   gfx_animation_ticker(&plain);
   CHECK(strncmp(text, "Chapter 02", 10) == 0,
         "focused cover title does not start at its beginning");
   CHECK(!ozone_cover_ticker_index(cover, p_anim, 8, 80, true, true),
         "focused cover pixel ticker does not start at its beginning");
   p_anim->ticker_idx++;
   p_anim->ticker_pixel_idx += 8;
   CHECK(!ozone_cover_ticker_index(cover, p_anim, 8, 80, true, false)
         && !ozone_cover_ticker_index(cover, p_anim, 8, 80, true, true),
         "cover title moves before its beginning can be read");
   p_anim->ticker_idx += 3;
   p_anim->ticker_pixel_idx += 24;
   CHECK(ozone_cover_ticker_index(cover, p_anim, 8, 80, true, false) == 2
         && ozone_cover_ticker_index(cover, p_anim, 8, 80, true, true) == 16,
         "focused cover title does not continue scrolling");
   ozone_cover_ticker_index(cover, p_anim, 8, 80, false, false);
   CHECK(!ozone_cover_ticker_index(cover, p_anim, 8, 80, true, false)
         && !ozone_cover_ticker_index(cover, p_anim, 8, 80, true, true),
         "returning cover focus keeps a previous scroll position");
   CHECK(p_anim->ticker_idx == 1004 && p_anim->ticker_pixel_idx == 10032,
         "cover focus resets shared ticker counters");
   CHECK(!ozone_cover_ticker_index(NULL, p_anim, 8, 80, true, true),
         "missing cover state cannot display the title beginning");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   CHECK(!ozone_cover_ticker_index(cover, p_anim, 8, 100, true, false)
         && !ozone_cover_ticker_index(cover, p_anim, 8, 100, true, true),
         "resizing the title field keeps an old scroll position");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 32;
   CHECK(!ozone_cover_ticker_index(cover, p_anim, 12, 100, true, false)
         && !ozone_cover_ticker_index(cover, p_anim, 12, 100, true, true),
         "changing title font size keeps an old scroll position");
   p_anim->ticker_idx += 4;
   p_anim->ticker_pixel_idx += 48;
   CHECK(ozone_cover_ticker_index(cover, p_anim, 12, 100, true, false) == 2
         && ozone_cover_ticker_index(cover, p_anim, 12, 100, true, true) == 24,
         "a stable resized title does not resume scrolling");
   p_anim->ticker_idx = saved_idx;
   p_anim->ticker_pixel_idx = saved_pixel_idx;
   free(cover);
}

static void check_more_hover(ozone_handle_t *ozone)
{
   int x, y;
   memset(ozone, 0, sizeof(*ozone));
   ozone->last_scale_factor = 1;
   ozone->last_dims = VIDEO_SCALE_PACK(640, 480);
   ozone->dimensions.header_height = 80;
   ozone->dimensions.footer_height = 80;
   ozone->dimensions.entry_icon_padding = 15;
   ozone->fonts.footer.line_height = 30;
   ozone->fonts.entries_label.line_height = 30;
   ozone->pointer_active_delta = 2;
   ozone->more_count = 8;
   ozone->more_open = true;
   CHECK(ozone_more_geometry(ozone, ozone->last_dims), "hover panel does not fit");
   x = ozone->more_x + 20;
   y = ozone->more_y + ozone->more_header_height + ozone->more_row_height / 2;
   ozone->pointer.type = MENU_POINTER_MOUSE;
   ozone->pointer.pos = ozone->more_pointer_pos = VIDEO_POS_PACK(x, y);
   ozone->more_selection = 1;
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 1, "resting mouse overrides keyboard selection");
   ozone->pointer.pos = VIDEO_POS_PACK(x + 1, y);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 1, "mouse jitter changes panel selection");
   ozone->pointer.pos = VIDEO_POS_PACK(x + 3, y);
   ozone_more_pointer(ozone);
   CHECK(!ozone->more_selection, "slow accumulated movement does not select hovered row");
   ozone->pointer.pos = VIDEO_POS_PACK(x, y + ozone->more_row_height);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 1, "hover does not follow mouse to second row");
   ozone->more_pointer_pos = VIDEO_POS_PACK(x + 3, y);
   ozone_wheel_scroll(ozone, 1);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 2, "resting mouse reverses wheel navigation");
   ozone->pointer.pos = VIDEO_POS_PACK(x, ozone->more_y + 1);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 2, "panel title changes selected action");
   ozone->pointer.pos = VIDEO_POS_PACK(-10, y);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 2, "off-window mouse changes selected action");
   ozone->pointer.type = MENU_POINTER_TOUCHSCREEN;
   ozone->pointer.pos = VIDEO_POS_PACK(x, y);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 2, "released touch position acts as mouse hover");
   ozone->pointer.type = MENU_POINTER_MOUSE;
   ozone->pointer.flags = MENU_INP_PTR_FLG_RESET;
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == 2, "reset pointer changes selected action");
   ozone->pointer.flags = 0;
   ozone->more_selection = 7;
   ozone_more_geometry(ozone, ozone->last_dims);
   ozone->more_pointer_pos = VIDEO_POS_PACK(0, 0);
   ozone_more_pointer(ozone);
   CHECK(ozone->more_selection == ozone->more_first,
         "hover ignores the scrolled viewport offset");
   ozone->more_open = false;
}

static void check_primary_fit(ozone_handle_t *ozone)
{
   unsigned swap;
   for (swap = 0; swap < 2; swap++)
   {
      float ok_x, back_x;
      memset(ozone, 0, sizeof(*ozone));
      ozone->last_scale_factor = 1;
      ozone->footer_labels.ok.width = 1000;
      ozone->footer_labels.confirm[OZONE_CONFIRM_OK].width = 1000;
      ozone->footer_labels.back.width = 900;
      ozone->footer_labels.more.width = 90;
      ozone->footer_labels.search.width = 1000;
      ozone->footer_labels.search.str = "Search";
      ozone->footer_labels.search.show = true;
      ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, swap != 0, false);
      ok_x = ozone->footer_labels.ok.x;
      back_x = ozone->footer_labels.back.x;
      CHECK(ozone->footer_labels.more.show && ozone->more_count == 1,
            "long primary labels make overflow actions unreachable");
      CHECK(ozone->footer_labels.more.x >= 40,
            "More extends past left margin with long primary labels");
      CHECK(ozone->footer_labels.ok.width == 1000 && ozone->footer_labels.back.width == 900,
            "fitting footer destroys cached primary label measurements");
      CHECK(ok_x >= 40 && back_x >= 40
            && ok_x + ozone->footer_labels.primary_width + 36.6f <= 600.1f
            && back_x + ozone->footer_labels.primary_width + 36.6f <= 600.1f,
            "constrained primary controls extend past footer margins");
      CHECK(ozone->footer_labels.more.x + 126.6f <= (swap ? ok_x : back_x),
            "More overlaps constrained primary control");
      CHECK(ozone_footer_action(ozone,
               (unsigned)(ok_x + ozone->footer_labels.primary_width + 35)) == MENU_ACTION_OK,
            "constrained confirm text is not clickable");
      CHECK(ozone_footer_action(ozone,
               (unsigned)(back_x + ozone->footer_labels.primary_width + 35)) == MENU_ACTION_CANCEL,
            "constrained Back text is not clickable");
      CHECK(ozone_footer_action(ozone, (unsigned)((swap ? back_x : ok_x) - 1))
            == MENU_ACTION_NOOP, "truncated text extends into gap beside next control");
      ozone->footer_labels.search.show = true;
      ozone_layout_footer(ozone, 640, 40, 35, 6.4f, 55.8f, swap != 0, false);
      CHECK(ozone_footer_action(ozone, (unsigned)(ozone->footer_labels.ok.x
               + ozone->footer_labels.primary_width + 41)) == MENU_ACTION_OK,
            "keyboard spacing leaves the end of confirm text unclickable");
      ozone->footer_labels.search.show = true;
      ozone_layout_footer(ozone, 4000, 40, 35, 1.6f, 51, swap != 0, false);
      CHECK(ozone->footer_labels.primary_width >= 1000
            && ozone->footer_labels.search.show && !ozone->footer_labels.more.show,
            "growing window does not restore full labels and actions");
      ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, swap != 0, false);
      CHECK(ozone->footer_labels.ok.x == ok_x && ozone->footer_labels.back.x == back_x,
            "resizing changes constrained control anchors");
      ozone->footer_labels.search.show = false;
      ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, swap != 0, false);
      CHECK(!ozone->footer_labels.more.show && !ozone->more_count,
            "footer offers an empty overflow panel");
      CHECK(ozone->footer_labels.ok.x >= 40 && ozone->footer_labels.back.x >= 40,
            "primary-only footer is not constrained");
      CHECK(ozone->footer_labels.primary_width == 236,
            "primary labels reserve space for an empty More panel");
      ozone->footer_labels.back.width = 32;
      ozone->footer_labels.search.show = true;
      ozone_layout_footer(ozone, 640, 40, 35, 1.6f, 51, swap != 0, false);
      CHECK(ozone->footer_labels.primary_width == 299
            && ozone->footer_labels.more.show && ozone->footer_labels.more.x >= 40,
            "long confirm label cannot use space left by short Back label");
      CHECK(ozone_footer_action(ozone, (unsigned)(ozone->footer_labels.ok.x + 334))
            == MENU_ACTION_OK, "extended confirm label is not clickable");
   }
}

static void check_current_cover(void)
{
   struct playlist_entry entry;
   memset(&entry, 0, sizeof(entry));
   entry.path = "/roms/one/Game.rom";
   entry.core_path = "/cores/demo_libretro.so";
   CHECK(ozone_cover_is_current(&entry, entry.path, entry.core_path, NULL),
         "loaded content and core do not mark the current cover");
   CHECK(!ozone_cover_is_current(&entry, NULL, entry.core_path, NULL),
         "closed content retains a current-cover marker");
   CHECK(!ozone_cover_is_current(&entry, "", entry.core_path, NULL),
         "empty active content marks a cover");
   CHECK(!ozone_cover_is_current(&entry, "/roms/two/Game.rom", entry.core_path, NULL),
         "same filename in another directory is marked current");
   CHECK(!ozone_cover_is_current(&entry, entry.path, "/cores/other_libretro.so", NULL),
         "different associated core is marked current");
   CHECK(ozone_cover_is_current(&entry, entry.path, "/relocated/demo_libretro.so", NULL),
         "relocated matching core basename loses the marker");
   CHECK(!ozone_cover_is_current(&entry, entry.path, NULL, NULL),
         "missing active core marks a cover");
   entry.core_path = FILE_PATH_DETECT;
   CHECK(ozone_cover_is_current(&entry, entry.path, "/cores/demo_libretro.so",
            "/defaults/demo_libretro.so"), "playlist default core is ignored");
   CHECK(!ozone_cover_is_current(&entry, entry.path, "/cores/demo_libretro.so",
            FILE_PATH_DETECT), "unresolved core association marks a cover");
   CHECK(!ozone_cover_is_current(NULL, entry.path, "/cores/demo_libretro.so", NULL),
         "missing playlist entry marks a cover");
}

static void check_playlist_confirm(void)
{
   struct playlist_entry entry;
   memset(&entry, 0, sizeof(entry));
   entry.path = "/roms/one/Game.rom";
   CHECK(ozone_playlist_confirm_action(&entry, entry.path, true) == OZONE_CONFIRM_RESUME,
         "single-click current content does not say Resume");
   CHECK(ozone_playlist_confirm_action(&entry, entry.path, false) == OZONE_CONFIRM_OPTIONS,
         "hidden Quick Menu Resume is advertised as automatic resume");
   CHECK(ozone_playlist_confirm_action(&entry, "/roms/two/Game.rom", true) == OZONE_CONFIRM_RUN,
         "same filename at another path is presented as resume");
   CHECK(ozone_playlist_confirm_action(&entry, "/roms/two/Game.rom", false) == OZONE_CONFIRM_RUN,
         "hidden Resume changes confirmation for other content");
   CHECK(ozone_playlist_confirm_action(&entry, NULL, true) == OZONE_CONFIRM_RUN,
         "unloaded content is presented as resume");
   CHECK(ozone_playlist_confirm_action(NULL, entry.path, true) == OZONE_CONFIRM_RUN,
         "missing playlist entry is presented as resume");
}

static void check_sidebar_index(ozone_handle_t *ozone)
{
   size_t i;
   char name[64];
   memset(ozone, 0, sizeof(*ozone));
   ozone->system_tab_end = 9;
   for (i = 0; i < 300; i++)
   {
      snprintf(name, sizeof(name), "%c Collection %03u", i < 260 ? 'A' : 'B',
            (unsigned)i);
      if (!menu_rows_append(&ozone->horizontal_list, name, NULL, 0, 0, i))
         break;
   }
   CHECK(ozone->horizontal_list.size == 300, "sidebar index fixture allocation failed");
   if (ozone->horizontal_list.size == 300)
   {
      ozone_sidebar_entries_build_scroll_indices(ozone);
      CHECK(ozone->sidebar_index_size == 3 && ozone->sidebar_index_list[1] == 270,
            "large sidebar alphabet positions wrap before the B playlists");
      CHECK(ozone->sidebar_index_list[ozone->sidebar_index_size - 1] == 309,
            "sidebar alphabet endpoint does not identify the last category");
      ozone->horizontal_list.size = 20;
      ozone_sidebar_entries_build_scroll_indices(ozone);
      CHECK(ozone->sidebar_index_list[ozone->sidebar_index_size - 1] == 29,
            "single-letter sidebar group ends inside the playlist list");
      ozone->horizontal_list.size = 300;
   }
   menu_rows_deinitialize(&ozone->horizontal_list);
}

static void check_sidebar_artwork(ozone_handle_t *ozone)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *saved_list = menu_st->entries.list;
   gfx_thumbnail_path_data_t *saved_path = menu_st->thumbnail_path_data;
   size_t saved_selection = menu_st->selection_ptr;
   settings_t *saved_settings = config_get_ptr();
   gfx_thumbnail_path_data_t *path = (gfx_thumbnail_path_data_t*)calloc(1, sizeof(*path));
   menu_list_t lists = {0};
   menu_rows_t list = {0};
   menu_rows_t *ptr = &list;
   struct menu_row items[2] = {{0}};
   unsigned i;
   CHECK(path != NULL, "artwork paths");
   if (!path)
      return;
   if (!saved_settings)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   lists.menu_stack = lists.selection_buf = &ptr;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   list.list = items;
   list.size = 2;
   items[1].path = "Game";
   items[1].label = "Game";
   items[1].type = FILE_TYPE_RPL_ENTRY;
   menu_st->entries.list = &lists;
   menu_st->selection_ptr = ozone->selection = 1;
   menu_st->thumbnail_path_data = path;
   path->playlist_left_mode = path->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_BOXARTS;
   ozone->flags = OZONE_FLAG_IS_PLAYLIST | OZONE_FLAG_WANT_THUMBNAIL_BAR;
   ozone->show_thumbnail_bar = ozone->reduce_motion = true;
   ozone->last_dims = VIDEO_SCALE_PACK(800, 600);
   ozone->dimensions.thumbnail_bar_width = 200;
   ozone->animations.thumbnail_bar_position = 200;
   ozone->animations.left_thumbnail_alpha = 1.0f;
   ozone->thumbnails.left.status = ozone->thumbnails.right.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   ozone->thumbnails.left.alpha = ozone->thumbnails.right.alpha = 1.0f;
   ozone->thumbnails.left.dims = ozone->thumbnails.right.dims = VIDEO_SCALE_PACK(100, 150);
   ozone->thumbnails.stream_delay = OZONE_THUMBNAIL_STREAM_DELAY;
   ozone_update_thumbnail_image(ozone);
   CHECK(ozone->thumbnails.right.delay_timer == OZONE_THUMBNAIL_STREAM_DELAY
         && ozone->thumbnails.left.delay_timer == OZONE_THUMBNAIL_STREAM_DELAY,
         "playlist previews can start on the first frame after selection changes");
   ozone->thumbnails.left.status = ozone->thumbnails.right.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   ozone->thumbnails.left.alpha = ozone->thumbnails.right.alpha = 1.0f;
   ozone->thumbnails.left.dims = ozone->thumbnails.right.dims = VIDEO_SCALE_PACK(100, 150);
   for (i = 0; i < 2; i++)
   {
      gfx_thumbnail_t *thumb = i ? &ozone->thumbnails.left : &ozone->thumbnails.right;
      ozone->pointer.type = i ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
      ozone_pointer_up(ozone, 700, i ? 450 : 150, 0,
            MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      CHECK(ozone->media.artwork == thumb
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS),
            "open only the selected sidebar image");
      ozone->media.mailbox.views[gfx_media_read_slot(&ozone->media.mailbox.slots)].statusbars_hidden = false;
      CHECK(ozone_get_artwork_coverage(ozone, 800, 600) == OZONE_COVERS_LIST,
            "opaque artwork covers the playlist");
      ozone->media.mailbox.views[gfx_media_read_slot(&ozone->media.mailbox.slots)].statusbars_hidden = true;
      CHECK(ozone_get_artwork_coverage(ozone, 800, 600) == OZONE_COVERS_SCREEN,
            "hidden bars let opaque artwork replace both menu backgrounds");
      ozone->animations.fullscreen_thumbnail_alpha = 0.99f;
      CHECK(ozone_get_artwork_coverage(ozone, 800, 600) == OZONE_COVERS_NONE,
            "playlist remains visible during artwork fade");
      ozone->animations.fullscreen_thumbnail_alpha = 1.0f;
      CHECK(ozone_get_artwork_coverage(ozone, 800, 0) == OZONE_COVERS_NONE,
            "invalid viewer dimensions keep the underlying list");
      ozone->media.mailbox.views[gfx_media_read_slot(&ozone->media.mailbox.slots)].statusbars_hidden = false;
      ozone->footer_labels.random_select.show = true;
      ozone->footer_labels.metadata_override.show = true;
      ozone->footer_labels.cycle_thumbnails.show = true;
      ozone->footer_labels.sort_by_title.show = true;
      ozone->more_count = 1;
      ozone_layout_footer(ozone, i ? 480 : 1920, 40, 35, 1.6f, 51, i != 0, false);
      CHECK(ozone->footer_labels.ok.show && ozone->footer_labels.back.show
            && !ozone->footer_labels.random_select.show
            && !ozone->footer_labels.metadata_override.show
            && !ozone->footer_labels.cycle_thumbnails.show
            && !ozone->footer_labels.sort_by_title.show
            && !ozone->footer_labels.more.show && !ozone->more_count,
            "single artwork removes stale playlist hints and overflow actions");
      menu_media_controls_thumbnail(&ozone->media, &ozone->thumbnails.left,
            &ozone->thumbnails.right, true, 800, 600, NULL, 1000);
      CHECK(ozone->media.controls.target.image
            && ozone->media.controls.target.user == thumb
            && !ozone->media.controls.target.source_path, "image controls without game path");
      ozone_pointer_up(ozone, 400, 100, 0,
            i ? MENU_INPUT_GESTURE_SWIPE_UP : MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
      CHECK(ozone->media.artwork == thumb
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS),
            "releasing a drag keeps the same playlist artwork open");
      ozone->media.controls.statusbars_hidden = true;
      {
         const gfx_media_rect_t *button = &ozone->media.controls.layout.buttons[1];
         CHECK(button->w && button->h, "zoom button has a hit area");
         ozone_pointer_up(ozone, button->x + button->w / 2, button->y + button->h / 2,
               0, MENU_INPUT_GESTURE_LONG_PRESS, NULL, NULL, 0);
         CHECK(ozone->media.controls.image_zoom == i && ozone->media.artwork == thumb,
               "only touch holds zoom over a hidden toolbar");
         if (i)
         {
            ozone->media.controls.pan_y = 20;
            ozone_pointer_up(ozone, 400, 100, 0, MENU_INPUT_GESTURE_LONG_PRESS, NULL, NULL, 0);
            CHECK(!ozone->media.controls.image_zoom && !ozone->media.controls.pan_y,
                  "second touch hold restores centred artwork");
         }
      }
      ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_UP);
      CHECK(ozone->media.controls.image_zoom == 1 && menu_st->selection_ptr == 1,
            "zoom artwork without moving the playlist selection");
      ozone->media.controls.pan_y = 20;
      ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_DOWN);
      CHECK(!ozone->media.controls.image_zoom && !ozone->media.controls.pan_y,
            "returning to fit resets artwork pan");
      if (i)
         ozone_pointer_up(ozone, 400, 100, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      else
         ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_CANCEL);
      CHECK(!ozone->media.artwork && !(ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)
            && menu_st->selection_ptr == 1 && list.size == 2, "return to selected playlist row");
      CHECK(ozone_get_artwork_coverage(ozone, 800, 600) == OZONE_COVERS_NONE,
            "playlist draws immediately on close");
   }
   {
      ozone_node_t node = {0};
      ozone_cover_t cover = {0};
      ozone->cover_list = true;
      ozone->depth = 1;
      ozone->categories_selection_ptr = 1;
      ozone->cover_end = 2;
      ozone->cover_row_height = 180;
      ozone->last_scale_factor = 1.0f;
      items[1].userdata = &node;
      node.cover = &cover;
      node.position_y = 180;
      OZONE_NODE_SET_HEIGHT(&node, 180);
      cover.image.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
      cover.image.alpha = 1.0f;
      cover.image.dims = VIDEO_SCALE_PACK(100, 150);
      cover.image.status = GFX_THUMBNAIL_STATUS_MISSING;
      CHECK(ozone_hits_row_cover(ozone, &list, 1, 60, 270, true)
            && !ozone_hits_row_cover(ozone, &list, 1, 60, 270, false),
            "empty cover accepts drops and ignores taps");
      cover.image.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
      CHECK(ozone_hits_row_cover(ozone, &list, 1, 60, 270, true)
            && !ozone_hits_row_cover(ozone, &list, 1, 250, 270, true),
            "replacement drop is confined to the cover slot");
      CHECK(!ozone_hits_row_cover(ozone, &list, 1, 250, 270, false),
            "title area keeps the playlist action");
      ozone_pointer_up(ozone, 60, 270, 1, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
      CHECK(ozone->media.artwork == &ozone->thumbnails.right
            && (ozone->flags2 & OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS),
            "row cover opens viewer without retaining a row pointer");
      ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_CANCEL);
      items[1].userdata = NULL;
   }
   menu_media_controls_cancel(&ozone->media);
   menu_st->entries.list = saved_list;
   menu_st->selection_ptr = saved_selection;
   menu_st->thumbnail_path_data = saved_path;
   free(path);
   if (!saved_settings)
      retroarch_config_deinit();
}

static void check_zoom_bars(void)
{
   gfx_media_view_t view = {0};
   view.image_zoom = 1;
   CHECK(ozone_image_overlaps_bars(&view, 840, 840, 900),
         "portrait zoom hides both bars");
   CHECK(!ozone_image_overlaps_bars(&view, 600, 840, 900),
         "exact vertical fit keeps bars visible");
   CHECK(!ozone_image_overlaps_bars(&view, 400, 840, 900),
         "wide image can zoom without touching bars");
   view.pan_y = -1.0f;
   CHECK(ozone_image_overlaps_bars(&view, 590, 840, 900),
         "pan into header hides both bars");
   view.pan_y = 1.0f;
   CHECK(ozone_image_overlaps_bars(&view, 590, 840, 900),
         "pan into footer hides both bars");
   view.image_zoom = 0;
   CHECK(!ozone_image_overlaps_bars(&view, 840, 840, 900),
         "zooming back to fit restores bars");
}

static unsigned settings_taps;
static size_t settings_tapped_row;

static int record_settings_tap(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   (void)path;
   (void)label;
   (void)type;
   (void)entry_idx;
   settings_taps++;
   settings_tapped_row = idx;
   return 0;
}

static int record_settings_tap_select(struct menu_row_view *entry, size_t idx)
{
   return record_settings_tap(entry->path, entry->label, entry->type, idx, entry->entry_idx);
}

static void check_settings_search_pointer(ozone_handle_t *ozone,
      struct menu_row *row)
{
   struct menu_state *menu = menu_state_get_ptr();
   static menu_file_list_cbs_t cbs;
   struct menu_row_view entry = {0};
   static ozone_node_t nodes[2];
   unsigned i;
   cbs.action_select = record_settings_tap_select;
   cbs.action_start = record_settings_tap;
   ozone->last_dims = VIDEO_SCALE_PACK(800, 600);
   ozone->dimensions.header_height = 60;
   ozone->dimensions.entry_padding_horizontal_half = 20;
   ozone->dimensions_sidebar_width = 180;
   ozone->animations.scroll_y = -40;
   for (i = 0; i < 2; i++)
   {
      nodes[i].position_y = i * 100;
      OZONE_NODE_SET_HEIGHT(&nodes[i], 100);
      row[i].userdata = &nodes[i];
      row[i].actiondata = &cbs;
   }
   for (i = 0; i < 2; i++)
   {
      ozone->pointer.type = i ? MENU_POINTER_MOUSE : MENU_POINTER_TOUCHSCREEN;
      ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
      menu->selection_ptr = 0;
      settings_taps = 0;
      menu_ctx_ozone.pointer_down(ozone, 178, 195, 0, NULL, &entry, 0);
      ozone_pointer_up(ozone, 202, 195, 1, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
      CHECK(!settings_taps && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "a press from the sidebar cannot activate a result");

      /* The touch index may still point to the previous row on press. */
      menu_ctx_ozone.pointer_down(ozone, 300, 195, 0, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 195, 1, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
      CHECK(settings_taps == 1 && settings_tapped_row == 1 &&
            !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "one tap from sidebar activates only the touched result");
      settings_taps = 0;
      menu_ctx_ozone.pointer_down(ozone, 300, 100, 0, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 195, 1, MENU_INPUT_GESTURE_LONG_PRESS, NULL, &entry, 0);
      CHECK(!settings_taps, "a hold from another result cannot reset the selection");
      menu_ctx_ozone.pointer_down(ozone, 300, 195, 1, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 195, 1, MENU_INPUT_GESTURE_LONG_PRESS, NULL, &entry, 0);
      CHECK(settings_taps == 1, "holding the selected result resets it once");
      settings_taps = 0;
      menu_ctx_ozone.pointer_down(ozone, 300, 100, 0, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 235, 0, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
      CHECK(menu->selection_ptr == 1, "blank space preserves the selected result");
      menu_ctx_ozone.pointer_down(ozone, 300, 195, 1, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 235, 1, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
      menu_ctx_ozone.pointer_down(ozone, 300, 195, 1, NULL, &entry, 0);
      ozone_pointer_up(ozone, 190, 195, 1, MENU_INPUT_GESTURE_TAP, NULL, &entry, 0);
      menu_ctx_ozone.pointer_down(ozone, 300, 195, 1, NULL, &entry, 0);
      ozone_pointer_up(ozone, 300, 195, 1, MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, 0);
      CHECK(!settings_taps, "blank space, padding and a short hold do not activate results");
   }
   for (i = 0; i < 2; i++)
   {
      row[i].userdata = NULL;
      row[i].actiondata = NULL;
   }
}

static void check_settings_search_right(ozone_handle_t *ozone)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved = menu->entries.list;
   const menu_ctx_driver_t *driver = menu->driver_ctx;
   size_t selection = menu->selection_ptr;
   settings_t *settings = config_get_ptr();
   menu_search_terms_t search = {0};
   menu_file_list_cbs_t frame = {0};
   static gfx_thumbnail_path_data_t paths;
   gfx_thumbnail_path_data_t *saved_paths = menu->thumbnail_path_data;
   unsigned remember;
   struct menu_row tab = {0}, row[2] = {{0}};
   menu_rows_t stack = {0}, results = {0};
   menu_rows_t *top = &stack, *rows = &results;
   menu_list_t lists = {0};
   enum menu_action action;

   if (!settings)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone->show_sidebar = ozone->reduce_motion = true;
   ozone->depth = 1;
   menu->thumbnail_path_data = &paths;
   remember = config_get_ptr()->uints.menu_remember_selection;
   config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_ALWAYS;
   ozone->tab_selection[0] = 1;
   search.size = 1;
   search.settings_scope = true;
   menu_search_set_term(&search, 0, "Sync");
   frame.data.search = &search;
   tab.label = (char*)MENU_ENUM_LABEL_SETTINGS_TAB_STR;
   tab.actiondata = &frame;
   row[0].label = "video_vsync";
   row[0].path = "Vertical Sync (VSync)";
   row[1].label = "audio_sync";
   row[1].path = "Audio Sync";
   stack.list = &tab;
   results.list = row;
   stack.size = 1;
   results.size = 2;
   lists.menu_stack = &top;
   lists.selection_buf = &rows;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   menu->entries.list = &lists;
   menu->driver_ctx = &menu_ctx_ozone;
   menu->selection_ptr = 0;

   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_LEFT)
         == MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE,
         "Left in the sidebar must not edit a filtered setting");
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_START)
         == MENU_ACTION_NOOP, "Start in the sidebar must not reset a result");
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_CANCEL)
         == MENU_ACTION_CANCEL, "Back reaches the search filter from the sidebar");
   action = ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT);
   CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR) &&
         action == MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL,
         "Right enters Settings results without editing the first match");
   CHECK(menu_settings_search_active() && menu->selection_ptr == 0,
         "entering results keeps the query and selection");
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
         == MENU_ACTION_RIGHT, "second Right reaches the focused setting");
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_LEFT)
         == MENU_ACTION_LEFT, "Left reaches the focused setting");
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_START)
         == MENU_ACTION_START, "Start still resets a focused setting");
   ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_OK)
         == MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL &&
         !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
         "OK enters results without activating a setting");
   {
      static const enum menu_action edits[] = {
         MENU_ACTION_LEFT, MENU_ACTION_RIGHT, MENU_ACTION_OK, MENU_ACTION_START
      };
      unsigned i;
      ozone->first_onscreen_entry = ozone->last_onscreen_entry = 1;
      for (i = 0; i < ARRAY_SIZE(edits); i++)
      {
         menu->selection_ptr = 0;
         ozone->flags |= OZONE_FLAG_CURSOR_MODE;
         action = ozone_parse_menu_entry_action(ozone, false, false, edits[i]);
         CHECK(action == MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL &&
               menu->selection_ptr == 1 && !(ozone->flags & OZONE_FLAG_CURSOR_MODE),
               "after scrolling, focus the visible result before editing");
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, edits[i]) == edits[i],
               "a second press acts on the visible result");
      }
      ozone->first_onscreen_entry = 0;
      menu->selection_ptr = 0;
   }
   search.selection[0] = 4;
   check_settings_search_pointer(ozone, row);
   CHECK(menu_entries_search_pop(&menu->selection_ptr) && menu->selection_ptr == 4
         && !menu_settings_search_active(), "clearing search restores the original row");
   menu->entries.list = saved;
   menu->driver_ctx = driver;
   menu->thumbnail_path_data = saved_paths;
   config_get_ptr()->uints.menu_remember_selection = remember;
   menu->selection_ptr = selection;
   if (!settings)
      retroarch_config_deinit();
}


static size_t preview_copy_path(menu_rows_t *list, unsigned *width,
      unsigned type, unsigned i, const char *label, char *value,
      size_t len, const char *path, char *out, size_t capacity)
{
   CHECK(false, "browser preview requested a filename copy");
   return strlcpy(out, path, capacity);
}

static void check_media_tiles(void)
{
   static const char *names[] = {
      "zxroms/cassette.bmp", "roms/ZXROMS/microdrive.BMP", "zxroms/plus3disk.bmp",
      "other/cassette.bmp", "notzxroms/microdrive.bmp", "zxroms/photo.bmp"
   };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(names); i++)
   {
      struct texture_image image = {0};
      image.width  = 40;
      image.height = 25;
      image.pixels = (uint32_t*)calloc(40 * 25, sizeof(uint32_t));
      CHECK(image.pixels, "media tile allocation");
      if (!image.pixels)
         return;
      menu_tiles_media_icon(names[i], &image);
      if (i < 3)
      {
         uint32_t *pixels = image.pixels;
         CHECK(image.width == MENU_ART_SIZE && image.height == MENU_ART_SIZE,
               "small ZX indicator uses a procedural tile");
         menu_tiles_media_icon(names[i], &image);
         CHECK(image.pixels == pixels, "large images keep their pixels");
      }
      else
         CHECK(image.width == 40 && image.height == 25, "unrelated picture keeps its size");
      image_texture_free(&image);
   }
}

static void check_browser_preview(void)
{
   static gfx_thumbnail_path_data_t paths;
   static ozone_handle_t ozone;
   struct menu_state *menu = menu_state_get_ptr();
   gfx_thumbnail_path_data_t *saved = menu->thumbnail_path_data;
   menu_list_t *saved_lists = menu->entries.list;
   size_t selection = menu->selection_ptr;
   menu_list_t lists = {0};
   menu_rows_t list = {0}, stack = {0};
   menu_rows_t *rows = &list, *top = &stack;
   struct menu_row row = {0};
   ozone_node_t node = {0};
   menu_file_list_cbs_t cbs = {0};
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   lists.selection_buf = &rows;
   lists.menu_stack = &top;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   menu->entries.list = &lists;
   menu->selection_ptr = 0;
   menu->thumbnail_path_data = &paths;
   ozone.flags = OZONE_FLAG_IS_FILE_LIST;
   list.browser_sortable = true;
   list.list = &row;
   list.size = 1;
   row.type = FILE_TYPE_IMAGEVIEWER;
   row.path = "cover.png";
   row.userdata = &node;
   row.actiondata = &cbs;
   node.fullpath = "images";
   cbs.enum_idx = MSG_UNKNOWN;
   cbs.action_get_value = preview_copy_path;
   ozone_set_thumbnail_content(&ozone, "imageviewer");
   CHECK((ozone.flags & OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE)
         && string_is_equal(paths.content_img, row.path), "preview the original filename");
   row.path = "unsupported.txt";
   ozone_set_thumbnail_content(&ozone, "imageviewer");
   CHECK(!(ozone.flags & (OZONE_FLAG_WANT_THUMBNAIL_BAR
         | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE)), "reject unsupported preview");
   row.type = FILE_TYPE_IMAGE;
   row.path = "photo.png";
   cbs.file_unit = 1;
   ozone_set_thumbnail_content(&ozone, "imageviewer");
   CHECK((ozone.flags & OZONE_FLAG_WANT_THUMBNAIL_BAR)
         && string_is_equal(paths.content_img, row.path), "preview image with metadata");
   list.size = 0;
   ozone_set_thumbnail_content(&ozone, "imageviewer");
   CHECK(!(ozone.flags & (OZONE_FLAG_WANT_THUMBNAIL_BAR
         | OZONE_FLAG_FULLSCREEN_THUMBNAILS_AVAILABLE))
         && !*paths.content_path, "clear a stale preview selection");
   menu->entries.list = saved_lists;
   menu->selection_ptr = selection;
   menu->thumbnail_path_data = saved;
   if (init)
      retroarch_config_deinit();
}

static void check_browser_values(void)
{
   static const unsigned types[] = {
      FILE_TYPE_PLAIN, FILE_TYPE_DIRECTORY, FILE_TYPE_IN_CARCHIVE,
      FILE_TYPE_MUSIC, FILE_TYPE_MOVIE, FILE_TYPE_IMAGE,
      FILE_TYPE_IMAGEVIEWER, FILE_TYPE_CARCHIVE
   };
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved = menu->entries.list;
   menu_list_t lists = {0};
   menu_rows_t list = {0}, stack = {0};
   menu_rows_t *rows = &list, *top = &stack;
   struct menu_row item = {0};
   menu_file_list_cbs_t cbs = {0};
   struct menu_row_text draw_fields;
   char sublabel_text[MENU_LABEL_MAX_LENGTH];
   char title_text[MENU_LABEL_MAX_LENGTH];
   char entry_path_text[NAME_MAX_LENGTH];
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry;
   bool init = !config_get_ptr();
   size_t i;
   if (init)
      retroarch_config_init();
   lists.menu_stack = &top;
   lists.selection_buf = &rows;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   menu->entries.list = &lists;
   list.list = &item;
   list.size = 1;
   item.path = "Example";
   item.actiondata = &cbs;
   cbs.enum_idx = MSG_UNKNOWN;
   item.type = FILE_TYPE_RPL_ENTRY;
   {
      char snapshot_path_text[NAME_MAX_LENGTH];
      char snapshot_value_text[NAME_MAX_LENGTH];
      struct menu_row_view snapshot;
      char snapshot_text[MENU_LABEL_MAX_LENGTH];
      const char *title;
      cbs.enum_idx = MENU_ENUM_LABEL_PLAYLIST_ENTRY;
      menu_cbs_init_bind_get_string_representation(&cbs, item.path, "", item.type, 0);
      MENU_ENTRY_INITIALIZE(snapshot);
      snapshot.path_buffer = snapshot_path_text;
      snapshot.value_buffer = snapshot_value_text;
      snapshot.rich_label = snapshot_text;
      snapshot.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get(&snapshot, 0, 0, &list, true);
      MENU_ENTRY_INITIALIZE(entry);
      entry.path_buffer = entry_path_text;
      entry.value_buffer = entry_value_text;
      entry.rich_label = title_text;
      entry.flags = snapshot.flags;
      title = menu_entry_get_draw(&entry, 0, &list);
      CHECK(title == item.path && !*entry.path && string_is_equal(title, snapshot.path)
            && entry.spacing == snapshot.spacing && entry.spacing == 10
            && *entry.value && string_is_equal(entry.value, snapshot.value),
            "playlist redraw should borrow the title and preserve spacing");
      MENU_ENTRY_INITIALIZE(entry);
      entry.path_buffer = entry_path_text;
      entry.rich_label = title_text;
      CHECK(menu_entry_get_draw(&entry, 0, &list) == item.path && !*entry.path,
            "title-only playlist redraw copied its path");
      cbs.enum_idx = MSG_UNKNOWN;
      menu_cbs_init_bind_get_string_representation(&cbs, item.path, "",
            FILE_TYPE_USE_DIRECTORY, 0);
      MENU_ENTRY_INITIALIZE(entry);
      entry.path_buffer = entry_path_text;
      entry.value_buffer = entry_value_text;
      entry.rich_label = title_text;
      entry.flags = snapshot.flags;
      title = menu_entry_get_draw(&entry, 0, &list);
      CHECK(title == entry.path && string_is_equal(title, item.path)
            && !*entry.value && !entry.spacing,
            "playlist redraw ignored a replacement value callback");
   }
   cbs.action_get_value = preview_copy_path;
   CHECK(ozone_cover_title(&entry, &list, 0, title_text, draw_fields.path) == item.path && !*entry.path,
         "live playlist title was copied");
   cbs.action_label = browser_sublabel;
   browser_sublabel_calls = 0;
   MENU_ENTRY_INITIALIZE(entry);
   menu_entry_get_draw(&entry, 0, &list);
   CHECK(!entry.rich_label && !entry.path_buffer && !entry.value_buffer
         && !*entry.path && !*entry.value && !browser_sublabel_calls,
         "row without title storage requested a generated label");
   CHECK(ozone_cover_title(&entry, &list, 0, title_text, draw_fields.path) == title_text
         && string_is_equal(title_text, "Details") && browser_sublabel_calls == 1,
         "playlist title did not use the caller buffer");
   cbs.action_label = NULL;
   cbs.action_get_value = NULL;
   for (i = 0; i < ARRAY_SIZE(types); i++)
   {
      item.type = types[i];
      menu_cbs_init_bind_get_string_representation(&cbs, item.path, "", item.type, 0);
      list.browser_sortable = list.browser_preview = false;
      ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, NULL);
      CHECK(entry.value[0], "non-browser row lost its value");
      list.browser_preview = (i & 1) != 0;
      list.browser_sortable = !list.browser_preview;
      ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, NULL);
      CHECK(!entry.value[0] && !(entry.flags & MENU_ENTRY_FLAG_VALUE_ENABLED),
            "browser requested a hidden badge");
      CHECK(!ozone_is_current_entry_settings(0),
            "browser badge offered Reset to Defaults");
   }
   item.label = "browser-id";
   cbs.action_sublabel = browser_sublabel;
   browser_sublabel_calls = 0;
   ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, sublabel_text);
   CHECK(!*entry.label && !(entry.flags & MENU_ENTRY_FLAG_LABEL_ENABLED),
         "live icon identifier was copied");
   CHECK(browser_sublabel_calls == 1 && string_is_equal(entry.sublabel, "Details"),
         "visible browser sublabel missing");
   ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, NULL);
   CHECK(browser_sublabel_calls == 1 && !*entry.sublabel,
         "hidden browser sublabel requested or retained");
   cbs.file_unit = 1;
   cbs.data.file_value = 20000229;
   ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, NULL);
   CHECK(entry.file_metadata && string_is_equal(entry.value, "2000-02-29"),
         "browser lost date metadata");
   CHECK(!ozone_is_current_entry_settings(0),
         "browser date offered Reset to Defaults");
   cbs.file_unit = 3;
   cbs.data.file_value = 15;
   ozone_resolve_draw_entry(&entry, 0, &list, title_text, &draw_fields, NULL);
   CHECK(entry.file_metadata && string_is_equal(entry.value, "1.5 KiB"),
         "browser lost size metadata");
   CHECK(!ozone_is_current_entry_settings(0),
         "browser size offered Reset to Defaults");
   menu->entries.list = saved;
   if (init)
      retroarch_config_deinit();
}

/* Row visibility varies by driver and configuration. Check relationships
 * between settings without depending on absolute indices or group numbers. */
static unsigned settings_row_group(enum msg_hash_enums id)
{
   menu_file_list_cbs_t cbs = {0};
   struct menu_row row     = {0};
   menu_rows_t list         = {0};

   cbs.enum_idx   = id;
   row.actiondata = &cbs;
   list.list      = &row;
   list.size      = 1;
   return menu_settings_group(&list, 0);
}

static void check_settings_spans(ozone_handle_t *ozone)
{
   menu_file_list_cbs_t confirm = {0}, clock = {0};
   struct menu_row rows[5] = {0};
   menu_rows_t list = {0};
   menu_settings_span_t span = {0};
   menu_settings_span_t clipped = {0};
   ozone_node_t node = {0};
   int top, bottom;
   size_t i;

   confirm.enum_idx = MENU_ENUM_LABEL_CONFIRM_RESET;
   clock.enum_idx   = MENU_ENUM_LABEL_TIME_SHOW;
   list.list = rows;
   list.size = ARRAY_SIZE(rows);
   for (i = 0; i < list.size; i++)
      rows[i].actiondata = i == 3 ? &clock : &confirm;

   menu_settings_group_span(&list, 1, 5, 2, &span);
   CHECK(span.first == 1 && span.end == 3 && span.above && !span.below,
         "focus finds the clipped start without crossing a different group");
   menu_settings_group_span(&list, 1, 5, 3, &span);
   CHECK(span.first == 3 && span.end == 4 && !span.above && !span.below,
         "next group has two real edges");
   menu_settings_group_span(&list, 1, 5, 4, &span);
   CHECK(span.first == 4 && span.end == 5 && !span.above && !span.below,
         "a repeated group ID starts a new section at the list end");
   menu_settings_group_span(&list, 1, 2, 1, &clipped);
   CHECK(clipped.first == 1 && clipped.end == 2 && clipped.above && clipped.below,
         "a single visible row can continue past both edges");

   rows[1].userdata = &node;
   OZONE_NODE_SET_HEIGHT(&node, 60);
   CHECK(ozone_settings_rail(ozone, &list, 1, 2, 1, 0, 480, &top, &bottom)
         && bottom - top == 60, "Ozone keeps the rail on a clipped section");
   CHECK(!ozone_settings_rail(ozone, &list, 1, 2, 2, 0, 480, &top, &bottom),
         "offscreen focus does not highlight a visible neighbour");
   rows[3].userdata = &node;
   CHECK(!ozone_settings_rail(ozone, &list, 3, 4, 3, 0, 480, &top, &bottom),
         "a standalone row has no rail");
}

static void check_settings_links(void)
{
   struct menu_row_view entry = {0};
   entry.type = MENU_SETTING_ACTION;
   entry.value = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE);
   entry.enum_idx = MENU_ENUM_LABEL_CORE_MANAGER_LIST;
   CHECK(menu_entry_is_settings_link(&entry), "Manage Cores has no descriptor");
   entry.enum_idx = MENU_ENUM_LABEL_PLAYLIST_MANAGER_LIST;
   CHECK(menu_entry_is_settings_link(&entry), "Manage Playlists opens a list");
   entry.enum_idx = MENU_ENUM_LABEL_START_CORE;
   CHECK(!menu_entry_is_settings_link(&entry), "a command is not a submenu");
   entry.setting_type = ST_ACTION;
   entry.enum_idx = MENU_ENUM_LABEL_ACCOUNTS_LIST;
   CHECK(menu_entry_is_settings_link(&entry), "Accounts opens a list");
   entry.enum_idx = MENU_ENUM_LABEL_ACCOUNTS_TWITCH;
   CHECK(menu_entry_is_settings_link(&entry), "account provider opens a page");
   entry.flags |= MENU_ENTRY_FLAG_CHECKED;
   CHECK(!menu_entry_is_settings_link(&entry), "retain the checkmark");
   entry.flags = 0;
   entry.value = "";
   CHECK(!menu_entry_is_settings_link(&entry), "only replace the More marker");
}

static void check_settings_groups(void)
{
   unsigned group = settings_row_group(MENU_ENUM_LABEL_NETPLAY_TCP_UDP_PORT);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_NETPLAY_IP_ADDRESS)
         && group != settings_row_group(MENU_ENUM_LABEL_NETPLAY_MAX_CONNECTIONS),
         "netplay address and port stay separate from connection limits");
   group = settings_row_group(MENU_ENUM_LABEL_VIDEO_RECORD_QUALITY);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_RECORD_CONFIG)
         && group != settings_row_group(MENU_ENUM_LABEL_VIDEO_RECORD_THREADS),
         "hiding the custom preset does not group quality with encoder threads");
   group = settings_row_group(MENU_ENUM_LABEL_CONTENT_HISTORY_DIRECTORY);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_CONTENT_VIDEO_HISTORY_DIRECTORY)
         && group != settings_row_group(MENU_ENUM_LABEL_CONTENT_FAVORITES_DIRECTORY),
         "media histories stay together and separate from favorites");
   group = settings_row_group(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_X);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_VIDEO_VIEWPORT_CUSTOM_HEIGHT)
         && group != settings_row_group(MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX),
         "custom viewport geometry stays separate from aspect ratio");
   group = settings_row_group(MENU_ENUM_LABEL_VIDEO_HARD_SYNC);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_VIDEO_HARD_SYNC_FRAMES)
         && group != settings_row_group(MENU_ENUM_LABEL_VIDEO_ADAPTIVE_VSYNC),
         "hard sync owns its frame count independently of adaptive vsync");
   group = settings_row_group(MENU_ENUM_LABEL_FPS_SHOW);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_FPS_UPDATE_INTERVAL)
         && group != settings_row_group(MENU_ENUM_LABEL_FRAMECOUNT_SHOW),
         "frame count is independent of the FPS interval");
   group = settings_row_group(MENU_ENUM_LABEL_STATISTICS_SHOW);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_STATISTICS_HIDE_IN_MENU)
         && group != settings_row_group(MENU_ENUM_LABEL_TIME_SHOW),
         "statistics visibility does not include the clock");
   group = settings_row_group(MENU_ENUM_LABEL_MATERIALUI_SHOW_NAV_BAR);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_MATERIALUI_AUTO_ROTATE_NAV_BAR)
         && group != settings_row_group(MENU_ENUM_LABEL_MATERIALUI_LANDSCAPE_LAYOUT_OPTIMIZATION),
         "navigation bar rotation is separate from landscape layout");
#ifdef HAVE_OVERLAY
   group = settings_row_group(MENU_ENUM_LABEL_OVERLAY_X_OFFSET_LANDSCAPE);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_LANDSCAPE)
         && group != settings_row_group(MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_LANDSCAPE),
         "landscape offsets move the overlay independently of separation");
   group = settings_row_group(MENU_ENUM_LABEL_OVERLAY_X_OFFSET_PORTRAIT);
   CHECK(group == settings_row_group(MENU_ENUM_LABEL_OVERLAY_Y_OFFSET_PORTRAIT)
         && group != settings_row_group(MENU_ENUM_LABEL_OVERLAY_Y_SEPARATION_PORTRAIT),
         "portrait offsets move the overlay independently of separation");
#endif
}

/* Only Start on the Main Menu sidebar item and the header link leave the
 * classic list for Home; Back never does. */
static void check_home_return(ozone_handle_t *ozone)
{
   struct menu_row_view entry;
   bool init = !config_get_ptr();
   unsigned layout;
   if (init)
      retroarch_config_init();
   layout = config_get_ptr()->uints.menu_ozone_main_menu_layout;
   config_get_ptr()->uints.menu_ozone_main_menu_layout = 0;
   memset(ozone, 0, sizeof(*ozone));
   MENU_ENTRY_INITIALIZE(entry);
   ozone->depth = 1;

   CHECK(!ozone_home_link_visible(ozone), "Home links to itself");
   CHECK(ozone_menu_entry_action(ozone, &entry, 0, MENU_ACTION_CANCEL) == 0
         && !ozone->home.classic, "Back before Home is rebuilt opens Classic");

   ozone->home.classic = true;
   CHECK(ozone_home_link_visible(ozone) && !ozone_home_start_available(ozone),
         "the classic list links Home but keeps Start");
   ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(ozone_home_start_available(ozone), "Start returns Home from Main Menu");
   ozone->categories_selection_ptr = 1;
   CHECK(!ozone_home_start_available(ozone), "Start is another tab's own");
   ozone->categories_selection_ptr = 0;
   ozone->depth = 2;
   CHECK(!ozone_home_link_visible(ozone), "a submenu links Home");
   ozone->depth = 1;
   config_get_ptr()->uints.menu_ozone_main_menu_layout = 1;
   CHECK(!ozone_home_link_visible(ozone), "the Classic layout links Home");
   config_get_ptr()->uints.menu_ozone_main_menu_layout = 0;

   CHECK(ozone_menu_entry_action(ozone, &entry, 0, MENU_ACTION_START) == 0
         && !ozone->home.classic && ozone_home_root(ozone),
         "Start does not return Home");

   config_get_ptr()->uints.menu_ozone_main_menu_layout = layout;
   if (init)
      retroarch_config_deinit();
}

/* A dock press opens its shortcut once, after its pulse. Back, or closing
 * the menu before it ends, drops it. */
static void check_home_dock_press(ozone_handle_t *ozone)
{
   struct menu_row_view entry;
   ozone_home_t *h = &ozone->home;
   retro_time_t *now = &menu_state_get_ptr()->current_time_us;
   retro_time_t saved = *now;
   bool init = !config_get_ptr();
   unsigned layout, i;
   if (init)
      retroarch_config_init();
   layout = config_get_ptr()->uints.menu_ozone_main_menu_layout;
   config_get_ptr()->uints.menu_ozone_main_menu_layout = 0;
   MENU_ENTRY_INITIALIZE(entry);
   for (i = 0; i < 4; i++)
   {
      memset(ozone, 0, sizeof(*ozone));
      ozone->depth  = 1;
      h->active     = h->lower = true;
      h->shortcuts  = 1;
      h->dock[0].id = i == 3 ? OZ_HOME_SETTINGS : OZ_HOME_MENU;
      *now          = 1000000;
      ozone_home_activate(ozone, false);
      *now         += OZ_DOCK_PRESS / 2;
      CHECK(ozone_wheel_scroll(ozone, 1) && !h->button,
            "the wheel moves off a pressed shortcut");
      ozone_menu_entry_action(ozone, &entry, 0, MENU_ACTION_OK);
      CHECK(h->active && !h->classic && h->dock_press_time,
            "a shortcut opens before its pulse ends");
      if (i == 1 || i == 3)
         ozone_menu_entry_action(ozone, &entry, 0, MENU_ACTION_CANCEL);
      else if (i == 2)
         ozone_toggle(ozone, false);
      else
      {
         *now += OZ_DOCK_PRESS;
         ozone_menu_entry_action(ozone, &entry, 0, MENU_ACTION_NOOP);
      }
      CHECK(!h->dock_press_time && !h->settings_fading_out,
            "a finished or dropped press stays pending");
      CHECK(h->classic == !i, i ? "a dropped press opens its shortcut"
            : "a press opens nothing");
   }
   *now = saved;
   config_get_ptr()->uints.menu_ozone_main_menu_layout = layout;
   if (init)
      retroarch_config_deinit();
}

static void check_classic_edit(ozone_handle_t *ozone)
{
   menu_main_editor_t *e = &ozone->classic_editor;
   menu_main_state_t saved, restored;
   settings_t *settings;
   menu_rows_t rows = {0};
   static const enum msg_hash_enums ids[] = {
      MENU_ENUM_LABEL_CORE_LIST, MENU_ENUM_LABEL_LOAD_CONTENT_LIST,
      MENU_ENUM_LABEL_INFORMATION_LIST, OZ_CLASSIC_EDIT
   };
   unsigned i;
   bool init = !config_get_ptr();
   bool kiosk;
   if (init)
      retroarch_config_init();
   settings = config_get_ptr();
   kiosk = settings->bools.kiosk_mode_enable;
   settings->bools.kiosk_mode_enable = false;
   menu_main_read(&saved, settings, false);
   memset(ozone, 0, sizeof(*ozone));
   menu_main_defaults(e->history);
   menu_main_write(e->history, settings, false);
   for (i = 0; i < ARRAY_SIZE(ids); i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
      cbs->enum_idx = ids[i];
      menu_rows_append(&rows, "Row", "row", MENU_SETTING_ACTION, 0, i);
      rows.list[i].actiondata = cbs;
   }
   menu_main_arrange(e, &rows);
   menu_main_index(e);
   CHECK(e->count == 3 && ozone_classic_marked(&rows), "Classic keeps its recovery row");
   e->open = true;
   e->row = 40;
   e->width = 400;
   e->visible = 3;
   e->press = 0;
   menu_main_release(e, 40, 180);
   CHECK(e->selection == 2 && e->at == 1 && !e->history[1].hidden,
         "dragging Classic rows moves without toggling");
   menu_main_input(e, MENU_ACTION_OK);
   e->selection = e->count + MENU_MAIN_UNDO;
   menu_main_input(e, MENU_ACTION_OK);
   CHECK(e->at == 1 && !e->history[e->at].hidden, "undo keeps the previous move");
   e->selection = e->count + MENU_MAIN_REDO;
   menu_main_input(e, MENU_ACTION_OK);
   CHECK(e->history[e->at].hidden, "redo restores hidden command");
   e->selection = e->count + MENU_MAIN_MODE;
   menu_main_input(e, MENU_ACTION_OK);
   menu_main_input(e, MENU_ACTION_RIGHT);
   CHECK(e->advanced && e->history[e->at].scale[0] == 110 &&
         settings->uints.ozone_classic_icon_size == 100, "preview leaves saved settings unchanged");
   e->selection = 3 + MENU_MAIN_APPLY;
   menu_main_input(e, MENU_ACTION_OK);
   menu_main_read(&restored, settings, false);
   CHECK(!e->open && e->refresh && restored.scale[0] == 110, "Classic Apply saves sizes");
   e->history[0] = restored;
   e->at = e->last = 0;
   menu_main_arrange(e, &rows);
   menu_main_index(e);
   CHECK(rows.size == 3 && e->count == 3 && ozone_classic_marked(&rows) &&
         menu_main_row(&rows, ids[1]) == 0 && rows.list[0].entry_idx == 1 &&
         menu_main_row(&rows, ids[0]) < 0, "hidden rows are editable and actions follow moves");
   e->advanced = false;
   e->selection = e->count + MENU_MAIN_RESET;
   menu_main_input(e, MENU_ACTION_OK);
   CHECK(!e->history[e->at].hidden && e->history[e->at].scale[0] == 100,
         "Reset restores Classic defaults");
   menu_main_input(e, MENU_ACTION_CANCEL);
   CHECK(!e->at && e->history[0].hidden == restored.hidden && e->history[0].scale[0] == 110,
         "Cancel discards the reset");
   for (i = 0; i < 3; i++)
   {
      static const enum msg_hash_enums tail[] = {
         MENU_ENUM_LABEL_RESTART_RETROARCH, MENU_ENUM_LABEL_QUIT_RETROARCH,
         MENU_ENUM_LABEL_SHOW_WIMP
      };
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
      cbs->enum_idx = tail[i];
      menu_rows_append(&rows, "Row", "row", MENU_SETTING_ACTION, 0, i);
      rows.list[rows.size - 1].actiondata = cbs;
   }
   menu_main_defaults(e->history);
   menu_main_arrange(e, &rows);
   CHECK(ozone_classic_marked(&rows) && menu_main_row(&rows, OZ_CLASSIC_EDIT) + 1 ==
         menu_main_row(&rows, MENU_ENUM_LABEL_RESTART_RETROARCH),
         "Classic editor precedes Restart and remains discoverable");
   CHECK(menu_main_row(&rows, MENU_ENUM_LABEL_SHOW_WIMP) + 1 ==
         menu_main_row(&rows, OZ_CLASSIC_EDIT), "Desktop precedes Classic editor");
   menu_rows_deinitialize(&rows);
   menu_main_write(&saved, settings, false);
   settings->bools.kiosk_mode_enable = kiosk;
   if (init)
      retroarch_config_deinit();
}

static void views_pad(ozone_handle_t *ozone, unsigned button, enum menu_action expected)
{
   struct menu_state *menu = menu_state_get_ptr();
   input_bits_t held = {{0}}, pressed = {{0}};
   enum menu_action action;
   menu->input_time_us += 16667;
   menu_event(config_get_ptr(), &held, &pressed, false);
   BIT256_SET(held, button);
   BIT256_SET(pressed, button);
   menu->input_time_us += 16667;
   action = menu_event(config_get_ptr(), &held, &pressed, false);
   CHECK(action == expected, "Video Views receives the D-pad direction");
   if (action == expected)
      ozone_menu_entry_action(ozone, NULL, menu->selection_ptr, action);
}

static void views_preview_game(void *driver, void *chain, unsigned dims,
      unsigned pos, unsigned size)
{
   unsigned *calls = (unsigned*)driver;
   (void)chain;
   (void)dims;
   CHECK(VIDEO_POS_X(pos) == 40 && VIDEO_POS_Y(pos) == 40
         && size == VIDEO_SCALE_PACK(160, 120), "Game preview fits inside its pane");
   (*calls)++;
}

static void check_views_preview(void)
{
   gfx_display_t *disp = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = disp->dispctx;
   const gfx_game_preview_t *old = disp->game_preview;
   gfx_display_ctx_driver_t ctx = {0};
   unsigned games = 0, frames = 0;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   gfx_game_preview_t preview = {views_preview_game, &games, NULL, VIDEO_SCALE_PACK(320, 240)};
   ctx.draw = check_glyph_quad;
   ctx.blend_begin = ctx.blend_end = check_glyph_blend;
   disp->dispctx = &ctx;
   disp->game_preview = &preview;
   gfx_thumbnail_init_blank(&ozone_side_media);
   ozone_side_media.texture = 1;
   ozone_side_media.dims = VIDEO_SCALE_PACK(320, 180);
   ozone_side_media.alpha = 1.0f;
   ozone_side_media.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   gfx_display_blend_begin(&ctx, &frames);
   ozone_views_preview(disp, &frames, dims, true, 40, 20, 160, 160);
   ozone_views_preview(disp, &frames, dims, false, 210, 20, 120, 160);
   CHECK(games == 1 && frames == 1 && disp->blend_on,
         "Game and media previews leave blending active for the card");
   gfx_display_blend_end(&ctx, &frames);
   gfx_thumbnail_init_blank(&ozone_side_media);
   disp->game_preview = old;
   disp->dispctx = saved;
}

static void check_video_views(ozone_handle_t *ozone)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t lists = {0};
   menu_rows_t rows = {0}, stack = {0};
   menu_rows_t *items = &rows, *top = &stack;
   menu_list_t *saved = menu->entries.list;
   size_t selection = menu->selection_ptr;
   bool init = !config_get_ptr();
   settings_t *settings;
   bool beside, queue, split_game, swap, show_load;
   unsigned share;
   unsigned flags, i, j;
   if (init)
      retroarch_config_init();
   settings = config_get_ptr();
   show_load = settings->bools.menu_show_load_content;
   settings->bools.menu_show_load_content = true;
   share = settings->uints.media_player_game_share;
   settings->uints.media_player_game_share = 60;
   swap = settings->bools.media_player_swap_panes;
   settings->bools.media_player_swap_panes = false;
   split_game = settings->bools.media_player_split_game;
   beside = settings->bools.media_player_beside_menu;
   queue = settings->bools.media_player_split_queue;
   flags = settings->flags;
   memset(ozone, 0, sizeof(*ozone));
   lists.selection_buf = &items;
   lists.menu_stack = &top;
   lists.selection_buf_size = lists.menu_stack_size = 1;
   menu->entries.list = &lists;
   ozone->depth = 2;
   menu_rows_append(&stack, "", MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST_STR, 0, 0, 0);
   CHECK(ozone_views_open(ozone), "Video Views uses its dedicated screen");
   {
      rarch_setting_t *token = menu_setting_new();
      rows.userdata_free = free;
      CHECK(token != NULL, "Settings available for Video Views");
      if (token)
      {
         menu_displaylist_build_list(&rows, settings, DISPLAYLIST_VIDEO_VIEWS_LIST, false);
         CHECK(rows.size >= 3 * OZONE_VIEW_MODES - 1 && rows.size <= 3 * OZONE_VIEW_MODES && rows.list[1].label
               && string_is_equal(rows.list[1].label, "media_player_beside_menu")
               && string_is_equal(rows.list[2].label, "media_player_split_queue"),
               "Layout choices precede the shortcuts");
         CHECK(ozone_views_has_player(&rows), "Playback row routes to Load Content");
         {
            const menu_ctx_driver_t *driver = menu->driver_ctx;
            uint64_t old_flags = menu->flags;
            struct retro_keybind *hotkey = input_config_bind_edit(0, RARCH_ENABLE_HOTKEY);
            uint16_t old_key = hotkey->joykey;
            retro_time_t old_time = menu->input_time_us;
            hotkey->joykey = NO_BTN;
            menu->driver_ctx = &menu_ctx_ozone;
            menu->flags |= MENU_ST_FLAG_ALIVE;
            ozone->last_dims = VIDEO_SCALE_PACK(1280, 720);
            settings->bools.media_player_split_queue = false;
            menu->selection_ptr = 2;
            views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_LEFT, MENU_ACTION_LEFT);
            CHECK(menu->selection_ptr == 1, "Left from inactive Queue reaches Menu + Media");
            views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_RIGHT, MENU_ACTION_RIGHT);
            CHECK(menu->selection_ptr == 2, "Right returns to Queue");
            views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_DOWN, MENU_ACTION_DOWN);
            CHECK(menu->selection_ptr == OZONE_VIEW_MODES
                  + 5 * (rows.size - 1 - OZONE_VIEW_MODES) / (2 * OZONE_VIEW_MODES),
                  "Down reaches the shortcut below Queue");
            views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_UP, MENU_ACTION_UP);
            CHECK(menu->selection_ptr == 2 && !settings->bools.media_player_split_queue,
                  "Up returns without changing the layout");
            for (i = OZONE_VIEW_MODES; i + 1 < rows.size; i++)
            {
               menu->selection_ptr = i;
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_DOWN, MENU_ACTION_DOWN);
               CHECK(menu->selection_ptr == rows.size - 1, "Down reaches Load Content");
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_UP, MENU_ACTION_UP);
               CHECK(menu->selection_ptr == i, "Up restores the original column");
            }
            /* Roll Left to Down without a neutral frame. */
            {
               input_bits_t held = {{0}}, pressed = {{0}};
               unsigned delay = settings->uints.menu_scroll_delay;
               settings->uints.menu_scroll_delay = 250;
               menu->selection_ptr = 2;
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_LEFT, MENU_ACTION_LEFT);
               BIT256_SET(held, RETRO_DEVICE_ID_JOYPAD_LEFT);
               BIT256_SET(held, RETRO_DEVICE_ID_JOYPAD_DOWN);
               BIT256_SET(pressed, RETRO_DEVICE_ID_JOYPAD_DOWN);
               menu->input_time_us += 16667;
               CHECK(menu_event(settings, &held, &pressed, false) == MENU_ACTION_NOOP,
                     "Diagonal does not step twice");
               BIT256_CLEAR(held, RETRO_DEVICE_ID_JOYPAD_LEFT);
               BIT256_CLEAR(pressed, RETRO_DEVICE_ID_JOYPAD_DOWN);
               menu->input_time_us += 16667;
               CHECK(menu_event(settings, &held, &pressed, false) == MENU_ACTION_DOWN,
                     "Rolling to Down steps as soon as Left releases");
               BIT256_CLEAR(pressed, RETRO_DEVICE_ID_JOYPAD_DOWN);
               menu->input_time_us += 200000;
               CHECK(menu_event(settings, &held, &pressed, false) == MENU_ACTION_NOOP,
                     "New direction gets its own repeat delay");
               menu->input_time_us += 50000;
               CHECK(menu_event(settings, &held, &pressed, false) == MENU_ACTION_DOWN,
                     "Held direction repeats after the delay");
               settings->uints.menu_scroll_delay = delay;
            }
            ozone->last_dims = VIDEO_SCALE_PACK(540, 960);
            for (i = 0; i < OZONE_VIEW_MODES; i++)
            {
               menu->selection_ptr = i;
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_DOWN, MENU_ACTION_DOWN);
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_DOWN, MENU_ACTION_DOWN);
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_UP, MENU_ACTION_UP);
               views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_UP, MENU_ACTION_UP);
               CHECK(menu->selection_ptr == i, "Portrait rows preserve the layout column");
            }
            {
               void *saved_data = menu->userdata;
               menu->userdata = ozone;
               menu_rows_append(&stack, "", "settings", 0, 0, 0);
               menu->selection_ptr = 2;
               ozone->player.active = true;
               ozone->player.focus = 2;
               CHECK(!ozone_views_open(ozone) && ozone_player_has_focus(ozone),
                     "Player owns navigation outside Video Views");
#ifdef HAVE_AUDIOMIXER
               {
                  unsigned volume = settings->uints.media_player_side_volume;
                  settings->uints.media_player_side_volume = 60;
                  ozone->player.focus = 4;
                  settings->bools.media_player_split_queue = false;
                  views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_LEFT, MENU_ACTION_LEFT);
                  CHECK(settings->uints.media_player_side_volume == 55,
                        "A background Off switch cannot block volume down");
                  settings->bools.media_player_split_queue = true;
                  views_pad(ozone, RETRO_DEVICE_ID_JOYPAD_RIGHT, MENU_ACTION_RIGHT);
                  CHECK(settings->uints.media_player_side_volume == 60
                        && settings->bools.media_player_split_queue,
                        "A background On switch cannot block volume up");
                  settings->uints.media_player_side_volume = volume;
                  settings->bools.media_player_split_queue = false;
               }
#endif
               ozone->player.focus = 2;
               CHECK(ozone_player_pointer(ozone, 20, 200, true, false)
                     && ozone_player_pointer(ozone, 20, 200, false, true)
                     && !ozone_player_has_focus(ozone) && ozone->player.active
                     && menu->selection_ptr == 2,
                     "Background tap returns to the same menu entry without stopping");
               ozone->player.active = false;
               menu_rows_pop(&stack, NULL);
               menu->userdata = saved_data;
            }
            menu->driver_ctx = driver;
            hotkey->joykey = old_key;
            menu->flags = old_flags;
            menu->input_time_us = old_time;
         }
         menu->selection_ptr = rows.size - 1;
         CHECK(!ozone_views_action(ozone, MENU_ACTION_OK), "Idle row uses the browser callback");
         ozone->player.active = true;
         CHECK(ozone_views_action(ozone, MENU_ACTION_OK) && ozone->player.focus == 1,
               "Active row opens controls");
         CHECK(ozone_player_action(ozone, MENU_ACTION_CANCEL) && !ozone->player.focus
               && menu->selection_ptr == rows.size - 1, "Back retains the playback row");
         ozone->player.focus = 2;
         CHECK(ozone_player_pointer(ozone, 100, 100, true, false)
               && ozone_player_pointer(ozone, 100, 100, false, true)
               && ozone->player.active && !ozone->player.focus,
               "Tapping a background card dismisses controls without activating Stop");
         ozone->flags |= OZONE_FLAG_CURSOR_MODE;
         ozone->net_press = 1;
         ozone_menu_entry_action(ozone, NULL, menu->selection_ptr, MENU_ACTION_SCAN);
         ozone_menu_entry_action(ozone, NULL, menu->selection_ptr, MENU_ACTION_CANCEL);
         CHECK(!ozone->player.focus && !ozone->net_press
               && !(ozone->flags & OZONE_FLAG_CURSOR_MODE)
               && menu->selection_ptr == rows.size - 1,
               "Controller Back keeps focus on the strip and cancels stale pointer input");
         ozone->player.active = false;
#if OZONE_VIEW_MODES == 4
         {
            unsigned corner = settings->uints.media_player_pip_corner;
            unsigned divisor = settings->uints.media_player_pip_divisor;
            menu->selection_ptr = 3;
            settings->bools.media_player_split_game = true;
            ozone->last_dims = VIDEO_SCALE_PACK(1280, 720);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_SEARCH);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_RIGHT);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_RIGHT);
            CHECK(ozone->views_edit.share == 70 && ozone_game_share(settings) == 60
                  && menu->selection_ptr == 3, "Divider stops at 70 without applying the draft");
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_SEARCH);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_RIGHT);
            CHECK(ozone->views_edit.share == 60 && ozone->views_edit.swap,
                  "Right moves the divider right after swapping panes");
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_CANCEL);
            CHECK(!ozone->views_edit.mode && !settings->bools.media_player_swap_panes,
                  "Back discards the pane swap");
            ozone->last_dims = VIDEO_SCALE_PACK(540, 960);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_SEARCH);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_UP);
            ozone_menu_entry_action(ozone, NULL, 3, MENU_ACTION_OK);
            CHECK(ozone_game_share(settings) == 50 && !ozone->views_edit.mode,
                  "Portrait Up shrinks the top game pane and OK saves");
            settings->uints.media_player_game_share = 60;
            settings->uints.media_player_pip_corner = 0;
            settings->uints.media_player_pip_divisor = 3;
            menu->selection_ptr = 1;
            ozone_views_action(ozone, MENU_ACTION_OK);
            ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_SEARCH);
            ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_UP);
            ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_LEFT);
            ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_SEARCH);
            CHECK(ozone_pip_corner(settings) == 0 && ozone_pip_divisor(settings) == 3,
                  "Inset preview leaves playback unchanged");
            ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_OK);
            CHECK(ozone_pip_corner(settings) == 2 && ozone_pip_divisor(settings) == 2,
                  "Save the half-size inset at top left");
            settings->uints.media_player_pip_corner = corner;
            settings->uints.media_player_pip_divisor = divisor;
         }
         CHECK(rows.size > 4 && string_is_equal(rows.list[4].label, "media_player_swap_panes"),
               "Swap Panes follows the layout choices");
         CHECK(rows.size > 5 && string_is_equal(rows.list[5].label, "media_player_pip_divisor"),
               "PiP Size follows Swap Panes");
#endif
         menu_setting_free(token);
         free(token);
      }
   }
   for (j = 0; j < 2; j++)
   {
      ozone->last_dims = j ? VIDEO_SCALE_PACK(540, 960) : VIDEO_SCALE_PACK(1280, 720);
      ozone->dimensions.header_height = ozone->dimensions.footer_height = 48;
      for (i = 0; i < rows.size; i++)
      {
         ozone_views_cell_t c = ozone_views_cell(ozone, ozone->last_dims, (int)rows.size, i);
         CHECK(ozone_views_hit(ozone, c.x + c.w / 2, c.y + c.h / 2) == (int)i,
               "Every card owns its center");
         CHECK(c.y >= 48 && c.y + c.h <= (int)VIDEO_SCALE_H(ozone->last_dims) - 48,
               "Video Views leaves both status bars clear");
      }
   }
   for (i = 0; i < OZONE_VIEW_MODES; i++)
   {
      menu->selection_ptr = i;
      CHECK(ozone_views_action(ozone, MENU_ACTION_OK) && ozone_views_mode(settings) == i
            && !(settings->bools.media_player_beside_menu && settings->bools.media_player_split_queue),
            "Selecting a layout replaces the previous mode");
   }
   ozone->player.active = true;
   gfx_thumbnail_init_blank(&ozone_side_media);
   {
      ozone_player_box_t box = { 100, 50, 240, 420, 40, 350 };
      CHECK(ozone_player_target(&box, 101, 70) == OZ_PLAYER_PREVIOUS
            && ozone_player_target(&box, 220, 70) == OZ_PLAYER_TITLE
            && ozone_player_target(&box, 339, 70) == OZ_PLAYER_NEXT,
            "Track buttons flank the side player title");
      CHECK(ozone_player_target(&box, 220, 310) == OZ_PLAYER_SEEK
            && ozone_player_target(&box, 220, 350) == OZ_PLAYER_PAUSE
            && ozone_player_target(&box, 220, 390) == OZ_PLAYER_STOP,
            "Timeline, pause and stop have separate touch targets");
#ifdef HAVE_AUDIOMIXER
      CHECK(ozone_player_target(&box, 101, 450) == OZ_PLAYER_QUIETER
            && ozone_player_target(&box, 220, 450) == OZ_PLAYER_MUTE
            && ozone_player_target(&box, 339, 450) == OZ_PLAYER_LOUDER
            && ozone_player_target(&box, 101, 468) == OZ_PLAYER_VOLUME
            && ozone_player_target(&box, 339, 468) == OZ_PLAYER_VOLUME,
            "Volume buttons leave the full slider accessible");
#endif
      CHECK(ozone_player_seek_target(&box, 101, 330) == OZ_PLAYER_SEEK_BACK
            && ozone_player_seek_target(&box, 339, 330) == OZ_PLAYER_SEEK_FORWARD
            && ozone_player_seek_target(&box, 220, 330) == OZ_PLAYER_SEEK
            && ozone_player_seek_target(&box, 101, 310) == OZ_PLAYER_SEEK
            && ozone_player_seek_target(&box, 339, 310) == OZ_PLAYER_SEEK,
            "Seek arrows leave both ends of the timeline accessible");
      CHECK(ozone_player_seek_time(&box, 100, 9000000) == 0
            && ozone_player_seek_time(&box, 220, 9000000) == 4500000
            && ozone_player_seek_time(&box, 339, 9000000) == 9000000,
            "Timeline maps the midpoint and clamps both margins");
   }
   CHECK(ozone_queue_first_row(1, 21) == 1 && ozone_queue_first_row(11, 21) == 8
         && ozone_queue_first_row(21, 21) == 15 && ozone_queue_first_row(2, 3) == 1,
         "Queue keeps the selected file visible at both ends and in the middle");
   CHECK(!ozone_player_action(ozone, MENU_ACTION_DOWN), "The menu owns navigation during playback");
   CHECK(ozone_player_action(ozone, MENU_ACTION_SCAN) && ozone->player.focus == 1,
         "Y focuses the player");
#ifdef HAVE_AUDIOMIXER
   {
      unsigned volume = settings->uints.media_player_side_volume;
      settings->uints.media_player_side_volume = 65;
      ozone_player_action(ozone, MENU_ACTION_UP);
      ozone_player_action(ozone, MENU_ACTION_LEFT);
      CHECK(settings->uints.media_player_side_volume == 60, "Side volume steps by five");
      ozone_player_action(ozone, MENU_ACTION_OK);
      CHECK(!settings->uints.media_player_side_volume, "Mute side audio");
      ozone_player_action(ozone, MENU_ACTION_OK);
      CHECK(settings->uints.media_player_side_volume == 60, "Unmute restores the prior level");
      {
         ozone_player_box_t b;
         CHECK(ozone_player_box(ozone, ozone->last_dims, 4, &b), "Volume panel is visible");
         {
            int y = b.controls + 2 * b.row + b.row / 2;
            int x = b.x + b.w / 2;
            ozone_player_pointer(ozone, x, y, true, false);
            ozone_player_pointer(ozone, x, y, false, true);
            CHECK(!settings->uints.media_player_side_volume, "Tap volume label to mute");
            ozone_player_action(ozone, MENU_ACTION_OK);
            ozone_player_pointer(ozone, b.x + b.w - 1, y, true, false);
            ozone_player_pointer(ozone, b.x + b.w - 1, y, false, true);
            CHECK(settings->uints.media_player_side_volume == 65 && ozone->player.focus == 4,
                  "Controller restores volume and plus raises it without moving focus");
         }
      }
      ozone_player_action(ozone, MENU_ACTION_DOWN);
      settings->uints.media_player_side_volume = volume;
   }
#endif
#ifdef HAVE_GFX_WIDGETS
   {
      runloop_state_t *runloop = runloop_state_get_ptr();
      bool loaded = runloop_content_loaded();
      bool media_first;
      {
         ozone_player_view_t *view = &ozone->player.pages[0];
         const ozone_music_info_t *music;
         view->ready = true;
         view->state.position_us = 3000000;
         view->state.duration_us = 9000000;
         view->state.paused = true;
#ifdef HAVE_AUDIOMIXER
         view->volume = 65;
         retro_atomic_store_release_int(&ozone_side_controls, 1);
#endif
         strlcpy(view->title, "Track 02", sizeof(view->title));
         ozone_music_publish(view);
         view->title[0] = 0;
         gfx_media_receive_slot(&ozone_music_slots);
         music = &ozone_music_pages[gfx_media_read_slot(&ozone_music_slots)];
         CHECK(string_is_equal(music->title, "Track 02") && music->paused
               && music->position_us == 3000000 && music->duration_us == 9000000,
               "Gameplay gets an independent music title, clock and pause state");
#ifdef HAVE_AUDIOMIXER
         CHECK(music->focused && music->volume == 65,
               "Focused volume is independent of the track title");
         retro_atomic_store_release_int(&ozone_side_controls, 0);
#endif
         view->state.seeking = true;
         view->state.seek_target_us = 7000000;
         strlcpy(view->title, "Track 02", sizeof(view->title));
         ozone_music_publish(view);
         gfx_media_receive_slot(&ozone_music_slots);
         CHECK(ozone_music_pages[gfx_media_read_slot(&ozone_music_slots)].position_us == 7000000,
               "Gameplay clock previews the pending seek");
         view->state.seeking = false;
         ozone_music_publish(NULL);
         gfx_media_receive_slot(&ozone_music_slots);
         CHECK(!ozone_music_pages[gfx_media_read_slot(&ozone_music_slots)].title[0],
               "Leaving music clears the gameplay caption");
      }
      runloop->current_core.flags |= RETRO_CORE_FLAG_GAME_LOADED;
      ozone_player_toggle(ozone, false);
#if OZONE_VIEW_MODES == 4
      CHECK(ozone_game_media_area(VIDEO_SCALE_PACK(1280,720), &media_first) == VIDEO_SCALE_PACK(768,720)
            && ozone_game_media_area(VIDEO_SCALE_PACK(540,960), &media_first) == VIDEO_SCALE_PACK(540,576),
            "Game and media share the long axis in either orientation");
      for (i = 0; i < 5; i++)
      {
         unsigned percent = 30 + ((i + 4) % 5) * 10;
         ozone_player_toggle(ozone, true);
         CHECK(ozone_views_action(ozone, MENU_ACTION_OK)
               && ozone_game_share(settings) == percent, "Cycle split proportions");
         ozone_player_toggle(ozone, false);
         CHECK(ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first) == VIDEO_SCALE_PACK(percent*10,600)
               && ozone_game_media_area(VIDEO_SCALE_PACK(600,1000), &media_first) == VIDEO_SCALE_PACK(600,percent*10),
               "Resume uses the selected game percentage");
         ozone_game_media_input(ozone, 0, true, 100);
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_L2, false, 200);
         CHECK(settings->bools.media_player_swap_panes
               && ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first)
                  == VIDEO_SCALE_PACK(percent*10,600) && media_first
               && ozone_game_media_area(VIDEO_SCALE_PACK(600,1000), &media_first)
                  == VIDEO_SCALE_PACK(600,percent*10) && media_first,
               "L2 puts media on the left or top without resizing the game");
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_R3, false, 210);
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_R3, false, 220);
         CHECK(ozone_game_share(settings) == MAX(30U, percent - 10)
               && ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first)
                  == VIDEO_SCALE_PACK(MAX(30U, percent - 10)*10,600) && media_first,
               "R3 enlarges split media once and preserves pane order");
         if (percent > 30)
            ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_L3, false, 240);
         CHECK(ozone_game_share(settings) == percent, "L3 restores the split ratio");
         ozone_game_media_input(ozone, 0, false, 300);
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_L2, false, 400);
         CHECK(settings->bools.media_player_swap_panes, "L2 again keeps media first");
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_SELECT, false, 410);
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_SELECT, false, 420);
         CHECK(!settings->bools.media_player_split_game
               && (unsigned)retro_atomic_load_acquire_int(&ozone_side_visible)
                  == ozone_pip_layout(settings), "Held Select switches to PiP once");
         ozone_game_media_input(ozone, 0, false, 430);
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_SELECT, false, 440);
         CHECK(settings->bools.media_player_split_game
               && ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first)
                  == VIDEO_SCALE_PACK(percent*10,600) && media_first,
               "Select restores the split ratio and pane order");
         ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_R2, false, 500);
         CHECK(!settings->bools.media_player_swap_panes
               && ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first)
                  == VIDEO_SCALE_PACK(percent*10,600) && !media_first
               && ozone_game_media_area(VIDEO_SCALE_PACK(600,1000), &media_first)
                  == VIDEO_SCALE_PACK(600,percent*10) && !media_first,
               "R2 puts media on the right or bottom without resizing the game");
         ozone_player_toggle(ozone, true);
         menu->selection_ptr = OZONE_VIEW_MODES;
         CHECK(ozone_views_action(ozone, MENU_ACTION_OK) && ozone_views_mode(settings) == 3,
               "Swap preserves Game + Media");
         ozone_player_toggle(ozone, false);
         CHECK(ozone_game_media_area(VIDEO_SCALE_PACK(1000,600), &media_first)
               == VIDEO_SCALE_PACK(percent*10,600) && media_first,
               "Swapping retains game size and moves media first");
         ozone_player_toggle(ozone, true);
         CHECK(ozone_views_action(ozone, MENU_ACTION_OK) && !settings->bools.media_player_swap_panes,
               "Swap again restores pane order");
         menu->selection_ptr = 3;
         ozone_player_toggle(ozone, false);
      }
#endif
      CHECK(ozone_game_media_showing() && ozone->player.active && !ozone->player.focus,
            "Resume transfers playback to the game and releases controls");
      {
         unsigned down = 1U << RETRO_DEVICE_ID_JOYPAD_DOWN;
         unsigned back = 1U << (settings->bools.input_menu_swap_ok_cancel_buttons
               ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
#ifdef HAVE_AUDIOMIXER
         unsigned volume = settings->uints.media_player_side_volume;
         settings->uints.media_player_side_volume = 65;
#endif
         CHECK(!ozone_game_media_input(ozone, down, false, 100),
               "Ordinary gameplay keeps its controls");
         CHECK(ozone_game_media_input(ozone, down, true, 200)
               && ozone_game_media_input(ozone, down, true, 300)
               && ozone_game_media_input(ozone, 0, false, 400),
               "Focus hotkey consumes the held chord and toggles only once");
#ifdef HAVE_AUDIOMIXER
         CHECK(settings->uints.media_player_side_volume == 65,
               "Switching focus ignores held directions");
         CHECK(ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_X, false, 410)
               && ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_X, false, 420)
               && !settings->uints.media_player_side_volume,
               "Holding X mutes the side player only once");
         ozone_game_media_input(ozone, 0, false, 430);
         CHECK(ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_X, false, 440)
               && settings->uints.media_player_side_volume == 65,
               "A fresh X press restores the previous volume");
         CHECK(ozone_game_media_input(ozone, down, false, 500)
               && settings->uints.media_player_side_volume == 60,
               "Focused Down adjusts side volume");
         {
            retro_time_t due = 500 + (retro_time_t)settings->uints.menu_scroll_delay * 1000;
            if (due > 500)
               ozone_game_media_input(ozone, down, false, due - 1);
            CHECK(settings->uints.media_player_side_volume == 60,
                  "Holding a direction respects the menu delay");
            ozone_game_media_input(ozone, down, false, due);
            ozone_game_media_input(ozone, down, false, due + 124999);
            CHECK(settings->uints.media_player_side_volume == 55,
                  "A held direction repeats once per interval");
            ozone_game_media_input(ozone, down, false, due + 1000000);
            CHECK(settings->uints.media_player_side_volume == 50,
                  "A stalled frame does not replay missed volume steps");
            ozone_game_media_input(ozone, down | (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT),
                  false, due + 1000100);
            ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_RIGHT,
                  false, due + 1000200);
            CHECK(ozone->player.game_repeat_button == (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT)
                  && ozone->player.game_repeat_at > due + 1000100,
                  "Rolling from volume to seek starts a new delay");
         }
         settings->uints.media_player_side_volume = volume;
#endif
         CHECK(ozone_game_media_input(ozone, back, false, 5000000)
               && !ozone_game_media_input(ozone, 0, false, 5000100)
               && ozone_game_media_showing(), "Back leaves media running and releases controls");
         CHECK(ozone_game_media_input(ozone, 0, true, 5000200),
               "Focus can be reacquired");
      }
      ozone_player_toggle(ozone, true);
      CHECK(ozone_game_media_area(VIDEO_SCALE_PACK(1280,720), &media_first) == VIDEO_SCALE_PACK(1280,720),
            "Reopening the menu restores the full viewport");
      CHECK(!ozone_game_media_showing() && ozone->player.active,
            "Reopening the menu retains playback without a second picture");
      CHECK(!retro_atomic_load_acquire_int(&ozone_side_controls),
            "Opening the menu releases direct gameplay controls");
#if OZONE_VIEW_MODES == 4
      {
         unsigned saved_corner = settings->uints.media_player_pip_corner;
         unsigned saved_divisor = settings->uints.media_player_pip_divisor;
         settings->uints.media_player_pip_divisor = 3;
         settings->uints.media_player_pip_corner = 0;
         menu->selection_ptr = 1;
         for (i = 0; i <= 4; i++)
         {
            unsigned x, y, corner = i % 4;
            CHECK(ozone_views_action(ozone, MENU_ACTION_OK)
                  && ozone_pip_corner(settings) == corner, "Cycle all four inset corners");
            menu->selection_ptr = OZONE_VIEW_MODES + 1;
            for (j = 0; j < 3; j++)
            {
               unsigned divisor = j == 0 ? 2 : j == 1 ? 4 : 3;
               unsigned bounds;
               unsigned l2 = 1U << RETRO_DEVICE_ID_JOYPAD_L2;
               unsigned r2 = 1U << RETRO_DEVICE_ID_JOYPAD_R2;
               CHECK(ozone_views_action(ozone, MENU_ACTION_OK)
                     && ozone_pip_divisor(settings) == divisor && ozone_views_mode(settings) == 1,
                     "PiP Size cycles independently of the layout");
               ozone_player_toggle(ozone, false);
               CHECK(ozone_game_media_area(VIDEO_SCALE_PACK(1200,600), &media_first)
                     == VIDEO_SCALE_PACK(1200,600), "Inset leaves the game viewport intact");
               bounds = ozone_pip_bounds(retro_atomic_load_acquire_int(&ozone_side_visible),
                     1200, 600, &x, &y);
               CHECK(bounds == VIDEO_SCALE_PACK(1200 / divisor, 600 / divisor)
                     && x == (corner == 1 || corner == 2 ? 20U : 1180U - 1200 / divisor)
                     && y == (corner < 2 ? 590U - 600 / divisor : 10U),
                     "Resume uses the preview size and corner");
               CHECK(!ozone_game_media_input(ozone, r2, false, 100),
                     "The game owns triggers before player focus");
               ozone_game_media_input(ozone, r2, true, 200);
               ozone_game_media_input(ozone, r2, false, 300);
               CHECK(ozone_pip_corner(settings) == corner, "Held trigger does not move on focus");
               ozone_game_media_input(ozone, 0, false, 400);
               ozone_game_media_input(ozone, r2, false, 500);
               ozone_game_media_input(ozone, r2, false, 900000);
               CHECK(ozone_pip_corner(settings) == (corner + 1) % 4
                     && ozone_pip_divisor(settings) == divisor
                     && (unsigned)retro_atomic_load_acquire_int(&ozone_side_visible)
                        == ozone_pip_layout(settings), "R2 moves one corner clockwise at the same size");
               ozone_game_media_input(ozone, l2 | r2, false, 910000);
               CHECK(ozone_pip_corner(settings) == (corner + 1) % 4,
                     "Opposing triggers leave the inset alone");
               ozone_game_media_input(ozone, 0, false, 920000);
               ozone_game_media_input(ozone, l2, false, 930000);
               CHECK(ozone_pip_corner(settings) == corner, "L2 reverses the move");
               ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_L3, false, 940000);
               CHECK(ozone_pip_divisor(settings) == MIN(4U, divisor + 1)
                     && ozone_pip_corner(settings) == corner
                     && (unsigned)retro_atomic_load_acquire_int(&ozone_side_visible)
                        == ozone_pip_layout(settings), "L3 shrinks PiP in place");
               if (divisor < 4)
                  ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_R3, false, 950000);
               CHECK(ozone_pip_divisor(settings) == divisor, "R3 restores PiP size");
               ozone_player_toggle(ozone, true);
            }
            menu->selection_ptr = 1;
         }
         settings->uints.media_player_pip_corner = saved_corner;
         settings->uints.media_player_pip_divisor = saved_divisor;
      }
#endif
      if (!loaded)
         runloop->current_core.flags &= ~RETRO_CORE_FLAG_GAME_LOADED;
      ozone_player_action(ozone, MENU_ACTION_SCAN);
   }
#endif
   CHECK(ozone_player_action(ozone, MENU_ACTION_CANCEL) && !ozone->player.focus
         && ozone->player.active, "Back leaves playback running");
   ozone_player_action(ozone, MENU_ACTION_SCAN);
   ozone_player_action(ozone, MENU_ACTION_DOWN);
   ozone_player_action(ozone, MENU_ACTION_OK);
   CHECK(!ozone->player.active && !ozone->player.focus, "Stop releases the player");
   settings->bools.menu_show_load_content = show_load;
   settings->uints.media_player_game_share = share;
   settings->bools.media_player_swap_panes = swap;
   settings->bools.media_player_split_game = split_game;
   settings->bools.media_player_beside_menu = beside;
   settings->bools.media_player_split_queue = queue;
   settings->flags = flags;
   menu_rows_deinitialize(&rows);
   menu_rows_deinitialize(&stack);
   menu->entries.list = saved;
   menu->selection_ptr = selection;
   if (init)
      retroarch_config_deinit();
}

static void check_split_queue(ozone_handle_t *ozone)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t lists = {0};
   menu_rows_t rows = {0}, stack = {0};
   menu_rows_t *items = &rows, *top = &stack;
   menu_list_t *saved = menu->entries.list;
   size_t selection = menu->selection_ptr;
   const ozone_queue_page_t *page;
   unsigned dims = VIDEO_SCALE_PACK(960, 540);
   unsigned i;
   bool init = !config_get_ptr();
   char label[8];
   const char *name = "A\xc3\xa9-long-\xc3\xa9Z";
   CHECK(gfx_media_title_copy(label, sizeof(label), name, strlen(name)) == 5
         && !strcmp(label, "A...Z"), "queue clips both UTF-8 boundaries");
   CHECK(gfx_media_title_copy(label, sizeof(label), "009.mp4", 7) == 7
         && !strcmp(label, "009.mp4"), "queue keeps exact fit");
   name = "Long-Album-Track-003.mp4";
   CHECK(gfx_media_title_copy(label, sizeof(label), name, strlen(name)) == 7
         && !strcmp(label, "L...003"), "narrow queue preserves track number");
   CHECK(gfx_media_title_copy(label, 6, "009.mp4", 7) == 3
         && !strcmp(label, "009"), "short numeric stem fits without extension");
   if (init)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   lists.selection_buf = &items;
   lists.menu_stack = &top;
   lists.selection_buf_size = lists.menu_stack_size = 1;
   menu->entries.list = &lists;
   menu->selection_ptr = 0;
   menu_rows_append(&stack, "/movies", "", FILE_TYPE_DIRECTORY, 0, 0);
   for (i = 1; i <= 10; i++)
   {
      char name[32];
      snprintf(name, sizeof(name), "episode%u.mp4", i);
      menu_rows_append(&rows, name, "", FILE_TYPE_MOVIE, 0, 0);
   }
   menu_rows_append(&rows, "atlas.png", "", FILE_TYPE_IMAGEVIEWER, 0, 0);
   menu_rows_append(&rows, "manual.pdf", "", FILE_TYPE_IMAGEVIEWER, 0, 0);
   menu_rows_append(&rows, "guide.jpg", "", FILE_TYPE_IMAGEVIEWER, 0, 0);
   menu->selection_ptr = 10;
   ozone->player.queue = menu_picture_queue_new(menu);
   ozone->player.picture = ozone->player.active = true;
   ozone->player.focus = 1;
   ozone_player_action(ozone, MENU_ACTION_DOWN);
   ozone_player_action(ozone, MENU_ACTION_DOWN);
   CHECK(ozone->player.focus == 1, "Picture controls skip volume");
   ozone_player_action(ozone, MENU_ACTION_OK);
   CHECK(ozone->player.focus == 3 && ozone->player.cursor == 1
         && string_is_equal(menu_media_queue_name(ozone->player.queue, 2), "guide.jpg")
         && !menu_media_queue_name(ozone->player.queue, 3),
         "Pictures have a separate queue without movies or documents");
   CHECK(menu_media_queue_select(ozone->player.queue, menu, 2)
         && menu->selection_ptr == 12, "Picture queue selects the matching browser row");
   ozone->media.queue = ozone->player.queue;
   ozone_queue_update(ozone, dims, true);
   gfx_media_receive_slot(&ozone->queue_slots);
   page = &ozone->queue_pages[gfx_media_read_slot(&ozone->queue_slots)];
   CHECK(page->picture && page->playing == 2 && page->count == 2,
         "Gallery publishes the image heading and picture number");
   ozone_queue_update(ozone, dims, false);
   ozone->media.queue = NULL;
   menu_media_queue_free(ozone->player.queue);
   ozone->player.picture = false;
   ozone->player.focus = 0;
   menu->selection_ptr = 0;
   ozone->player.queue = menu_media_queue_new(menu);
   ozone->player.active = true;
#ifdef HAVE_GFX_WIDGETS
   {
      unsigned queue = 1U << RETRO_DEVICE_ID_JOYPAD_Y;
      unsigned down = 1U << RETRO_DEVICE_ID_JOYPAD_DOWN;
      unsigned back = 1U << (config_get_ptr()->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
      bool active = dispwidget_get_ptr()->active;
      const ozone_music_info_t *caption;
      unsigned playing, count;
      dispwidget_get_ptr()->active = true;
      gfx_thumbnail_init_blank(&ozone_side_media);
      ozone_game_media_input(ozone, 0, true, 100);
      ozone_game_media_input(ozone, queue, false, 200);
      ozone_game_media_input(ozone, down, false, 300);
      ozone_player_update(ozone, 300);
      gfx_media_receive_slot(&ozone_music_slots);
      caption = &ozone_music_pages[gfx_media_read_slot(&ozone_music_slots)];
      menu_media_queue_position(ozone->player.queue, &playing, &count);
      CHECK(caption->focused && caption->has_queue
            && !ozone->player.queue_follow && playing == 1 && count == 10
            && caption->playing == playing
            && caption->selected == 2
            && string_is_equal(caption->above, "episode1.mp4")
            && string_is_equal(caption->title, "episode2.mp4")
            && string_is_equal(caption->below, "episode3.mp4"),
            "Gameplay queue previews adjacent tracks without changing playback");
      ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_RIGHT, false, 400);
      CHECK(ozone->player.cursor == 2 + OZONE_QUEUE_ROWS, "Right pages through the gameplay queue");
      ozone_game_media_input(ozone, 1U << RETRO_DEVICE_ID_JOYPAD_START, false, 450);
      menu_media_queue_position(ozone->player.queue, &playing, &count);
      CHECK(ozone->player.focus == 3 && ozone->player.queue_follow
            && playing == 1 && ozone->player.cursor == playing,
            "Start returns to the current track without leaving the queue");
      ozone_game_media_input(ozone, back, false, 500);
      CHECK(!ozone->player.focus && ozone_game_media_input(ozone, 0, false, 600),
            "Back closes the queue and keeps player focus");
      ozone_game_media_input(ozone, queue, false, 700);
      CHECK(ozone->player.cursor == 1, "Reopening starts on the playing file");
      ozone_player_toggle(ozone, true);
      CHECK(!ozone->player.focus && !retro_atomic_load_acquire_int(&ozone_side_controls),
            "Opening the menu dismisses gameplay queue controls");
      ozone_music_publish(NULL);
      dispwidget_get_ptr()->active = active;
   }
#endif
   ozone->player.focus = 2;
   ozone_player_action(ozone, MENU_ACTION_SEARCH);
   CHECK(ozone->player.focus == 3 && ozone->player.cursor == 1,
         "Queue opens on the playing track");
   ozone_player_action(ozone, MENU_ACTION_RIGHT);
   CHECK(ozone->player.cursor == 1 + OZONE_QUEUE_ROWS, "Right advances one page");
   ozone_player_action(ozone, MENU_ACTION_RIGHT);
   CHECK(ozone->player.cursor == 10, "Right stops at the last track");
   ozone->last_dims = dims;
   ozone->hide_thumbnail_bar = true;
   {
      ozone_player_box_t b = {0};
      if (ozone_player_box(ozone, dims, 3, &b))
      {
         int y = b.y + b.h - 1;
         int right = b.x + b.w - 1;
         ozone_player_pointer(ozone, right, y, true, false);
         ozone_player_pointer(ozone, right, y, false, true);
         CHECK(ozone->player.focus == 3 && ozone->player.cursor == 10,
               "Tapping the last page arrow again keeps the queue open");
         ozone_player_action(ozone, MENU_ACTION_UP);
         ozone_player_pointer(ozone, right, y, true, false);
         ozone_player_pointer(ozone, right, y, false, true);
         CHECK(ozone->player.focus == 3 && ozone->player.cursor == 10,
               "Right arrow reaches the last visible track");
         for (i = 0; i < 3; i++)
         {
            ozone_player_pointer(ozone, b.x, y, true, false);
            ozone_player_pointer(ozone, b.x, y, false, true);
         }
         CHECK(ozone->player.focus == 3 && ozone->player.cursor == 1,
               "Repeated left arrow taps stop at the first track");
      }
      else
         CHECK(false, "Queue controls are visible");
   }
   ozone->hide_thumbnail_bar = false;
   ozone_player_action(ozone, MENU_ACTION_CANCEL);
   CHECK(ozone->player.focus == 2, "Back restores Stop without selecting a track");
#ifdef HAVE_AUDIOMIXER
   ozone->player.focus = 4;
   ozone_player_action(ozone, MENU_ACTION_SEARCH);
   ozone_player_action(ozone, MENU_ACTION_SEARCH);
   CHECK(ozone->player.focus == 4, "Closing the queue restores Volume");
#endif
   ozone->player.focus = 0;
   ozone_player_queue_open(&ozone->player);
   ozone_player_action(ozone, MENU_ACTION_CANCEL);
   CHECK(!ozone->player.focus, "Closing a pointer-opened queue returns to the menu");
   ozone->player.focus = 2;
   ozone_player_action(ozone, MENU_ACTION_SEARCH);
   ozone_player_action(ozone, MENU_ACTION_OK);
   CHECK(ozone->player.focus == 1, "Confirming the playing track focuses Play");
   menu_media_queue_free(ozone->player.queue);
   ozone->player.queue = NULL;
   ozone->player.active = false;
   ozone->player.focus = 0;
   ozone->media.queue = menu_media_queue_new(menu);
   CHECK(ozone_queue_update(ozone, dims, false) == 960, "Queue starts disabled");
   CHECK(ozone_queue_update(ozone, dims, true) == 640, "Player reserves the queue column");
   for (i = 0; i < 9; i++)
      ozone_queue_action(ozone, MENU_ACTION_DOWN);
   ozone_queue_update(ozone, dims, true);
   gfx_media_receive_slot(&ozone->queue_slots);
   page = &ozone->queue_pages[gfx_media_read_slot(&ozone->queue_slots)];
   CHECK(menu->selection_ptr == 0 && !page->picture && page->playing == 1 && page->focus == 10
         && page->first == 4 && string_is_equal(page->names[6], "episode10.mp4"),
         "Queue scroll leaves the playing file alone");
   CHECK(ozone_queue_action(ozone, MENU_ACTION_OK) && menu->selection_ptr == 9,
         "Queue confirmation selects a distant movie");
   ozone->last_dims = dims;
   ozone->flags2 |= OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   ozone->media.controls.held = true;
   ozone_pointer_up(ozone, 800, page->top + page->row * 3 / 2, 0,
         MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(menu->selection_ptr == 3 && !ozone->media.controls.held,
         "Tap selects the first visible queue row and releases the pointer");
   CHECK(ozone_queue_update(ozone, VIDEO_SCALE_PACK(540, 960), true) == 540
         && !ozone_queue_action(ozone, MENU_ACTION_UP),
         "Portrait restores the normal viewer and controls");
   menu_media_queue_free(ozone->media.queue);
   ozone->media.queue = NULL;
   menu_rows_deinitialize(&rows);
   menu_rows_deinitialize(&stack);
   menu->entries.list = saved;
   menu->selection_ptr = selection;
   if (init)
      retroarch_config_deinit();
}

static void check_home_shortcuts(ozone_handle_t *ozone)
{
   bool init = !config_get_ptr();
   settings_t *settings;
   ozone_home_t *h = &ozone->home;
   menu_rows_t rows = {0};
   char saved[sizeof(settings->arrays.ozone_home_shortcuts)];
   bool kiosk;
   if (init)
      retroarch_config_init();
   settings = config_get_ptr();
   kiosk = settings->bools.kiosk_mode_enable;
   settings->bools.kiosk_mode_enable = false;
   memcpy(saved, settings->arrays.ozone_home_shortcuts, sizeof(saved));
   settings->arrays.ozone_home_shortcuts[0] = '\0';
   memset(ozone, 0, sizeof(*ozone));
   ozone->last_dims = VIDEO_SCALE_PACK(1280, 720);
   ozone->horizontal_list.size = 1;
   ozone_home_build(ozone, &rows, settings);
   CHECK(h->dock[h->shortcuts - 1].id == OZ_HOME_EDIT, "Home keeps Edit available");
   {
      unsigned i;
      for (i = 0; i < h->shortcuts; i++)
         if (string_is_equal(h->dock[i].label, "Video Views"))
            break;
      CHECK(i < h->shortcuts, "Home offers Video Views by default");
      for (i = 1; i < OZONE_HOME_SHORTCUTS; i++)
         if (h->shortcuts_order[i].id == OZ_HOME_SETTINGS)
            break;
      CHECK(i < OZONE_HOME_SHORTCUTS && h->shortcuts_order[i - 1].id == OZ_HOME_VIDEO_VIEWS,
            "Video Views immediately precedes Settings by default");
   }
   {
      unsigned old = settings->uints.ozone_home_thumbnail_size;
      int base;
      settings->uints.ozone_home_thumbnail_size = 100;
      ozone_home_layout(ozone, ozone->last_dims);
      base = h->size;
      settings->uints.ozone_home_thumbnail_size = 60;
      ozone_home_layout(ozone, ozone->last_dims);
      CHECK(h->size < base && ozone_home_hit(h, h->left, h->top) == 0,
            "small thumbnails retain their hit boxes");
      settings->uints.ozone_home_thumbnail_size = 120;
      ozone_home_layout(ozone, ozone->last_dims);
      CHECK(h->size > base && h->top + h->size < h->dock_y,
            "large thumbnails leave room for shortcuts");
      settings->uints.ozone_home_thumbnail_size = old;
   }
   h->active = h->lower = true;
   ozone_home_input(ozone, MENU_ACTION_SCAN, settings);
   CHECK(h->context.editing && h->context.selection == 1, "Y edits the selected shortcut");
   ozone_home_context_input(ozone, MENU_ACTION_LEFT);
   ozone_home_context_input(ozone, MENU_ACTION_OK);
   CHECK(h->dock[0].id != OZ_HOME_LIBRARY, "hide Playlists");
   ozone_home_context_input(ozone, MENU_ACTION_DOWN);
   ozone_home_context_input(ozone, MENU_ACTION_OK);
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   ozone_home_build(ozone, &rows, settings);
   CHECK(h->dock[0].id == OZ_HOME_LOAD && h->dock[0].index == INT_MAX,
         "saved order and visibility survive without a classic Load row");
   strlcpy(settings->arrays.ozone_home_shortcuts, "45G012378j",
         sizeof(settings->arrays.ozone_home_shortcuts));
   ozone_home_build(ozone, &rows, settings);
   CHECK(h->shortcuts_order[2].id == OZ_HOME_VIDEO_VIEWS
         && h->shortcuts_order[2].visible
         && h->shortcuts_order[3].id == OZ_HOME_SETTINGS,
         "Older docks gain Video Views immediately before Settings");
   strlcpy(settings->arrays.ozone_home_shortcuts, "aabbcdefghijk!",
         sizeof(settings->arrays.ozone_home_shortcuts));
   ozone_home_build(ozone, &rows, settings);
   CHECK(h->shortcuts == 1 && h->dock[0].id == OZ_HOME_EDIT,
         "duplicates and hiding every shortcut cannot lock out Edit");
   settings->bools.kiosk_mode_enable = true;
   ozone_home_build(ozone, &rows, settings);
   CHECK(h->dock[h->shortcuts - 1].id == OZ_HOME_MENU && !ozone_home_edit(ozone, 0),
         "kiosk ignores overrides and disables editing");
   settings->bools.kiosk_mode_enable = kiosk;
   memcpy(settings->arrays.ozone_home_shortcuts, saved, sizeof(saved));
   ozone->horizontal_list.size = 0;
   if (init)
      retroarch_config_deinit();
}

#ifdef HAVE_HOME_PLACEMENT
static void check_media_edit_pencil(ozone_handle_t *ozone)
{
   bool init = !config_get_ptr();
   bool kiosk;
   if (init)
      retroarch_config_init();
   kiosk = config_get_ptr()->bools.kiosk_mode_enable;
   config_get_ptr()->bools.kiosk_mode_enable = false;
   memset(ozone, 0, sizeof(*ozone));
   ozone->flags2 = OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   ozone->dimensions.header_height = 48;
   ozone->dimensions.spacer_1px = 1;
   ozone->last_scale_factor = 1.0f;
   CHECK(!ozone_media_edit_visible(ozone), "no editor on an empty thumbnail");
   ozone->media.controls.target.user = ozone;
   ozone->media.controls.visible = true;
   gfx_media_controls_publish(&ozone->media.controls, &ozone->media.mailbox);
   gfx_media_receive_slot(&ozone->media.mailbox.slots);
   CHECK(ozone_media_edit_visible(ozone) && ozone_media_edit_hit(ozone, 30, 72)
         && !ozone_media_edit_hit(ozone, 30, 24), "playback pencil sits below the header");
   config_get_ptr()->bools.kiosk_mode_enable = true;
   CHECK(!ozone_media_edit_visible(ozone) && !ozone_media_edit_open(ozone),
         "kiosk mode disables media editing");
   config_get_ptr()->bools.kiosk_mode_enable = kiosk;
   if (init)
      retroarch_config_deinit();
}
#endif

static void check_home_game_context(ozone_handle_t *ozone)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_input_pointer_hw_state_t saved = menu->input_pointer_hw_state;
   enum menu_pointer_type type = menu->input_state.pointer.type;
   menu_rows_t rows = {0};
   unsigned layout;
   ozone_home_t *h = &ozone->home;
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   ozone->depth = 1;
   /* No classic Playlists row or Favorites tab. */
   ozone->horizontal_list.size = 1;
   ozone_home_build(ozone, &rows, config_get_ptr());
   CHECK(h->shortcuts && h->dock[0].id == OZ_HOME_LIBRARY,
         "Home offers installed playlists independently of the classic row");
   h->lower = true;
   ozone_home_enter_grid(h);
   CHECK(!h->browser.lists, "Playlists opens All Games");
   h->lower = h->grid = false;
   ozone_home_enter_grid(h);
   CHECK(!h->browser.lists, "Show More opens All Games");
   {
      struct menu_row row = {0};
      bool kiosk = config_get_ptr()->bools.kiosk_mode_enable;
      row.path = (char*)"Test.lpl";
      ozone->horizontal_list.list = &row;
      h->active = h->browser.lists = true;
      h->tiles[0].id = OZ_HOME_COLLECTION;
      h->tiles[0].index = ozone->system_tab_end + 1;
      config_get_ptr()->bools.kiosk_mode_enable = false;
      ozone_home_input(ozone, MENU_ACTION_SCAN, config_get_ptr());
      CHECK(h->context.count == 6, "Y opens playlist actions");
      if (h->context.count == 6)
      {
         h->context.selection = 4;
         ozone_home_context_input(ozone, MENU_ACTION_OK);
         CHECK(h->context.count == 2 && !h->context.selection
               && h->context.items[0] == OZ_GAME_BACK,
               "delete requires confirmation and defaults to Back");
         ozone_home_context_input(ozone, MENU_ACTION_OK);
         CHECK(!h->context.count && h->browser.lists, "Back keeps the playlist");
      }
      ozone_home_clear(h);
      CHECK(h->browser.lists, "returning from management keeps the Playlists tab");
      config_get_ptr()->bools.kiosk_mode_enable = true;
      CHECK(ozone_home_context_open(ozone, 0, config_get_ptr())
            && h->context.count == 2, "kiosk allows only Open and Back");
      ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
      config_get_ptr()->bools.kiosk_mode_enable = kiosk;
      ozone->horizontal_list.list = NULL;
      h->browser.lists = false;
   }
   ozone->horizontal_list.size = 0;
   h->active = h->grid = true;
   h->tiles[0].id = h->tiles[1].id = OZ_HOME_RECENT;
   layout = config_get_ptr()->uints.menu_ozone_main_menu_layout;
   config_get_ptr()->uints.menu_ozone_main_menu_layout = 0;
   h->columns = h->count = h->page_size = 2;
   h->pitch = h->size = 100;
   h->browser.bottom = 100;
   menu->input_state.pointer.type = MENU_POINTER_MOUSE;
   menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(150, 40);
   menu->input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_CANCEL;
   ozone_home_input(ozone, MENU_ACTION_CANCEL, config_get_ptr());
   CHECK(h->active && h->grid && h->tile == 1,
         "right click targets the game under the mouse without leaving the grid");
   menu->input_state.pointer.type = type;
   menu->input_pointer_hw_state = saved;
   CHECK(h->context.count, "right click opens the game menu");
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   {
      struct menu_row_view underlying = {0};
      ozone->footer_labels.confirm[OZONE_CONFIRM_OPTIONS].str = "Options";
      ozone_footer_scan_action(ozone, &underlying);
      ozone_layout_footer(ozone, 1920, 40, 35, 1.6f, 51, false, false);
      CHECK(ozone->footer_labels.scan.show
            && ozone->footer_labels.scan.action == MENU_ACTION_SCAN
            && string_is_equal(ozone->footer_labels.scan.str, "Options"),
            "All Games shows the gamepad action that opens the context menu");
      h->browser.focus = 1;
      ozone_footer_scan_action(ozone, &underlying);
      CHECK(!ozone->footer_labels.scan.show, "no game options on the toolbar");
      h->browser.focus = 0;
      ozone_test_preview = true;
      CHECK(ozone_home_playlist_pending(),
            "a parsed playlist preview cannot resolve a game outside the first batch");
      ozone_test_preview = false;
      CHECK(!ozone_home_playlist_pending(), "published rows allow game actions");
   }
   ozone_home_input(ozone, MENU_ACTION_SCAN, config_get_ptr());
   CHECK(h->context.count && h->tile == 1, "Y opens actions for the focused game");
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   rows.size = 1;
   h->press = 0;
   ozone->pointer.pos = VIDEO_POS_PACK(50, 40);
   ozone->pointer.type = MENU_POINTER_TOUCHSCREEN;
   ozone->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   ozone->pointer.press_duration = MENU_INPUT_PRESS_TIME_LONG;
   ozone_home_update(ozone, &rows, config_get_ptr(), VIDEO_SCALE_PACK(800, 600), true);
   CHECK(h->context.count && !h->tile && h->press < 0 && h->context.press < 0,
         "holding a game opens its actions without arming a menu row");
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   h->grid = false;
   h->tiles[0].id = OZ_HOME_RESUME;
   h->tile = 1;
   ozone_home_input(ozone, MENU_ACTION_SCAN, config_get_ptr());
   CHECK(h->context.count && h->context.items[0] == OZ_GAME_RUN,
         "Y opens game actions on the Home carousel");
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   h->press = 0;
   ozone_home_update(ozone, &rows, config_get_ptr(), VIDEO_SCALE_PACK(800, 600), true);
   CHECK(h->context.count && !h->tile && h->press < 0
         && ozone_home_commands[h->context.items[0]].label == MENU_ENUM_LABEL_VALUE_RESUME_CONTENT,
         "holding the running Home game offers Resume");
   ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
   h->tiles[0].id = OZ_HOME_LOAD;
   CHECK(!ozone_home_context_open(ozone, 0, config_get_ptr()),
         "Load Content is not a game");
   {
      struct menu_row row = {0};
      rows.list = &row;
      ozone->pointer.flags = 0;
      ozone->reduce_motion = true;
      ozone->tabs[1] = OZONE_SYSTEM_TAB_FAVORITES;
      ozone->system_tab_end = 1;
      ozone->dimensions.header_height = 44;
      h->press = -1;
      h->active = h->lower = true;
      h->button = 0;
      h->shortcuts = 1;
      h->dock[0].id = OZ_HOME_FAVORITES;
      ozone_home_activate(ozone, false);
      ozone_home_update(ozone, &rows, config_get_ptr(), VIDEO_SCALE_PACK(800, 600), false);
      CHECK(h->grid && !h->browser.lists && h->browser.filter
            && h->browser.choices[h->browser.filter].kind == OZ_FILTER_FAVORITES,
            "Home Favorites opens filtered All Games even with no playlists");
      h->return_count = 5;
      h->return_depth = 3;
      h->pending_tab = ozone->categories_selection_ptr;
      h->context.selection = 3;
      h->active = false;
      ozone->depth = 3;
      ozone_home_update(ozone, &rows, config_get_ptr(), VIDEO_SCALE_PACK(800, 600), false);
      ozone_home_restore_game(ozone);
      CHECK(!h->active && !h->context.count && h->return_count == 5,
            "Native game details keep the Home panel suspended");
      ozone->depth = 1;
      h->pending_path = strdup("Test.rom");
      h->pending_action = MENU_ENUM_LABEL_INFORMATION;
      {
         struct menu_row_view pending_entry = {0};
         ozone_menu_entry_action(ozone, &pending_entry, 0, MENU_ACTION_CANCEL);
      }
      CHECK(!h->pending_path, "Back cancels the pending game lookup");
      CHECK(h->active && h->grid && h->browser.filter && !h->return_count
            && h->context.count == 5 && h->context.selection == 3,
            "Back restores the selected game action over Favorites");
      ozone_home_context_input(ozone, MENU_ACTION_CANCEL);
      CHECK(ozone_grid_hit(h, 160, h->browser.zoom_y) == OZ_GRID_FILTER
            && ozone_grid_hit(h, 400, h->browser.zoom_y) == OZ_GRID_ZOOM
            && ozone_grid_hit(h, 640, h->browser.zoom_y) == OZ_GRID_SORT,
            "All Games toolbar targets follow their values");
      h->pending_tab = 1; /* A game launched via a playlist tab. */
      h->return_depth = 2;
      h->page_start = 18;
      h->tile = 13;
      h->active = false;
      ozone->depth = 2;
      ozone_home_suspend(h);
      ozone_home_restore_game(ozone);
      CHECK(!h->active && h->return_depth == 2 && h->grid && h->browser.filter,
            "Quick Menu keeps the launching grid suspended");
      ozone->depth = 1;
      ozone_home_restore_game(ozone);
      CHECK(h->active && h->grid && h->browser.filter && !h->return_depth
            && !h->context.count && h->page_start == 18 && h->tile == 13,
            "Back from gameplay restores the scrolled Favorites grid directly");
      {
         runloop_state_t *runloop = runloop_state_get_ptr();
         struct menu_state *menu = menu_state_get_ptr();
         uint64_t saved_flags = menu->flags;
         bool loaded = runloop_content_loaded();
         runloop->current_core.flags |= RETRO_CORE_FLAG_GAME_LOADED;
         ozone_toggle(ozone, false);
         menu->flags &= ~MENU_ST_FLAG_ALIVE;
         ozone_home_restore_game(ozone);
         CHECK(!h->active && h->return_depth == 2, "A closing frame cannot consume Back");
         menu->flags |= MENU_ST_FLAG_PENDING_QUICK_MENU;
         ozone_toggle(ozone, true);
         menu->flags |= MENU_ST_FLAG_ALIVE;
         ozone_home_restore_game(ozone);
         menu->flags &= ~MENU_ST_FLAG_PENDING_QUICK_MENU;
         CHECK(h->return_depth == 2 && !h->active && h->grid && h->browser.filter,
               "Resuming from Favorites keeps the grid through another menu toggle");
         ozone->depth = 2;
         ozone_home_restore_game(ozone);
         CHECK(!h->active, "The suspended grid stays behind Quick Menu");
         ozone->depth = 1;
         ozone_home_restore_game(ozone);
         CHECK(h->active && h->browser.filter && h->page_start == 18 && h->tile == 13,
               "Repeated Back preserves the selected Favorites tile and page");
         menu->flags = saved_flags;
         if (!loaded)
            runloop->current_core.flags &= ~RETRO_CORE_FLAG_GAME_LOADED;
      }
      h->page_start = h->tile = 0;
      h->browser.focus = OZ_GRID_FILTER;
      ozone_grid_input(ozone, MENU_ACTION_RIGHT);
      CHECK(h->browser.focus == OZ_GRID_SORT, "Right moves from filter to sort");
      ozone->horizontal_list.size = 1;
      ozone_home_grid_layout(ozone, VIDEO_SCALE_PACK(360, 800));
      CHECK(h->browser.source_y == h->top
            && ozone_grid_hit(h, 60, h->browser.zoom_y) == OZ_GRID_FILTER
            && ozone_grid_hit(h, 300, h->browser.zoom_y) == OZ_GRID_SORT,
            "Portrait toolbar leaves the sidebar aligned with the first game");
      ozone->horizontal_list.size = 0;
      ozone_grid_back(h);
      CHECK(!h->grid && h->lower && !h->browser.filter,
            "Back returns to the Home dock and clears the Favorites filter");
      h->return_depth = 2;
      h->active = false;
      h->tile = 1;
      ozone->depth = 2;
      ozone_home_suspend(h);
      ozone_home_restore_game(ozone);
      CHECK(h->return_depth == 2 && !h->grid && !h->active,
            "The Quick Menu keeps a recent Home launch suspended");
      ozone->depth = 1;
      ozone_home_restore_game(ozone);
      CHECK(!h->return_depth && !h->active && !h->classic && !h->lower && !h->tile,
            "Back rebuilds Home with the newly running game first");
      h->classic = true;
      ozone_home_suspend(h);
      ozone_home_restore_game(ozone);
      CHECK(h->classic && !h->return_depth,
            "Classic launches have no hidden Home playlist to unwind");
   }
   config_get_ptr()->uints.menu_ozone_main_menu_layout = layout;
   ozone_home_clear(h);
   if (init)
      retroarch_config_deinit();
}

static void check_home_playlist_selection(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   memset(ozone, 0, sizeof(*ozone));
   h->columns = 4;
   b->source_count = 8;
   b->source_y = 150;
   b->source_w = 120;
   b->source_h = 30;
   b->visible_sources = 3;
   ozone_grid_input(ozone, MENU_ACTION_LEFT);
   ozone_grid_input(ozone, MENU_ACTION_DOWN);
   ozone_grid_input(ozone, MENU_ACTION_OK);
   CHECK(b->selected == 1 && b->sources && b->sources[0],
         "Left, Down and OK select the first playlist");
   ozone_grid_control(ozone, ozone_grid_hit(h, 50, 225));
   CHECK(b->selected == 2 && b->sources[0] && b->sources[1],
         "a pointer can add a second playlist");
   {
      playlist_t *view = playlist_view_new();
      struct playlist_entry entry = {0};
      unsigned *order;
      entry.path = (char*)"Halo";
      CHECK(playlist_view_append(view, &entry, "Xbox"), "append first system");
      entry.path = (char*)"Bayonetta";
      CHECK(playlist_view_append(view, &entry, "Xbox 360"), "append second system");
      entry.path = (char*)"Z";
      entry.label = (char*)"Dark Souls";
      CHECK(playlist_view_append(view, &entry, "Xbox 360"), "append labelled title");
      ozone_grid_rebuild(h, view);
      order = (unsigned*)b->order;
      CHECK(!b->sort && order && b->matches == 3 && order[0] == 1
            && order[1] == 2 && order[2] == 0, "system default merges selected titles A-Z");
      b->sort = 2;
      ozone_grid_rebuild(h, view);
      order = (unsigned*)b->order;
      CHECK(order && order[0] == 0 && order[1] == 2 && order[2] == 1,
            "explicit descending order overrides the merged default");
      b->sort = 0;
      strlcpy(b->query, "sOuLs", sizeof(b->query));
      ozone_grid_rebuild(h, view);
      CHECK(b->matches == 1 && ((unsigned*)b->order)[0] == 2,
            "search matches displayed titles and keeps the original index");
      strlcpy(b->query, "halo", sizeof(b->query));
      ozone_grid_rebuild(h, view);
      CHECK(b->matches == 1 && ((unsigned*)b->order)[0] == 0,
            "search falls back to filenames");
      strlcpy(b->query, "absent", sizeof(b->query));
      ozone_grid_rebuild(h, view);
      CHECK(b->order && !b->matches, "empty search results stay empty");
      ozone_grid_back(h);
      CHECK(!*b->query && b->dirty && b->selected == 2,
            "Back clears search and keeps selected playlists");
      ozone_grid_rebuild(h, view);
      playlist_free(view);
   }
   ozone_grid_input(ozone, MENU_ACTION_OK);
   CHECK(b->selected == 1 && b->sources[0] && !b->sources[1],
         "OK removes only the focused playlist");
   CHECK(!ozone_grid_effective_sort(b), "one playlist retains its native default");
   ozone_grid_input(ozone, MENU_ACTION_DOWN);
   ozone_source_tick(b, 100000, true);
   CHECK(b->first_source == 1 && b->cursor == 3,
         "the playlist cursor scrolls past the last visible row");
   ozone_grid_source_scroll(b, -1);
   ozone_source_tick(b, 150000, true);
   h->press_pos = VIDEO_POS_PACK(50, 225);
   b->source_drag = true;
   b->sample_time = 150000;
   ozone_source_drag(h, 210, 170000);
   ozone_source_tick(b, 170000, false);
   CHECK(b->source_offset == 15 && ozone_grid_hit(h, 50, 166) == OZ_GRID_CHOICE + 1
         && b->selected == 1, "dragging moves hit regions without selecting a system");
   ozone_source_drag(h, 225, 190000);
   ozone_source_tick(b, 190000, false);
   b->source_drag = b->scrolling = h->dragged = false;
   ozone_grid_control(ozone, ozone_grid_hit(h, 50, 151));
   CHECK(!b->selected && !b->sources, "All clears the playlist selection");
   ozone_grid_input(ozone, MENU_ACTION_RIGHT);
   CHECK(!b->focus, "Right returns to the games");

   h->active = h->grid = true;
   h->saved_tile = 2;
   h->saved_lower = true;
   b->tab_x = 200;
   b->tab_w = 160;
   b->tab_y = 48;
   ozone_grid_control(ozone, ozone_grid_hit(h, 24, 24));
   CHECK(!h->grid && h->tile == 2 && h->lower,
         "top-left Back returns to the Home shortcut");
   ozone_home_clear(h);
}

static void check_home_strip_drag(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   retro_time_t *now = &menu_state_get_ptr()->current_time_us;
   retro_time_t saved = *now;
   int x, y, pitch, start;
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   ozone->last_dims = VIDEO_SCALE_PACK(360, 800);
   ozone->depth = 1;
   ozone->pointer.type = MENU_POINTER_TOUCHSCREEN;
   h->active = true;
   h->count = 9;
   h->shortcuts = 5;
   *now = 1000000;
   ozone_home_layout(ozone, ozone->last_dims);
   pitch = h->pitch;
   x = h->left + pitch + h->size / 2;
   y = h->top + h->size / 2;
   start = ozone_home_tile_x(h, 1);
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   ozone->pointer.pos = VIDEO_POS_PACK(x - 2, y);
   *now += 16000;
   ozone_home_layout(ozone, ozone->last_dims);
   CHECK(!h->scroll && !h->dragged, "tap jitter moves Home");
   ozone->pointer.pos = VIDEO_POS_PACK(x + 40, y);
   *now += 16000;
   ozone_home_layout(ozone, ozone->last_dims);
   CHECK(!h->scroll && h->dragged, "dragging past the first tile is clamped");
   ozone->pointer.pos = VIDEO_POS_PACK(x + 30, y);
   *now += 16000;
   ozone_home_layout(ozone, ozone->last_dims);
   CHECK(ozone_home_tile_x(h, 1) == start - 10,
         "reversing at an edge does not require retracing the overshoot");
   ozone_home_release(ozone, x + 30, y, MENU_INPUT_GESTURE_SWIPE_RIGHT);
   *now += 150000;
   ozone_home_layout(ozone, ozone->last_dims);
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone->pointer.pos = VIDEO_POS_PACK(x - pitch, y);
   *now += 32000;
   ozone_home_layout(ozone, ozone->last_dims);
   CHECK(ozone_home_tile_x(h, 1) == start - pitch && h->dragged,
         "portrait tiles follow the finger before release");
   ozone->pointer.pos = VIDEO_POS_PACK(x - pitch + 20, y);
   *now += 16000;
   ozone_home_layout(ozone, ozone->last_dims);
   CHECK(ozone_home_tile_x(h, 1) == start - pitch + 20 && h->browser.velocity < 0,
         "a reversal immediately changes direction");
   *now += 300000;
   ozone_home_release(ozone, x - pitch + 20, y, MENU_INPUT_GESTURE_SWIPE_LEFT);
   CHECK(h->first == 1 && h->tile == 1 && !h->browser.tracking,
         "a paused drag snaps once without stale momentum");
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   CHECK(h->dragged, "stopping a snap must consume the tap");
   ozone_home_release(ozone, x, y, MENU_INPUT_GESTURE_TAP);
   *now += 100000;
   ozone_home_layout(ozone, ozone->last_dims);
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   *now += 40000;
   ozone_home_release(ozone, x - pitch, y, MENU_INPUT_GESTURE_SWIPE_LEFT);
   CHECK(h->first > 2 && h->first <= 4, "a quick flick has bounded momentum");
   ozone->reduce_motion = true;
   ozone_home_layout(ozone, ozone->last_dims);
   start = h->first;
   ozone_pointer_down(ozone, x - pitch, y, 0, NULL, NULL, 0);
   *now += 30000;
   ozone_home_release(ozone, x, y, MENU_INPUT_GESTURE_SWIPE_RIGHT);
   CHECK(h->first == (unsigned)start - 1, "reduced motion skips the glide");
   *now = saved;
   if (init)
      retroarch_config_deinit();
}

static void check_home_grid_scroll(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   retro_time_t *now = &menu_state_get_ptr()->current_time_us;
   retro_time_t saved = *now;
   unsigned i;
   memset(ozone, 0, sizeof(*ozone));
   *now         = 1000000;
   ozone->depth = 1;
   h->active    = h->grid = true;
   h->columns   = 10;
   h->page_size = 50;
   h->total     = 95;
   h->tile      = 49;
   h->pitch     = 40;
   h->diameter  = 12;

   b->focus = OZ_GRID_SORT;
   CHECK(ozone_wheel_scroll(ozone, 1) && ozone_wheel_scroll(ozone, 1)
         && b->scroll_rows == 2, "wheel notches are lost between frames");
   CHECK(ozone_grid_scroll(h, true) && h->page_start == 20 && h->tile == 49
         && !b->focus && !b->scroll_rows && !b->offset,
         "the wheel moves the viewport by rows");
   CHECK(!ozone_grid_scroll(h, true), "a scroll is applied twice");
   b->scroll_rows = 100;
   CHECK(ozone_grid_scroll(h, true) && h->page_start == 50 && h->tile == 44,
         "the last row ends the scroll with the selection on a game");
   b->scroll_rows = -100;
   CHECK(ozone_grid_scroll(h, true) && !h->page_start,
         "the first row ends the scroll");

   /* Smoothly: part of a row at first, all of it in the end */
   b->scroll_rows = 1;
   *now          += 16000;
   CHECK(!ozone_grid_scroll(h, false) && b->offset > 0
         && b->offset < h->pitch, "a notch jumps a whole row");
   for (i = 0; i < 60; i++)
   {
      *now += 16000;
      ozone_grid_scroll(h, false);
   }
   CHECK(h->page_start == 10 && !b->offset && b->position == b->destination,
         "a smooth scroll does not settle on its row");
   b->scroll_rows = -1;
   ozone_grid_scroll(h, true);

   h->total       = 50;
   b->scroll_rows = 1;
   CHECK(!ozone_grid_scroll(h, true) && !h->page_start && !b->scroll_rows
         && !b->offset, "a grid that fits scrolls");

   /* Let go at rest, then flicked */
   h->total = 500;
   for (i = 0; i < 2; i++)
   {
      b->position    = b->destination = b->velocity = 0.0f;
      b->drag_pixels = 0;
      b->sample_time = *now;
      b->tracking    = true;
      h->press       = 3;
      h->press_pos   = VIDEO_POS_PACK(100, 300);
      *now          += 16000;
      ozone_grid_drag(h, 100, 297, false);
      ozone_grid_drag(h, 20, 260, false);
      CHECK(!b->scrolling && !b->destination,
            "a tap or a sideways drag scrolls");
      ozone_grid_drag(h, 100, 215, false);
      ozone_grid_drag(h, 100, 215, false);
      CHECK(b->scrolling && b->destination == 85.0f,
            "a held drag scrolls by its distance");
      if (!i)
         *now += 100000;
      CHECK(ozone_home_release(ozone, 100, 215,
               MENU_INPUT_GESTURE_SWIPE_UP) == 0
            && !b->tracking && !b->scrolling, "the release keeps dragging");
      if (i)
         CHECK(b->destination > 80.0f && b->destination <= 240.0f
               && !((int)b->destination % h->pitch),
               "a flick does not glide on to a row");
      else
         CHECK(b->destination == 80.0f,
               "a drag at rest does not settle on the nearest row");
   }

   b->tracking       = true;
   h->press          = 3;
   h->grid_open_time = 1;
   ozone_home_release(ozone, 100, 300, MENU_INPUT_GESTURE_TAP);
   CHECK(!b->tracking && h->press < 0,
         "a tap while the grid opens leaves the mouse without hover");
   *now = saved;
}

static unsigned slider_cursors;

static void count_slider_cursor(gfx_display_ctx_draw_t *draw, void *data,
      unsigned dims)
{
   (void)data;
   (void)dims;
   if (VIDEO_SCALE_W(draw->dims) > 300 && VIDEO_SCALE_H(draw->dims) == 51)
      slider_cursors++;
}

/* The thumb is a slider row's focus. A row with no slider to show, its
 * value out of range or its space too narrow, keeps the cursor. */
static void check_slider_focus(ozone_handle_t *ozone)
{
   gfx_display_t *disp = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = disp->dispctx;
   gfx_display_ctx_driver_t ctx = {0};
   static uintptr_t icons[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
   static video_frame_info_t video;
   ozone_theme_t theme = ozone_theme_dark;
   math_matrix_4x4 mat = {0};
   menu_file_list_cbs_t cbs;
   struct menu_row item;
   menu_rows_t list, title;
   menu_rows_t *stack = &title, *rows = &list;
   struct menu_row heading;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *saved_list = menu_st->entries.list;
   menu_list_t lists = {0};
   ozone_node_t node;
   rarch_setting_t setting;
   int unit = footer_width_unit;
   bool init = !config_get_ptr();
   if (init)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   memset(&cbs, 0, sizeof(cbs));
   memset(&item, 0, sizeof(item));
   memset(&list, 0, sizeof(list));
   memset(&title, 0, sizeof(title));
   memset(&heading, 0, sizeof(heading));
   memset(&node, 0, sizeof(node));
   memset(&setting, 0, sizeof(setting));
   /* No such setting is listed, so its fraction is unknown */
   setting.enum_idx              = MENU_ENUM_LABEL_AUDIO_VOLUME;
   cbs.setting                   = &setting;
   cbs.enum_idx                  = MENU_ENUM_LABEL_AUDIO_VOLUME;
   item.actiondata               = &cbs;
   item.userdata                 = &node;
   list.list                     = &item;
   list.size                     = 1;
   item.path                     = "Volume";
   heading.label                 = "";
   title.list                    = &heading;
   title.size                    = 1;
   lists.menu_stack              = &stack;
   lists.selection_buf           = &rows;
   lists.menu_stack_size         = lists.selection_buf_size = 1;
   menu_st->entries.list         = &lists;
   node.attr                     = 50;
   theme.name                    = NULL;
   ozone->theme                  = &theme;
   ozone->last_scale_factor      = 1.0f;
   ozone->last_dims              = VIDEO_SCALE_PACK(640, 480);
   ozone->dimensions.entry_height = 50;
   ozone->dimensions.spacer_1px  = 1;
   ozone->fonts.entries_label.glyph_width = 10;
   ozone->animations.alpha       = 1.0f;
   ozone->animations.cursor_alpha = 1.0f;
   footer_width_unit             = 10;
   ctx.draw                      = count_slider_cursor;
   disp->dispctx                 = &ctx;
   slider_cursors                = 0;
   ozone_draw_entries(ozone, icons, disp, anim_get_ptr(), &video, NULL,
         ozone->last_dims, 0, 0, &list, 1.0f, 0.0f, false, false, &mat);
   CHECK(slider_cursors, "a slider row without its slider shows no focus");
   footer_width_unit             = unit;
   disp->dispctx                 = saved;
   menu_st->entries.list         = saved_list;
   if (init)
      retroarch_config_deinit();
   memset(ozone, 0, sizeof(*ozone));
}

#ifdef HAVE_REMOTE_RETROPAD
static void check_pad_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   unsigned *runs = (unsigned*)ctx;
   CHECK(x >= 0 && y >= 0 && x + w <= VIDEO_SCALE_W(dims)
         && y + h <= VIDEO_SCALE_H(dims), "software pad stays in frame");
   if (color == 0xff171c24)
      (*runs)++;
}

static void check_pad_column_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   CHECK(x >= 210 && x + w <= 310, "port preview stays in the reserved column");
   check_pad_rect(ctx, dims, x, y, w, h, color);
}

static void check_pad_label(void *ctx, unsigned dims, int x, int y,
      int height, const char *text, uint32_t color)
{
   (void)ctx;
   (void)color;
   CHECK(text && *text && height > 0 && x >= 0 && y >= 0
         && x < (int)VIDEO_SCALE_W(dims) && y < (int)VIDEO_SCALE_H(dims),
         "software pad shoulder labels");
}
#endif

static size_t dropdown_choice;
static unsigned dropdown_type;
static size_t dropdown_value;
static unsigned dropdown_cancelled;

static int dropdown_ok(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   CHECK(string_is_equal(label, "123") && string_is_equal(path, "choice"),
         "dropdown confirmation passes the original setting label and path");
   dropdown_type = type;
   dropdown_value = entry_idx;
   dropdown_choice = idx;
   return 0;
}

static int dropdown_cancel(const char *path, const char *label, unsigned type, size_t idx)
{
   dropdown_cancelled++;
   return 0;
}

static void check_dropdown(ozone_handle_t *ozone)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_list_t *saved = st->entries.list;
   const menu_ctx_driver_t *driver = st->driver_ctx;
   void *userdata = st->userdata;
   size_t selection = st->selection_ptr;
   menu_input_pointer_t pointer = st->input_state.pointer;
   settings_t *settings = config_get_ptr();
   menu_list_t lists = {0};
   menu_rows_t rows = {0};
   menu_rows_t *ptr = &rows;
   struct menu_row items[20] = {{0}};
   menu_file_list_cbs_t cbs = {0};
   ozone_dropdown_t *d = &ozone->dropdown;
   size_t i;
   int x, y;
   if (!settings)
      retroarch_config_init();
   memset(ozone, 0, sizeof(*ozone));
   lists.menu_stack = lists.selection_buf = &ptr;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   rows.list = items;
   rows.size = ARRAY_SIZE(items);
   cbs.action_ok = dropdown_ok;
   cbs.action_cancel = dropdown_cancel;
   for (i = 0; i < rows.size; i++)
   {
      items[i].path = "choice";
      items[i].label = "123";
      items[i].actiondata = &cbs;
   }
   st->entries.list = &lists;
   st->driver_ctx = &menu_ctx_ozone;
   st->userdata = ozone;
   st->selection_ptr = 0;
   ozone->last_dims = VIDEO_SCALE_PACK(800, 400);
   ozone->dimensions.header_height = ozone->dimensions.footer_height = 40;
   ozone->dimensions.entry_height = 32;
   d->depth = 2;
   d->anchor = 340;
   ozone_dropdown_layout(ozone, rows.size, 0);
   CHECK(d->y >= 40 && d->y + d->visible * d->row <= 360,
         "dropdown stays between the header and footer");
   x = d->x + 10;
   y = d->y + 10;
   st->input_state.pointer.type = MENU_POINTER_MOUSE;
   st->input_state.pointer.flags = 0;
   st->input_state.pointer.pos = VIDEO_POS_PACK(x, y + d->row);
   ozone_dropdown_pointer(ozone);
   CHECK(st->selection_ptr == 1, "mouse hover moves choice focus");
   ozone_menu_entry_action(ozone, NULL, 1, MENU_ACTION_DOWN);
   ozone_dropdown_pointer(ozone);
   CHECK(st->selection_ptr == 2, "stationary pointer leaves gamepad focus alone");
   CHECK(ozone_wheel_scroll(ozone, 30) && st->selection_ptr == rows.size - 1
         && d->first + d->visible == rows.size, "wheel stops at last choice");
   ozone_wheel_scroll(ozone, -30);
   CHECK(!st->selection_ptr && !d->first, "wheel returns to first choice");
   dropdown_choice = OZONE_ENTRY_NONE;
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   st->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
   st->input_state.pointer.pos = VIDEO_POS_PACK(x, y - d->row);
   ozone_dropdown_pointer(ozone);
   ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(d->first == 1 && dropdown_choice == OZONE_ENTRY_NONE,
         "touch drag scrolls without activating the release row");
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone_pointer_up(ozone, x, y + d->row, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_choice == OZONE_ENTRY_NONE, "press and release must match");
   ozone_pointer_down(ozone, x, y + d->row, 0, NULL, NULL, 0);
   ozone_pointer_up(ozone, x, y + d->row, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_choice == 2, "tap commits the displayed row after scrolling");
   st->input_state.pointer.type = MENU_POINTER_MOUSE;
   st->input_state.pointer.flags = 0;
   x = d->x + d->width - 1;
   y = d->y + d->visible * d->row - 1;
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(d->first + d->visible == rows.size && dropdown_choice == 2,
         "scrollbar press reaches the bottom without choosing an item");
   x = d->x + 10;
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_choice == rows.size - 1, "mouse click commits the last row");
   ozone_pointer_down(ozone, 5, y, 0, NULL, NULL, 0);
   ozone_pointer_up(ozone, 5, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_cancelled == 1 && dropdown_choice == rows.size - 1, "outside click only cancels");
   ozone_pointer_up(ozone, 5, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_cancelled == 1, "unpaired release cannot dismiss another popup");
   dropdown_choice = OZONE_ENTRY_NONE;
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   ozone_wheel_scroll(ozone, -3);
   ozone_wheel_scroll(ozone, 3);
   ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(dropdown_choice == OZONE_ENTRY_NONE, "wheel reversal cancels an outstanding press");
   ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
   d->depth = 0;
   ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
   CHECK(!d->captured && dropdown_choice == OZONE_ENTRY_NONE,
         "closing with a controller absorbs the remaining pointer release");

   for (i = 1; i <= 3; i++)
   {
      int width = 320 * i, height = 560 * i;
      ozone->dimensions.header_height = ozone->dimensions.footer_height = 40 * i;
      ozone->dimensions.entry_height = 32 * i;
      ozone->dimensions.entry_padding_horizontal_full = 48 * i;
      ozone->dimensions.spacer_5px = 5 * i;
      ozone->last_dims = VIDEO_SCALE_PACK(width, height);
      d->visible = 0;
      d->anchor = -100;
      ozone_dropdown_layout(ozone, 10000, 7543);
      CHECK(d->first + d->visible / 2 == 7543 && d->width >= width / 2
            && d->x >= 0 && d->x + d->width <= width
            && d->y >= ozone->dimensions.header_height, "portrait popup centres a deep choice");
      d->anchor = height;
      ozone_dropdown_layout(ozone, 10000, 9999);
      CHECK(d->first + d->visible == 10000 &&
            d->y + (int)d->visible * d->row <= height - ozone->dimensions.footer_height,
            "bottom-edge popup is inside the viewport at each scale");
   }
   {
      static const struct { unsigned display, type; } cases[] = {
         { DISPLAYLIST_DROPDOWN_LIST, MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM },
         { DISPLAYLIST_DROPDOWN_LIST_SPECIAL, MENU_SETTING_DROPDOWN_SETTING_CORE_OPTIONS_ITEM_SPECIAL },
         { DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PARAMETER, MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM },
         { DISPLAYLIST_DROPDOWN_LIST_INPUT_RETROPAD_BIND, MENU_SETTING_DROPDOWN_ITEM_INPUT_RETROPAD_BIND },
         { DISPLAYLIST_DROPDOWN_LIST_AUDIO_DEVICE, MENU_SETTING_DROPDOWN_ITEM_AUDIO_DEVICE }
      };
      menu_displaylist_info_t info = {0};
      ozone_node_t node = {0};
      info.list = &rows;
      items[0].userdata = &node;
      for (i = 0; i < ARRAY_SIZE(cases); i++)
      {
         d->depth = 0;
         st->selection_ptr = 0;
         ozone_list_push(NULL, ozone, &info, cases[i].display);
         CHECK(d->depth == rows.size, "specialised dropdown opens over the parent");
         items[1].type = cases[i].type;
         items[1].entry_idx = 42 + i;
         ozone_dropdown_layout(ozone, rows.size, 0);
         x = d->x + 10;
         y = d->y + d->row + 10;
         ozone_pointer_down(ozone, x, y, 0, NULL, NULL, 0);
         ozone_pointer_up(ozone, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK(dropdown_choice == 1 && dropdown_type == cases[i].type && dropdown_value == 42 + i,
               "specialised choice preserves its action type and original value");
      }
      free(ozone->entries_old);
   }
   st->input_state.pointer = pointer;
   st->entries.list = saved;
   st->driver_ctx = driver;
   st->userdata = userdata;
   st->selection_ptr = selection;
   memset(ozone, 0, sizeof(*ozone));
   if (!settings)
      retroarch_config_deinit();
}

static void check_home_scene_demand(void)
{
   ozone_home_t *h = (ozone_home_t*)calloc(1, sizeof(*h));
   gfx_thumbnail_t covers[4] = {0};
   unsigned i;
   CHECK(h, "Home scene demand fixture");
   if (!h)
      return;
   h->covers = covers;
   h->columns = 2;
   h->count = 4;
   h->size = h->pitch = 100;
   for (i = 0; i < h->count; i++)
   {
      h->tiles[i].id = OZ_HOME_RECENT;
      h->tiles[i].seed = i << 5;
      covers[i].status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   }
   h->active = true;
   CHECK(!ozone_home_needed_scenes(h, 200, 0), "complete covers need no scenes");
   covers[1].status = covers[2].status = GFX_THUMBNAIL_STATUS_MISSING;
   CHECK(ozone_home_needed_scenes(h, 200, 0) == 2, "skip off-screen covers");
   h->scroll = 0.5f;
   CHECK(ozone_home_needed_scenes(h, 200, 2) == 4, "only new partial tile needs art");
   h->grid = true;
   h->browser.bottom = 100;
   CHECK(ozone_home_needed_scenes(h, 200, 0) == 2, "skip grid prefetch rows");
   h->browser.offset = 10;
   CHECK(ozone_home_needed_scenes(h, 200, 0) == 6, "include partial grid rows");
   h->active = false;
   CHECK(!ozone_home_needed_scenes(h, 200, 0), "inactive Home needs no artwork");
   free(h);
}

static void check_home_scenes(void)
{
   static uint32_t still[128 * 128], pixels[128 * 128];
   unsigned scene, frame, i;
   for (scene = 0; scene < 4; scene++)
   {
      ozone_home_scene_pixels(still, scene, 0);
      for (frame = 1; frame < OZONE_HOME_SCENE_FRAMES; frame++)
      {
         unsigned stars = 0, other = 0;
         ozone_home_scene_pixels(pixels, scene, frame);
         for (i = 0; i < ARRAY_SIZE(still); i++)
         {
            if (pixels[i] == still[i])
               continue;
            if (i / 128 < 48 && (still[i] >> 24) == 205)
               stars++;
            else
               other++;
         }
         CHECK(stars && !other, "stars twinkle while the reflection and scenery stay still");
      }
      ozone_home_scene_pixels(pixels, scene, frame);
      CHECK(!memcmp(still, pixels, sizeof(still)), "landscape loop closes");
   }
   {
      uint8_t *map = (uint8_t*)pixels; /* Reuse the Retro frame buffer. */
      uint32_t *detail = (uint32_t*)malloc(256 * 256 * sizeof(*detail));
      CHECK(detail, "detailed landscape workspace");
      if (!detail)
         return;
      for (scene = 0; scene < 4; scene++)
      {
         ozone_home_detailed_map(map, scene);
         ozone_home_detailed_pixels(detail, map, 0);
         /* Keep 32 rows each of sky and shoreline. */
         memcpy(still, detail, sizeof(still) / 2);
         memcpy(still + 32 * 256, detail + 132 * 256, sizeof(still) / 2);
         for (frame = 1; frame < OZONE_HOME_SCENE_FRAMES; frame++)
         {
            ozone_home_detailed_pixels(detail, map, frame);
            CHECK(memcmp(still, detail, sizeof(still) / 2) != 0,
                  "detailed stars twinkle");
            CHECK(!memcmp(still + 32 * 256, detail + 132 * 256, sizeof(still) / 2),
                  "detailed reflections stay still");
            CHECK(detail[164 * 256] == 0xffffffu, "caption area stays clear");
         }
         /* Compare the queued masks to the ordinary upload path. */
         for (frame = 0; frame < OZONE_HOME_SCENE_FRAMES; frame++)
         {
            unsigned side;
            for (side = 256; side >= 64; side /= 2)
            {
               struct texture_image image = {0};
               uint8_t *coverage = (uint8_t*)still;
               image.width = image.height = 256;
               image.pixels = detail;
               ozone_home_detailed_pixels(detail, map, frame);
               menu_icon_reduce(&image, side);
               ozone_home_detail_coverage(coverage, map, frame, side);
               for (i = 0; i < side * side; i++)
                  if (coverage[i] != (detail[i] >> 24))
                     break;
               CHECK(i == side * side, "compact landscape matches RGBA upload");
            }
         }
      }
      free(detail);
   }
}

int main(void)
{
   static const unsigned widths[] = {320, 640, 1280, 1920};
   ozone_handle_t *ozone = (ozone_handle_t*)calloc(1, sizeof(*ozone));
   size_t i;
   if (!ozone)
      return 1;
   check_home_scene_demand();
   check_home_scenes();
   check_dropdown(ozone);
#ifdef HAVE_REMOTE_RETROPAD
   {
      struct menu_row_view entry;
      MENU_ENTRY_INITIALIZE(entry);
      entry.enum_idx = MSG_REMOTE_PAD_TEST;
      {
         struct gfx_mono_work *work = (struct gfx_mono_work*)malloc(sizeof(*work));
         CHECK(work, "controller mask scratch");
         for (i = 0; work && i < ARRAY_SIZE(menu_pad_layouts); i++)
         {
            const struct menu_pad_layout *p = &menu_pad_layouts[i];
            CHECK(gfx_mono_outline(work, menu_pad_points + p->start, p->count),
                  "controller shell rasterizes");
            CHECK((work->pixels[p->left_y * 256 + p->left_x] >> 24) == 255
                  && (work->pixels[p->right_y * 256 + p->right_x] >> 24) == 255
                  && (work->pixels[p->face_y * 256 + p->face_x + p->pitch_x] >> 24) == 255,
                  "sticks and face buttons have no baked-in holes");
            if (i == MENU_PAD_PS4 || i == MENU_PAD_PS5)
               CHECK(!(work->pixels[(p->cross_y - 10) * 256 + p->cross_x] >> 24),
                     "PlayStation direction highlight shows through the shell");
         }
         free(work);
         for (i = 0; i < ARRAY_SIZE(menu_pad_layouts); i++)
         {
            const struct menu_pad_layout *p = &menu_pad_layouts[i];
            unsigned factor;
            for (factor = 1; factor <= 6; factor++)
            {
               unsigned width = 256 * factor;
               unsigned count = width * 208 * factor;
               uint32_t *mask = (uint32_t*)calloc(count + 2, sizeof(*mask));
               CHECK(mask && menu_pad_raster(p, mask + 1, factor)
                     && !mask[0] && !mask[count + 1]
                     && mask[1 + factor * (width * p->left_y + p->left_x)] == 0xffffffffu,
                     "scaled shell fits its canvas and covers the left stick");
               if (mask && menu_pad_touch_row(i, 80))
               {
                  unsigned tile = 44 * 26 * factor * factor;
                  unsigned center = 1 + (13 * 44 * factor + 22) * factor;
                  menu_pad_touch_mask(mask + 1, factor);
                  CHECK(mask[center] && mask[center + tile]
                        && mask[center + 2 * tile] && mask[center + 3 * tile]
                        && !mask[1 + 22 * 44 * factor * factor]
                        && !mask[0] && !mask[count + 1],
                        "touchpad mask includes the panel and excludes the grips");
               }
               free(mask);
            }
         }
      }
      {
         unsigned runs = 0;
         menu_pad_software(&runs, VIDEO_SCALE_PACK(320, 240), 0, 320, 110, 210,
               check_pad_rect, check_pad_label);
         CHECK(runs, "compact software preview draws controls");
         runs = 0;
         menu_pad_software(&runs, VIDEO_SCALE_PACK(320, 240), 210, 310, 10, 230,
               check_pad_column_rect, check_pad_label);
         CHECK(runs, "port column draws controls");
      }
      menu_entry_action(&entry, 0, MENU_ACTION_OK);
      CHECK(menu_pad_testing(), "Test Controller opens locally");
      {
         unsigned runs = 0;
         menu_pad_software(&runs, VIDEO_SCALE_PACK(320, 240), 0, 320, 215, 210,
               check_pad_rect, check_pad_label);
         CHECK(runs, "full software test uses the entire frame");
      }
      menu_entry_action(&entry, 0, MENU_ACTION_DOWN);
      menu_entry_action(&entry, 0, MENU_ACTION_OK);
      CHECK(menu_pad_testing(),
            "test consumes navigation and confirm");
      menu_entry_action(&entry, 0, MENU_ACTION_CANCEL);
      CHECK(menu_pad_testing(), "a Back tap is test input");
      {
         struct menu_state *menu = menu_state_get_ptr();
         retro_time_t saved_time = menu->input_time_us;
         bool init = !config_get_ptr();
         settings_t *settings;
         unsigned swap;
         bool old_swap;
         unsigned saved_dims = video_driver_get_output_dims();
         menu_ctx_pointer_t point = {0};
         if (init) retroarch_config_init();
         settings = config_get_ptr();
         old_swap = settings->bools.input_menu_swap_ok_cancel_buttons;
         video_driver_set_output_dims(VIDEO_SCALE_PACK(640, 480));
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
         point.gesture = MENU_INPUT_GESTURE_SWIPE_DOWN;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
         CHECK(menu_pad_testing(), "swipe should not dismiss controller test");
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
         point.gesture = MENU_INPUT_GESTURE_LONG_PRESS;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
         CHECK(menu_pad_testing(), "long press should not dismiss controller test");
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
         point.gesture = MENU_INPUT_GESTURE_TAP;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
         CHECK(!menu_pad_testing(), "tap dismisses controller test");
         menu_entry_action(&entry, 0, MENU_ACTION_OK);
         for (swap = 0; swap < 2; swap++)
         {
            unsigned back = swap ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
            input_bits_t held = {{0}};
            input_bits_t pressed = {{0}};
            if (swap) menu_entry_action(&entry, 0, MENU_ACTION_OK);
            settings->bools.input_menu_swap_ok_cancel_buttons = swap != 0;
            menu->input_time_us = 100;
            BIT256_SET(held, back);
            menu_event(settings, &held, &pressed, false);
            menu->input_time_us += 500000;
            BIT256_CLEAR(held, back);
            menu_event(settings, &held, &pressed, false);
            CHECK(menu_pad_testing(), "short Back press and release keep testing");
            menu->input_time_us += 100000;
            BIT256_SET(held, back);
            menu_event(settings, &held, &pressed, false);
            menu->input_time_us += 999999;
            menu_event(settings, &held, &pressed, false);
            CHECK(menu_pad_testing(), "separate Back holds do not accumulate");
            menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
            menu->input_time_us++;
            CHECK(menu_event(settings, &held, &pressed, false) == MENU_ACTION_NOOP
                  && !menu_pad_testing(), "one second of Back ends only the test");
            CHECK(menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point)
                  && !point.retcode, "controller test consumes release after Back");
         }
         video_driver_set_output_dims(saved_dims);
         settings->bools.input_menu_swap_ok_cancel_buttons = old_swap;
         menu->input_time_us = saved_time;
         if (init) retroarch_config_deinit();
      }
      memset(ozone, 0, sizeof(*ozone));
      CHECK(string_is_equal(menu_button_default_label(RETRO_DEVICE_ID_JOYPAD_B,
                  MENU_BUTTONS_XBOX), "A")
            && string_is_equal(menu_button_default_label(RETRO_DEVICE_ID_JOYPAD_B,
                  MENU_BUTTONS_NINTENDO), "B")
            && string_is_equal(menu_button_default_label(RETRO_DEVICE_ID_JOYPAD_B,
                  MENU_BUTTONS_PLAYSTATION), "Cross"), "south button follows controller");
   }
#endif
   check_settings_links();
   check_settings_groups();
   check_settings_spans(ozone);
   check_compact_reset(ozone);
   for (i = 0; i < ARRAY_SIZE(widths); i++)
   {
      check_footer(ozone, widths[i], 1.0f, false);
      check_footer(ozone, widths[i], 1.0f, true);
      check_footer(ozone, widths[i], 0.75f, false);
      check_footer(ozone, widths[i], 0.75f, true);
   }
   check_browser_values();
   check_media_tiles();
   check_browser_preview();
   check_zoom_bars();
   check_settings_search_right(ozone);
   check_sidebar_artwork(ozone);
   check_footer_font_refresh(ozone);
   check_columns(ozone);
   check_motion(ozone);
   check_confirmation(ozone);
   check_playlist_confirm();
   check_cover_sublabel();
   check_current_cover();
   check_cover_wrap(ozone);
   check_metadata_clip(ozone);
   check_more(ozone);
   check_more_hover(ozone);
   check_more_ticker(ozone);
   check_sidebar_ticker(ozone);
   check_sidebar_label_collision();
   check_header_ticker(ozone);
   check_icon_masks();
   check_reduced_masks();
   check_unicode_headers(ozone);
   check_playlist_header_icon(ozone);
   check_sidebar_name_borrow(ozone);
   check_core_icons(ozone);
   check_shared_icons(ozone);
   check_playlist_category_icons(ozone);
   check_cover_details(ozone);
   check_cover_footer(ozone);
   check_cover_ticker();
   check_primary_fit(ozone);
   check_sidebar_index(ozone);
   check_button_icons(ozone);
   check_home_return(ozone);
   check_home_dock_press(ozone);
   check_classic_edit(ozone);
   check_home_shortcuts(ozone);
   check_views_preview();
   check_video_views(ozone);
   check_split_queue(ozone);
#ifdef HAVE_HOME_PLACEMENT
   check_media_edit_pencil(ozone);
#endif
   check_home_game_context(ozone);
   check_home_playlist_selection(ozone);
   check_home_strip_drag(ozone);
   check_home_grid_scroll(ozone);
   check_slider_focus(ozone);
   free(ozone);
   if (failures)
      return 1;
   puts("ozone_navigation: all lanes passed");
   return 0;
}
