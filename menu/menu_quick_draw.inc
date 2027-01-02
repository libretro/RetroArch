static unsigned quick_action_glyph(enum msg_hash_enums id)
{
   switch (id)
   {
      case MSG_QUICK_EDIT_SORT: return QUICK_ICON_SORT;
      case MENU_ENUM_LABEL_CORE_INFORMATION: return QUICK_ICON_PAD;
      case MENU_ENUM_LABEL_CONTENT_INFO_LABEL: return QUICK_ICON_INFO;
      case MENU_ENUM_LABEL_CONTENT_INFO_PATH: return QUICK_ICON_FOLDER;
      case MENU_ENUM_LABEL_CONTENT_INFO_DATABASE: return QUICK_ICON_DISC;
      case MENU_ENUM_LABEL_CONTENT_INFO_RUNTIME: return QUICK_ICON_CLOCK;
      case MENU_ENUM_LABEL_CONTENT_INFO_LAST_PLAYED: return QUICK_ICON_REWIND;
      case MENU_ENUM_LABEL_CONTENT_INFO_PLAY_COUNT: return QUICK_ICON_PLAY;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_INFORMATION:
      case MENU_ENUM_LABEL_INFORMATION: return QUICK_ICON_INFO;
      case MENU_ENUM_LABEL_CONTENT_SHOW_REWIND:
      case MENU_ENUM_LABEL_REWIND_SETTINGS: return QUICK_ICON_REWIND;
      case MENU_ENUM_LABEL_CONTENT_SHOW_LATENCY: return QUICK_ICON_CLOCK;
      case MENU_ENUM_LABEL_CONTENT_SHOW_OVERLAYS: return QUICK_ICON_DISPLAY;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_REPLAY:
      case MENU_ENUM_LABEL_PLAY_REPLAY: return QUICK_ICON_PLAY;
      case MENU_ENUM_LABEL_RECORD_REPLAY: return QUICK_ICON_RECORD;
      case MENU_ENUM_LABEL_QUICK_MENU_STOP_STREAMING:
      case MENU_ENUM_LABEL_QUICK_MENU_STOP_RECORDING:
      case MENU_ENUM_LABEL_HALT_REPLAY: return QUICK_ICON_STOP;
      case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES: return QUICK_ICON_CHECK;
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_MANAGER: return QUICK_ICON_FOLDER;
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET: return QUICK_ICON_LOAD;
      case MSG_PROFILE_QR_SHARE: return QUICK_ICON_SIGNAL;
      case MSG_PROFILE_QR_SCAN: return QUICK_ICON_CAMERA;
      case MSG_PROFILE_QR_PASTE: return QUICK_ICON_LOAD;
      case MSG_PROFILE_QR_UNDO: return QUICK_ICON_RESET;
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CURRENT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CORE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_PARENT:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GAME: return QUICK_ICON_SAVE;
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND: return QUICK_ICON_PREPEND;
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND: return QUICK_ICON_ADD;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_HDR:
      case MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_HDR_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_HDR_PAPER_WHITE_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_MAX_NITS:
      case MENU_ENUM_LABEL_VIDEO_HDR_USE_DISPLAY_PEAK: return QUICK_ICON_HDR;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SCALING:
      case MENU_ENUM_LABEL_VIDEO_SCALING_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_SCALE_INTEGER:
      case MENU_ENUM_LABEL_VIDEO_ASPECT_RATIO_INDEX:
#ifdef HAVE_TEMPORAL_UPSCALER
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_QUALITY:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_PRESET:
      case MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_SHARPNESS:
#endif
      case MENU_ENUM_LABEL_VIDEO_SHADER_SCALE_PASS: return QUICK_ICON_SCALE;
      case MENU_ENUM_LABEL_VIDEO_SHADER_FILTER_PASS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS: return QUICK_ICON_OPTIONS;
      case MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PASS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_NUM_PASSES: return QUICK_ICON_SHADER;
      case MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS: return QUICK_ICON_EDIT;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESUME_CONTENT:
      case MENU_ENUM_LABEL_RESUME_CONTENT: return QUICK_ICON_PLAY;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CLOSE_CONTENT:
      case MENU_ENUM_LABEL_CLOSE_CONTENT: return QUICK_ICON_STOP;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVESTATE_SUBMENU:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_SAVESTATE_LIST:
      case MENU_ENUM_LABEL_SAVE_STATE: return QUICK_ICON_SAVE;
      case MENU_ENUM_LABEL_LOAD_STATE: return QUICK_ICON_LOAD;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_RESTART_CONTENT:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_UNDO_SAVE_LOAD_STATE:
      case MENU_ENUM_LABEL_RESTART_CONTENT:
      case MENU_ENUM_LABEL_UNDO_LOAD_STATE:
      case MENU_ENUM_LABEL_UNDO_SAVE_STATE: return QUICK_ICON_RESET;
      case MENU_ENUM_LABEL_REMAP_FILE_MANAGER_LIST: return QUICK_ICON_SAVE;
      case MENU_ENUM_LABEL_INPUT_TURBO_FIRE_SETTINGS: return QUICK_ICON_CLOCK;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CORE_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_CONTENT_DIR_OVERRIDES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SAVE_GAME_OVERRIDES:
      case MENU_ENUM_LABEL_CORE_OPTIONS:
      case MENU_ENUM_LABEL_QUICK_MENU_OVERRIDE_OPTIONS: return QUICK_ICON_OPTIONS;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_FAVORITES:
      case MENU_ENUM_LABEL_ADD_TO_FAVORITES: return QUICK_ICON_HEART;
      case MENU_ENUM_LABEL_ACHIEVEMENT_LIST: return QUICK_ICON_CUP;
      case MENU_ENUM_LABEL_DISK_OPTIONS: return QUICK_ICON_DISC;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CONTROLS:
      case MENU_ENUM_LABEL_INPUT_LIBRETRO_DEVICE:
      case MENU_ENUM_LABEL_INPUT_REMAP_PORT:
      case MENU_ENUM_LABEL_INPUT_REMAP_FIND:
      case MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS: return QUICK_ICON_PAD;
      case MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE: return QUICK_ICON_OPTIONS;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_TAKE_SCREENSHOT:
      case MENU_ENUM_LABEL_TAKE_SCREENSHOT: return QUICK_ICON_CAMERA;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_SHADERS:
      case MENU_ENUM_LABEL_SHADER_OPTIONS: return QUICK_ICON_SHADER;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_CHEATS:
      case MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS: return QUICK_ICON_CHEAT;
      case MENU_ENUM_LABEL_LATENCY_SETTINGS: return QUICK_ICON_CLOCK;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_RECORDING:
      case MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING: return QUICK_ICON_RECORD;
      case MENU_ENUM_LABEL_PYROWAVE_DEVICES:
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_START_STREAMING:
      case MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING: return QUICK_ICON_SIGNAL;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_GAME_SCREENS:
      case MENU_ENUM_LABEL_STATE_SLOT:
      case MENU_ENUM_LABEL_VIDEO_GAME_SCREENS_SETTINGS:
      case MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS:
      case MENU_ENUM_LABEL_VIDEO_LAYOUT_DISPLAY_SETTINGS: return QUICK_ICON_DISPLAY;
      case MENU_ENUM_LABEL_QUICK_MENU_SHOW_ADD_TO_PLAYLIST:
      case MENU_ENUM_LABEL_ADD_TO_PLAYLIST_QUICKMENU: return QUICK_ICON_ADD;
      default: return QUICK_ICON_LIST;
   }
}

static unsigned quick_glyph(const struct quick_item *item)
{
   if (item->picker_icon)
      return item->picker_icon;
   if (item->file_type == FILE_TYPE_DIRECTORY || item->file_type == FILE_TYPE_PARENT_DIRECTORY)
      return QUICK_ICON_FOLDER;
   if (item->file_type == FILE_TYPE_SHADER_PRESET)
      return item->favorite ? QUICK_ICON_HEART :
            item->recent ? QUICK_ICON_CLOCK : QUICK_ICON_SHADER;
   return quick_action_glyph(item->id);
}

