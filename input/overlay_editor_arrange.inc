/* SPDX-License-Identifier: GPL-3.0-or-later */
struct editor_arrange_item
{
   unsigned index, parent;
   float x, y, dx, dy, start, end;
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

/* Insert the source as a block beyond the target group in the direction
 * of travel. Stage only changed descriptors, preserving unknown fields. */
bool overlay_editor_move_layer(unsigned index, unsigned target, unsigned *selected)
{
   unsigned n = overlay_editor_count(), i, j, at, size = 0, dest = 0;
   unsigned *order;
   const char *src, *dst;
   bool forward = index < target;
   if (!editor_doc || editor_saving || editor_gesture || !selected ||
         n > 65535 || index >= n || target >= n || target == index)
      return false;
   src = editor_desc(index, "_group");
   dst = editor_desc(target, "_group");
   if (*src && !strcmp(src, dst))
      return false;
   order = (unsigned*)malloc(n * sizeof(*order));
   if (!order)
      return false;
   at = target;
   if (*dst)
      for (i = 0; i < n; i++)
         if (!strcmp(dst, editor_desc(i, "_group")))
            at = forward ? MAX(at, i) : MIN(at, i);
   for (i = 0; i <= n; i++)
   {
      if (i == at + (forward ? 1u : 0u))
         for (j = 0; j < n; j++)
            if (j == index || (*src && !strcmp(src, editor_desc(j, "_group"))))
            {
               if (j == index)
                  dest = size;
               order[size++] = j;
            }
      if (i < n && i != index && (!*src || strcmp(src, editor_desc(i, "_group"))))
         order[size++] = i;
   }
   editor_start_change();
   for (i = 0; i < n; i++)
      if (order[i] != i && !editor_transfer_fields(order[i], editor_page, n+i, true, true))
         goto rollback;
   for (i = 0; i < n; i++)
      if (order[i] != i && !editor_transfer_fields(n+i, editor_page, i, true, true))
         goto rollback;
   *selected = dest;
   free(order);
   return true;
rollback:
   editor_clear_changes(&editor_previous, true);
   free(order);
   return false;
}

/* Rotate in page pixels, then translate the whole selection just enough
 * to fit. Never clamp individual buttons and distort their spacing. */
static bool editor_transform_positions(struct editor_arrange_item *items,
      unsigned size, enum overlay_arrange_action action, float cx, float cy, float spacing)
{
   float aspect = overlay_editor_aspect();
   float min_x = -400, max_x = 400, min_y = -400, max_y = 400;
   float shift_x, shift_y;
   unsigned i;
   bool changed = false;
   if (size < 2 || !(aspect > 0))
      return false;
   for (i = 0; i < size; i++)
   {
      struct editor_arrange_item *item = &items[i];
      float x = item->x - cx, y = item->y - cy;
      float tx = x, ty = y, px, py, w, h, vw, vh;
      switch (action)
      {
         case OVERLAY_ARRANGE_TURN_RIGHT: tx = -y / aspect; ty = x * aspect; break;
         case OVERLAY_ARRANGE_TURN_LEFT:  tx = y / aspect; ty = -x * aspect; break;
         case OVERLAY_ARRANGE_MIRROR_X:   tx = -x; break;
         case OVERLAY_ARRANGE_MIRROR_Y:   ty = -y; break;
         case OVERLAY_ARRANGE_WIDEN:      tx *= spacing > 0 ? spacing : 1.1f; break;
         case OVERLAY_ARRANGE_NARROW:     tx /= 1.1f; break;
         case OVERLAY_ARRANGE_TALLER:     ty *= spacing > 0 ? spacing : 1.1f; break;
         case OVERLAY_ARRANGE_SHORTER:    ty /= 1.1f; break;
         default: return false;
      }
      item->dx = tx - x;
      item->dy = ty - y;
      if (!overlay_editor_bounds(item->index, false, &px, &py, &w, &h) ||
          !overlay_editor_bounds(item->index, true, &px, &py, &vw, &vh))
         return false;
      w = MAX(w, vw);
      h = MAX(h, vh);
      px = cx + tx;
      py = cy + ty;
      min_x = MAX(min_x, w - px);
      max_x = MIN(max_x, 1 - w - px);
      min_y = MAX(min_y, h - py);
      max_y = MIN(max_y, 1 - h - py);
      if (fabs(item->dx) > 0.000001f || fabs(item->dy) > 0.000001f)
         changed = true;
   }
   if (!changed || min_x > max_x || min_y > max_y)
      return false;
   /* A spacing drag keeps the first row or column pinned. */
   if (spacing > 0)
      return min_x <= 0.000001f && max_x >= -0.000001f &&
             min_y <= 0.000001f && max_y >= -0.000001f;
   shift_x = MAX(min_x, MIN(0.0f, max_x));
   shift_y = MAX(min_y, MIN(0.0f, max_y));
   for (i = 0; i < size; i++)
   {
      items[i].dx += shift_x;
      items[i].dy += shift_y;
   }
   return true;
}

static bool editor_arrange(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, unsigned *first, unsigned *total,
      float drag_factor, struct overlay_arrange_preview *preview)
{
   struct editor_arrange_item *items;
   unsigned i, j, size = 0, units = 0;
   float left = 400, right = -400, top = 400, bottom = -400;
   float factor = action == OVERLAY_ARRANGE_GROW ? 1.1f : 1.0f / 1.1f;
   float anchor_x = 400, anchor_y = 400;
   bool scale = action == OVERLAY_ARRANGE_GROW || action == OVERLAY_ARRANGE_SHRINK;
   bool transform = action >= OVERLAY_ARRANGE_TURN_RIGHT;
   bool align = action <= OVERLAY_ARRANGE_GAP_Y;
   bool edges = align && action >= OVERLAY_ARRANGE_LEFT;
   bool gaps = action == OVERLAY_ARRANGE_GAP_X || action == OVERLAY_ARRANGE_GAP_Y;
   bool horizontal = action == OVERLAY_ARRANGE_COLUMN || action == OVERLAY_ARRANGE_SPACE_X ||
         (edges && action <= OVERLAY_ARRANGE_RIGHT) || action == OVERLAY_ARRANGE_GAP_X;
   float start = 400, end = -400, occupied = 0;
   bool layer = action == OVERLAY_ARRANGE_FRONT || action == OVERLAY_ARRANGE_BACK;
   bool ok = false;
   char group[48], key[64];
   const char *single;
   if (!editor_doc || editor_saving || index >= count ||
         (editor_gesture && !scale && action < OVERLAY_ARRANGE_WIDEN) ||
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
      if ((scale || align || transform) && overlay_editor_locked(i))
         goto done;
      if (!overlay_editor_bounds(i, true, &item->x, &item->y, &w, &h))
         goto done;
      if (edges)
      {
         float pos = horizontal ? item->x : item->y;
         float radius = horizontal ? w : h;
         struct editor_arrange_item *root = item;
         if (item->parent != i)
         {
            for (j = 0; j < size && items[j].index != item->parent; j++) {}
            if (j == size)
               goto done;
            root = &items[j];
            root->start = MIN(root->start, pos - radius);
            root->end = MAX(root->end, pos + radius);
         }
         else
         {
            root->start = pos - radius;
            root->end = pos + radius;
         }
         start = MIN(start, root->start);
         end = MAX(end, root->end);
      }
      if (align && item->parent != i)
         continue;
      if (scale && drag_factor > 0)
      {
         anchor_x = MIN(anchor_x, item->x - w);
         anchor_y = MIN(anchor_y, item->y - h);
      }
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
   if (transform && !editor_transform_positions(items, size, action,
            drag_factor > 0 ? left : (left + right) * 0.5f,
            drag_factor > 0 ? top : (top + bottom) * 0.5f, drag_factor))
      goto done;
   if (drag_factor > 0)
      factor = drag_factor;
   else
   {
      anchor_x = (left + right) * 0.5f;
      anchor_y = (top + bottom) * 0.5f;
   }
   if (gaps)
   {
      for (i = 0; i < size; i++)
         if (items[i].index == items[i].parent)
            occupied += items[i].end - items[i].start;
      if (units < 3 || end - start < occupied - 0.00001f)
         goto done;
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
            float x, y, w, h;
            item->dx = (item->x - anchor_x) * (factor - 1);
            item->dy = (item->y - anchor_y) * (factor - 1);
            if (editor_gesture && factor > 1 &&
                  (!overlay_editor_bounds(item->index, true, &x, &y, &w, &h) ||
                   x + item->dx < w * factor || x + item->dx > 1 - w * factor ||
                   y + item->dy < h * factor || y + item->dy > 1 - h * factor))
               goto done;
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
            if (gaps)
            {
               float gap = (end - start - occupied) / (units - 1);
               pos = item->start;
               target = start;
               for (j = 0; j < size; j++)
                  if (items[j].index == items[j].parent &&
                        (items[j].start < pos || (items[j].start == pos && j < i)))
                     target += items[j].end - items[j].start + gap;
            }
            else if (edges)
            {
               float anchor = action == OVERLAY_ARRANGE_LEFT || action == OVERLAY_ARRANGE_TOP ?
                     0 : action == OVERLAY_ARRANGE_RIGHT || action == OVERLAY_ARRANGE_BOTTOM ? 1 : 0.5f;
               pos = item->start + anchor * (item->end - item->start);
               target = start + anchor * (end - start);
            }
            else if (action == OVERLAY_ARRANGE_SPACE_X || action == OVERLAY_ARRANGE_SPACE_Y)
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
   if (preview)
   {
      memset(preview, 0, count * sizeof(*preview));
      for (i = 0; i < size; i++)
      {
         preview[items[i].index].included = true;
         preview[items[i].index].dx = items[i].dx;
         preview[items[i].index].dy = items[i].dy;
      }
      ok = true;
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
      if (align || scale || transform)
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
         if (*editor_desc(id, "_layer_group_name"))
         {
            editor_key(key, sizeof(key), id, "_layer_group_name");
            if (!editor_set(key, NULL))
               goto rollback;
         }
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

bool overlay_editor_arrange_preview(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, struct overlay_arrange_preview *preview)
{
   unsigned first, total;
   return preview && action <= OVERLAY_ARRANGE_GAP_Y &&
         editor_arrange(index, marked, count, action, &first, &total, 0, preview);
}

bool overlay_editor_arrange(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, unsigned *first, unsigned *total)
{
   return editor_arrange(index, marked, count, action, first, total, 0, NULL);
}

bool overlay_editor_space_selection(unsigned index, const bool *marked,
      unsigned count, bool horizontal, float factor)
{
   unsigned first, total;
   if (!editor_gesture || !marked || !(factor > 0 && factor <= 400) || factor == 1)
      return false;
   return editor_arrange(index, marked, count, horizontal ?
         OVERLAY_ARRANGE_WIDEN : OVERLAY_ARRANGE_TALLER, &first, &total, factor, NULL);
}

bool overlay_editor_scale_selection(unsigned index, const bool *marked,
      unsigned count, float factor)
{
   unsigned first, total;
   if (!editor_gesture || !marked || !(factor > 0 && factor <= 400) || factor == 1)
      return false;
   return editor_arrange(index, marked, count, factor > 1 ?
         OVERLAY_ARRANGE_GROW : OVERLAY_ARRANGE_SHRINK, &first, &total, factor, NULL);
}
