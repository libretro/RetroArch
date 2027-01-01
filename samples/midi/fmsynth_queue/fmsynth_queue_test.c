/* The FM synth's MIDI event queue, between the threads that write
 * events and the audio thread that renders.
 *
 * - Events reach the renderer whole and in each writer's order, with
 *   one writer or two, while it renders as fast as it can.
 * - A ring that fills between blocks loses its oldest events, never
 *   the newest: a note-off sent last is applied and no voice is left
 *   on.
 * - The renderer stops at a slot a writer has claimed and not yet
 *   filled, and takes it, then the rest, in order once it is.
 * - Under writers that never pause, every event is either applied or
 *   counted as dropped - none is lost unseen, none applied twice.
 * - Nothing is logged from the audio thread; dropped events are
 *   reported once, at teardown.
 *
 * Channel volume (CC7) carries the order: each writer sends rising
 * values on its own channels, so a value going backwards is an event
 * out of order, and one on a channel or controller nobody wrote is a
 * torn event. The driver is included for its statics. */

#include <stdio.h>
#include <stdarg.h>
#include <signal.h>
#include <unistd.h>

#include <rthreads/rthreads.h>

#include "../../../midi/drivers/fmsynth_midi.c"

static int warnings;
void RARCH_WARN(const char *fmt, ...) { (void)fmt; warnings++; }
bool midi_device_names_append(struct midi_device_names *names, const char *name)
{
   (void)names;
   (void)name;
   return true;
}

