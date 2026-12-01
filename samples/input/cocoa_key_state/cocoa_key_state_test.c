/* cocoa_key_state_test.c -- key presses and releases, through the
 * queue that holds the Cocoa input driver's key state to the poll.
 *
 * The bug this pins (issue #20210): Cocoa wrote a key's state as its
 * event arrived, between run loop iterations. In-game the poll runs
 * inside the core's frame, after the frontend's hotkey checks, so a key
 * read live and the poll's list of the bound keys disagreed for a frame
 * after every press and release: a Menu Toggle sharing a key with
 * Hotkey Enable opened the menu on the press.
 *
 * The claims:
 *
 *   1. A change is not seen until the poll, and is seen after it.
 *   2. Changes between two polls are applied in the order they came:
 *      a press and its release leave the key up, a release and a new
 *      press leave it down.
 *   3. A full queue applies its oldest change at once and keeps the
 *      rest for the poll; after the poll the state is as if nothing
 *      had overflowed.
 *   4. Clearing drops what is queued and leaves the state alone.
 *
 * The queue is the driver's own, from cocoa_key_state.h. A sabotage
 * mode writes the state as the event arrives, as the driver did, and
 * is asserted to be caught. */

#include <stdio.h>
#include <string.h>

#include <boolean.h>

#include "cocoa_key_state.h"

#define MAX_KEYS 256

static bool state[MAX_KEYS];
static cocoa_key_queue_t queue;
static unsigned failures;
static bool sabotage_live = false;

#define CHECK(cond, msg) do { if (!(cond)) { \
   if (!sabotage_live) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
   failures++; } } while (0)

static void reset(void)
{
   memset(state, 0, sizeof(state));
   cocoa_key_queue_clear(&queue);
}

/* A key event, as the driver takes it. */
static void event(unsigned code, bool down)
{
   if (sabotage_live)
      state[code] = down;
   cocoa_key_queue_push(&queue, state, code, down);
}

static void poll(void)
{
   cocoa_key_queue_apply(&queue, state);
}

static void claim_seen_at_poll(void)
{
   reset();
   event(82, true);
   CHECK(!state[82], "a press was seen before the poll");
   poll();
   CHECK(state[82], "a press was not seen after the poll");
   event(82, false);
   CHECK(state[82], "a release was seen before the poll");
   poll();
   CHECK(!state[82], "a release was not seen after the poll");
}

static void claim_order(void)
{
   reset();
   event(10, true);
   event(10, false);
   poll();
   CHECK(!state[10], "a press and its release left the key down");

   state[11] = true;
   event(11, false);
   event(11, true);
   poll();
   CHECK(state[11], "a release and a new press left the key up");

   event(12, true);
   event(13, true);
   event(12, false);
   poll();
   CHECK(!state[12] && state[13], "two keys' changes were mixed up");
}

static void claim_overflow(void)
{
   unsigned i;
   reset();
   for (i = 0; i < COCOA_KEY_QUEUE_SIZE; i++)
      event(i, true);
   CHECK(!state[0], "a change was applied before the queue was full");
   event(COCOA_KEY_QUEUE_SIZE, true);
   CHECK(state[0], "a full queue did not apply its oldest change");
   CHECK(!state[1], "a full queue applied more than its oldest change");
   poll();
   for (i = 0; i <= COCOA_KEY_QUEUE_SIZE; i++)
      CHECK(state[i], "a change was lost past a full queue");
}

static void claim_clear(void)
{
   reset();
   state[20] = true;
   event(20, false);
   event(21, true);
   cocoa_key_queue_clear(&queue);
   CHECK(state[20] && !state[21], "clearing touched the state");
   poll();
   CHECK(state[20] && !state[21], "clearing did not drop the queue");
}

static void run_claims(void)
{
   claim_seen_at_poll();
   claim_order();
   claim_overflow();
   claim_clear();
}

int main(void)
{
   unsigned caught;

   run_claims();
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }

   sabotage_live = true;
   run_claims();
   caught        = failures;
   sabotage_live = false;
   if (!caught)
   {
      printf("FAIL: the state written as events arrive was not caught\n");
      return 1;
   }

   printf("PASS cocoa_key_state_test\n");
   return 0;
}
