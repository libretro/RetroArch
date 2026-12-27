#ifndef GFX_WIDGET_MESSAGE_GATE_H
#define GFX_WIDGET_MESSAGE_GATE_H

#include <stddef.h>
#include <retro_atomic.h>

/* Bound the producer scan before taking the gate. If the first excluded
 * byte continues a UTF-8 character, omit its partial prefix too. */
static size_t widget_message_length(const char *text, size_t limit)
{
   size_t len = 0;
   if (!text)
      return 0;
   while (len < limit && text[len])
      len++;
   if (len == limit)
      while (len && ((unsigned char)text[len] & 0xc0) == 0x80)
         len--;
   return len;
}

/* Multiple writers, one widget owner. Hold only while updating bounded
 * pending data or swapping slots. Never allocate, draw or call callbacks
 * inside the gate. The frame loop skips a busy writer until next frame. */
enum { WIDGET_MSG_EMPTY, WIDGET_MSG_READY, WIDGET_MSG_BUSY };

static int widget_message_acquire(retro_atomic_int_t *gate)
{
   int status;
   do
   {
      status = retro_atomic_load_relaxed_int(gate);
   } while (status == WIDGET_MSG_BUSY ||
         !retro_atomic_cas_int(gate, status, WIDGET_MSG_BUSY));
   return status;
}

static int widget_message_try_take(retro_atomic_int_t *gate)
{
   return retro_atomic_load_relaxed_int(gate) == WIDGET_MSG_READY &&
         retro_atomic_cas_int(gate, WIDGET_MSG_READY, WIDGET_MSG_BUSY);
}

#endif
