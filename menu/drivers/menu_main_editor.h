#ifndef MENU_MAIN_EDITOR_H__
#define MENU_MAIN_EDITOR_H__

typedef struct menu_main_state
{
   unsigned hidden, scale[3];
   unsigned char order[32];
} menu_main_state_t;

typedef struct menu_main_editor
{
   menu_main_state_t history[24];
   unsigned at, last, available, count, selection, first, pointer;
   unsigned char slots[32];
   char labels[32][96];
   int base_icon, base_height, base_spacing;
   int x, top, row, width, visible, press, arrow;
   /* Optional per-screen settings backend. */
   void (*save_layout)(unsigned page, const menu_main_state_t *state);
   unsigned page;
   bool open, advanced, dragged, refresh, xmb;
} menu_main_editor_t;

static int menu_main_row(const menu_rows_t *rows, enum msg_hash_enums id)
{
   size_t i;
   for (i = 0; rows && i < rows->size; i++)
   {
      const menu_file_list_cbs_t *cbs =
            (const menu_file_list_cbs_t*)rows->list[i].actiondata;
      if (cbs && cbs->enum_idx == id)
         return (int)i;
   }
   return -1;
}

/* Classic has a native action list. Keep the editor independent of Home:
 * the saved keys identify commands, never translated labels or row numbers.
 * Append new keys at the end so a build without a feature keeps its slot. */
static const enum msg_hash_enums menu_main_ids[] = {
   MENU_ENUM_LABEL_CONTENT_SETTINGS,
   MENU_ENUM_LABEL_START_CORE,
   MENU_ENUM_LABEL_CORE_LIST_UNLOAD,
   MENU_ENUM_LABEL_CORE_LIST,
#ifdef HAVE_NETWORKING
   MENU_ENUM_LABEL_START_NET_RETROPAD,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_LOAD_CONTENT_LIST,
   MENU_ENUM_LABEL_SUBSYSTEM_SETTINGS,
   MENU_ENUM_LABEL_SESSION_SETUP,
   MENU_ENUM_LABEL_GOTO_FAVORITES,
   MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY,
   MENU_ENUM_LABEL_LOAD_DISC,
   MENU_ENUM_LABEL_DUMP_DISC,
#ifdef HAVE_LAKKA
   MENU_ENUM_LABEL_EJECT_DISC,
#else
   MSG_UNKNOWN,
#endif
#ifdef HAVE_CLOUDSYNC
   MENU_ENUM_LABEL_CLOUD_SYNC_SYNC_NOW,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_PLAYLISTS_TAB,
   MENU_ENUM_LABEL_ADD_CONTENT_LIST,
   MENU_ENUM_LABEL_NETPLAY,
   MENU_ENUM_LABEL_ONLINE_UPDATER,
#ifdef HAVE_MIST
   MENU_ENUM_LABEL_CORE_MANAGER_STEAM_LIST,
#else
   MSG_UNKNOWN,
#endif
   MENU_ENUM_LABEL_SETTINGS,
   MENU_ENUM_LABEL_INFORMATION_LIST,
   MENU_ENUM_LABEL_CONFIGURATIONS_LIST,
   MENU_ENUM_LABEL_SHOW_WIMP,
   MENU_ENUM_LABEL_SWITCH_CPU_PROFILE,
   MENU_ENUM_LABEL_SWITCH_GPU_PROFILE,
   MENU_ENUM_LABEL_RESTART_RETROARCH,
   MENU_ENUM_LABEL_QUIT_RETROARCH,
   MENU_ENUM_LABEL_REBOOT,
   MENU_ENUM_LABEL_SHUTDOWN
};

static const char menu_main_keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";

static void menu_main_defaults(menu_main_state_t *s)
{
   unsigned i;
   s->hidden = 0;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      s->order[i] = i;
   for (i = 0; i < 3; i++)
      s->scale[i] = 100;
}

