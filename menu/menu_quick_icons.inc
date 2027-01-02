/* Draw the whole set on one 64-unit design grid. Each sample records
 * coverage until all cutouts and overlapping strokes have been combined. */
#define QM_BOX(x,y,w,h,r,e) ozone_icon_box(p,x,y,w,h,r,r,e)
#define QM_DISC(x,y,r,e) QM_BOX(x,y,r,r,r,e)
#define QM_LINE(x,y,u,v,r) ozone_icon_stroke(p,x,y,u,v,r)
#define QM_POLY(v) ozone_icon_polygon(p,v,ARRAY_SIZE(v),false)

static void menu_quick_coverage(uint32_t *p, unsigned glyph)
{
   static const ozone_point_t play[] = {{16,7},{57,32},{16,57}};
   static const ozone_point_t down[] = {{13,28},{51,28},{32,46}};
   static const ozone_point_t arrow[] = {{6,8},{6,28},{26,28}};
   static const ozone_point_t heart[] = {
      {32,56}, {25,50},{6,36},{6,22}, {6,8},{23,3},{32,16},
      {41,3},{58,8},{58,22}, {58,36},{39,50},{32,56}
   };
   static const ozone_point_t pad[] = {
      {32,15}, {23,15},{10,7},{6,31}, {0,55},{10,57},{21,45},
      {24,42},{40,42},{43,45}, {54,57},{64,55},{58,31},
      {54,7},{41,15},{32,15}
   };
   static const ozone_point_t back_left[] = {{4,32},{29,12},{29,52}};
   static const ozone_point_t back_right[] = {{31,32},{56,12},{56,52}};
   int i;
   memset(p,0,MENU_ART_SIZE*MENU_ART_SIZE*sizeof(*p));
   switch (glyph)
   {
      case QUICK_ICON_PLAY:
         QM_POLY(play);
         break;
      case QUICK_ICON_STOP:
         QM_BOX(32,32,20,20,5,false);
         break;
      case QUICK_ICON_SAVE:
         QM_BOX(32,32,23,23,5,false);
         QM_BOX(32,17,12,8,2,true);
         QM_BOX(38,17,2.5,5,1,false);
         QM_BOX(32,43,15,11,2,true);
         QM_BOX(32,41,9,2,2,false);
         break;
      case QUICK_ICON_LOAD:
         QM_BOX(32,45,24,10,5,false);
         QM_BOX(32,40,18,9,1,true);
         QM_BOX(32,20,5,13,2,false);
         QM_POLY(down);
         break;
      case QUICK_ICON_RESET:
         QM_DISC(32,32,24,false);
         QM_DISC(32,32,17,true);
         QM_BOX(10,32,10,3,0,true);
         QM_POLY(arrow);
         break;
      case QUICK_ICON_OPTIONS:
         for (i = 0; i < 3; i++)
         {
            int x = i == 1 ? 43 : 21;
            QM_BOX(32,15+17*i,24,2.5,2.5,false);
            QM_DISC(x,15+17*i,7,false);
            QM_DISC(x,15+17*i,2.5,true);
         }
         break;
      case QUICK_ICON_HEART:
         ozone_icon_contour(p,heart,4,false,false);
         break;
      case QUICK_ICON_CUP:
         QM_BOX(32,22,25,11,7,false);
         QM_BOX(32,22,20,6,3,true);
         QM_BOX(32,16,15,7,2,false);
         QM_DISC(32,25,15,false);
         QM_BOX(32,45,4,8,1,false);
         QM_BOX(32,53,14,3,3,false);
         break;
      case QUICK_ICON_DISC:
         QM_DISC(32,32,25,false);
         QM_DISC(32,32,11,true);
         QM_DISC(32,32,7,false);
         QM_DISC(32,32,3,true);
         break;
      case QUICK_ICON_PAD:
         ozone_icon_contour(p,pad,5,false,false);
         QM_BOX(19,29,8,2.6,1,true);
         QM_BOX(19,29,2.6,8,1,true);
         QM_DISC(41,32,3.5,true);
         QM_DISC(49,25,3.5,true);
         break;
      case QUICK_ICON_CAMERA:
         QM_BOX(32,35,26,18,5,false);
         QM_BOX(32,16,11,6,3,false);
         QM_DISC(32,35,13,true);
         QM_DISC(32,35,8,false);
         QM_DISC(51,24,2.5,true);
         break;
      case QUICK_ICON_SHADER:
         for (i=0; i<3; i++)
         {
            int y = 19+13*i;
            QM_LINE(9,y,32,y+11,3);
            QM_LINE(32,y+11,55,y,3);
         }
         QM_LINE(9,19,32,8,3);
         QM_LINE(32,8,55,19,3);
         break;
      case QUICK_ICON_CHEAT:
         QM_LINE(12,52,43,21,5);
         QM_LINE(43,8,43,18,3);
         QM_LINE(50,21,57,21,3);
         QM_LINE(23,12,23,23,2.5);
         QM_LINE(17,17.5,29,17.5,2.5);
         QM_LINE(45,37,45,49,2.5);
         QM_LINE(39,43,51,43,2.5);
         break;
      case QUICK_ICON_CLOCK:
         QM_DISC(32,32,25,false);
         QM_DISC(32,32,19,true);
         QM_LINE(32,18,32,33,3);
         QM_LINE(32,33,43,40,3);
         break;
      case QUICK_ICON_RECORD:
         QM_DISC(32,32,24,false);
         QM_DISC(32,32,19,true);
         QM_DISC(32,32,13,false);
         break;
      case QUICK_ICON_SIGNAL:
         QM_DISC(32,31,26,false);
         QM_DISC(32,31,21,true);
         QM_DISC(32,31,15,false);
         QM_DISC(32,31,10,true);
         QM_BOX(32,9,12,10,0,true);
         QM_BOX(32,52,12,10,0,true);
         QM_DISC(32,31,6,false);
         QM_LINE(32,31,32,54,3);
         break;
      case QUICK_ICON_DISPLAY:
         QM_BOX(32,28,26,19,5,false);
         QM_BOX(32,28,20,13,1,true);
         QM_BOX(32,50,4,5,0,false);
         QM_BOX(32,54,15,2.5,2.5,false);
         break;
      case QUICK_ICON_PREPEND:
         QM_LINE(43,10,43,34,3);
         QM_LINE(31,22,55,22,3);
         QM_LINE(10,20,19,20,3);
         QM_LINE(10,34,27,34,3);
         QM_LINE(10,48,50,48,3);
         break;
      case QUICK_ICON_ADD:
         QM_LINE(43,28,43,52,3);
         QM_LINE(31,40,55,40,3);
         QM_LINE(10,14,50,14,3);
         QM_LINE(10,28,27,28,3);
         QM_LINE(10,42,19,42,3);
         break;
      case QUICK_ICON_EDIT:
         QM_LINE(9,12,44,12,3);
         QM_LINE(9,26,30,26,3);
         QM_LINE(9,40,19,40,3);
         QM_LINE(31,49,49,31,5);
         QM_LINE(54,24,57,27,3);
         QM_DISC(26,54,3,false);
         break;
      case QUICK_ICON_INFO:
         QM_DISC(32,32,26,false);
         QM_DISC(32,32,20,true);
         QM_DISC(32,22,4,false);
         QM_LINE(32,32,32,44,3.5);
         break;
      case QUICK_ICON_REWIND:
         QM_POLY(back_left);
         QM_POLY(back_right);
         break;
      case QUICK_ICON_SORT:
         QM_LINE(8,15,34,15,3);
         QM_LINE(8,31,26,31,3);
         QM_LINE(8,47,18,47,3);
         QM_LINE(46,12,46,51,3);
         QM_LINE(35,40,46,51,3);
         QM_LINE(57,40,46,51,3);
         break;
      case QUICK_ICON_HDR:
         QM_DISC(32,32,16,false);
         QM_DISC(32,32,10,true);
         QM_LINE(32,5,32,10,2.5);
         QM_LINE(32,54,32,59,2.5);
         QM_LINE(5,32,10,32,2.5);
         QM_LINE(54,32,59,32,2.5);
         QM_LINE(13,13,17,17,2.5);
         QM_LINE(47,47,51,51,2.5);
         QM_LINE(13,51,17,47,2.5);
         QM_LINE(47,17,51,13,2.5);
         break;
      case QUICK_ICON_NATIVE:
         QM_BOX(32,32,26,20,5,false);
         QM_BOX(32,32,20,14,1,true);
         QM_BOX(32,32,6,6,1,false);
         break;
      case QUICK_ICON_DLSS:
         QM_LINE(11,19,32,32,2.5);
         QM_LINE(11,45,32,32,2.5);
         QM_LINE(32,32,53,19,2.5);
         QM_LINE(32,32,53,45,2.5);
         QM_DISC(11,19,6,false);
         QM_DISC(11,45,6,false);
         QM_DISC(53,19,6,false);
         QM_DISC(53,45,6,false);
         QM_DISC(32,32,9,false);
         QM_DISC(32,32,3,true);
         break;
      case QUICK_ICON_FSR:
         QM_LINE(10,30,32,11,3.5);
         QM_LINE(32,11,54,30,3.5);
         QM_LINE(10,51,32,32,3.5);
         QM_LINE(32,32,54,51,3.5);
         break;
      case QUICK_ICON_XESS:
         QM_LINE(11,11,53,53,3);
         QM_LINE(11,53,53,11,3);
         QM_LINE(37,11,53,11,3);
         QM_LINE(53,11,53,27,3);
         QM_LINE(37,53,53,53,3);
         QM_LINE(53,53,53,37,3);
         break;
      case QUICK_ICON_METALFX:
         QM_LINE(32,6,57,32,3);
         QM_LINE(57,32,32,58,3);
         QM_LINE(32,58,7,32,3);
         QM_LINE(7,32,32,6,3);
         QM_LINE(9,32,55,32,2.5);
         QM_LINE(32,8,32,56,2.5);
         break;
      case QUICK_ICON_CHECK:
         QM_LINE(10,32,25,47,5);
         QM_LINE(25,47,54,16,5);
         break;
      case QUICK_ICON_FOLDER:
         QM_BOX(19,20,13,9,4,false);
         QM_BOX(32,35,26,18,5,false);
         QM_BOX(32,35,20,12,1,true);
         break;
      case QUICK_ICON_SCALE:
         QM_LINE(11,53,53,11,3);
         QM_LINE(35,11,53,11,3);
         QM_LINE(53,11,53,29,3);
         QM_LINE(11,35,11,53,3);
         QM_LINE(11,53,29,53,3);
         break;
      case QUICK_ICON_MOVE:
         QM_LINE(15,24,32,8,4);
         QM_LINE(32,8,49,24,4);
         QM_LINE(15,40,32,56,4);
         QM_LINE(32,56,49,40,4);
         break;
      case QUICK_ICON_COMPARE:
         QM_LINE(22,17,7,32,4);
         QM_LINE(7,32,22,47,4);
         QM_LINE(42,17,57,32,4);
         QM_LINE(57,32,42,47,4);
         break;
      case QUICK_ICON_NEXT:
         QM_LINE(23,12,43,32,5);
         QM_LINE(43,32,23,52,5);
         break;
      default:
         for (i=0; i<3; i++)
         {
            QM_DISC(12,16+16*i,4,false);
            QM_LINE(24,16+16*i,53,16+16*i,3);
         }
         break;
   }
}