static void quick_binding_pixels(void *ctx,
      void (*rect)(void *, int, int, int, int, unsigned), enum menu_button_symbol button,
      int x, int y, int size, unsigned ink)
{
   const uint8_t *rows = menu_button_pixels(button);
   int i, j;
   if (!rows)
      return;
   for (i = 0; i < 6; i++)
      for (j = 0; j < 6; j++)
         if (rows[i] & (32 >> j))
            rect(ctx,x+j*size/6,y+i*size/6,(j+1)*size/6-j*size/6,
                  (i+1)*size/6-i*size/6,ink);
}

static void quick_binding_rect(void *ctx, int x, int y, int w, int h, unsigned ink)
{
   menu_tile_rect((video_frame_info_t*)ctx,x,y,w,h,ink);
}

#ifdef HAVE_RGUI
/* Unit-grid silhouettes are emitted as horizontal runs. No icon files,
 * texture uploads or font-specific symbols are required. */
static void quick_icon(void *ctx,
      void (*rect)(void *, int, int, int, int, unsigned), unsigned shape,
      int x, int y, int size, unsigned ink)
{
   static const unsigned short shapes[][9] = {
      { 0, 0x1ff, 0, 0, 0x1ff, 0, 0, 0x1ff, 0 },
      { 2, 14, 62, 254, 510, 254, 62, 14, 2 },
      { 0, 254, 254, 254, 254, 254, 254, 254, 0 },
      { 0x1fe, 0x10a, 0x10a, 0x10a, 0x1fe, 0x102, 0x17a, 0x17a, 0xfe },
      { 16, 16, 16, 84, 56, 16, 0, 257, 511 },
      { 0, 121, 133, 259, 15, 256, 129, 126, 0 },
      { 0, 68, 511, 68, 0, 16, 511, 16, 0 },
      { 0, 238, 511, 511, 511, 254, 124, 56, 16 },
      { 56, 68, 254, 387, 325, 387, 254, 0, 0 },
      { 124, 130, 273, 297, 341, 297, 273, 130, 124 },
      { 0, 254, 257, 389, 335, 261, 387, 0, 0 },
      { 0, 56, 511, 313, 325, 325, 313, 511, 0 },
      { 16, 16, 511, 257, 511, 257, 511, 16, 16 },
      { 0, 0, 0, 0, 170, 0, 0, 0, 0 },
      { 124, 146, 273, 273, 305, 321, 257, 130, 124 },
      { 56, 254, 254, 511, 511, 511, 254, 254, 56 },
      { 0, 16, 124, 146, 341, 16, 16, 16, 16 },
      { 511, 257, 257, 257, 257, 257, 511, 16, 124 },
      { 0, 511, 0, 31, 128, 479, 128, 0, 0 },
      { 63, 0, 15, 256, 135, 192, 96, 48, 24 },
      { 124, 130, 273, 257, 273, 273, 273, 130, 124 },
      { 0, 264, 396, 462, 495, 462, 396, 264, 0 },
      { 0, 159, 128, 143, 128, 323, 128, 0, 0 },
      { 0, 256, 384, 192, 97, 51, 30, 12, 0 },
      { 0, 15, 511, 257, 257, 257, 257, 511, 0 },
      { 480, 384, 320, 32, 16, 8, 5, 3, 15 },
      { 0, 0, 128, 479, 128, 31, 0, 511, 0 },
      { 16, 56, 84, 16, 16, 16, 84, 56, 16 },
      { 0, 8, 24, 48, 96, 48, 24, 8, 0 },
      { 16, 16, 16, 16, 511, 16, 16, 16, 16 },
      { 0, 511, 257, 257, 273, 257, 257, 511, 0 },
      { 0, 387, 387, 68, 56, 68, 387, 387, 0 },
      { 16, 40, 68, 130, 273, 40, 68, 130, 257 },
      { 481, 258, 324, 40, 16, 40, 324, 258, 481 },
      { 16, 56, 84, 146, 511, 146, 84, 56, 16 },
      { 16, 130, 56, 68, 325, 68, 56, 130, 16 }
   };
   int i, j;
   if (shape >= ARRAY_SIZE(shapes))
      shape = QUICK_ICON_LIST;
   for (i = 0; i < 9; i++)
   {
      unsigned bits = shapes[shape][i];
      for (j = 0; bits; )
      {
         int first;
         while (!(bits & 1))
         {
            bits >>= 1;
            j++;
         }
         first = j;
         while (bits & 1)
         {
            bits >>= 1;
            j++;
         }
         rect(ctx, x + first*size/9, y + i*size/9,
               MAX(1,j*size/9-first*size/9), MAX(1,(i+1)*size/9-i*size/9), ink);
      }
   }
}

#endif

/* Register only the visible rail, leaving the label available for
 * opening the value picker. Native slider input validates the captured
 * row and shader type again before changing a live parameter. */
static void quick_slider_track(const struct quick_page *page,
      const struct quick_item *item, size_t index,
      int x, int y, int width, int radius, int marker, int thumb)
{
   struct menu_row_view entry;
   MENU_ENTRY_INITIALIZE(entry);
   /* Pix16 draws the overlay at UI resolution, but native slider
    * input, like normal list input, is in framebuffer coordinates. */
   if (page->pix16)
   {
      unsigned fb = disp_get_ptr()->framebuf_dims;
      int w = VIDEO_SCALE_W(page->dims), h = VIDEO_SCALE_H(page->dims);
      int fw = VIDEO_SCALE_W(fb), fh = VIDEO_SCALE_H(fb);
      if (!fw || !fh || !w || !h)
         return;
      x = x*fw/w;
      y = y*fh/h;
      width = MAX(1,width*fw/w);
      radius = MAX(1,radius*fh/h);
      marker = (int)(item->fraction*width);
      thumb = MAX(1,thumb*fw/w);
   }
   entry.type = item->file_type;
   entry.idx = index;
   entry.enum_idx = item->id;
   entry.shader_fraction = item->fraction;
   menu_input_meter_track(&entry,x-thumb/2,y,width+thumb,radius,marker,thumb);
}

/* Render thread only. A published page fixes the strings, column
 * geometry and row styles. Thumbnails can still arrive independently
 * and change the space available to an individual caption. */
struct quick_caption
{
   char text[sizeof(quick_view.root.items[0].title)];
   float scale;
   int room;
   unsigned second;
   bool fits;
};

static struct
{
   const font_data_t *font;
   const font_data_t *caption_font;
   uint32_t generation;
   const char *footer_source;
   char footer[2][MENU_LABEL_MAX_LENGTH];
   bool two_lines;
   float action_scale;
   int action_width[2];
   char parent[sizeof(quick_view.title)];
   char heading[sizeof(quick_view.title)];
   char preset[sizeof(quick_view.title)];
   char slot_name[64], slot_status[128];
   enum msg_hash_enums slot_message;
   float heading_scale;
   bool stacked;
   struct quick_caption columns[3][QUICK_ROWS];
   /* Only the active column draws values. */
   struct
   {
      char text[sizeof(quick_view.root.items[0].title)];
      int width;
   } values[QUICK_ROWS];
} quick_layout;

static void quick_fit_caption(struct quick_caption *caption,
      const struct quick_item *item, const font_data_t *font,
      int room, int u, float scale, bool shrink)
{
   char *text = caption->text;
   /* A plain, unmodified caption already fits at this size, regardless
    * of whether the new row permits shrinking or wrapping. */
   if (caption->fits && caption->room == room && caption->scale == scale &&
         !strcmp(text,item->title))
      return;
   caption->fits = false;
   caption->room = room;
   caption->scale = scale;
   caption->second = 0;
   strlcpy(text,item->title,sizeof(caption->text));
   if (shrink)
   {
      size_t len = strlen(text);
      int measured = font_driver_get_message_width((void*)font,text,len,scale);
      if (measured <= room)
      {
         caption->fits = true;
         return;
      }
      if (measured > 0)
         caption->scale = MAX(u*0.34f/font->size,scale*(room-1)/measured);
      /* Wrap within the tile, keeping the bottom of meters clear. */
      if (!item->slider && room >= 2*u &&
            font_driver_get_message_width((void*)font,text,len,caption->scale) > room)
      {
         size_t split = menu_tile_fit(font,text,len,room,caption->scale);
         while (split && text[split] != ' ')
            split--;
         if (split)
         {
            text[split] = '\0';
            caption->second = (unsigned)split+1;
            menu_tile_clip(font,text+split+1,sizeof(caption->text)-split-1,room,caption->scale);
            return;
         }
      }
   }
   menu_tile_clip(font,text,sizeof(caption->text),room,caption->scale);
}