static unsigned failures;
#define CHECK(cond, ...) \
   do { if (!(cond)) { printf("FAIL line %d: ", __LINE__); \
        printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static void watchdog(int sig)
{
   (void)sig;
   printf("FAIL: hung\n");
   fflush(stdout);
   _exit(1);
}

static void send(fmsynth_t *fm, uint8_t a, uint8_t b, uint8_t c)
{
   uint8_t     data[3];
   midi_event_t ev;
   data[0]       = a;
   data[1]       = b;
   data[2]       = c;
   ev.data       = data;
   ev.data_size  = 3;
   ev.delta_time = 0;
   midi_fmsynth.write(fm, &ev);
}

static unsigned active_voices(fmsynth_t *fm)
{
   unsigned i, n = 0;
   for (i = 0; i < FMSYNTH_MAX_VOICES; i++)
      if (fm->voices[i].active)
         n++;
   return n;
}

/* ---- writers and the renderer, at once ---- */

#define VALUES 127   /* CC7 values 1..127 per channel */

typedef struct
{
   fmsynth_t *fm;
   unsigned   first, count;   /* channels */
} writer_t;

static retro_atomic_int_t writers_done;

static void writer(void *data)
{
   writer_t *w = (writer_t*)data;
   unsigned v, c;
   for (v = 1; v <= VALUES; v++)
   {
      for (c = w->first; c < w->first + w->count; c++)
         send(w->fm, (uint8_t)(0xB0 | c), 7, (uint8_t)v);
      if (!(v & 15))
         usleep(50);
   }
   retro_atomic_fetch_add_int(&writers_done, 1);
}

static void case_concurrent(unsigned nwriters)
{
   static float out[2 * 64];
   writer_t  w[2];
   sthread_t *t[2];
   unsigned  i, c, blocks = 0, backwards = 0, torn = 0;
   uint8_t   last[FMSYNTH_NUM_CHANNELS];
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);

   for (c = 0; c < FMSYNTH_NUM_CHANNELS; c++)
   {
      fm->volume[c] = 0;
      last[c]       = 0;
   }
   retro_atomic_store_release_int(&writers_done, 0);
   for (i = 0; i < nwriters; i++)
   {
      w[i].fm    = fm;
      w[i].count = FMSYNTH_NUM_CHANNELS / nwriters;
      w[i].first = i * w[i].count;
      t[i]       = sthread_create(writer, &w[i]);
   }

   /* The audio thread: render, look, render. */
   for (;;)
   {
      bool done = retro_atomic_load_acquire_int(&writers_done)
         == (int)nwriters;
      midi_fmsynth.render(fm, out, 64, 48000);
      blocks++;
      for (c = 0; c < FMSYNTH_NUM_CHANNELS; c++)
      {
         if (fm->volume[c] < last[c])
            backwards++;
         if (fm->volume[c] > VALUES)
            torn++;
         last[c] = fm->volume[c];
      }
      /* the controllers nobody wrote stay as they were */
      for (c = 0; c < FMSYNTH_NUM_CHANNELS; c++)
         if (fm->expression[c] != 127 || fm->pan[c] != 64)
            torn++;
      if (done)
         break;
   }
   for (i = 0; i < nwriters; i++)
      sthread_join(t[i]);
   midi_fmsynth.render(fm, out, 64, 48000);

   CHECK(!backwards, "%u volume steps went backwards (%u writer(s))",
         backwards, nwriters);
   CHECK(!torn, "%u torn events (%u writer(s))", torn, nwriters);
   for (c = 0; c < FMSYNTH_NUM_CHANNELS; c++)
      CHECK(fm->volume[c] == VALUES,
            "channel %u ended at %u, not the last value sent", c,
            fm->volume[c]);
   CHECK(!warnings, "the audio thread logged");
   printf("ok    %u writer(s), %u blocks rendered alongside\n",
         nwriters, blocks);
   midi_fmsynth.free(fm);
   warnings = 0;
}

/* ---- every event applied or counted dropped ---- */

#define STRESS_NOTES 20000

static void note_writer(void *data)
{
   writer_t *w = (writer_t*)data;
   unsigned i;
   for (i = 0; i < STRESS_NOTES; i++)
      send(w->fm, (uint8_t)(0x90 | w->first), (uint8_t)(36 + (i % 48)), 100);
   retro_atomic_fetch_add_int(&writers_done, 1);
}

static void case_stress(void)
{
   static float out[2 * 16];
   writer_t  w[2];
   sthread_t *t[2];
   unsigned  i, applied, dropped;
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);

   retro_atomic_store_release_int(&writers_done, 0);
   for (i = 0; i < 2; i++)
   {
      w[i].fm    = fm;
      w[i].first = i ? 3 : 1;
      w[i].count = 1;
      t[i]       = sthread_create(note_writer, &w[i]);
   }
   while (retro_atomic_load_acquire_int(&writers_done) < 2)
      midi_fmsynth.render(fm, out, 16, 48000);
   for (i = 0; i < 2; i++)
      sthread_join(t[i]);
   midi_fmsynth.render(fm, out, 16, 48000);

   /* a note-on that is applied takes a voice and counts one */
   applied = fm->note_counter;
   dropped = (unsigned)retro_atomic_load_acquire_int(&fm->event_dropped);
   CHECK(applied + dropped == 2 * STRESS_NOTES,
         "%u applied + %u dropped of %u sent", applied, dropped,
         2 * STRESS_NOTES);
   CHECK(!warnings, "the audio thread logged");
   printf("ok    unthrottled writers: %u applied, %u dropped\n",
         applied, dropped);
   midi_fmsynth.free(fm);
   warnings = 0;
}

/* ---- a slot a writer has claimed and not finished ---- */

