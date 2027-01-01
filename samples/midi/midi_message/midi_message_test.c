/* The messages midi/midi_message.h makes of the bytes a core writes:
 * running status, real-time bytes in the middle of others, SysEx ended,
 * cut short and too long, and bytes that belong to nothing. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../midi/midi_message.h"

size_t midi_driver_get_event_size(uint8_t status)
{
   static const uint8_t sys[16] = { 0, 2, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
   if (status < 0x80)
      return 0;
   if (status >= 0xF0)
      return sys[status & 15];
   return ((status & 0xE0) == 0xC0) ? 2 : 3;
}

static unsigned failures;

/* in and want are hex bytes; messages in want are split by '|'. */
static void expect(const char *what, const char *in, const char *want)
{
   uint8_t *data = (uint8_t*)malloc(8);   /* a SysEx of eight fits */
   char got[256] = "";
   midi_message_t m;
   midi_event_t ev;
   const char *p;
   midi_message_init(&m, data, 8);
   for (p = in; *p; p += strspn(p, " "))
   {
      size_t i;
      uint8_t byte = (uint8_t)strtoul(p, (char**)&p, 16);
      if (!midi_message_put(&m, byte, 10, &ev))
         continue;
      if (*got)
         strcat(got, "|");
      for (i = 0; i < ev.data_size; i++)
         sprintf(got + strlen(got), i ? " %02X" : "%02X", ev.data[i]);
   }
   if (strcmp(got, want))
   {
      failures++;
      printf("FAIL %s:\n  got  %s\n  want %s\n", what, got, want);
   }
   free(data);
}

int main(void)
{
   uint8_t data[8];
   uint32_t time = 0;
   unsigned i;
   midi_message_t m;
   midi_event_t ev;

   expect("whole messages", "90 3C 64 C1 05 E2 00 40", "90 3C 64|C1 05|E2 00 40");
   expect("running status", "90 3C 64 3C 00 40 64 C1 05 06",
         "90 3C 64|90 3C 00|90 40 64|C1 05|C1 06");
   expect("data before any status", "3C 64 90 3C 64", "90 3C 64");
   expect("a clock inside a note", "90 F8 3C FE 64 3E 64",
         "F8|FE|90 3C 64|90 3E 64");
   expect("a clock inside a SysEx", "F0 7E F8 7F 09 01 F7",
         "F8|F0 7E 7F 09 01 F7");
   expect("a SysEx ends running status", "90 3C 64 F0 01 F7 3C 64",
         "90 3C 64|F0 01 F7");
   expect("a SysEx cut short", "F0 01 02 90 3C 64", "90 3C 64");
   expect("a SysEx that just fits", "F0 1 2 3 4 5 6 F7", "F0 01 02 03 04 05 06 F7");
   expect("a SysEx too long", "F0 1 2 3 4 5 6 7 8 9 F7 90 3C 64", "90 3C 64");
   expect("an end of nothing", "F7 90 3C 64 F7", "90 3C 64");
   expect("a message cut short", "90 3C 80 3C 40", "80 3C 40");
   expect("system common", "F3 05 F6 F2 01 02", "F3 05|F6|F2 01 02");

   /* The time of every byte is in one message or another. */
   midi_message_init(&m, data, sizeof(data));
   srand(1);
   for (i = 1; i <= 100000; i++)
   {
      if (midi_message_put(&m, (uint8_t)rand(), 10, &ev))
      {
         time += ev.delta_time;
         if (time != i * 10 || !ev.data_size || ev.data_size > sizeof(data)
               || !(ev.data[0] & 0x80))
         {
            failures++;
            printf("FAIL byte %u: time %u, size %u\n", i, time,
                  (unsigned)ev.data_size);
            break;
         }
      }
   }

   if (failures)
      return 1;
   puts("PASS");
   return 0;
}