static void menu_quick_mask(struct texture_image *image, unsigned glyph, unsigned limit)
{
   menu_quick_coverage(image->pixels,glyph);
   image->width = image->height = ozone_icon_resolve_size(image->pixels, limit);
}

#undef QM_BOX
#undef QM_DISC
#undef QM_LINE
#undef QM_POLY

#ifdef HAVE_THREADS
struct menu_quick_masks
{
   unsigned refs;
   unsigned limit;
   unsigned groups;
   uint32_t *pixels[QUICK_ICON_COUNT];
};

/* Each worker needs one native canvas beyond its retained prefixes.
 * The next glyph starts immediately after the previous upload pixels. */
static void menu_quick_render_group(unsigned group, void *data)
{
   struct menu_quick_masks *masks = (struct menu_quick_masks*)data;
   unsigned area = masks->limit * masks->limit;
   unsigned i = group * QUICK_ICON_COUNT / masks->groups;
   unsigned end = (group + 1) * QUICK_ICON_COUNT / masks->groups;
   uint32_t *pixels = (uint32_t*)(masks + 1) + i * area
         + group * (MENU_ART_SIZE * MENU_ART_SIZE - area);
   for (; i < end; i++, pixels += area)
   {
      struct texture_image image = {0};
      image.pixels = masks->pixels[i] = pixels;
      menu_quick_mask(&image, i, masks->limit);
   }
}