struct quick_stamp
{
   uintptr_t texture;
   int x, y, side;
   unsigned tint;
   int cell;
};

/* The first sheet has an eighth of a tile clear on every side.
 * The others need at least 16 rendered pixels to isolate adjacent
 * masks under trilinear filtering, including after a resize. */
static unsigned quick_cell(const menu_tiles_theme_t *theme, unsigned glyph, int row)
{
   unsigned cell = theme->quick_cell[glyph];
   return cell <= 4 || row >= 30 ? cell : 0;
}

/* Leading icons occupy separate cells across at most three columns.
 * Only the active column has arrows, drawn after the leading icons. */
struct quick_masks
{
   struct quick_stamp icons[3 * QUICK_ROWS], arrows[QUICK_ROWS];
   int nicons, narrows, right;
};

/* Allow a column of repeated glyphs (such as shader presets) plus
 * the four matching rail icons. The render thread reuses the strip. */
static void quick_draw_cells(video_frame_info_t *info, struct quick_masks *masks,
      int first)
{
   gfx_display_t *disp = disp_get_ptr();
   gfx_display_ctx_draw_t draw = {0};
   struct video_coords coords = {0};
   enum { capacity = QUICK_ROWS + 4 };
   /* Keep one strip per sheet. Geometry is independent of the texture
    * handle, which may change when the video context is recreated. */
   static struct quick_strip
   {
      unsigned dims;
      struct quick_stamp stamps[capacity];
      float xy[12*capacity], uv[12*capacity], rgba[24*capacity];
   } strips[ARRAY_SIZE(((menu_tiles_theme_t*)0)->quick_atlas)];
   struct quick_strip *strip = &strips[masks->icons[first].cell / 4];
   float *xy = strip->xy, *uv = strip->uv, *rgba = strip->rgba;
   int i, n = 0;
   int w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
   if (strip->dims != info->dims)
   {
      strip->dims = info->dims;
      memset(strip->stamps, 0, sizeof(strip->stamps));
   }
   coords.vertex = xy;
   coords.tex_coord = uv;
   coords.color = rgba;
   draw.coords = &coords;
   draw.texture = masks->icons[first].texture;
   draw.dims = info->dims;
   draw.scale_factor = 1.0f;
   for (i = first; i < masks->nicons && n < capacity; i++)
   {
      struct quick_stamp *s = &masks->icons[i];
      struct quick_stamp *last = &strip->stamps[n];
      int v;
      if (s->texture != draw.texture)
         continue;
      if (last->side == s->side && last->x == s->x && last->y == s->y &&
            last->cell == s->cell && last->tint == s->tint)
      {
         n++;
         s->texture = 0;
         continue;
      }
      *last = *s;
      for (v = n ? -1 : 0; v <= 4; v++)
      {
         int k = n*6+v;
         int corner = v < 0 ? 0 : MIN(v,3);
         int right = corner & 1;
         int bottom = corner < 2;
         xy[2*k]   = (float)(s->x+right*s->side)/w;
         xy[2*k+1] = (float)(h-s->y-bottom*s->side)/h;
         uv[2*k]   = ((s->cell&1)+right)*0.5f;
         uv[2*k+1] = (((s->cell>>1)&1)+bottom)*0.5f;
         rgba[4*k]   = (s->tint>>16)/255.0f;
         rgba[4*k+1] = ((s->tint>>8)&255)/255.0f;
         rgba[4*k+2] = (s->tint&255)/255.0f;
         rgba[4*k+3] = 1.0f;
      }
      n++;
      s->texture = 0;
   }
   coords.vertices = n*6-2;
   gfx_display_draw(disp->dispctx,&draw,info->userdata,info->dims);
   disp->stats.v[GFX_DISPLAY_STAT_QUADS] += n;
   disp->stats.v[GFX_DISPLAY_STAT_BATCHES]++;
   if ((unsigned)n > disp->stats.v[GFX_DISPLAY_STAT_BATCH_MAX])
      disp->stats.v[GFX_DISPLAY_STAT_BATCH_MAX] = n;
}

static void quick_draw_masks(video_frame_info_t *info, struct quick_masks *masks)
{
   int i, j;
   /* Keep equal textures adjacent for gfx_display's quad batch. */
   for (i = 0; i < masks->nicons; i++)
   {
      uintptr_t texture = masks->icons[i].texture;
      if (!texture)
         continue;
      if (masks->icons[i].cell >= 0)
      {
         quick_draw_cells(info,masks,i);
         continue;
      }
      for (j = i; j < masks->nicons; j++)
      {
         struct quick_stamp *stamp = &masks->icons[j];
         if (stamp->texture == texture)
         {
            menu_tile_quad(info,stamp->x,stamp->y,stamp->side,stamp->side,
                  stamp->tint,1.0f,&stamp->texture);
            stamp->texture = 0;
         }
      }
   }
   for (i = 0; i < masks->narrows; i++)
   {
      struct quick_stamp *stamp = &masks->arrows[i];
      menu_tile_quad(info,stamp->x,stamp->y,stamp->side,stamp->side,
            stamp->tint,1.0f,&stamp->texture);
   }
   masks->nicons = masks->narrows = 0;
}

