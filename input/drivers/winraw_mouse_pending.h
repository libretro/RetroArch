#ifndef WINRAW_MOUSE_PENDING_H
#define WINRAW_MOUSE_PENDING_H

#include <retro_atomic.h>

enum winraw_mouse_position_source
{
   WINRAW_MOUSE_DELTA,
   WINRAW_MOUSE_ABSOLUTE,
   WINRAW_MOUSE_CURSOR
};

/* Avoid a locked write for an empty field. A report arriving after a
 * zero load stays pending. For a nonzero field take the current word
 * atomically, including any motion or wheel bits added since the load. */
static INLINE int winraw_mouse_take_pending(retro_atomic_int_t *field)
{
   return retro_atomic_load_relaxed_int(field)
      ? retro_atomic_exchange_int(field, 0) : 0;
}

static INLINE enum winraw_mouse_position_source winraw_mouse_take_position(
      retro_atomic_int_t *cursor, retro_atomic_int_t *absolute)
{
   if (winraw_mouse_take_pending(cursor))
   {
      /* Discarding a superseded flag publishes no payload. */
      retro_atomic_store_relaxed_int(absolute, 0);
      return WINRAW_MOUSE_CURSOR;
   }
   if (winraw_mouse_take_pending(absolute))
      return WINRAW_MOUSE_ABSOLUTE;
   return WINRAW_MOUSE_DELTA;
}

#endif