/* Both submission and surface completion release on the main thread. */
static void menu_quick_masks_release(void *data)
{
   struct menu_quick_masks *masks = (struct menu_quick_masks*)data;
   if (!--masks->refs)
      free(masks);
}

static bool menu_quick_masks_queue(menu_tiles_theme_t *theme, unsigned limit)
{
   unsigned i;
   unsigned groups = image_texture_set_has_pool() ? 4 : 1;
   unsigned pixels = groups * MENU_ART_SIZE * MENU_ART_SIZE
         + (QUICK_ICON_COUNT - groups) * limit * limit;
   enum texture_filter_type filter = gfx_display_texture_filter();
   struct menu_quick_masks *masks = (struct menu_quick_masks*)malloc(
         sizeof(*masks) + pixels * sizeof(uint32_t));
   if (!masks)
      return false;
   masks->refs = 1;
   masks->groups = groups;
   masks->limit = limit;
   image_texture_set_run_pooled(groups, menu_quick_render_group, masks);
   for (i = 0; i < QUICK_ICON_COUNT; i++)
   {
      struct texture_image image = {0};
      gfx_surface_t *surface = gfx_surface_still(&theme->quick[i], filter);
      if (!surface || surface->inflight)
         continue;
      image.width = image.height = limit;
      image.pixels = masks->pixels[i];
      if (!surface->handle)
      {
         surface->menu_mask = 1;
         masks->refs++;
         if (gfx_surface_submit_image_borrowed(surface, &image,
                  masks, menu_quick_masks_release))
            continue;
         masks->refs--;
      }
      menu_icon_submit_limit(surface, &image, limit);
   }
   menu_quick_masks_release(masks);
   return true;
}
#endif