static void case_unfinished(void)
{
   static float out[2 * 16];
   fmsynth_t *fm   = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   /* A writer takes its number and is held before it fills the slot. */
   unsigned  n     = (unsigned)retro_atomic_fetch_add_int(&fm->event_head, 1);
   unsigned  slot  = n % FMSYNTH_EVENT_QUEUE;
   uint32_t  words[FMSYNTH_EVENT_MAX / 4];
   uint8_t   msg[3] = { 0x92, 40, 100 };
   unsigned  i;

   retro_atomic_store_release_int(&fm->event_slot[slot].seq, (int)(n * 2u + 1u));
   /* Others write after it, and finish. */
   send(fm, 0x92, 41, 100);
   send(fm, 0x92, 42, 100);
   midi_fmsynth.render(fm, out, 16, 48000);
   CHECK(fm->note_counter == 0,
         "%u events were applied past one not yet written", fm->note_counter);

   /* It finishes: all three, in order. */
   memset(words, 0, sizeof(words));
   memcpy(words, msg, sizeof(msg));
   retro_atomic_store_relaxed_int(&fm->event_slot[slot].len, 3);
   for (i = 0; i < FMSYNTH_EVENT_MAX / 4; i++)
      retro_atomic_store_relaxed_int(&fm->event_slot[slot].data[i], (int)words[i]);
   retro_atomic_store_release_int(&fm->event_slot[slot].seq, (int)(n * 2u + 2u));
   midi_fmsynth.render(fm, out, 16, 48000);
   CHECK(fm->note_counter == 3, "%u of 3 applied once written",
         fm->note_counter);
   for (i = 0; i < FMSYNTH_MAX_VOICES; i++)
      if (fm->voices[i].active && fm->voices[i].note == 40)
         CHECK(fm->voices[i].age == 1,
               "the event written last but claimed first was not applied first");
   CHECK(!retro_atomic_load_acquire_int(&fm->event_dropped),
         "an event that was only late was counted as dropped");
   midi_fmsynth.free(fm);
   warnings = 0;
   printf("ok    the renderer waits for a slot still being written\n");
}

/* ---- a full ring keeps the newest ---- */

static void case_overflow(void)
{
   static float out[2 * 64];
   unsigned  i;
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);

   /* note on, a ring and a half of controllers, note off - all before
    * the next block */
   send(fm, 0x90, 60, 100);
   for (i = 0; i < FMSYNTH_EVENT_QUEUE + FMSYNTH_EVENT_QUEUE / 2; i++)
      send(fm, 0xB1, 7, (uint8_t)(i & 0x7F));
   send(fm, 0x80, 60, 0);
   midi_fmsynth.render(fm, out, 64, 48000);

   CHECK(!active_voices(fm), "the note-off sent last was lost: %u voice(s) on",
         active_voices(fm));
   CHECK(fm->volume[1] == (uint8_t)((FMSYNTH_EVENT_QUEUE
               + FMSYNTH_EVENT_QUEUE / 2 - 1) & 0x7F),
         "the newest controller value was not applied");
   CHECK((unsigned)retro_atomic_load_acquire_int(&fm->event_dropped)
         == FMSYNTH_EVENT_QUEUE / 2 + 2,
         "%d dropped, not the %u oldest",
         retro_atomic_load_acquire_int(&fm->event_dropped),
         FMSYNTH_EVENT_QUEUE / 2 + 2);
   CHECK(!warnings, "rendering logged the drops");
   midi_fmsynth.free(fm);
   CHECK(warnings == 1, "teardown reported the drops %d time(s), not once",
         warnings);
   warnings = 0;
   printf("ok    a full ring keeps the newest, reported at teardown\n");
}

/* A note let go before it has died down to its sustain level, which for
 * a piano is silence, ends as any other does, and the synth then has
 * nothing to say and holds nothing back. */
static void case_release(void)
{
   static float out[1600];
   unsigned program, k, hung = 0;
   for (program = 0; program < 128; program++)
   {
      bool sounds   = true;
      fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      send(fm, 0xC0, (uint8_t)program, 0);
      send(fm, 0x90, 60, 100);
      for (k = 0; k < 6; k++)
         midi_fmsynth.render(fm, out, 800, 48000);
      CHECK(active_voices(fm) == 1, "program %u does not sound", program);
      send(fm, 0x80, 60, 0);
      for (k = 0; k < 600; k++)
         sounds = midi_fmsynth.render(fm, out, 800, 48000);
      hung += active_voices(fm) != 0;
      CHECK(!sounds && !fm->dc_y[0] && !fm->dc_y[1],
            "program %u: not idle 10 s after the note", program);
      midi_fmsynth.free(fm);
   }
   CHECK(!hung, "%u programs hang when let go early", hung);
   printf("ok    every program ends when its note is let go\n");
}

static void quiet_after(fmsynth_t *fm, const char *what)
{
   static float out[1600];
   unsigned k;
   for (k = 0; k < 600; k++)
      midi_fmsynth.render(fm, out, 800, 48000);
   CHECK(!active_voices(fm), "%s: %u voice(s) hang", what, active_voices(fm));
   midi_fmsynth.free(fm);
}

