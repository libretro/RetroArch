/* Test for input/input_text_slots.h: text an IME has committed, on its
 * way from the window's thread to the frontend's, in slots the key lane
 * marks (input/input_key_lane.h). It includes both headers and drives
 * the very same code.
 *
 * 1. a mark says which slot and how long, for every slot and length;
 * 2. the slots run out and come back: a claim with none free gets
 *    nothing, a freed one is claimed again;
 * 3. four writers at once, each committing texts of 1 to 256 units
 *    through the key lane, one reader taking them: every text arrives
 *    whole or is dropped with its slot given back - none torn, none
 *    twice, each writer's in its order - and at the end every slot is
 *    free.
 *
 * Build with SANITIZER=undefined,address and SANITIZER=thread too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>

#include <libretro.h>
#include <retro_atomic.h>

/* the pause point: a writer that has marked itself stops right after it
 * has seen a slot free, before it claims it, until told to go on */
static retro_atomic_int_t stopped, go_on;
static __thread int stop_me;
#define INPUT_TEXT_SLOTS_AFTER_LOOK(s, i) do { \
   if (stop_me) \
   { \
      retro_atomic_store_release_int(&stopped, 1); \
      while (!retro_atomic_load_acquire_int(&go_on)) \
         sched_yield(); \
   } } while (0)

#include "input/input_key_lane.h"
#include "input/input_text_slots.h"

#define WRITERS 4
#define TEXTS   20000

static unsigned failures;
#define CHECK(cond, msg) do { if (!(cond)) { failures++; \
   printf("FAIL %s\n", msg); } else printf("ok   %s\n", msg); } while (0)

static input_key_lane_t   lane;
static input_text_slots_t slots;

static retro_atomic_int_t writers_done;
static retro_atomic_int_t dropped[WRITERS];
static unsigned           delivered[WRITERS];
static long               last_seq[WRITERS];
static unsigned long      torn, out_of_order, not_marks;

static size_t text_units(unsigned seq)
{
   return 1 + (seq * 37u) % INPUT_TEXT_SLOT_UNITS;
}

/* writer and seq go in the first two units, so two at least */
static size_t text_units_sent(unsigned seq)
{
   size_t units = text_units(seq);
   return units < 2 ? 2 : units;
}

static uint16_t text_unit(unsigned writer, unsigned seq, size_t i)
{
   if (i == 0)
      return (uint16_t)writer;
   if (i == 1)
      return (uint16_t)seq;
   return (uint16_t)(writer * 7919u + seq * 31u + (unsigned)i);
}

/* the reader's: what the frontend's thread does with a mark */
static void deliver(bool down, unsigned code, uint32_t character,
      uint16_t mod, unsigned device)
{
   unsigned slot, writer, seq;
   size_t   units, i;
   const uint16_t *t;
   (void)down; (void)code; (void)mod; (void)device;

   if (!INPUT_TEXT_IS_MARK(character))
   {
      not_marks++;
      return;
   }
   slot  = INPUT_TEXT_MARK_SLOT(character);
   units = INPUT_TEXT_MARK_UNITS(character);
   t     = slots.text[slot];
   writer = t[0];
   seq    = units > 1 ? t[1] : 0;

   if (writer >= WRITERS)
   {
      torn++;
      input_text_slots_free(&slots, slot);
      return;
   }
   if (units != text_units_sent(seq))
      torn++;
   for (i = 0; i < units; i++)
      if (t[i] != text_unit(writer, seq, i))
      {
         torn++;
         break;
      }
   /* seq is 16 bits in the text: compare in that */
   if (last_seq[writer] >= 0
         && (uint16_t)(seq - (unsigned)last_seq[writer]) == 0)
      out_of_order++;
   if (last_seq[writer] >= 0
         && (uint16_t)(seq - (unsigned)last_seq[writer]) > 0x8000u)
      out_of_order++;
   last_seq[writer] = (long)seq;
   delivered[writer]++;
   input_text_slots_free(&slots, slot);
}

static unsigned  late_slot;
static uint16_t *late_text;
static retro_atomic_int_t late_done;

/* a writer that sees the last free slot and is stopped before claiming it */
static void *late_writer(void *arg)
{
   (void)arg;
   stop_me   = 1;
   late_text = input_text_slots_claim(&slots, &late_slot);
   retro_atomic_store_release_int(&late_done, 1);
   return NULL;
}

static void *writer_main(void *arg)
{
   unsigned writer = (unsigned)(size_t)arg;
   unsigned seq;

   for (seq = 0; seq < TEXTS; seq++)
   {
      unsigned  slot;
      size_t    units = text_units_sent(seq), i;
      uint16_t *t     = input_text_slots_claim(&slots, &slot);

      if (!t)
      {
         retro_atomic_fetch_add_int(&dropped[writer], 1);
         sched_yield();
         continue;
      }
      for (i = 0; i < units; i++)
         t[i] = text_unit(writer, seq, i);
      if (!input_key_lane_push(&lane, true, RETROK_UNKNOWN,
               INPUT_TEXT_MARK_OF(slot, units), 0, RETRO_DEVICE_KEYBOARD))
      {
         input_text_slots_free(&slots, slot);
         retro_atomic_fetch_add_int(&dropped[writer], 1);
      }
   }
   retro_atomic_fetch_add_int(&writers_done, 1);
   return NULL;
}