static void menu_quick_icons_build(menu_tiles_theme_t *theme,
      const bool *wanted, unsigned count)
{
   unsigned i;
   unsigned limit = MIN(128, menu_icon_limit(QUICK_ICON_COUNT));
   unsigned area = MENU_ART_SIZE*MENU_ART_SIZE;
   uint32_t *scratch = NULL;
   menu_icon_batch_t *batch;
#ifdef HAVE_THREADS
   /* Packing requires a resolve that produces exactly the requested side.
    * Draws read the handle from the surface, so it may arrive later. */
   if (!wanted && (limit == 64 || limit == 128) && video_driver_thread_wrapper_active()
         && menu_quick_masks_queue(theme, limit))
      return;
#endif
   /* These immutable white sprites use the batch canvas directly.
    * Only the unbatched path needs its own raster buffer. */
   batch = menu_icon_batch_begin_sized(area, true, true, count);
   if (!batch && !(scratch = (uint32_t*)malloc(area * sizeof(*scratch))))
      return;
   for (i = 0; i < QUICK_ICON_COUNT; i++)
   {
      struct texture_image image = {0};
      gfx_surface_t *surface;
      if (wanted && !wanted[i])
         continue;
      surface = gfx_surface_still(&theme->quick[i], gfx_display_texture_filter());
      if (!surface || surface->handle || surface->inflight)
         continue;
      if (menu_icon_batch_mask(batch,surface,menu_quick_mask,i,limit,false))
         continue;
      image.pixels = menu_icon_batch_pixels(batch,scratch);
      menu_quick_mask(&image,i,limit);
      menu_icon_batch_submit(batch,surface,&image,limit);
   }
   menu_icon_batch_end(batch);
   free(scratch);
}

void menu_quick_icons_init(menu_tiles_theme_t *theme)
{
   menu_quick_icons_build(theme, NULL, QUICK_ICON_COUNT);
}

#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
#ifdef HAVE_THREADS
static const unsigned quick_cells[][4] = {
   { QUICK_ICON_STOP, QUICK_ICON_SAVE, QUICK_ICON_RESET, QUICK_ICON_OPTIONS },
   { QUICK_ICON_CAMERA, QUICK_ICON_SIGNAL, QUICK_ICON_RECORD, QUICK_ICON_HEART },
   { QUICK_ICON_CLOCK, QUICK_ICON_REWIND, QUICK_ICON_CHEAT, QUICK_ICON_SHADER }
};

struct quick_atlas_build
{
   unsigned glyphs[4];
   unsigned side;
   uint32_t *pixels;
};

static void quick_render_cell(unsigned i, void *data)
{
   struct quick_atlas_build *build = (struct quick_atlas_build*)data;
   unsigned side = build->side;
   uint32_t *dst = build->pixels + (i&1)*side + (i>>1)*side*side*2;
   uint32_t *mask = build->pixels + 4*side*side + i*MENU_ART_SIZE*MENU_ART_SIZE;
   menu_quick_coverage(mask,build->glyphs[i]);
   ozone_icon_resolve_into(mask,side,dst,2*side);
}