static const char *quick_column_draw(video_frame_info_t *info, const font_data_t *font,
      const menu_tiles_theme_t *theme, const struct quick_column *col,
      int origin, int span, bool active, struct quick_masks *masks)
{
   int u = quick_view.row, i, gap = MAX(1,u/16);
   float scale = u * 0.39f / font->size;
   bool labels = !masks;
   const char *overflow = NULL;
   if (labels && span < 2*u)
      return NULL;
   for (i = 0; i < col->count; i++)
   {
      const struct quick_item *item = &col->items[i];
      bool selected = i == col->focus;
      float grow = selected && active ? quick_view.focus : 0.0f;
      int inset = gap + (int)((1.0f-grow)*gap);
      int y = (col->pinned && i == col->count-1 ? QUICK_ROWS : i+1)*u;
      int icon = MAX(10,(int)(u*(0.56f+0.12f*grow)));
      bool choice = active && (quick_view.shader_picker || quick_view.slot_picker);
      bool reuse = quick_layout.font != NULL;
      bool metadata = !choice && item->id == MENU_ENUM_LABEL_CORE_INFO_ENTRY;
      int padding = metadata ? u/3 : u;
      bool pass = item->id == MENU_ENUM_LABEL_VIDEO_SHADER_PASS;
      bool detail = item->id == MENU_ENUM_LABEL_VIDEO_SHADER_FILTER_PASS ||
            item->id == MENU_ENUM_LABEL_VIDEO_SHADER_SCALE_PASS ||
            item->id == MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_RES_PASS;
      int left = origin, width = span;
      int end = left + width - 4*gap - (item->running ? u*2/3 : 0);
      unsigned ink = selected ? theme->selected_text : theme->text;
      struct quick_caption *caption;
      size_t slot;
      if (detail && width >= 4*u)
      {
         left += u/3;
         width -= u/3;
      }
      if (!labels)
      {
         unsigned tint = selected ? ink >> 8 : menu_tiles_mix_color(theme->accent,ink >> 8,30);
         unsigned glyph = choice ? QUICK_ICON_CHECK : quick_glyph(item);
         unsigned cell = item->button == MENU_SYMBOL_NONE ? quick_cell(theme,glyph,u) : 0;
         uintptr_t texture = cell ? GFX_SURFACE_HANDLE(theme->quick_atlas[(cell-1)/4])
               : item->button != MENU_SYMBOL_NONE
               ? menu_button_texture(item->button, (float)MIN(icon,120))
               : GFX_SURFACE_HANDLE(theme->quick[glyph]);
         int stripe = selected && active ? gap : 0;
         if (width <= u)
            inset = gap;
         /* The opaque selection stripe covers the full tile height. */
         menu_tile_quad(info,left+inset+stripe,y+inset,width-2*inset-stripe,u-2*inset,
               selected ? theme->selection : theme->header,selected ? 0.92f : 0.24f,NULL);
         if (item->running && width >= 2*u)
         {
            uintptr_t check = GFX_SURFACE_HANDLE(theme->quick[QUICK_ICON_CHECK]);
            if (check)
               menu_tile_quad(info,end+gap,y+u/5,u*3/5,u*3/5,tint,1.0f,&check);
         }
         if (pass && width >= 2*u)
            menu_tile_rect(info,left+inset,y+inset,width-2*inset,MAX(1,gap/2),theme->accent);
         if (item->slider && active && width >= 3*u)
         {
            int track = end-left-u;
            int fill = (int)(item->fraction*track);
            int bar = y+u-3*gap;
            quick_slider_track(&quick_view,item,col->start+i,left+u,bar,track,
                  MAX(2,u/7),fill,2*gap);
            if (menu_hdr_luminance(item->id))
            {
               menu_hdr_ramp(disp_get_ptr(),info->userdata,info->dims,
                     left+u,bar,track,2*gap,1.0f);
               menu_tile_rect(info,left+u+fill-gap,bar-2*gap,2*gap,4*gap,
                     item->fraction > 0.5f ? 0 : 0xffffff);
            }
            else
            {
               menu_tile_quad(info,left+u,bar,track,gap,ink>>8,0.28f,NULL);
               if (fill)
                  menu_tile_rect(info,left+u,bar,fill,gap,theme->accent);
               menu_tile_rect(info,left+u+fill-gap,bar-gap,2*gap,3*gap,ink>>8);
            }
         }
         if (selected && active)
            menu_tile_rect(info,left+inset,y+inset,gap,u-2*inset,theme->accent);
         if (selected && col->moving)
         {
            menu_tile_rect(info,left+inset,y+inset,width-2*inset,gap,theme->accent);
            menu_tile_rect(info,left+inset,y+u-inset-gap,width-2*inset,gap,theme->accent);
            menu_tile_rect(info,left+width-inset-gap,y+inset,gap,u-2*inset,theme->accent);
         }
         if (texture && !metadata && (!choice || item->checked))
         {
            struct quick_stamp *stamp = &masks->icons[masks->nicons++];
            stamp->texture = texture;
            stamp->cell = (int)cell - 1;
            stamp->x = left+(u-icon)/2;
            stamp->y = y+(u-icon)/2;
            stamp->side = icon;
            stamp->tint = tint;
            masks->right = MAX(masks->right,stamp->x + icon);
         }
         else if (item->button != MENU_SYMBOL_NONE)
            quick_binding_pixels(info,quick_binding_rect,item->button,
                  left+(u-icon)/2,y+(u-icon)/2,icon,tint);
      }
      if (width < 2*u)
         continue;
      if (active && (col->sorting || !strcmp(item->value,"...")))
      {
         unsigned shape = col->sorting ? QUICK_ICON_MOVE : QUICK_ICON_NEXT;
         int side = col->sorting ? u/2 : u/3;
         if (col->sorting)
            end = left + width - u/2;
         if (!labels && GFX_SURFACE_HANDLE(theme->quick[shape]))
         {
            struct quick_stamp *stamp = &masks->arrows[masks->narrows++];
            stamp->texture = GFX_SURFACE_HANDLE(theme->quick[shape]);
            stamp->x = end-side/2;
            stamp->y = y+(u-side)/2;
            stamp->side = side;
            stamp->tint = ink>>8;
            masks->right = MAX(masks->right,stamp->x + side);
         }
         end -= side/2;
      }
      else if (labels && *item->value && active && !choice)
      {
         char *value = quick_layout.values[i].text;
         if (!reuse)
         {
            size_t cap = sizeof(quick_layout.values[i].text);
            strlcpy(value,item->value,cap);
            menu_tile_clip(font,value,cap,pass ? width/2 : width/3,scale);
            quick_layout.values[i].width = font_driver_get_message_width(
                  (void*)font,value,strlen(value),scale);
         }
         gfx_display_draw_text(font,value,end,y+u*5/8,info->dims,
               ink,TEXT_ALIGN_RIGHT,scale,false,0.0f,false);
         end -= quick_layout.values[i].width+3*gap;
      }
      if (!labels)
         continue;
      if (active && quick_view.slot_picker && quick_view.preview_width && width >= 5*u)
      {
         int slot = (int)col->start + i - 1;
         struct quick_image *image = quick_image_for(slot);
         gfx_thumbnail_t *thumb = quick_image_ready(slot);
         if (thumb)
         {
            int side = u - 2*inset;
            gfx_thumbnail_draw_rounded(info->userdata, info->dims, thumb,
                  end-u, y+inset, VIDEO_SCALE_PACK(u,side), MAX(1,u/12));
         }
         /* Keep the date and slot label still as the image arrives. */
         if (thumb || (retro_atomic_load_acquire_int(&image->slot) == slot &&
               retro_atomic_load_acquire_int(&image->thumb.status) == GFX_THUMBNAIL_STATUS_PENDING))
            end -= u + gap;
      }
      /* Consecutive visible rows occupy distinct slots. Keep a row's
       * caption in the same slot when the viewport moves by one. */
      if (col->pinned)
         slot = i == col->count-1 ? QUICK_ROWS-1 : (col->start+i) % (QUICK_ROWS-1);
      else
         slot = (col->start+i) % QUICK_ROWS;
      caption = &quick_layout.columns[active ? 0 : col == &quick_view.root ? 1 : 2][slot];
      if (!reuse || caption->room != end-left-padding)
         quick_fit_caption(caption,item,font,end-left-padding,u,scale,
               active && (item->slider || quick_view.slot_picker || width < 9*u));
      if (caption->second)
      {
         gfx_display_draw_text(font,caption->text,left+padding,y+u*7/16,info->dims,
               ink,TEXT_ALIGN_LEFT,caption->scale,false,0.0f,false);
         gfx_display_draw_text(font,caption->text+caption->second,left+padding,y+u*13/16,
               info->dims,ink,TEXT_ALIGN_LEFT,caption->scale,false,0.0f,false);
         continue;
      }
      if (selected && item->slider && strcmp(caption->text,item->title))
         overflow = item->title;
      gfx_display_draw_text(font,caption->text,left+padding,y+u*5/8,info->dims,
            ink,TEXT_ALIGN_LEFT,caption->scale,false,0.0f,false);
   }
   if (!labels && active && col->total > (size_t)col->count)
   {
      int height, top = quick_thumb(col, u, &height);
      /* Small rows can leave a mask under the scrollbar. */
      if (masks->right > origin+span-gap)
         quick_draw_masks(info,masks);
      menu_tile_rect(info,origin+span-gap,top,gap,height,theme->scrollbar);
   }
   return overflow;
}

/* Only the video thread reads this result, immediately after drawing. */
static bool quick_dialog_drawn;

bool menu_quick_dialog_drawn(void)
{
   return quick_dialog_drawn;
}

static void quick_cursor(video_frame_info_t *info, const menu_tiles_theme_t *theme,
      int x, int y, int gap)
{
   if (info->menu_mouse_enable && (info->fullscreen || info->input_driver_grab_mouse_state)
         && (unsigned)x < VIDEO_SCALE_W(info->dims)
         && (unsigned)y < VIDEO_SCALE_H(info->dims))
   {
      menu_tile_rect(info,x-gap*2,y,gap*5,gap,theme->accent);
      menu_tile_rect(info,x,y-gap*2,gap,gap*5,theme->accent);
   }
}

