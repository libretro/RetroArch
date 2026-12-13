/* cocoa_key_state_test.c -- key presses and releases, through the
 * Cocoa input driver's key state.
 *
 * Key events arrive between run loop iterations; every keyboard read
 * in a frame must see the keys as they were at the poll.
 *
 * The claims:
 *
 *   1. A change is not seen by the reads until the poll, and is seen
 *      after it; the event side sees it at once.
 *   2. Between two polls only the last change of a key counts: a press
 *      and its release leave the key up, a release and a new press
 *      leave it down, and keys do not mix.
 *   3. A release of every held key (the driver's reset) is seen at the
 *      next poll, not before.
 *   4. Every code below 256 is its own bit, across the word edges.
 *   5. Clearing leaves no key down on either side.
 *
 * The state is the driver's own, from cocoa_key_state.h; the driver
 * itself only builds against the Apple SDKs, so its wiring is not
 * exercised here. A sabotage mode writes the polled state as the event
 * arrives and is asserted to be caught. */

#include <stdio.h>
#include <string.h>

#include <boolean.h>

#include "cocoa_key_state.h"

#define MAX_KEYS 256

static cocoa_key_state_t keys;
static unsigned failures;
static bool sabotage_live = false;

#define CHECK(cond, msg) do { if (!(cond)) { \
   if (!sabotage_live) printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
   failures++; } } while (0)

#define POLLED(code) (COCOA_KEY_POLLED(keys, code) != 0)
#define LIVE(code)   (COCOA_KEY_LIVE(keys, code) != 0)

/* A key event, as the driver takes it. */
static void event(unsigned code, bool down)
{
   COCOA_KEY_WRITE(keys, code, down);
   if (sabotage_live)
   {
      if (down)
         BIT256_SET(keys.polled, code);
      else
         BIT256_CLEAR(keys.polled, code);
   }
}

static void poll(void)
{
   COCOA_KEY_POLL(keys);
}

static void claim_seen_at_poll(void)
{
   COCOA_KEY_CLEAR(keys);
   event(82, true);
   CHECK(!POLLED(82), "a press was seen before the poll");
   CHECK(LIVE(82), "the event side did not see a press");
   poll();
   CHECK(POLLED(82), "a press was not seen after the poll");
   event(82, false);
   CHECK(POLLED(82), "a release was seen before the poll");
   CHECK(!LIVE(82), "the event side did not see a release");
   poll();
   CHECK(!POLLED(82), "a release was not seen after the poll");
}

static void claim_last_change(void)
{
   COCOA_KEY_CLEAR(keys);
   event(10, true);
   event(10, false);
   poll();
   CHECK(!POLLED(10), "a press and its release left the key down");

   event(11, true);
   poll();
   event(11, false);
   event(11, true);
   poll();
   CHECK(POLLED(11), "a release and a new press left the key up");

   event(12, true);
   event(13, true);
   event(12, false);
   poll();
   CHECK(!POLLED(12) && POLLED(13), "two keys' changes were mixed up");
}

static void claim_reset(void)
{
   unsigned i;
   COCOA_KEY_CLEAR(keys);
   event(4, true);
   event(225, true);
   poll();
   event(30, true);
   for (i = 1; i < MAX_KEYS; i++)
      if (LIVE(i))
         event(i, false);
   CHECK(POLLED(4) && POLLED(225), "a reset was seen before the poll");
   poll();
   for (i = 0; i < MAX_KEYS; i++)
      CHECK(!POLLED(i), "a key was down after a reset's poll");
}

static void claim_every_code(void)
{
   unsigned i;
   COCOA_KEY_CLEAR(keys);
   for (i = 0; i < MAX_KEYS; i++)
   {
      unsigned j;
      event(i, true);
      poll();
      for (j = 0; j < MAX_KEYS; j++)
         CHECK(POLLED(j) == (j == i), "a code's bit was not its own");
      event(i, false);
      poll();
   }
}

static void claim_clear(void)
{
   unsigned i;
   COCOA_KEY_CLEAR(keys);
   event(31, true);
   event(32, true);
   poll();
   event(255, true);
   COCOA_KEY_CLEAR(keys);
   for (i = 0; i < MAX_KEYS; i++)
      CHECK(!POLLED(i) && !LIVE(i), "a key was down after clearing");
}

static void run_claims(void)
{
   claim_seen_at_poll();
   claim_last_change();
   claim_reset();
   claim_every_code();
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