/* Every key let go is let go, whatever else has its number. */
static void case_keys(void)
{
   static float out[1600];
   unsigned i;
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   send(fm, 0xC0, 48, 0);
   for (i = 0; i < 8; i++)
   {
      send(fm, 0x90, 60, 100);
      midi_fmsynth.render(fm, out, 800, 48000);
      send(fm, 0x80, 60, 0);
      midi_fmsynth.render(fm, out, 800, 48000);
   }
   quiet_after(fm, "a key repeated before it has died away");

   fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   send(fm, 0xC0, 48, 0);
   send(fm, 0x90, 60, 100);
   midi_fmsynth.render(fm, out, 800, 48000);
   send(fm, 0x90, 60, 100);
   midi_fmsynth.render(fm, out, 800, 48000);
   send(fm, 0x80, 60, 0);
   quiet_after(fm, "two strikes and one release");

   for (i = 0; i < 2; i++)
   {
      unsigned k;
      fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      send(fm, 0xC0, 16, 0);
      send(fm, 0xB0, 64, 127);
      for (k = 0; k < 3; k++)
      {
         send(fm, 0x90, 60, 100);
         midi_fmsynth.render(fm, out, 800, 48000);
         send(fm, 0x80, 60, 0);
         midi_fmsynth.render(fm, out, 800, 48000);
      }
      for (k = 0; k < 100; k++)
         midi_fmsynth.render(fm, out, 800, 48000);
      CHECK(active_voices(fm) == 1, "the pedal holds %u voices", active_voices(fm));
      send(fm, 0xB0, i ? 121 : 64, 0);
      quiet_after(fm, i ? "controllers reset with the pedal down" : "pedal up");
   }

   fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   send(fm, 0xB0, 101, 0);
   send(fm, 0xB0, 100, 0);
   send(fm, 0xB0, 6, 12);
   send(fm, 0xB0, 99, 1);
   send(fm, 0xB0, 98, 8);
   send(fm, 0xB0, 6, 64);
   midi_fmsynth.render(fm, out, 800, 48000);
   CHECK(fm->bend_range[0] == 12, "an NRPN's data set the bend range to %d",
         fm->bend_range[0]);
   midi_fmsynth.free(fm);
   printf("ok    repeated keys, the pedal and the controllers let go\n");
}

/* The voice engine against the plain loop it stands for, a sample and an
 * operator at a time in double. */
