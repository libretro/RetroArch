/* SPDX-License-Identifier: GPL-3.0-or-later */
struct editor_arrange_item
{
   unsigned index, parent;
   float x, y, dx, dy;
};

/* Stage the selected descriptors just beyond the live range. Shift
 * survivors in the safe direction and preserve draw order in both sets. */
static bool editor_layer_selection(struct editor_arrange_item *items,
      unsigned size, unsigned count, bool front)
{
   unsigned i, j = 0, start = front ? count - size : 0;
   for (i = 0; i < size; i++)
      if (!editor_transfer_fields(items[i].index, editor_page, count + i, true, true))
         return false;
   for (i = 0; i < count; i++)
   {
      unsigned src = front ? i : count - i - 1;
      if (j < size && items[front ? j : size - j - 1].index == src)
         j++;
      else if (j && !editor_transfer_fields(src, editor_page,
               front ? src - j : src + j, true, true))
         return false;
   }
   for (i = 0; i < size; i++)
      if (!editor_transfer_fields(count + i, editor_page, start + i, true, true))
         return false;
   return true;
}

bool overlay_editor_arrange(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, unsigned *first, unsigned *total)
{
   struct editor_arrange_item *items;
   unsigned i, j, size = 0, units = 0;
   float left = 400, right = -400, top = 400, bottom = -400;
   float factor = action == OVERLAY_ARRANGE_GROW ? 1.1f : 1.0f / 1.1f;
   bool scale = action == OVERLAY_ARRANGE_GROW || action == OVERLAY_ARRANGE_SHRINK;
   bool align = action <= OVERLAY_ARRANGE_SPACE_Y;
   bool horizontal = action == OVERLAY_ARRANGE_COLUMN || action == OVERLAY_ARRANGE_SPACE_X;
   bool layer = action == OVERLAY_ARRANGE_FRONT || action == OVERLAY_ARRANGE_BACK;
   bool ok = false;
   char group[48], key[64];
   const char *single;
   if (!editor_doc || editor_saving || editor_gesture || index >= count ||
         count != overlay_editor_count() || count > 65535 || !first || !total)
      return false;
   single = editor_desc(index, "_group");
   items = (struct editor_arrange_item*)calloc(count, sizeof(*items));
   if (!items)
      return false;
   for (i = 0; i < count; i++)
   {
      struct editor_arrange_item *item;
      float w, h;
      if (marked ? !editor_selection_includes(marked, count, i)
                 : i != index && (!*single || strcmp(single, editor_desc(i, "_group"))))
         continue;
      item = &items[size++];
      item->index = i;
      item->parent = overlay_editor_group_parent(i);
      if ((scale || align) && overlay_editor_locked(i))
         goto done;
      if (!overlay_editor_bounds(i, true, &item->x, &item->y, &w, &h))
         goto done;
      if (align && item->parent != i)
         continue;
      units++;
      left = MIN(left, item->x); right = MAX(right, item->x);
      top = MIN(top, item->y); bottom = MAX(bottom, item->y);
   }
   if (!size || (align && units < 2) || (action == OVERLAY_ARRANGE_GROUP && size < 2))
      goto done;
   if (action == OVERLAY_ARRANGE_GROUP)
   {
      unsigned serial = 1;
      do
      {
         snprintf(group, sizeof(group), "group-%u", serial++);
         for (j = 0; j < count; j++)
            if (!strcmp(group, editor_desc(j, "_group")))
               break;
      } while (j < count);
   }
   if (align || scale)
      for (i = 0; i < size; i++)
      {
         struct editor_arrange_item *item = &items[i];
         float low = horizontal ? left : top, high = horizontal ? right : bottom;
         float pos = horizontal ? item->x : item->y;
         float target = (low + high) * 0.5f;
         if (scale)
         {
            item->dx = (item->x - (left + right) * 0.5f) * (factor - 1);
            item->dy = (item->y - (top + bottom) * 0.5f) * (factor - 1);
         }
         else if (item->parent != item->index)
         {
            for (j = 0; j < i && items[j].index != item->parent; j++) {}
            if (j == i)
               goto done;
            item->dx = items[j].dx;
            item->dy = items[j].dy;
         }
         else
         {
            if (action == OVERLAY_ARRANGE_SPACE_X || action == OVERLAY_ARRANGE_SPACE_Y)
            {
               unsigned rank = 0;
               if (units < 3)
                  goto done;
               for (j = 0; j < size; j++)
               {
                  float other = horizontal ? items[j].x : items[j].y;
                  if (items[j].parent == items[j].index &&
                        (other < pos || (other == pos && j < i)))
                     rank++;
               }
               target = low + (high - low) * rank / (units - 1);
            }
            if (horizontal)
               item->dx = target - pos;
            else
               item->dy = target - pos;
         }
         if (item->x + item->dx < 0 || item->x + item->dx > 1 ||
               item->y + item->dy < 0 || item->y + item->dy > 1)
            goto done;
      }
   editor_start_change();
   if (layer)
   {
      if (!editor_layer_selection(items, size, count, action == OVERLAY_ARRANGE_FRONT))
         goto rollback;
      *first = action == OVERLAY_ARRANGE_FRONT ? count - size : 0;
   }
   else for (i = 0; i < size; i++)
   {
      unsigned id = items[i].index;
      if (align || scale)
      {
         if (!editor_move_one(id, items[i].dx, items[i].dy))
            goto rollback;
         if (scale)
         {
            editor_key(key, sizeof(key), id, "_layout_scale_x");
            if (!editor_set_number(key, factor * editor_scale(id, "_layout_scale_x")))
               goto rollback;
            editor_key(key, sizeof(key), id, "_layout_scale_y");
            if (!editor_set_number(key, factor * editor_scale(id, "_layout_scale_y")))
               goto rollback;
         }
      }
      else if (action == OVERLAY_ARRANGE_GROUP || action == OVERLAY_ARRANGE_UNGROUP)
      {
         editor_key(key, sizeof(key), id, "_group");
         if (!editor_set(key, action == OVERLAY_ARRANGE_GROUP ? group : NULL))
            goto rollback;
      }
      else
      {
         editor_key(key, sizeof(key), id, "_locked");
         if (!editor_set(key, action == OVERLAY_ARRANGE_LOCK ? "true" : NULL))
            goto rollback;
      }
   }
   *total = size;
   ok = true;
   goto done;
rollback:
   editor_clear_changes(&editor_previous, true);
done:
   free(items);
   return ok;
}
