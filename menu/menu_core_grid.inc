/* Category tiles share the menu's selection, stack and search terms. */
static void core_grid_reset(void)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(core_grid.icons); i++)
      gfx_surface_free(core_grid.icons[i].surface);
   memset(&core_grid, 0, sizeof(core_grid));
}

static const char *core_grid_category(void)
{
   const menu_rows_t *stack = MENU_LIST_GET(menu_driver_state.entries.list, 0);
   if (stack && stack->size && stack->list[stack->size - 1].type == FILE_TYPE_CORE_CATEGORY)
      return stack->list[stack->size - 1].path;
   return NULL;
}

static void core_grid_layout_init(struct core_grid_layout *g, unsigned dims,
      size_t selection, size_t count)
{
   int area, target;
   size_t cols, last, row;
   size_t *first = &core_grid.first[core_grid_category() ? 1 : 0];
   g->width   = VIDEO_SCALE_W(dims);
   g->height  = VIDEO_SCALE_H(dims);
   g->bar     = MAX(12, g->height / 16);
   area       = MAX(1, g->height - 3 * g->bar);
   target     = MAX(48, area * (4 - core_grid.zoom) / 12);
   if (g->width <= 400 && core_grid.zoom <= 0)
      target = MAX(target, core_grid.zoom ? 100 : 80);
   g->columns = MAX(1, MIN(8, (g->width + target / 2) / target));
   g->rows    = MAX(1, MIN(6, (area + target / 2) / target));
   g->pitch   = MAX(1, MIN(area / g->rows, g->width / g->columns));
   g->left    = (g->width - g->columns * g->pitch) / 2;
   g->top     = 2 * g->bar + (area - g->rows * g->pitch) / 2;
   cols       = g->columns;
   row        = selection / cols;
   last       = (count - 1) / cols;
   *first = MIN(*first, row);
   if (row >= *first + g->rows)
      *first = row + 1 - g->rows;
   *first = MIN(*first, last + 1 > (size_t)g->rows
         ? last + 1 - g->rows : 0);
   g->first = *first * cols;
}

static unsigned core_grid_category_icon(const char *name)
{
   static const struct { const char *name; unsigned id; } icons[] = {
      { "Emulator", MENU_PLATFORM_F_CART },
      { "Game", MENU_PLATFORM_F_PAD },
      { "Game engine", MENU_PLATFORM_F_ENGINE },
      { "Computer", MENU_PLATFORM_F_KEYS },
      { "Media player", MENU_PLATFORM_VIDEO },
      { "Images", MENU_PLATFORM_IMAGE },
      { "Music player", MENU_PLATFORM_AUDIO },
      { "Music", MENU_PLATFORM_F_AUDIO },
      { "Karaoke player", MENU_PLATFORM_F_BARS },
      { "Streaming", MENU_PLATFORM_F_NET },
      { "Streaming client", MENU_PLATFORM_F_NET },
      { "Tech demo", MENU_PLATFORM_F_GPU },
      { "Test", MENU_PLATFORM_F_TARGET },
      { "Utility", MENU_PLATFORM_F_CPU },
      { "Virtual machine", MENU_PLATFORM_F_ROM },
      { "Launcher", MENU_PLATFORM_F_SHIP }
   };
   size_t i;
   for (i = 0; i < ARRAY_SIZE(icons); i++)
      if (string_is_equal_noncase(name, icons[i].name))
         return icons[i].id;
   return MENU_PLATFORM_F_MULTI;
}