static void case_engine(void)
{
   static float gain_l[FMSYNTH_OPS], gain_r[FMSYNTH_OPS];
   unsigned program;
   double worst  = 0.0;
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   for (program = 0; program < 128; program++)
   {
      fmsynth_voice_t v;
      const fmsynth_patch_t *pt = fmsynth_patch_for_program(program);
      float full[FMSYNTH_OPS];
      double from[FMSYNTH_OPS];
      double phase[FMSYNTH_OPS] = {0}, last[FMSYNTH_OPS] = {0};
      unsigned j, c, i, k;
      memset(&v, 0, sizeof(v));
      v.patch = pt;
      v.fresh = 1;
      for (c = 0; c < pt->nconn; c++)
         CHECK(pt->conn[c].from >= pt->conn[c].to,
               "program %u: operator %u drives a later one", program,
               pt->conn[c].from);
      for (j = 0; j < pt->nops; j++)
      {
         /* 2^-20 of a cycle a sample, which both sides hold exactly. */
         v.op_inc_c[j] = (uint32_t)(3000 + 7919 * j + 40 * program) << 12;
         v.op_amp[j]   = pt->op[j].amp;
         /* A strong push on itself is chaotic, and parts any two runs that
          * differ in the last bit: hold it to where it settles. */
         for (c = 0; c < pt->nconn; c++)
            if (     pt->conn[c].to == j && pt->conn[c].from == j
                  && v.op_amp[j] > 0.1f / pt->conn[c].depth)
               v.op_amp[j] = 0.1f / pt->conn[c].depth;
         full[j]       = v.op_amp[j];
         gain_l[j]     = 0.25f + 0.125f * j;
         gain_r[j]     = 1.0f - 0.125f * j;
      }
      for (k = 0; k < 40; k++)
      {
         /* The last step of a block may be any length. */
         unsigned n = (k & 3) == 3 ? 1 + (k * 5) % 31 : FMSYNTH_CONTROL;
         float out[2 * FMSYNTH_CONTROL] = {0};
         for (j = 0; j < pt->nops; j++)
         {
            from[j]        = v.op_amp[j];
            v.op_amp_to[j] = full[j] * (float)((k + j) % 5) * 0.25f;
         }
         fmsynth_run_voice(&v, out, gain_l, gain_r, n);
         for (i = 0; i < n; i++)
         {
            double mod[FMSYNTH_OPS] = {0}, l = 0.0, r = 0.0;
            for (c = 0; c < pt->nconn; c++)
               mod[pt->conn[c].to] += pt->conn[c].depth * last[pt->conn[c].from];
            for (j = 0; j < pt->nops; j++)
            {
               last[j]   = sin(6.283185307179586 * (phase[j] + mod[j]))
                  * (from[j] + (v.op_amp_to[j] - from[j]) * (i + 1) / n);
               phase[j] += v.op_inc_c[j] / 4294967296.0;
               if (pt->op[j].carrier)
               {
                  l += last[j] * gain_l[j];
                  r += last[j] * gain_r[j];
               }
            }
            l = fabs(l - out[2 * i]);
            r = fabs(r - out[2 * i + 1]);
            worst = l > worst ? l : worst;
            worst = r > worst ? r : worst;
         }
      }
   }
   CHECK(worst < 5e-5, "the engine is %g off the plain loop", worst);
   midi_fmsynth.free(fm);
   printf("ok    the voice engine is the plain loop, to %.1e\n", worst);
}

static void sysex(fmsynth_t *fm, const uint8_t *data, size_t size)
{
   midi_event_t ev;
   ev.data       = (uint8_t*)data;
   ev.data_size  = size;
   ev.delta_time = 0;
   midi_fmsynth.write(fm, &ev);
}

/* The largest second difference of the left channel: a jump in the
 * middle of a wave stands far above the wave's own. */
static float jump(const float *out, unsigned frames)
{
   unsigned i;
   float most = 0.0f;
   for (i = 2; i < frames; i++)
   {
      float d = fabsf(out[2 * i] - 2.0f * out[2 * i - 2] + out[2 * i - 4]);
      most    = d > most ? d : most;
   }
   return most;
}

/* The resets a song opens with, the frontend's volume, and changes of
 * level without a click. */