static void menu_main_read(menu_main_state_t *s, const settings_t *settings, bool xmb)
{
   const char *order = xmb ? settings->arrays.xmb_main_order : settings->arrays.ozone_classic_order;
   unsigned i, seen = 0, n = 0;
   menu_main_defaults(s);
   s->hidden = (xmb ? settings->uints.xmb_main_hidden : settings->uints.ozone_classic_hidden);
   s->scale[0] = MIN(150, MAX(50, (xmb ? settings->uints.xmb_main_icon_size : settings->uints.ozone_classic_icon_size)));
   s->scale[1] = MIN(160, MAX(80, (xmb ? settings->uints.xmb_main_row_height : settings->uints.ozone_classic_row_height)));
   s->scale[2] = MIN(250, (xmb ? settings->uints.xmb_main_spacing : settings->uints.ozone_classic_spacing));
   for (; *order; order++)
   {
      const char *p = strchr(menu_main_keys, *order);
      if (p && !(seen & (1u << (p - menu_main_keys))))
      {
         s->order[n++] = (unsigned char)(p - menu_main_keys);
         seen |= 1u << (p - menu_main_keys);
      }
   }
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      if (!(seen & (1u << i)))
         s->order[n++] = i;
}

static void menu_main_write(const menu_main_state_t *s, settings_t *settings, bool xmb)
{
   unsigned i;
   char *order = xmb ? settings->arrays.xmb_main_order : settings->arrays.ozone_classic_order;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
      order[i] = menu_main_keys[s->order[i]];
   order[i] = '\0';
   if (xmb)
   {
      settings->uints.xmb_main_hidden = s->hidden;
      settings->uints.xmb_main_icon_size = s->scale[0];
      settings->uints.xmb_main_row_height = s->scale[1];
      settings->uints.xmb_main_spacing = s->scale[2];
   }
   else
   {
      settings->uints.ozone_classic_hidden = s->hidden;
      settings->uints.ozone_classic_icon_size = s->scale[0];
      settings->uints.ozone_classic_row_height = s->scale[1];
      settings->uints.ozone_classic_spacing = s->scale[2];
   }
   settings->flags |= SETTINGS_FLG_MODIFIED;
}

/* Move whole rows with their callbacks and driver nodes. Keep unavailable
 * commands in the saved order and leave protected actions outside the editor. */
static void menu_main_insert_before(menu_rows_t *rows, int pos, int before)
{
   if (pos > before && before >= 0)
   {
      struct menu_row row = rows->list[pos];
      memmove(rows->list + before + 1, rows->list + before,
            (pos - before) * sizeof(row));
      rows->list[before] = row;
   }
}

static void menu_main_arrange(menu_main_editor_t *e, menu_rows_t *rows)
{
   unsigned i, out = 0;
   int power, desktop;
   const menu_main_state_t *s = &e->history[0];
   e->available = 0;
   for (i = 0; i < ARRAY_SIZE(s->order); i++)
   {
      unsigned key = s->order[i];
      int pos;
      struct menu_row row;
      if (key >= ARRAY_SIZE(menu_main_ids) || menu_main_ids[key] == MSG_UNKNOWN)
         continue;
      pos = menu_main_row(rows, menu_main_ids[key]);
      if (pos < (int)out)
         continue;
      row = rows->list[pos];
      e->available |= 1u << key;
      strlcpy(e->labels[key], row.path ? row.path : "", sizeof(e->labels[key]));
      if (s->hidden & (1u << key))
      {
         memmove(rows->list + pos, rows->list + pos + 1,
               (rows->size - pos - 1) * sizeof(row));
         rows->list[rows->size - 1] = row;
         menu_rows_pop(rows, NULL);
      }
      else
      {
         menu_main_insert_before(rows, pos, out++);
      }
   }

   /* Keep recovery accessible even when Restart or Quit is hidden. */
   power = menu_main_row(rows, MENU_ENUM_LABEL_RESTART_RETROARCH);
   if (power < 0)
      power = menu_main_row(rows, MENU_ENUM_LABEL_QUIT_RETROARCH);
   desktop = menu_main_row(rows, MENU_ENUM_LABEL_SHOW_WIMP);
   if (power >= 0 && desktop > power)
      menu_main_insert_before(rows, desktop, power++);
   menu_main_insert_before(rows, menu_main_row(rows, e->xmb
         ? MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN : MENU_ENUM_LABEL_VALUE_OZONE_EDIT_CLASSIC), power);
}

static void menu_main_index(menu_main_editor_t *e)
{
   unsigned i;
   e->count = 0;
   for (i = 0; i < ARRAY_SIZE(e->history[0].order); i++)
      if (e->available & (1u << e->history[e->at].order[i]))
         e->slots[e->count++] = i;
}