static enum menu_action core_grid_input(struct menu_state *st,
      enum menu_action action, unsigned dims)
{
   const menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   menu_input_pointer_hw_state_t *hw = &st->input_pointer_hw_state;
   bool enabled = st->input_state.pointer.type != MENU_POINTER_DISABLED;
   bool pressed = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
   bool grid = core_grid_rows() != NULL;
   bool toggle = action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN;
   size_t index, cols;
   struct core_grid_layout g;
   if (!grid && (!rows || !rows->size || rows->list[0].type != FILE_TYPE_CORE_VIEW))
      return action;
   if (grid)
   {
      int x = VIDEO_POS_X(hw->pos);
      int y = VIDEO_POS_Y(hw->pos);
      bool hover = st->input_state.pointer.type == MENU_POINTER_MOUSE
            && hw->pos != core_grid.pointer && action == MENU_ACTION_NOOP;
      index = MIN(st->selection_ptr, rows->size - 1);
      core_grid_layout_init(&g, dims, index, rows->size);
      cols = g.columns;
      core_grid.pointer = hw->pos;
      if (pressed && !core_grid.pressed)
      {
         core_grid.press_x = x;
         core_grid.press_y = y;
         core_grid.dragged = false;
      }
      if (pressed && abs(y - core_grid.press_y) >= g.pitch / 2 + 1)
      {
         action = y < core_grid.press_y ? MENU_ACTION_DOWN : MENU_ACTION_UP;
         core_grid.press_y = y;
         core_grid.dragged = true;
      }
      if (enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_UP))
         action = MENU_ACTION_UP;
      if (enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_DOWN))
         action = MENU_ACTION_DOWN;
      if (!pressed && (hover || core_grid.pressed) && !core_grid.dragged)
      {
         bool tap = core_grid.pressed && abs(x - core_grid.press_x) < g.bar
               && abs(y - core_grid.press_y) < g.bar;
         if (tap && y < g.bar)
         {
            if (x < g.width / 8)
               action = MENU_ACTION_CANCEL;
            else if (x > g.width - g.bar)
               action = MENU_ACTION_SEARCH;
            else if (x >= g.width / 2)
               toggle = true;
         }
         else if (tap && y < 2 * g.bar && x > g.width / 4 && x < 3 * g.width / 4)
         {
            if (x < g.width * 2 / 5)
               core_grid.zoom = MIN(2, core_grid.zoom + 1);
            else if (x > g.width * 3 / 5)
               core_grid.zoom = MAX(-1, core_grid.zoom - 1);
            else
               core_grid.zoom = 2 - (15 * x - 6 * g.width + g.width / 2) / g.width;
         }
         else if (x >= g.left && x < g.left + g.columns * g.pitch
               && y >= g.top && y < g.top + g.rows * g.pitch)
         {
            size_t hit = g.first + (y - g.top) / g.pitch * cols + (x - g.left) / g.pitch;
            if (hit < rows->size)
            {
               index = hit;
               if (tap)
                  action = MENU_ACTION_OK;
            }
         }
      }
      core_grid.pressed = pressed;
      if (!pressed)
         core_grid.dragged = false;
      if (enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
      {
         if (!menu_pointer_cancel_held && !st->input_state.cancel_inhibit)
            action = MENU_ACTION_CANCEL;
         menu_pointer_cancel_held = true;
      }
      else
      {
         menu_pointer_cancel_held = false;
         st->input_state.cancel_inhibit = false;
      }
      switch (action)
      {
         case MENU_ACTION_LEFT:
            if (index)
               index--;
            break;
         case MENU_ACTION_RIGHT:
            if (index + 1 < rows->size)
               index++;
            break;
         case MENU_ACTION_UP:
            if (index >= cols)
               index -= cols;
            break;
         case MENU_ACTION_DOWN:
            index = MIN(index + cols, rows->size - 1);
            break;
         case MENU_ACTION_START:
            core_grid.zoom = core_grid.zoom == -1 ? 2 : core_grid.zoom - 1;
            break;
         default:
            st->selection_ptr = index;
            if (!toggle)
            {
               core_grid.closing = action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL;
               return action;
            }
            break;
      }
      st->selection_ptr = index;
      action = MENU_ACTION_NOOP;
   }
   if (toggle && (!grid || !core_grid_category()))
   {
      settings_t *settings = config_get_ptr();
      configuration_set_bool(settings, settings->bools.core_updater_categories, !grid);
      st->selection_ptr = 0;
      st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      core_grid.closing = true;
      return MENU_ACTION_NOOP;
   }
   return action;
}

/* Generate one missing icon per frame. Software drivers retain only
 * a 32 x 32 mask. GPU surfaces live until menu context destruction. */
static void core_grid_icon_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      struct core_grid_icon *icon, unsigned platform, int x, int y, int side,
      uint32_t ink, bool software, bool *generated)
{
   unsigned i, j;
   if (icon->platform != platform)
   {
      struct texture_image image = {0};
      if (*generated)
         return;
      image.width = image.height = MENU_ART_SIZE;
      image.pixels = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE * sizeof(uint32_t));
      if (!image.pixels)
         return;
      *generated = true;
      menu_system_icon_render(image.pixels, platform, MENU_ART_MONO);
      if (software)
      {
         for (j = 0; j < 32; j++)
         {
            icon->mask[j] = 0;
            for (i = 0; i < 32; i++)
               if (image.pixels[((j * 2 + 1) * MENU_ART_SIZE / 64) * MENU_ART_SIZE
                        + (i * 2 + 1) * MENU_ART_SIZE / 64] >> 31)
                  icon->mask[j] |= 1u << i;
         }
      }
      else
      {
         gfx_surface_free(icon->surface);
         icon->surface = NULL;
         image.supports_rgba = gfx_surface_wants_rgba();
         if (gfx_surface_still(&icon->surface, gfx_display_texture_filter()))
            menu_icon_submit(icon->surface, &image, ARRAY_SIZE(core_grid.icons));
      }
      free(image.pixels);
      icon->platform = platform;
   }
   if (software)
   {
      for (j = 0; j < 32; j++)
         for (i = 0; i < 32; i++)
            if (icon->mask[j] & (1u << i))
            {
               unsigned start = i;
               while (i + 1 < 32 && (icon->mask[j] & (1u << (i + 1))))
                  i++;
               rect(ctx, dims, x + start * side / 32, y + j * side / 32,
                     (i + 1) * side / 32 - start * side / 32,
                     (j + 1) * side / 32 - j * side / 32, ink);
            }
   }
   else if (GFX_SURFACE_HANDLE(icon->surface))
   {
      struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
      float color[16];
      menu_grid_rgba(color, ink);
      gfx_display_draw_quad(gpu->disp, gpu->userdata, dims, x, y,
            VIDEO_SCALE_PACK(side, side), dims, color, &icon->surface->handle);
   }
}