/* Only pack a sheet when the current request needs all four icons. */
static bool quick_build_atlas(menu_tiles_theme_t *theme, bool *wanted, unsigned sheet,
      struct quick_atlas_build *build)
{
   gfx_display_ctx_driver_t *ctx = disp_get_ptr()->dispctx;
   struct texture_image image = {0};
   unsigned i;
   memcpy(build->glyphs,quick_cells[sheet],sizeof(build->glyphs));
   /* The recording icons can share the first page with pinned Edit
    * while Favorites is still offscreen. Pack only requested masks. */
   if (build->glyphs[3] == QUICK_ICON_HEART && !wanted[QUICK_ICON_HEART] &&
         wanted[QUICK_ICON_EDIT])
      build->glyphs[3] = QUICK_ICON_EDIT;
   if (!ctx || !ctx->handles_vertex_strip || !image_texture_set_has_pool() ||
         (ctx->type != GFX_VIDEO_DRIVER_VULKAN && ctx->type != GFX_VIDEO_DRIVER_OPENGL &&
          ctx->type != GFX_VIDEO_DRIVER_OPENGL_CORE &&
          ctx->type != GFX_VIDEO_DRIVER_DIRECT3D10 &&
          ctx->type != GFX_VIDEO_DRIVER_DIRECT3D11 &&
          ctx->type != GFX_VIDEO_DRIVER_DIRECT3D12))
      return false;
   for (i = 0; i < ARRAY_SIZE(quick_cells[0]); i++)
      if (!wanted[build->glyphs[i]] || theme->quick[build->glyphs[i]])
         return false;
   if (!build->pixels)
   {
      build->side = MIN(128,menu_icon_limit(QUICK_ICON_COUNT));
      if (build->side != 64 && build->side != 128)
         return false;
      build->pixels = (uint32_t*)malloc(4*(build->side*build->side+
               MENU_ART_SIZE*MENU_ART_SIZE)*sizeof(uint32_t));
      if (!build->pixels)
         return false;
   }
   if (!gfx_surface_still(&theme->quick_atlas[sheet],gfx_display_texture_filter()))
      return false;
   image_texture_set_run_pooled(ARRAY_SIZE(quick_cells[0]),quick_render_cell,build);
   image.pixels = build->pixels;
   image.width = image.height = 2*build->side;
   gfx_surface_submit_stills_now(&theme->quick_atlas[sheet],&image,1,menu_icon_load_masks);
   if (!GFX_SURFACE_HANDLE(theme->quick_atlas[sheet]))
      return false;
   for (i = 0; i < ARRAY_SIZE(quick_cells[0]); i++)
   {
      theme->quick_cell[build->glyphs[i]] = (uint8_t)(4*sheet+i+1);
      wanted[build->glyphs[i]] = false;
   }
   return true;
}
#endif