enum menu_main_control
{
   MENU_MAIN_MODE, MENU_MAIN_UNDO, MENU_MAIN_REDO,
   MENU_MAIN_RESET, MENU_MAIN_APPLY, MENU_MAIN_CANCEL, MENU_MAIN_ACTIONS
};

static unsigned menu_main_fields(const menu_main_editor_t *e)
{
   return e->advanced ? 3 : e->count;
}

static void menu_main_push(menu_main_editor_t *e, const menu_main_state_t *next)
{
   if (!memcmp(next, &e->history[e->at], sizeof(*next)))
      return;
   if (e->at + 1 == ARRAY_SIZE(e->history))
   {
      memmove(e->history, e->history + 1, e->at * sizeof(*next));
      e->at--;
   }
   e->history[++e->at] = *next;
   e->last = e->at;
   menu_main_index(e);
}

static void menu_main_move(menu_main_editor_t *e, unsigned target)
{
   menu_main_state_t next = e->history[e->at];
   unsigned i = e->selection;
   unsigned char key = next.order[e->slots[i]];
   while (i != target)
   {
      unsigned j = i < target ? i + 1 : i - 1;
      next.order[e->slots[i]] = next.order[e->slots[j]];
      i = j;
   }
   next.order[e->slots[target]] = key;
   /* A continuous drag is a single undo step. */
   if (e->press >= 0 && e->dragged)
      e->history[e->at] = next;
   else
      menu_main_push(e, &next);
   e->selection = target;
}

static void menu_main_input(menu_main_editor_t *e, enum menu_action action)
{
   unsigned fields = menu_main_fields(e);
   unsigned count = fields + MENU_MAIN_ACTIONS;
   unsigned i = e->selection;
   menu_main_state_t next = e->history[e->at];
   if (action == MENU_ACTION_NOOP)
      return;
   if (action == MENU_ACTION_SCAN)
   {
      e->advanced = !e->advanced;
      e->selection = e->first = 0;
      return;
   }
   /* The commands form one column and the toolbar has two. */
   if (action == MENU_ACTION_UP)
   {
      if (i >= fields + 2)
         e->selection = i - 2;
      else if (i >= fields)
         e->selection = fields ? fields - 1 : count - 2 + i;
      else
         e->selection = i ? i - 1 : count - 1;
   }
   else if (action == MENU_ACTION_DOWN)
   {
      if (i < fields)
         e->selection = i + 1;
      else
         e->selection = i + 2 < count ? i + 2 : 0;
   }
   else if ((action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT) && i >= fields)
      e->selection = fields + ((i - fields) ^ 1);
   else if (action == MENU_ACTION_CANCEL)
   {
      if (e->advanced)
      {
         e->advanced = false;
         e->selection = e->count;
      }
      else
      {
         e->open = false;
         if (!e->save_layout)
            menu_main_read(e->history, config_get_ptr(), e->xmb);
         e->at = 0;
      }
   }
   else if (action == MENU_ACTION_OK && i >= fields)
   {
      switch (i - fields)
      {
         case MENU_MAIN_MODE:
            e->advanced = !e->advanced;
            e->selection = e->first = 0;
            break;
         case MENU_MAIN_UNDO:
            if (e->at)
               e->at--;
            break;
         case MENU_MAIN_REDO:
            if (e->at < e->last)
               e->at++;
            break;
         case MENU_MAIN_RESET:
            menu_main_defaults(&next);
            menu_main_push(e, &next);
            break;
         case MENU_MAIN_APPLY:
            if (!config_get_ptr()->bools.kiosk_mode_enable)
            {
               if (e->save_layout)
                  e->save_layout(e->page, &next);
               else
                  menu_main_write(&next, config_get_ptr(), e->xmb);
               e->refresh = true;
            }
            e->open = false;
            break;
         case MENU_MAIN_CANCEL:
            e->advanced = false;
            menu_main_input(e, MENU_ACTION_CANCEL);
            break;
      }
      menu_main_index(e);
   }
   else if (i < fields && e->advanced)
   {
      static const unsigned low[] = {50, 80, 0}, high[] = {150, 160, 250};
      if (action == MENU_ACTION_LEFT && next.scale[i] > low[i])
         next.scale[i] = MAX(low[i], next.scale[i] - MIN(next.scale[i], 10u));
      else if (action == MENU_ACTION_RIGHT)
         next.scale[i] = MIN(high[i], next.scale[i] + 10);
      else if (action == MENU_ACTION_START)
         next.scale[i] = 100;
      menu_main_push(e, &next);
   }
   else if (i < fields)
   {
      if (action == MENU_ACTION_OK)
      {
         next.hidden ^= 1u << next.order[e->slots[i]];
         menu_main_push(e, &next);
      }
      else if (action == MENU_ACTION_LEFT && i)
         menu_main_move(e, i - 1);
      else if (action == MENU_ACTION_RIGHT && i + 1 < fields)
         menu_main_move(e, i + 1);
   }
}