static void case_system(void)
{
   static const uint8_t gm[]   = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
   static const uint8_t gs[]   = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00,
      0x7F, 0x00, 0x41, 0xF7 };
   static const uint8_t xg[]   = { 0xF0, 0x43, 0x10, 0x4C, 0x00, 0x00, 0x7E,
      0x00, 0xF7 };
   static const uint8_t rst[]  = { 0xFF };
   static const uint8_t gs_reverb[] = { 0xF0, 0x41, 0x10, 0x42, 0x12, 0x40,
      0x01, 0x33, 0x00, 0x0C, 0xF7 };
   static const struct { const uint8_t *data; size_t size; bool resets; } msg[] = {
      { gm, sizeof(gm), true }, { gs, sizeof(gs), true }, { xg, sizeof(xg), true },
      { rst, sizeof(rst), true }, { gs_reverb, sizeof(gs_reverb), false }
   };
   static float out[2][1600], joined[1600];
   uint8_t volume[8] = { 0xF0, 0x7F, 0x7F, 0x04, 0x01, 0, 32, 0xF7 };
   fmsynth_t *fm;
   unsigned i, k, n;
   float worst = 0.0f;

   for (i = 0; i < sizeof(msg) / sizeof(msg[0]); i++)
   {
      fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      send(fm, 0xC2, 16, 0);
      send(fm, 0xB2, 7, 3);
      send(fm, 0xB2, 64, 127);
      send(fm, 0x92, 60, 100);
      send(fm, 0x82, 60, 0);
      sysex(fm, msg[i].data, msg[i].size);
      for (k = 0; k < 600; k++)
         midi_fmsynth.render(fm, out[0], 800, 48000);
      CHECK((active_voices(fm) == 0) == msg[i].resets
            && (fm->program[2] == 0) == msg[i].resets
            && (fm->volume[2] == 100) == msg[i].resets,
            "message %u: %u voice(s), program %u, volume %u", i,
            active_voices(fm), fm->program[2], fm->volume[2]);
      midi_fmsynth.free(fm);
   }

   for (n = 0; n < 2; n++)
   {
      fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      if (n)
         sysex(fm, volume, sizeof(volume));
      send(fm, 0x90, 60, 100);
      send(fm, 0x99, 38, 100);
      midi_fmsynth.render(fm, out[n], 800, 48000);
      midi_fmsynth.free(fm);
   }
   for (i = 0; i < 1600; i++)
   {
      float d = fabsf(out[0][i] * (4096.0f / 16383.0f) - out[1][i]);
      worst   = d > worst ? d : worst;
   }
   CHECK(worst < 1e-5f, "a quarter of the volume is %g off", worst);

   /* An organ at a steady level, then its volume moved. */
   fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   send(fm, 0xC0, 52, 0);
   send(fm, 0x90, 48, 100);
   for (k = 0; k < 60; k++)
      midi_fmsynth.render(fm, out[0], 800, 48000);
   worst = jump(out[0], 800);
   send(fm, 0xB0, 7, 20);
   midi_fmsynth.render(fm, out[1], 800, 48000);
   memcpy(joined, out[0] + 1200, 400 * sizeof(float));
   memcpy(joined + 400, out[1], 1200 * sizeof(float));
   /* All at once it is 0.006. */
   CHECK(jump(joined, 800) < 0.002f,
         "a volume change jumps by %g, the sound itself by %g",
         jump(joined, 800), worst);
   midi_fmsynth.free(fm);
   printf("ok    resets, the master volume, and no clicks\n");
}

/* What is lost to a full queue may be a note's end. */
static void case_lost(void)
{
   unsigned i;
   fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
   static float out[1600];
   send(fm, 0xC0, 16, 0);
   send(fm, 0xB0, 64, 127);
   send(fm, 0x90, 60, 100);
   midi_fmsynth.render(fm, out, 800, 48000);
   send(fm, 0x80, 60, 0);
   send(fm, 0xB0, 64, 0);
   for (i = 0; i < FMSYNTH_EVENT_QUEUE; i++)
      send(fm, 0xB1, 1, (uint8_t)(i & 127));
   quiet_after(fm, "a note whose end was lost");
   printf("ok    nothing hangs when events are lost\n");
}