static void menu_quick_icons_visible(menu_tiles_theme_t *theme)
{
   const struct quick_page *q = &quick_main;
   const struct quick_column *columns[3];
   bool wanted[QUICK_ICON_COUNT] = {false};
   unsigned c, glyph, missing = 0;
#ifdef HAVE_THREADS
   struct quick_atlas_build build = {0};
   unsigned extra[2], added = 0;
#endif

   columns[0] = &q->root;
   columns[1] = &q->middle;
   columns[2] = &q->child;

   /* Include the rails and the entire incoming column, even while the
    * panel is still sliding open. Shared masks need only one upload. */
   wanted[QUICK_ICON_NEXT] = true;
   wanted[QUICK_ICON_CHECK] = q->slot_picker || q->shader_picker;
   wanted[QUICK_ICON_COMPARE] = q->preset_browser;
   for (c = 0; c < ARRAY_SIZE(columns); c++)
   {
      int i;
      const struct quick_column *col = columns[c];
      if ((c == 1 && q->left <= q->rail) || (c == 2 && !q->level))
         continue;
      if (col->sorting)
         wanted[QUICK_ICON_MOVE] = true;
      for (i = 0; i < col->count; i++)
      {
         const struct quick_item *item = &col->items[i];
         if (item->running)
            wanted[QUICK_ICON_CHECK] = true;
         if (item->button == MENU_SYMBOL_NONE)
            wanted[quick_glyph(item)] = true;
      }
   }
   /* Scrolling usually exposes just one new icon. Reserve a canvas
    * only for each missing mask, up to the normal batch limit. */
   for (glyph = 0; glyph < QUICK_ICON_COUNT; glyph++)
   {
      if (!wanted[glyph])
         continue;
      if (quick_cell(theme,glyph,q->row) || GFX_SURFACE_HANDLE(theme->quick[glyph]))
         wanted[glyph] = false;
      else
         missing++;
   }
#ifdef HAVE_THREADS
   /* At the scrolling boundary, prepare the next group on the first
    * animation frame after input. If scrolling overtakes us, include
    * the newly visible icon in the same batch as before. */
   if (missing < 4 && !q->level && quick_selected != quick_opened &&
         q->root.focus == (q->root.count - q->root.pinned) / 2 &&
         q->root.start + q->root.count < q->root.total &&
         image_texture_set_has_pool() && !menu_quick_backdrop())
   {
      struct menu_state *st = menu_state_get_ptr();
      const menu_rows_t *list = MENU_LIST_GET_SELECTION(st->entries.list, 0);
      size_t row = q->root.start + q->root.count - q->root.pinned;
      /* Repeated or already loaded glyphs need no canvas. Look past
       * up to two such rows without growing the four-icon budget. */
      size_t end = row + 6 - missing;
      bool jump = missing > 1;
      if (!missing && q->focus == 0.0f)
      {
         quick_icons_dirty = true;
         return;
      }
      for (; list && row < list->size && row < end && missing < 4; row++)
      {
         const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
               list->list[row].actiondata;
         if (!cbs)
            continue;
         glyph = quick_action_glyph((enum msg_hash_enums)cbs->enum_idx);
         if (quick_cell(theme,glyph,q->row))
            continue;
         /* Do not start a batch until the next row needs an icon. */
         if (!missing && GFX_SURFACE_HANDLE(theme->quick[glyph]))
            break;
         if (!wanted[glyph] && !GFX_SURFACE_HANDLE(theme->quick[glyph]))
         {
            if (jump)
               extra[added++] = glyph;
            wanted[glyph] = true;
            missing++;
         }
      }
   }
   for (c = 0; missing >= 4 && c < ARRAY_SIZE(quick_cells); c++)
   {
      if (c && q->row < 30)
         break;
      if (!theme->quick_atlas[c] && quick_build_atlas(theme,wanted,c,&build))
         missing -= 4;
   }
   /* Immediate uploads consume the pixels before the next sheet reuses
    * the same atlas and four worker canvases. */
   free(build.pixels);
   /* A multi-row jump may expose half a sheet. Only pay for the extra
    * icons if they completed it. A successful pack consumed all four. */
   if (missing && added)
   {
      missing -= added;
      while (added)
         wanted[extra[--added]] = false;
   }
#endif
   if (missing)
      menu_quick_icons_build(theme, wanted, missing);
}
#endif

void menu_quick_icons_defer(menu_tiles_theme_t *theme, menu_media_controls_t *media, bool display)
{
   /* Threaded uploads complete on a later frame. Queue them at reset
    * so the first Quick Menu draw already has the full set. */
   if (video_driver_thread_wrapper_active() || menu_quick_active())
   {
      media->pending_quick = NULL;
      menu_quick_icons_init(theme);
      return;
   }
   media->pending_quick = theme;
   quick_icons_dirty = true;
   /* Ozone and XMB also use the monitor on their Settings pages. */
   if (display)
   {
      unsigned limit = MIN(128, menu_icon_limit(QUICK_ICON_COUNT));
      struct texture_image image = {0};
      gfx_surface_t *surface = gfx_surface_still(&theme->quick[QUICK_ICON_DISPLAY],
            gfx_display_texture_filter());
      if (!surface || surface->handle || surface->inflight)
         return;
      image.pixels = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE * sizeof(uint32_t));
      if (!image.pixels)
         return;
      menu_quick_mask(&image, QUICK_ICON_DISPLAY, limit);
      menu_icon_submit_limit(surface, &image, limit);
      free(image.pixels);
   }
}

void menu_quick_icons_free(menu_tiles_theme_t *theme)
{
   unsigned i;
   video_coord_array_free(&quick_labels.raster_block.carr);
   memset(&quick_labels, 0, sizeof(quick_labels));
   for (i = 0; i < QUICK_ICON_COUNT; i++)
   {
      gfx_surface_free(theme->quick[i]);
      theme->quick[i] = NULL;
   }
   for (i = 0; i < ARRAY_SIZE(theme->quick_atlas); i++)
   {
      gfx_surface_free(theme->quick_atlas[i]);
      theme->quick_atlas[i] = NULL;
   }
   memset(theme->quick_cell,0,sizeof(theme->quick_cell));
}