/* List and toolbar share one selection. Keep the toolbar fixed when the
 * commands need to scroll on short displays. */
static int menu_main_hit(const menu_main_editor_t *e, int x, int y)
{
   int line;
   y -= e->top;
   if (x < e->x || !e->row || y < 0)
      return -1;
   if (y < 2 * e->row)
   {
      if ((unsigned)e->visible < menu_main_fields(e) && y < e->row)
      {
         if (x >= e->x + e->width - e->row)
            return -3;
         if (x >= e->x + e->width - 2 * e->row)
            return -2;
      }
      return -1;
   }
   line = y / e->row - 2;
   if (line >= e->visible)
   {
      int col = (x - e->x) * 2 / e->width;
      line -= e->visible;
      return line < 3 && col < 2 ? (int)menu_main_fields(e) + line * 2 + col : -1;
   }
   return e->first + line < menu_main_fields(e) ? (int)e->first + line : -1;
}

static int menu_main_arrow(const menu_main_editor_t *e, int x)
{
   int right = e->x + e->width;
   return x >= right - e->row ? 1 : x >= right - 2 * e->row ? -1 : 0;
}

static void menu_main_pointer(menu_main_editor_t *e, const menu_input_pointer_t *pointer)
{
   int x = VIDEO_POS_X(pointer->pos), y = VIDEO_POS_Y(pointer->pos);
   int hit = menu_main_hit(e, x, y);
   if (e->press >= 0 && !e->advanced && (unsigned)e->press < e->count && !e->arrow
         && (pointer->flags & MENU_INP_PTR_FLG_PRESSED))
   {
      if (hit >= 0 && (unsigned)hit < e->count && hit != e->press
            && (pointer->flags & MENU_INP_PTR_FLG_DRAGGED))
      {
         e->selection = e->press;
         menu_main_move(e, hit);
         e->press = hit;
         e->dragged = true;
      }
   }
   else if (e->press == -1 && pointer->type == MENU_POINTER_MOUSE
         && e->pointer != pointer->pos && hit >= 0)
      e->selection = hit;
   e->pointer = pointer->pos;
}

static void menu_main_release(menu_main_editor_t *e, int x, int y)
{
   int hit = menu_main_hit(e, x, y);
   int press = e->press;
   int arrow = menu_main_arrow(e, x);
   e->press = -1;
   if (press >= 0 && (unsigned)press < e->count && !e->advanced && !e->arrow &&
         hit >= 0 && (unsigned)hit < e->count && hit != press)
   {
      e->selection = press;
      e->press = press;
      menu_main_move(e, hit);
      e->press = -1;
      return;
   }
   if (e->dragged || press != hit)
      return;
   if (hit < 0)
   {
      if (hit == -2 || hit == -3)
      {
         int first = hit == -2 ? (int)e->first - e->visible : (int)e->first + e->visible;
         e->first = MAX(0, MIN(first, (int)menu_main_fields(e) - e->visible));
         e->selection = e->first;
      }
      else if (x < e->x || y < e->top)
         menu_main_input(e, MENU_ACTION_CANCEL);
      return;
   }
   e->selection = hit;
   if ((unsigned)hit >= menu_main_fields(e))
      menu_main_input(e, MENU_ACTION_OK);
   else if (arrow == e->arrow)
      menu_main_input(e, arrow < 0 ? MENU_ACTION_LEFT :
            arrow > 0 ? MENU_ACTION_RIGHT : MENU_ACTION_OK);
}

#endif