/* The reverb and the drums against the plain loops they stand for. */
static void case_reverb(void)
{
   static const unsigned rates[] = { 8000, 48000, 192000 };
   static double comb[2][4][FMSYNTH_COMB_MAX], ap[2][2][FMSYNTH_ALLPASS_MAX];
   static float out[2 * 1000];
   unsigned r, k, i, c, ch;
   double worst = 0.0;
   for (r = 0; r < 3; r++)
   {
      double store[2][4] = {{0}};
      int at[2][4] = {{0}}, ap_at[2][2] = {{0}};
      fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      fmsynth_set_rate(fm, rates[r]);
      memset(comb, 0, sizeof(comb));
      memset(ap, 0, sizeof(ap));
      for (k = 0; k < 60; k++)
      {
         double want[2 * 1000];
         unsigned n = 1 + (k * 397) % 1000;
         for (i = 0; i < n; i++)
         {
            double in;
            out[2 * i]     = k < 30 ? (float)(rand() % 2001 - 1000) / 1000.0f : 0.0f;
            out[2 * i + 1] = k < 30 ? (float)(rand() % 2001 - 1000) / 1000.0f : 0.0f;
            in = ((double)out[2 * i] + out[2 * i + 1]) * 0.5 * FMSYNTH_REVERB_GAIN;
            for (ch = 0; ch < 2; ch++)
            {
               double sum = 0.0;
               for (c = 0; c < 4; c++)
               {
                  double *p    = &comb[ch][c][at[ch][c]];
                  sum         += *p;
                  store[ch][c] = *p * (1.0 - FMSYNTH_REVERB_DAMP)
                     + store[ch][c] * FMSYNTH_REVERB_DAMP;
                  *p           = in + store[ch][c] * FMSYNTH_REVERB_FB;
                  at[ch][c]    = (at[ch][c] + 1) % fm->comb_len[ch][c];
               }
               for (c = 0; c < 2; c++)
               {
                  double *p    = &ap[ch][c][ap_at[ch][c]];
                  double held  = *p;
                  *p           = sum + held * 0.5;
                  sum          = held - sum;
                  ap_at[ch][c] = (ap_at[ch][c] + 1) % fm->allpass_len[ch][c];
               }
               want[2 * i + ch] = out[2 * i + ch] + sum * FMSYNTH_REVERB_WET;
            }
         }
         fmsynth_reverb(fm, out, n);
         for (i = 0; i < 2 * n; i++)
            if (fabs(want[i] - out[i]) > worst)
               worst = fabs(want[i] - out[i]);
      }
      midi_fmsynth.free(fm);
   }
   CHECK(worst < 1e-6, "the reverb is %g off the plain loop", worst);
   printf("ok    the reverb is the plain loop, to %.1e\n", worst);
}

static void case_drums(void)
{
   static float out[1600];
   unsigned note;
   for (note = 0; note < 128; note++)
   {
      unsigned k, i, n = 0, blocks = 0;
      double worst = 0.0, phase = 0.0, mod = 0.0;
      uint32_t rng;
      fmsynth_voice_t v;
      bool sounds;
      fmsynth_t *fm = (fmsynth_t*)midi_fmsynth.init(NULL, NULL);
      fmsynth_note_on(fm, FMSYNTH_DRUM_CHANNEL, (uint8_t)note, 100);
      v   = fm->voices[0];
      rng = v.rng;
      for (k = 0; k < 40 && v.active; k++)
      {
         float step[2 * FMSYNTH_CONTROL] = {0};
         uint32_t inc = fmsynth_phase32(v.base_inc);
         double env   = v.env;
         fmsynth_run_drum(&v, step, inc, inc * 2, 0.5f, 0.25f, FMSYNTH_CONTROL);
         for (i = 0; i < FMSYNTH_CONTROL; i++, n++)
         {
            double s;
            env -= v.drum_dec;
            if (v.is_noise)
            {
               rng = rng * 1664525u + 1013904223u;
               s   = (rng & 0xFFFF) / 32768.0 - 1.0;
            }
            else
               s = sin(6.283185307179586 * (phase
                        + sin(6.283185307179586 * mod) * v.drum_index));
            phase += inc / 4294967296.0;
            mod   += inc * 2 / 4294967296.0;
            /* The last step comes down to nothing at its end. */
            if (v.active)
            {
               double d = fabs(s * env * 0.5 - step[2 * i]);
               worst    = d > worst ? d : worst;
               d        = fabs(s * env * 0.25 - step[2 * i + 1]);
               worst    = d > worst ? d : worst;
            }
         }
      }
      CHECK(worst < 2e-4, "drum %u is %g off the plain loop", note, worst);
      do
      {
         sounds = midi_fmsynth.render(fm, out, 800, 48000);
      } while (sounds && ++blocks < 600);
      CHECK(!sounds, "drum %u does not end", note);
      midi_fmsynth.free(fm);
   }
   printf("ok    the drums are the plain loop, and end\n");
}

int main(void)
{
   signal(SIGALRM, watchdog);
   alarm(60);
   case_overflow();
   case_unfinished();
   case_concurrent(1);
   case_concurrent(2);
   case_stress();
   case_release();
   case_keys();
   case_engine();
   case_system();
   case_lost();
   case_reverb();
   case_drums();
   alarm(0);
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("[pass] fmsynth_queue_test\n");
   return 0;
}
