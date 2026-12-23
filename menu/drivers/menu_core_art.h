#ifndef MENU_CORE_ART_H
#define MENU_CORE_ART_H

#include "menu_core_platform.h"

/* Nodes store only an index. Texture ownership stays with the active
 * driver through list sorting and outgoing animations. */
typedef struct
{
   gfx_surface_t *icons[MENU_PLATFORM_COUNT];
   enum menu_art_style style;
   bool pending;
} menu_core_art_t;

static void menu_core_art_free(menu_core_art_t *art)
{
   unsigned i;
   for (i = 1; i < MENU_PLATFORM_COUNT; i++)
   {
      gfx_surface_free(art->icons[i]);
      art->icons[i] = NULL;
   }
}

static bool menu_core_art_upload(gfx_surface_t **slot, unsigned id,
      enum menu_art_style style, uint32_t **scratch, size_t count)
{
   struct texture_image img = {0};
   if (!id)
      return false;
   if (!*scratch)
      *scratch = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE * sizeof(**scratch));
   if (!*scratch)
      return false;
   menu_system_icon_render(*scratch, id, style);
   img.width = img.height = MENU_ART_SIZE;
   img.pixels = *scratch;
   img.supports_rgba = gfx_surface_wants_rgba();
   return menu_icon_submit(gfx_surface_still(slot, gfx_display_texture_filter()),
         &img, count);
}

static void menu_core_art_bind(menu_core_art_t *art, const menu_rows_t *list,
      void (*set_platform)(void*, unsigned), enum menu_art_style style)
{
   size_t i;
   uint32_t *scratch = NULL;
   art->pending = false;
   if (art->style != style)
      menu_core_art_free(art);
   art->style = style;
   if (!list)
      return;
   for (i = 0; i < list->size; i++)
   {
      const struct menu_row *row = &list->list[i];
      unsigned id;
      if (!row->userdata || !menu_core_art_row(row->type))
         continue;
      id = menu_core_art_platform(row->alt);
      set_platform(row->userdata, id);
      if (id && !GFX_SURFACE_HANDLE(art->icons[id]))
         menu_core_art_upload(&art->icons[id], id, style, &scratch, list->size);
   }
   free(scratch);
}

#endif