static bool quick_confirm_dialog(video_frame_info_t *info, const font_data_t *font,
      const menu_tiles_theme_t *theme, struct quick_masks *masks, int u, int gap)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_dialog_buttons_t buttons;
   unsigned pos = st->input_state.pointer.pos;
   int mx = VIDEO_POS_X(pos), my = VIDEO_POS_Y(pos);
   int end = MIN(8*u,(int)VIDEO_SCALE_W(info->dims)*4/5);
   int left = u+u/3, room = end-left-u/3;
   int i, hover = -1, y = 2*u;
   float scale = u*0.46f/font->size;
   char line[MENU_LABEL_MAX_LENGTH];
   const char *text;
   enum msg_hash_enums heading;

   if (room < 2*u || st->dialog_st.button_count)
      return false;
   switch (st->dialog_st.confirm_msg)
   {
      case MSG_PRESS_AGAIN_TO_CLOSE_CONTENT:
         heading = MENU_ENUM_LABEL_VALUE_CLOSE_CONTENT;
         text = msg_hash_to_str(MENU_ENUM_SUBLABEL_CLOSE_CONTENT);
         break;
      case MSG_PRESS_AGAIN_TO_RESET:
         heading = MENU_ENUM_LABEL_VALUE_RESTART_CONTENT;
         text = msg_hash_to_str(MSG_PRESS_AGAIN_TO_RESET);
         break;
      case MSG_CONFIRM_DELETE_STATE:
         heading = MENU_ENUM_LABEL_VALUE_DELETE;
         /* Preserve the exact slot named by the delete action. */
         text = st->dialog_st.confirm_text;
         if (!text)
            return false;
         break;
      case MSG_CONFIRM_PORT_RESET:
         heading = MENU_ENUM_LABEL_VALUE_INPUT_BIND_DEFAULT_ALL;
         text = msg_hash_to_str(MSG_CONFIRM_PORT_RESET);
         break;
      default:
         return false;
   }
   menu_dialog_get_buttons(st,&buttons);
   if (!buttons.classic)
      return false;

   menu_tile_quad(info,0,0,end,VIDEO_SCALE_H(info->dims),theme->background,0.88f,NULL);
   masks->nicons = masks->narrows = masks->right = 0;
   quick_column_draw(info,font,theme,&quick_view.root,0,u,false,masks);
   quick_draw_masks(info,masks);
   gfx_display_flush_batch(disp_get_ptr());
   menu_tile_rect(info,u,u-gap,end-u,gap,theme->accent);
   strlcpy(line,msg_hash_to_str(heading),sizeof(line));
   menu_tile_clip(font,line,sizeof(line),room,scale);
   gfx_display_draw_text(font,line,left,u*2/3,info->dims,
         theme->header_text,TEXT_ALIGN_LEFT,scale,false,0.0f,false);

   scale = u*0.36f/font->size;
   while (*text && y < (QUICK_ROWS-1)*u)
   {
      size_t length = strcspn(text,"\n");
      size_t fit = menu_tile_fit(font,text,length,room,scale);
      size_t n = fit;
      while (n && n < length && text[n] != ' ')
         n--;
      if (!n)
         n = fit;
      if (!n)
         break;
      strlcpy(line,text,MIN(n+1,sizeof(line)));
      gfx_display_draw_text(font,line,left,y,info->dims,
            theme->text,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      text += n;
      while (*text == ' ' || *text == '\n')
         text++;
      y += u*3/5;
   }

   for (i = 0; i < 2; i++)
   {
      int width = (room-gap)/2;
      int x = left+i*(width+gap);
      bool selected = buttons.highlight == i;
      if (mx >= x && mx < x+width && my >= y && my < y+u)
         hover = i;
      menu_tile_quad(info,x,y,width,u,selected || hover == i ?
            theme->selection : theme->header,selected ? 0.96f : 0.55f,NULL);
      if (selected)
         menu_tile_rect(info,x,y+u-gap,width,gap,theme->accent);
      strlcpy(line,msg_hash_to_str((enum msg_hash_enums)buttons.label[i]),
            sizeof(line));
      menu_tile_clip(font,line,sizeof(line),width-2*gap,scale);
      gfx_display_draw_text(font,line,x+width/2,y+u*2/3,info->dims,
            selected ? theme->selected_text : theme->text,
            TEXT_ALIGN_CENTER,scale,false,0.0f,false);
   }
   menu_dialog_set_hover(st,hover);
   quick_cursor(info,theme,mx,my,gap);
   return true;
}

static font_data_impl_t quick_labels;

static void quick_flush_labels(unsigned dims)
{
   font_flush(dims, &quick_labels);
   font_driver_bind_block(quick_labels.font, NULL);
}