static int core_grid_luma(uint32_t color)
{
   return (77 * ((color >> 16) & 255) + 150 * ((color >> 8) & 255)
         + 29 * (color & 255)) >> 8;
}

static bool core_grid_draw(void *ctx, unsigned dims, enum menu_grid_style style,
      menu_grid_rect_t rect, menu_grid_label_t label, const menu_grid_palette_t *palette)
{
   const menu_rows_t *rows = core_grid_rows();
   const char *category = rows ? core_grid_category() : NULL;
   uint32_t background, text_color, ink, tile;
   int luma;
   unsigned shift;
   struct core_grid_layout g;
   size_t selection, i;
   int bar, gap, side;
   bool generated = false;
   bool software = style >= MENU_GRID_PIX16;
   if (!rows || VIDEO_SCALE_W(dims) < 160 || VIDEO_SCALE_H(dims) < 100)
      return false;
   background = palette->background | 0xff000000u;
   text_color = palette->text | 0xff000000u;
   ink        = palette->accent | 0xff000000u;
   luma       = core_grid_luma(background);
   /* Custom themes and XMB gradients can put similar colours together. */
   if (abs(core_grid_luma(text_color) - luma) < 100)
      text_color = luma < 128 ? 0xffffffffu : 0xff000000u;
   if (abs(core_grid_luma(ink) - luma) < 80)
      ink = text_color;
   tile = 0xff000000u;
   for (shift = 0; shift < 24; shift += 8)
      tile |= ((7 * ((background >> shift) & 255)
               + ((ink >> shift) & 255)) / 8) << shift;

   selection = MIN(menu_driver_state.selection_ptr, rows->size - 1);
   core_grid_layout_init(&g, dims, selection, rows->size);
   bar = g.bar;
   gap = MAX(1, g.pitch / 40);
   side = g.pitch - 2 * gap;
   rect(ctx, dims, 0, 0, g.width, g.height, background);
   rect(ctx, dims, 0, 0, g.width / 8, bar, tile);
   label(ctx, dims, g.width / 16, bar / 2, bar,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), text_color);
   label(ctx, dims, g.width - bar / 2, bar / 2, bar, "/", text_color);
   if (category)
      label(ctx, dims, g.width / 2, bar / 2, bar, category, ink);
   else
   {
      if (g.width >= 360)
      {
         label(ctx, dims, g.width / 7, bar / 2, bar, "L", text_color);
         label(ctx, dims, 9 * g.width / 10, bar / 2, bar, "R", text_color);
      }
      label(ctx, dims, g.width / 4, bar / 2, bar,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_CATEGORIES), ink);
      label(ctx, dims, 3 * g.width / 4, bar / 2, bar,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_DOWNLOAD_ALL), text_color);
      rect(ctx, dims, g.width / 8, bar - 2, g.width / 4, 2, ink);
   }
   label(ctx, dims, g.width / 3, bar + bar / 2, bar, "-", text_color);
   label(ctx, dims, 2 * g.width / 3, bar + bar / 2, bar, "+", text_color);
   rect(ctx, dims, g.width * 2 / 5, bar + bar / 2, g.width / 5, 1, text_color);
   rect(ctx, dims, g.width * 2 / 5 + (2 - core_grid.zoom) * g.width / 15 - bar / 8,
         bar + bar / 2 - bar / 8, bar / 4, bar / 4, ink);

   for (i = 0; i < (size_t)(g.columns * g.rows) && g.first + i < rows->size; i++)
   {
      size_t index = g.first + i;
      const char *name = rows->list[index].path;
      const char *short_name = rows->list[index].alt ? rows->list[index].alt : name;
      unsigned id = category ? menu_system_platform(name) : core_grid_category_icon(name);
      int x = g.left + (i % g.columns) * g.pitch + gap;
      int y = g.top + (i / g.columns) * g.pitch + gap;
      int h = MAX(12, side / 10);
      int icon = side * 3 / 5;
      char text[96];
      if (!id)
         id = menu_core_art_platform(name);
      if (!id)
         id = MENU_PLATFORM_F_PAD;
      if (index == selection)
         rect(ctx, dims, x - gap, y - gap, g.pitch, g.pitch, ink);
      rect(ctx, dims, x, y, side, side, tile);
      core_grid_icon_draw(ctx, dims, rect, &core_grid.icons[index % ARRAY_SIZE(core_grid.icons)],
            id, x + (side - icon) / 2, y + side / 12, icon, ink, software, &generated);
      utf8cpy(text, sizeof(text), short_name, (side - 6) / (software ? 8 : h * 2 / 3));
      label(ctx, dims, x + side / 2, y + side * 4 / 5, h, text, text_color);
   }
   label(ctx, dims, g.width / 2, g.height - bar / 2, bar,
         rows->list[selection].path, text_color);
   return true;
}