int main(void)
{
   pthread_t th[WRITERS];
   unsigned  i, slot, s, all_free = 1;
   unsigned long total_delivered = 0, total_dropped = 0;
   uint16_t *got[INPUT_TEXT_SLOTS + 1];

   /* 1. marks */
   {
      unsigned bad = 0;
      size_t   u;
      for (s = 0; s < INPUT_TEXT_SLOTS; s++)
         for (u = 1; u <= INPUT_TEXT_SLOT_UNITS; u++)
         {
            uint32_t m = INPUT_TEXT_MARK_OF(s, u);
            if (     !INPUT_TEXT_IS_MARK(m)
                  || INPUT_TEXT_MARK_SLOT(m)  != s
                  || INPUT_TEXT_MARK_UNITS(m) != u)
               bad++;
         }
      CHECK(!bad, "a mark gives back its slot and length, for every one");
      CHECK(!INPUT_TEXT_IS_MARK(0x40000000u | 0x4F60)
            && !INPUT_TEXT_IS_MARK(0x80000000u)
            && !INPUT_TEXT_IS_MARK('a'),
            "a character or a composition is no mark");
   }

   /* 2. running out and coming back */
   for (i = 0; i < INPUT_TEXT_SLOTS; i++)
      got[i] = input_text_slots_claim(&slots, &slot);
   got[INPUT_TEXT_SLOTS] = input_text_slots_claim(&slots, &slot);
   {
      unsigned distinct = 1;
      for (i = 0; i < INPUT_TEXT_SLOTS; i++)
         for (s = i + 1; s < INPUT_TEXT_SLOTS; s++)
            if (!got[i] || got[i] == got[s])
               distinct = 0;
      CHECK(distinct, "each slot claimed once while all are taken");
   }
   CHECK(!got[INPUT_TEXT_SLOTS], "no slot when all are taken");
   input_text_slots_free(&slots, 2);
   CHECK(input_text_slots_claim(&slots, &slot) == slots.text[2]
         && slot == 2, "a freed slot is claimed again");
   for (i = 0; i < INPUT_TEXT_SLOTS; i++)
      input_text_slots_free(&slots, i);

   /* 2b. two writers for one slot: the one that saw it free first but
    * claims it second gets nothing */
   {
      pthread_t late;
      unsigned  other;
      uint16_t *mine;
      /* all taken but the last */
      for (i = 0; i + 1 < INPUT_TEXT_SLOTS; i++)
         input_text_slots_claim(&slots, &other);
      pthread_create(&late, NULL, late_writer, NULL);
      /* it stops at the free slot - or there is none, and it is done */
      while (     !retro_atomic_load_acquire_int(&stopped)
               && !retro_atomic_load_acquire_int(&late_done))
         sched_yield();
      mine = input_text_slots_claim(&slots, &other);
      retro_atomic_store_release_int(&go_on, 1);
      pthread_join(late, NULL);
      CHECK(mine == slots.text[INPUT_TEXT_SLOTS - 1] && !late_text,
            "a slot two writers saw free goes to the one that claimed it");
      for (i = 0; i < INPUT_TEXT_SLOTS; i++)
         input_text_slots_free(&slots, i);
   }

   /* 3. four writers, one reader */
   for (i = 0; i < WRITERS; i++)
      last_seq[i] = -1;
   for (i = 0; i < WRITERS; i++)
      pthread_create(&th[i], NULL, writer_main, (void*)(size_t)i);
   while (retro_atomic_load_acquire_int(&writers_done) < WRITERS)
      input_key_lane_take(&lane, deliver);
   for (i = 0; i < WRITERS; i++)
      pthread_join(th[i], NULL);
   input_key_lane_take(&lane, deliver);

   for (i = 0; i < WRITERS; i++)
   {
      total_delivered += delivered[i];
      total_dropped   += (unsigned)retro_atomic_load_relaxed_int(&dropped[i]);
      if (delivered[i] + (unsigned)retro_atomic_load_relaxed_int(&dropped[i])
            != TEXTS)
         failures++, printf("FAIL writer %u: %u delivered + %d dropped"
               " != %u\n", i, delivered[i],
               retro_atomic_load_relaxed_int(&dropped[i]), TEXTS);
   }
   for (i = 0; i < INPUT_TEXT_SLOTS; i++)
      if (retro_atomic_load_relaxed_int(&slots.busy[i]))
         all_free = 0;

   printf("     %lu texts delivered, %lu dropped (no slot or lane full)\n",
         total_delivered, total_dropped);
   CHECK(total_delivered > 0, "texts got through");
   CHECK(!torn, "every text arrived whole, as its writer wrote it");
   CHECK(!out_of_order, "each writer's texts in its order, none twice");
   CHECK(!not_marks, "nothing but marks came through");
   CHECK(all_free, "every slot free at the end");

   printf("%s text_slots_test\n", failures ? "FAIL" : "PASS");
   return failures ? 1 : 0;
}