static bool quick_draw(video_frame_info_t *info, const font_data_t *font,
      const menu_tiles_theme_t *theme)
{
   struct quick_page *q = &quick_view;
   int u, x, end, gap, pass;
   bool actions, batch_labels, backdrop;
   struct quick_masks masks;
   float scale;
   const char *footer = NULL;
   static const font_data_t *compare_font;
   static uint32_t compare_generation;
   static char compare_labels[3][sizeof(q->preset)];
   static menu_tiles_theme_t palette;
   quick_dialog_drawn = false;
   if (retro_atomic_cas_int(&quick_lock, 0, 1))
   {
      if (quick_dirty)
      {
         *q = quick_pending;
         compare_font = NULL;
         quick_layout.font = NULL;
         quick_dirty = false;
      }
      else
         quick_copy_motion(q,&quick_pending);
      retro_atomic_store_release_int(&quick_lock, 0);
   }
   if (q->dims != info->dims || !font || font->size <= 0 || !disp_get_ptr()->dispctx)
      return false;
   if (!theme || !theme->text)
      theme = &menu_tiles_default_theme;
   if (q->pix16)
   {
      palette = *theme;
      palette.background = 0x191733;
      palette.header = 0x2F2751;
      palette.selection = 0x63449B;
      palette.scrollbar = palette.accent = 0xFFCE69;
      theme = &palette;
   }
   u = q->row;
   gap = MAX(1,u/16);
   x = q->left + q->slide;
   end = x+q->width;
   scale = u*0.49f/font->size;
   menu_tiles_viewport(info,true);
   if (menu_quick_backdrop() && quick_confirm_dialog(info,font,theme,&masks,u,gap))
   {
      quick_dialog_drawn = true;
      menu_tiles_viewport(info,false);
      return true;
   }
   if (q->upscale_compare || q->split_x || q->compare_loading)
   {
      uint32_t generation = font_driver_get_generation();
      /* Divider motion leaves the published page and label widths intact. */
      if (compare_font != font || compare_generation != generation)
      {
         int w = VIDEO_SCALE_W(info->dims), back = MIN(3*u,w/4), i;
         int side = (w-back)/2-2*(u/3);
         const char *names[3];
         names[0] = msg_hash_to_str(q->compare_loading ? MSG_LOADING : MSG_QUICK_SHADER_ORIGINAL);
         names[1] = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK);
         names[2] = q->upscale_compare ? q->preset : q->child.items[q->child.focus].title;
         for (i = 0; i < 3; i++)
         {
            int room = q->upscale_compare ? w/3-2*gap : (i == 1 ? back-2*gap : side);
            strlcpy(compare_labels[i],names[i],sizeof(compare_labels[i]));
            menu_tile_clip(font,compare_labels[i],sizeof(compare_labels[i]),room,scale);
         }
         compare_font = font;
         compare_generation = generation;
      }
   }
   if (q->upscale_compare)
   {
      int w = VIDEO_SCALE_W(info->dims), third = w/3, i;
      menu_tile_quad(info,0,0,w,u,theme->background,0.86f,NULL);
      menu_tile_quad(info,q->original ? 0 : 2*third,0,third,u,
            theme->selection,0.94f,NULL);
      menu_tile_rect(info,q->original ? 0 : 2*third,u-gap,third,gap,theme->accent);
      for (i = 0; i < 3; i++)
      {
         gfx_display_draw_text(font,compare_labels[i],i*third+third/2,u*2/3,info->dims,
               i == (q->original ? 0 : 2) ? theme->selected_text : theme->text,
               TEXT_ALIGN_CENTER,scale,false,0.0f,false);
      }
      menu_tiles_viewport(info,false);
      return true;
   }
   if (q->split_x || q->compare_loading)
   {
      int w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
      int line = MAX(1,u/28), center = q->split_x;
      int pad = u/3, i, back = MIN(3*u,w/4);
      uintptr_t grip = GFX_SURFACE_HANDLE(theme->quick[QUICK_ICON_COMPARE]);
      menu_tile_quad(info,0,0,w,u,theme->background,0.86f,NULL);
      if (q->split_x)
      {
         menu_tile_quad(info,center-line,u,3*line,h-u,0,0.55f,NULL);
         menu_tile_rect(info,center,u,line,h-u,theme->accent);
         menu_tile_quad(info,center-pad,h/2-pad,2*pad,2*pad,
               theme->background,0.94f,NULL);
         if (grip)
            menu_tile_quad(info,center-pad,h/2-pad,2*pad,2*pad,
                  theme->text>>8,1.0f,&grip);
      }
      menu_tile_quad(info,(w-back)/2,gap,back,u-2*gap,
            theme->selection,0.92f,NULL);
      gfx_display_draw_text(font,compare_labels[1],w/2,u*2/3,info->dims,
            theme->selected_text,TEXT_ALIGN_CENTER,scale,false,0.0f,false);
      for (i = 0; i < 2; i++)
      {
         gfx_display_draw_text(font,compare_labels[2*i],i ? w-pad : pad,u*2/3,info->dims,
               i ? theme->header_text : theme->text,
               i ? TEXT_ALIGN_RIGHT : TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      }
      menu_tiles_viewport(info,false);
      return true;
   }
   menu_tile_quad(info,0,0,end,VIDEO_SCALE_H(info->dims),theme->background,0.78f,NULL);
   actions = q->slot_preview || q->slot_saved || q->slot_overwrite ||
         q->favorite_action || q->compare_action;
   /* Batch the divider with the panel or with the footer actions.
    * Keep footer backgrounds after the text pass for blend state. */
   if (!actions)
      menu_tile_rect(info,gap,u-gap,end-2*gap,MAX(1,gap/2),theme->accent);
   if (quick_layout.caption_font != font || quick_layout.generation != font_driver_get_generation())
   {
      memset(quick_layout.columns,0,sizeof(quick_layout.columns));
      quick_layout.caption_font = font;
      quick_layout.font = NULL;
      quick_layout.generation = font_driver_get_generation();
   }
   /* Gather labels on backends that otherwise submit each row separately.
    * Slot thumbnails interleave with text and must keep their draw order. */
   batch_labels = !q->preview_width && !font->block_bound &&
         (disp_get_ptr()->dispctx->type == GFX_VIDEO_DRIVER_OPENGL ||
          disp_get_ptr()->dispctx->type == GFX_VIDEO_DRIVER_OPENGL_CORE ||
          disp_get_ptr()->dispctx->type == GFX_VIDEO_DRIVER_DIRECT3D11 ||
          disp_get_ptr()->dispctx->type == GFX_VIDEO_DRIVER_DIRECT3D12) &&
         font->renderer && font->renderer->bind_block && font->renderer->flush;
   /* Some font backends leave blending disabled. Submit the masks
    * together before any text changes the graphics state. */
   masks.nicons = masks.narrows = masks.right = 0;
   for (pass = 0; pass < 2; pass++)
   {
      struct quick_masks *pending = pass ? NULL : &masks;
      if (q->level)
         quick_column_draw(info,font,theme,&q->root,0,q->rail,false,pending);
      if (q->left > q->rail)
         quick_column_draw(info,font,theme,&q->middle,q->rail,q->left-q->rail,false,pending);
      if (q->width >= u)
         footer = quick_column_draw(info,font,theme,q->level ? &q->child : &q->root,
               x,q->width,true,pending);
      if (!pass)
      {
         quick_draw_masks(info,&masks);
         gfx_display_flush_batch(disp_get_ptr());
         if (batch_labels)
         {
            quick_labels.font = (font_data_t*)font;
            font_driver_bind_block(quick_labels.font, &quick_labels.raster_block);
         }
      }
   }
   if (q->preview_width)
   {
      bool saved = q->slot_saved || q->slot_overwrite;
      gfx_thumbnail_t *thumb = saved ? quick_image_ready(q->preview_slot) : NULL;
      if (thumb)
      {
         quick_layout.slot_message = MSG_UNKNOWN;
         gfx_thumbnail_draw_rounded(info->userdata, info->dims, thumb,
               q->preview_x, q->preview_y, VIDEO_SCALE_PACK(q->preview_width, q->preview_height),
               MAX(1,u/8));
      }
      else
      {
         int cx = q->preview_x + q->preview_width/2;
         int cy = q->preview_y + q->preview_height/2;
         float status_scale = u*0.32f/font->size;
         enum msg_hash_enums status = MENU_ENUM_LABEL_VALUE_SESSION_EMPTY;
         if (saved)
         {
            struct quick_image *image = quick_image_for(q->preview_slot);
            status = retro_atomic_load_acquire_int(&image->thumb.status) ==
                  GFX_THUMBNAIL_STATUS_PENDING ? MSG_LOADING : MSG_NO_THUMBNAIL_AVAILABLE;
         }
         menu_tile_quad(info,q->preview_x,q->preview_y,q->preview_width,q->preview_height,
               theme->header,0.55f,NULL);
         if (!quick_layout.font || quick_layout.slot_message != status)
         {
            quick_layout.slot_message = status;
            if (q->preview_slot < 0)
               strlcpy(quick_layout.slot_name,msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO),
                     sizeof(quick_layout.slot_name));
            else
               snprintf(quick_layout.slot_name,sizeof(quick_layout.slot_name),"#%d",q->preview_slot);
            menu_tile_clip(font,quick_layout.slot_name,sizeof(quick_layout.slot_name),
                  q->preview_width-2*gap,scale);
            strlcpy(quick_layout.slot_status,msg_hash_to_str(status),sizeof(quick_layout.slot_status));
            menu_tile_clip(font,quick_layout.slot_status,sizeof(quick_layout.slot_status),
                  q->preview_width-2*gap,status_scale);
         }
         gfx_display_draw_text(font,quick_layout.slot_name,cx,cy-gap,info->dims,
               theme->header_text,TEXT_ALIGN_CENTER,scale,false,0.0f,false);
         gfx_display_draw_text(font,quick_layout.slot_status,cx,cy+u/2,info->dims,
               theme->hint,TEXT_ALIGN_CENTER,status_scale,false,0.0f,false);
      }
   }
   if (q->left > u)
   {
      int start = q->left > q->rail ? q->rail : 0;
      if (!quick_layout.font)
      {
         strlcpy(quick_layout.parent,start ? q->middle_title :
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS),sizeof(q->title));
         menu_tile_clip(font,quick_layout.parent,sizeof(q->title),q->left-start-u,scale);
      }
      gfx_display_draw_text(font,quick_layout.parent,start+u/2,u*2/3,info->dims,
            theme->header_text,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
   }
   if (q->width >= 2*u)
   {
      bool show_preset = *q->preset && q->width >= 5*u;
      float preset_scale = u*0.34f/font->size;
      if (!quick_layout.font)
      {
         int room = q->width-u;
         quick_layout.stacked = false;
         if (show_preset)
         {
            int preset_width = font_driver_get_message_width((void*)font,
                  q->preset,strlen(q->preset),preset_scale);
            int heading = font_driver_get_message_width((void*)font,
                  q->title,strlen(q->title),scale);
            quick_layout.stacked = heading + preset_width + u/3 > room;
            strlcpy(quick_layout.preset,q->preset,sizeof(q->title));
            menu_tile_clip(font,quick_layout.preset,sizeof(q->title),room,preset_scale);
            if (quick_layout.stacked)
               scale = u*0.39f/font->size;
            else
               room -= preset_width+u/3;
         }
         strlcpy(quick_layout.heading,q->title,sizeof(q->title));
         if (q->width < 9*u && !*q->preset)
         {
            int measured = font_driver_get_message_width((void*)font,
                  quick_layout.heading,strlen(quick_layout.heading),scale);
            if (measured > room && measured > 0)
               scale = MAX(u*0.36f/font->size,scale*(room-1)/measured);
         }
         menu_tile_clip(font,quick_layout.heading,sizeof(q->title),room,scale);
         quick_layout.heading_scale = scale;
      }
      if (show_preset)
         gfx_display_draw_text(font,quick_layout.preset,
               quick_layout.stacked ? x+u/2 : x+q->width-u/2,
               quick_layout.stacked ? u*5/6 : u*2/3,info->dims,theme->hint,
               quick_layout.stacked ? TEXT_ALIGN_LEFT : TEXT_ALIGN_RIGHT,
               preset_scale,false,0.0f,false);
      gfx_display_draw_text(font,quick_layout.heading,x+u/2,
            quick_layout.stacked ? u*2/5 : u*2/3,info->dims,theme->header_text,
            TEXT_ALIGN_LEFT,quick_layout.heading_scale,false,0.0f,false);
   }
   /* Keep the heading and help in the row batch until another layer
    * needs to draw over them or the dialog takes over the viewport. */
   backdrop = menu_quick_backdrop();
   if (batch_labels && (actions || backdrop))
   {
      quick_flush_labels(info->dims);
      batch_labels = false;
   }
   if (actions)
      menu_tile_rect(info,gap,u-gap,end-2*gap,MAX(1,gap/2),theme->accent);
   if (backdrop)
   {
      menu_tiles_viewport(info,false);
      return true;
   }
   if (actions)
   {
      int i, y = (QUICK_ROWS+1)*u, hover = -1;
      int first = q->compare_action && !q->favorite_action ? 1 : 0;
      int last = q->favorite_action && !q->compare_action ? 1 : 2;
      int width = end/(last-first);
      int room = width-4*gap;
      int icon = MIN(u/2, room/3);
      int advance = icon >= 6 ? icon + u/8 : 0;
      int offsets[2];
      offsets[0] = q->action_button[0] ? advance : 0;
      offsets[1] = q->compare_right ? 2*advance : q->action_button[1] ? advance : 0;
      /* Keep Delete in the right half while the preview loads. */
      if (q->slot_saved && !q->slot_preview)
         first = 1;
      /* Actions replace the help text, so both can use the same buffers. */
      if (!quick_layout.font)
      {
         const char *labels[2];
         scale = u*0.36f/font->size;
         /* Keep both actions at the same size. Drop a shortcut only if
          * keeping it would make the action too small to read. */
         for (i = first; i < last; i++)
         {
            float minimum = u*0.30f/font->size;
            int space = room - offsets[i];
            labels[i] = q->action_label[i];
            if (font_driver_get_message_width((void*)font,
                     labels[i],strlen(labels[i]),minimum) > space)
               labels[i] = q->compare_action && i ? msg_hash_to_str(MSG_QUICK_COMPARE) :
                     labels[i] + q->action_prefix[i];
            {
               int measured = font_driver_get_message_width((void*)font,
                     labels[i],strlen(labels[i]),scale);
               if (measured > space && measured > 0)
                  scale = MAX(minimum,scale*(space-1)/measured);
            }
         }
         quick_layout.action_scale = scale;
         for (i = first; i < last; i++)
         {
            strlcpy(quick_layout.footer[i],labels[i],sizeof(quick_layout.footer[i]));
            menu_tile_clip(font,quick_layout.footer[i],sizeof(quick_layout.footer[i]),
                  room - offsets[i],scale);
            quick_layout.action_width[i] = font_driver_get_message_width((void*)font,
                  quick_layout.footer[i],strlen(quick_layout.footer[i]),scale);
         }
      }
      for (i = first; i < last; i++)
      {
         int left = (q->slot_saved ? i : i-first)*width;
         if (q->mouse_x >= left && q->mouse_x < left+width &&
               q->mouse_y >= y && q->mouse_y < y+u)
            hover = i;
         menu_tile_quad(info,left+gap,y+gap,width-2*gap,u-2*gap,
               hover == i ? theme->selection : theme->header,0.92f,NULL);
      }
      /* Font drivers can disable blending without updating blend_on.
       * Restore it once and submit both legends before the captions. */
      gfx_display_blend_begin(disp_get_ptr()->dispctx,info->userdata);
      for (i = first; i < last; i++)
      {
         int left = (q->slot_saved ? i : i-first)*width;
         unsigned color = hover == i ? theme->selected_text : theme->text;
         int offset = offsets[i];
         if (offset)
         {
            int x = left + (width - quick_layout.action_width[i] - offset)/2;
            menu_bind_key_draw(disp_get_ptr(),info->userdata,info->dims,
                  q->action_button[i],x,y+u/2,icon,color);
            if (i && q->compare_right)
               menu_bind_key_draw(disp_get_ptr(),info->userdata,info->dims,
                     q->compare_right,x+advance,y+u/2,icon,color);
         }
      }
      gfx_display_flush_batch(disp_get_ptr());
      for (i = first; i < last; i++)
      {
         int left = (q->slot_saved ? i : i-first)*width;
         unsigned color = hover == i ? theme->selected_text : theme->text;
         int offset = offsets[i];
         gfx_display_draw_text(font,quick_layout.footer[i],left+(width+offset)/2,y+u*5/8,info->dims,
               color,TEXT_ALIGN_CENTER,
               quick_layout.action_scale,false,0.0f,false);
      }
      footer = "";
   }
   if (!footer)
      footer = q->hint;
   if (*footer)
   {
      int baseline = (QUICK_ROWS+1)*u;
      int space = end-u;
      char *first = quick_layout.footer[0];
      char *second = quick_layout.footer[1];
      scale = u*0.30f/font->size;
      /* The source can switch from the hint to an overflowing slider
       * title when a thumbnail finishes loading. Both belong to q. */
      if (!quick_layout.font || quick_layout.footer_source != footer)
      {
         char *line;
         quick_layout.footer_source = footer;
         quick_layout.two_lines = false;
         strlcpy(first,footer,sizeof(quick_layout.footer[0]));
         if ((line = strchr(first,'\n')) != NULL)
            *line = 0;
         /* Prefer a word boundary. The fit is also a complete UTF-8
          * prefix for languages without spaces. */
         if (space > u && font_driver_get_message_width((void*)font,first,
                  strlen(first),scale) > space)
         {
            size_t fit = menu_tile_fit(font,first,strlen(first),space,scale);
            size_t split = fit;
            while (split && first[split] != ' ')
               split--;
            if (!split)
               split = fit;
            if (split && first[split])
            {
               char *tail = first+split;
               while (*tail == ' ')
                  tail++;
               strlcpy(second,tail,sizeof(quick_layout.footer[1]));
               first[split] = 0;
               menu_tile_clip(font,second,sizeof(quick_layout.footer[1]),space,scale);
               quick_layout.two_lines = true;
            }
         }
         menu_tile_clip(font,first,sizeof(quick_layout.footer[0]),space,scale);
      }
      if (quick_layout.two_lines)
         gfx_display_draw_text(font,second,u/2,baseline+u*4/5,
               info->dims,theme->hint,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      gfx_display_draw_text(font,first,u/2,baseline+(quick_layout.two_lines ? u*2/5 : u*5/8),
            info->dims,theme->hint,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
   }
   else
      quick_layout.footer_source = NULL;
   quick_layout.font = font;
   if (batch_labels)
      quick_flush_labels(info->dims);
   quick_cursor(info,theme,q->mouse_x,q->mouse_y,gap);
   menu_tiles_viewport(info,false);
   return true;
}

#ifdef HAVE_RGUI
bool menu_quick_software_update(unsigned dims, bool blocked)
{
   return quick_update(menu_state_get_ptr(), dims, blocked, true);
}

/* Several shader controls can share a long prefix. Elide the middle
 * instead of cutting off the word that identifies each control. */
static const char *quick_bitmap_label(const char *title, int cells,
      char *out, size_t capacity)
{
   size_t length, keep, head;
   if (cells < 7)
      return title;
   length = utf8len(title);
   if (length <= (size_t)cells)
      return title;
   keep = (size_t)cells - 3;
   head = keep / 2;
   utf8cpy(out,capacity,title,head);
   strlcat(out,"...",capacity);
   strlcat(out,utf8skip(title,length-(keep-head)),capacity);
   return out;
}

void menu_quick_software_draw(const menu_quick_canvas_t *canvas)
{
   struct quick_page *q = &quick_main;
   int u = q->row;
   int slide = q->slide;
   int n, i;
   void *data = canvas->data;
   const char *footer = q->hint;
   if (q->upscale_compare)
   {
      int third = VIDEO_SCALE_W(q->dims)/3;
      canvas->rect(data,0,0,3*third,u,QUICK_BACKGROUND);
      canvas->text(data,u/3,0,third-u/3,msg_hash_to_str(MSG_QUICK_SHADER_ORIGINAL),
            q->original ? QUICK_ACCENT : QUICK_TEXT);
      canvas->text(data,third+u/3,0,third-u/3,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),QUICK_TEXT);
      canvas->text(data,2*third+u/3,0,third-u/3,q->preset,
            q->original ? QUICK_TEXT : QUICK_ACCENT);
      return;
   }
   if (q->split_x || q->compare_loading)
   {
      int w = VIDEO_SCALE_W(q->dims), h = VIDEO_SCALE_H(q->dims);
      canvas->rect(data,0,0,w,u,QUICK_BACKGROUND);
      canvas->text(data,u/2,0,w/3-u/2,msg_hash_to_str(
            q->compare_loading ? MSG_LOADING : MSG_QUICK_SHADER_ORIGINAL),QUICK_TEXT);
      canvas->text(data,w/2-u,0,w/6+u,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),QUICK_TEXT);
      canvas->text(data,2*w/3,0,w/3,q->child.items[q->child.focus].title,QUICK_ACCENT);
      if (q->split_x)
      {
         canvas->rect(data,q->split_x-1,u,3,h-u,QUICK_BACKGROUND);
         canvas->rect(data,q->split_x,u,1,h-u,QUICK_ACCENT);
      }
      return;
   }
   canvas->rect(data,0,0,q->left+q->width+slide,VIDEO_SCALE_H(q->dims),QUICK_BACKGROUND);
   if (q->left > q->rail)
      canvas->text(data,q->rail+u/2,0,q->left-q->rail-u,q->middle_title,QUICK_ACCENT);
   else if (q->left > u)
      canvas->text(data,u/2,0,q->left-u,msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS),QUICK_ACCENT);
   if (q->width >= 2*u)
   {
      int start = q->left+slide+u/2;
      int room = q->width-u;
      if (*q->preset && room >= 5*u)
      {
         canvas->text(data,start+3*u,0,room-3*u,q->preset,QUICK_TEXT);
         room = 3*u;
      }
      canvas->text(data,start,0,room,q->title,QUICK_ACCENT);
   }

   if (q->preview_width)
      q->slot_preview = canvas->preview(data,q->preview_slot,q->preview_x,q->preview_y,
            q->preview_width,q->preview_height) && !quick_overwrite_until;
   for (n = 0; n < 3; n++)
   {
      bool active = n == 2;
      const struct quick_column *col = active ? (q->level ? &q->child : &q->root)
            : n ? &q->middle : &q->root;
      int x = active ? q->left+slide : n ? q->rail : 0;
      int width = active ? q->width : n ? q->left-q->rail : q->rail;
      if (width < u)
         continue;
      for (i = 0; i < col->count; i++)
      {
         const struct quick_item *item = &col->items[i];
         int y = (col->pinned && i == col->count-1 ? QUICK_ROWS : i+1)*u;
         bool focus = i == col->focus;
         int gap = focus && active && q->focus > 0.5f ? 1 : 2;
         int icon = MAX(9,u/2-gap+1);
         bool pass = item->id == MENU_ENUM_LABEL_VIDEO_SHADER_PASS;
         char compact[sizeof(item->title)];
         const char *caption = item->title;
         bool choice = active && (q->shader_picker || q->slot_picker);
         bool metadata = !choice && item->id == MENU_ENUM_LABEL_CORE_INFO_ENTRY;
         bool meter = item->slider && active && width >= 3*u;
         int padding = meter ? MAX(3,u/4) : metadata ? u/3 : u;
         int value = active && !choice && *item->value && strcmp(item->value,"...") ? width/3 : 0;
         unsigned color = focus ? QUICK_ACCENT : QUICK_TEXT;
         if (value && item->id == MENU_ENUM_LABEL_STATE_SLOT && canvas->cell_width > 0)
            value = MIN(value,(int)utf8len(item->value)*canvas->cell_width+2);
         canvas->rect(data,x+gap,y+gap,width-2*gap,u-2*gap,
               focus ? QUICK_SELECTED : QUICK_TILE);
         /* The bitmap font can fit the pass number or the filename
          * prefix, but rarely both beside a repeated Shader label. */
         if (pass && width >= 2*u)
         {
            const char *number = strrchr(caption,'#');
            if (number)
            {
               caption = number;
               if (value)
                  value = MAX(value,width-3*u);
            }
            canvas->rect(data,x+gap,y+gap,width-2*gap,1,QUICK_ACCENT);
         }
         else if (item->id == MENU_ENUM_LABEL_VIDEO_SHADER_FILTER_PASS)
            caption = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILTER);
         else if (item->id == MENU_ENUM_LABEL_VIDEO_SHADER_SCALE_PASS)
            caption = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SCALE);
         if (meter)
         {
            int track = width-padding-4;
            int fill = (int)(track*item->fraction);
            if (canvas->cell_width > 0)
            {
               int cell = canvas->cell_width;
               int available;
               /* Keep both columns steady when the focus border grows. */
               value = MIN(width/2,(int)strlen(item->value)*cell+4);
               available = (width-padding-value-2)/cell;
               caption = quick_bitmap_label(caption,available,compact,sizeof(compact));
               if (focus && caption == compact)
                  footer = item->title;
            }
            quick_slider_track(q,item,col->start+i,x+padding,y+u-4,track,
                  MAX(1,u/7),fill,2);
            canvas->rect(data,x+padding,y+u-4,track,1,QUICK_TEXT);
            canvas->rect(data,x+padding+fill-1,y+u-5,2,3,QUICK_ACCENT);
         }
         if (item->running && width >= 2*u)
         {
            value = 0;
            quick_icon(data,canvas->rect,QUICK_ICON_CHECK,
                  x+width-u+(u-icon)/2,y+(u-icon)/2,icon,QUICK_ACCENT);
         }
         if (active && col->sorting && width >= 2*u)
         {
            value = u;
            quick_icon(data,canvas->rect,QUICK_ICON_MOVE,
                  x+width-u+(u-icon)/2,y+(u-icon)/2,icon,color);
         }
         if (focus && col->moving)
         {
            canvas->rect(data,x+gap,y+gap,width-2*gap,1,QUICK_ACCENT);
            canvas->rect(data,x+gap,y+u-gap-1,width-2*gap,1,QUICK_ACCENT);
         }
         if (item->button != MENU_SYMBOL_NONE)
            quick_binding_pixels(data,canvas->rect,item->button,x+(u-icon)/2,y+(u-icon)/2,icon,color);
         else if (!meter && !metadata && (!choice || item->checked))
            quick_icon(data,canvas->rect,choice ? QUICK_ICON_CHECK : quick_glyph(item),
                  x+(u-icon)/2,y+(u-icon)/2,icon,color);
         if (width >= 2*u)
            canvas->text(data,x+padding,y,width-padding-value-gap-(item->running ? u : 0),caption,color);
         if (value && !col->sorting && width >= 2*u)
            canvas->text(data,x+width-value,y,value-gap,item->value,color);
      }
      if (active && col->total > (size_t)col->count)
      {
         int height, top = quick_thumb(col, u, &height);
         int bar = MAX(1,u/16);
         canvas->rect(data,x+width-bar,top,bar,height,QUICK_ACCENT);
      }
   }
   /* A confirmation can reuse this layout without its input hints. */
   if (!menu_quick_active())
      return;
   if (q->slot_preview || q->slot_saved || q->slot_overwrite || q->favorite_action || q->compare_action)
   {
      int first = q->compare_action && !q->favorite_action ? 1 : 0;
      int last = q->favorite_action && !q->compare_action ? 1 : 2;
      int width = (q->left+slide+q->width)/(last-first);
      int y = (QUICK_ROWS+1)*u;
      if (q->slot_saved && !q->slot_preview)
         first = 1;
      for (i = first; i < last; i++)
      {
         int left = (q->slot_saved ? i : i-first)*width;
         char compact[96];
         const char *label = q->action_label[i];
         int icon = MIN(u-4, MAX(6,u/2));
         int advance = q->action_button[i] && icon >= 6 ? icon + 3 : 0;
         int offset = i && q->compare_right ? 2*advance : advance;
         int room = width-6-offset;
         if (canvas->cell_width > 0 && (int)utf8len(label) > room/canvas->cell_width)
         {
            label = q->compare_action && i ? msg_hash_to_str(MSG_QUICK_COMPARE) :
                  label + q->action_prefix[i];
            if (q->favorite_action && !i && (int)utf8len(label) > room/canvas->cell_width)
            {
               snprintf(compact,sizeof(compact),"%c %s",
                     q->child.items[q->child.focus].favorite ? '-' : '+',
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB));
               label = compact;
            }
         }
         canvas->rect(data,left+1,y+1,width-2,u-2,QUICK_TILE);
         if (offset)
            quick_binding_pixels(data,canvas->rect,q->action_button[i],
                  left+3,y+(u-icon)/2,icon,QUICK_TEXT);
         if (offset && i && q->compare_right)
            quick_binding_pixels(data,canvas->rect,q->compare_right,
                  left+3+advance,y+(u-icon)/2,icon,QUICK_TEXT);
         canvas->text(data,left+3+offset,y,room,label,
               canvas->cell_width > 0 && (int)utf8len(label) > room/canvas->cell_width
               ? QUICK_HINT : QUICK_TEXT);
      }
   }
   else if (*footer)
      canvas->text(data,u/2,(QUICK_ROWS+1)*u,q->left+q->width-u,footer,QUICK_HINT);
}
#endif
