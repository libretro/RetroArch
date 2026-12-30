/* The WinMM driver on stand-ins for Windows' MIDI calls: what reaches the
 * device and when, SysEx in, devices changed while they are in use, and
 * notes arriving on a thread of their own. Runs anywhere. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <rthreads/rthreads.h>
#include <retro_atomic.h>

#include "../../../midi/drivers/winmm_midi.c"

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
   printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

typedef void (*fake_cb_t)(HMIDIIN, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
struct fake_in
{
   fake_cb_t cb;
   DWORD_PTR user;
   LPMIDIHDR bufs[8];
   unsigned nbufs, prepared, started;
};
struct fake_out
{
   LPMIDIHDR queued[8];
   unsigned nqueued, prepared;
   DWORD timediv;
};
static unsigned in_open, out_open, both_started;
static struct fake_in *in_last;
static struct fake_out *out_last;

UINT midiInGetNumDevs(void)  { return 2; }
UINT midiOutGetNumDevs(void) { return 2; }
MMRESULT midiInGetDevCapsA(DWORD_PTR i, MIDIINCAPSA *c, UINT n)
{ (void)n; strcpy(c->szPname, i ? "Two" : "One"); return 0; }
MMRESULT midiOutGetDevCapsA(DWORD_PTR i, MIDIOUTCAPSA *c, UINT n)
{ (void)n; strcpy(c->szPname, i ? "Two" : "One"); return 0; }
MMRESULT midiInOpen(HMIDIIN *h, UINT i, DWORD_PTR cb, DWORD_PTR user, DWORD f)
{
   (void)i; (void)f;
   *h         = in_last = (HMIDIIN)calloc(1, sizeof(**h));
   (*h)->cb   = (fake_cb_t)cb;
   (*h)->user = user;
   in_open++;
   (*h)->cb(*h, MIM_OPEN, user, 0, 0);
   return 0;
}
MMRESULT midiInStart(HMIDIIN h)
{ h->started = 1; if (in_open > 1) both_started++; return 0; }
MMRESULT midiInStop(HMIDIIN h)  { h->started = 0; return 0; }
MMRESULT midiInReset(HMIDIIN h)
{
   while (h->nbufs)
   {
      LPMIDIHDR b        = h->bufs[--h->nbufs];
      b->dwFlags         = (b->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
      b->dwBytesRecorded = 0;
      h->cb(h, MIM_LONGDATA, h->user, (DWORD_PTR)b, 0);
   }
   return 0;
}
MMRESULT midiInClose(HMIDIIN h)
{
   CHECK(!h->nbufs && !h->prepared, "an input closed with %u buffers, %u"
         " prepared", h->nbufs, h->prepared);
   free(h);
   in_open--;
   return 0;
}
MMRESULT midiInPrepareHeader(HMIDIIN h, LPMIDIHDR b, UINT n)
{ (void)n; b->dwFlags |= MHDR_PREPARED; h->prepared++; return 0; }
MMRESULT midiInUnprepareHeader(HMIDIIN h, LPMIDIHDR b, UINT n)
{
   (void)n;
   if (b->dwFlags & MHDR_INQUEUE)
      return MIDIERR_STILLPLAYING;
   b->dwFlags &= ~MHDR_PREPARED;
   h->prepared--;
   return 0;
}
MMRESULT midiInAddBuffer(HMIDIIN h, LPMIDIHDR b, UINT n)
{
   (void)n;
   CHECK(!(b->dwFlags & MHDR_INQUEUE) && h->nbufs < 8, "a buffer added twice");
   b->dwFlags = (b->dwFlags & ~MHDR_DONE) | MHDR_INQUEUE;
   h->bufs[h->nbufs++] = b;
   return 0;
}
MMRESULT midiStreamOpen(HMIDISTRM *h, UINT *i, DWORD n, DWORD_PTR cb,
      DWORD_PTR user, DWORD f)
{
   (void)i; (void)n; (void)cb; (void)user; (void)f;
   *h = out_last = (HMIDISTRM)calloc(1, sizeof(**h));
   out_open++;
   return 0;
}
MMRESULT midiStreamProperty(HMIDISTRM h, LPBYTE p, DWORD f)
{
   if (f & MIDIPROP_TEMPO)
      ((MIDIPROPTEMPO*)p)->dwTempo = 500000;
   else
      h->timediv = ((MIDIPROPTIMEDIV*)p)->dwTimeDiv;
   return 0;
}
MMRESULT midiStreamRestart(HMIDISTRM h) { (void)h; return 0; }
static void played(HMIDISTRM h)
{
   while (h->nqueued)
   {
      LPMIDIHDR b = h->queued[--h->nqueued];
      b->dwFlags  = (b->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
   }
}
MMRESULT midiStreamStop(HMIDISTRM h) { played(h); return 0; }
MMRESULT midiStreamClose(HMIDISTRM h)
{
   CHECK(!h->nqueued && !h->prepared, "an output closed with %u buffers"
         " queued, %u prepared", h->nqueued, h->prepared);
   free(h);
   out_open--;
   return 0;
}
MMRESULT midiStreamOut(HMIDISTRM h, LPMIDIHDR b, UINT n)
{
   (void)n;
   if (b->dwFlags & MHDR_INQUEUE)
   {
      CHECK(0, "a buffer still queued is sent again");
      return MIDIERR_STILLPLAYING;
   }
   b->dwFlags |= MHDR_INQUEUE;
   if (h->nqueued == 8)
   {
      CHECK(0, "more than eight buffers queued");
      return MIDIERR_STILLPLAYING;
   }
   h->queued[h->nqueued++] = b;
   return 0;
}
/* The first of them has played. */
static void played_one(HMIDISTRM h)
{
   LPMIDIHDR b = h->queued[0];
   memmove(h->queued, h->queued + 1, --h->nqueued * sizeof(b));
   b->dwFlags  = (b->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
}
MMRESULT midiOutPrepareHeader(HMIDIOUT h, LPMIDIHDR b, UINT n)
{ (void)n; b->dwFlags |= MHDR_PREPARED; h->prepared++; return 0; }
MMRESULT midiOutUnprepareHeader(HMIDIOUT h, LPMIDIHDR b, UINT n)
{
   (void)n;
   if (b->dwFlags & MHDR_INQUEUE)
      return MIDIERR_STILLPLAYING;
   b->dwFlags &= ~MHDR_PREPARED;
   h->prepared--;
   return 0;
}

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
bool midi_device_names_append(struct midi_device_names *names, const char *name)
{ (void)names; (void)name; return true; }
size_t midi_driver_get_event_size(uint8_t status)
{ return status < 0x80 ? 0 : ((status & 0xE0) == 0xC0) ? 2 : 3; }

static bool sysex_in(HMIDIIN h, const uint8_t *data, size_t size)
{
   LPMIDIHDR b;
   unsigned i;
   if (!h->nbufs)
      return false;
   b = h->bufs[0];
   for (i = 1; i < h->nbufs; i++)
      h->bufs[i - 1] = h->bufs[i];
   h->nbufs--;
   memcpy(b->lpData, data, size);
   b->dwBytesRecorded = (DWORD)size;
   b->dwFlags         = (b->dwFlags & ~MHDR_INQUEUE) | MHDR_DONE;
   h->cb(h, MIM_LONGDATA, h->user, (DWORD_PTR)b, 0);
   return true;
}

#define NOTES 200000
static retro_atomic_int_t sent_all;
static void notes(void *arg)
{
   unsigned i;
   HMIDIIN h = (HMIDIIN)arg;
   for (i = 0; i < NOTES; i++)
      h->cb(h, MIM_DATA, h->user, 0x90 | ((i & 127) << 8) | (((i >> 7) & 127) << 16), 0);
   retro_atomic_store_release_int(&sent_all, 1);
}

int main(void)
{
   uint8_t data[4096];
   uint8_t gm[6] = { 0xF0, 0x7E, 0x7F, 0x09, 0x01, 0xF7 };
   uint8_t note[3] = { 0x90, 60, 100 };
   midi_event_t ev;
   unsigned i, got = 0, total;
   int last = -1;
   sthread_t *t;
   winmm_midi_t *d = (winmm_midi_t*)midi_winmm.init(NULL, NULL);
   if (!d)
      return 1;

   ev.data       = note;
   ev.data_size  = 3;
   ev.delta_time = 0;
   CHECK(!midi_winmm.write(d, &ev) && midi_winmm.flush(d), "a write to no device");
   CHECK(!midi_winmm.read(d, &ev), "a read from no device");

   /* An output chosen while running, and its clock. */
   CHECK(midi_winmm.set_output(d, "One") && out_open == 1 && out_last->timediv,
         "an output chosen later");
   for (i = 0; i < 100; i++)
   {
      ev.data       = note;
      ev.data_size  = 3;
      ev.delta_time = 100;
      CHECK(midi_winmm.write(d, &ev), "note %u", i);
   }
   for (i = total = 0; i < 100; i++)
      total += d->out_bufs[0].data[i * 3];
   CHECK(total * d->tick_dur <= 10000.0
         && total * d->tick_dur > 10000.0 - 2.0 * d->tick_dur,
         "10 ms in 100 parts come to %g us", total * d->tick_dur);
   midi_winmm.flush(d);

   memset(d->out_bufs[1].data, 0xEE, sizeof(d->out_bufs[1].data));
   ev.data       = gm;
   ev.data_size  = sizeof(gm);
   ev.delta_time = 0;
   CHECK(midi_winmm.write(d, &ev), "a SysEx");
   CHECK((d->out_bufs[1].data[2] & 0xFFFFFF) == sizeof(gm)
         && !memcmp(&d->out_bufs[1].data[3], gm, sizeof(gm))
         && d->out_bufs[1].header.dwBytesRecorded == 20,
         "a SysEx of %u bytes in %u", d->out_bufs[1].data[2] & 0xFFFFFF,
         d->out_bufs[1].header.dwBytesRecorded);
   midi_winmm.flush(d);
   CHECK(out_last->nqueued == 2, "%u buffers queued", out_last->nqueued);
   CHECK(midi_winmm.set_output(d, "Two") && out_open == 1, "another output");

   /* The core far ahead of the stream: nothing is lost, nor out of order,
    * and past the first few buffers nothing waits. */
   {
      unsigned next = 0, played_notes = 0, b;
      for (i = 0; i < 60; i++)
      {
         unsigned k;
         for (k = 0; k < 10; k++, next++)
         {
            note[1]       = next & 127;
            note[2]       = (next >> 7) & 127;
            ev.data       = note;
            ev.data_size  = 3;
            ev.delta_time = 2000;
            CHECK(midi_winmm.write(d, &ev), "note %u is lost", next);
         }
         midi_winmm.flush(d);
         midi_winmm.flush(d);
         if (i % 10 == 9 || i > 40)
         {
            LPMIDIHDR h = out_last->nqueued ? out_last->queued[0] : NULL;
            const DWORD *data = h ? (const DWORD*)h->lpData : NULL;
            for (b = 0; h && b < h->dwBytesRecorded / 12; b++, played_notes++)
               CHECK((data[b * 3 + 2] >> 8 & 127)
                     + (data[b * 3 + 2] >> 16 & 127) * 128 == played_notes
                     && (played_notes < 30) == (data[b * 3] != 0),
                     "note %u: %08X after %u", played_notes, data[b * 3 + 2],
                     data[b * 3]);
            if (h)
               played_one(out_last);
         }
      }
      while (played_notes < next)
      {
         midi_winmm.flush(d);
         if (!out_last->nqueued)
            break;
         played_notes += out_last->queued[0]->dwBytesRecorded / 12;
         played_one(out_last);
      }
      CHECK(played_notes == next, "%u notes played of %u", played_notes, next);

      /* More in one go than a buffer holds. */
      for (i = 0; i < 1000; i++)
         CHECK(midi_winmm.write(d, &ev), "note %u of 1000 at once", i);
   }

   /* SysEx in: more of them than there are buffers, and none too long. */
   CHECK(midi_winmm.set_input(d, "One") && in_open == 1, "an input");
   for (i = 0; i < 20; i++)
   {
      gm[2] = (uint8_t)i;
      CHECK(sysex_in(in_last, gm, sizeof(gm)), "no buffer for SysEx %u", i);
      in_last->cb(in_last, MIM_DATA, in_last->user, 0x643C90, 0);
      ev.data      = data;
      ev.data_size = sizeof(data);
      CHECK(midi_winmm.read(d, &ev) && ev.data_size == sizeof(gm)
            && !memcmp(ev.data, gm, sizeof(gm)), "SysEx %u", i);
      ev.data_size = sizeof(data);
      CHECK(midi_winmm.read(d, &ev) && ev.data_size == 3 && ev.data[1] == 60,
            "the note after SysEx %u", i);
   }
   memset(data, 1, sizeof(data));
   data[0] = 0xF0;
   sysex_in(in_last, data, COREMIDI_MAX_EVENT_SIZE);
   CHECK(!midi_winmm.read(d, &ev), "part of a SysEx came through");

   /* Another input: what the last one sent is gone. */
   in_last->cb(in_last, MIM_DATA, in_last->user, 0x643C90, 0);
   CHECK(midi_winmm.set_input(d, "Two") && in_open == 1 && !both_started,
         "%u inputs open, %u started beside another", in_open, both_started);
   CHECK(!midi_winmm.read(d, &ev), "a note of the last input");

   retro_atomic_store_release_int(&sent_all, 0);
   t = sthread_create(notes, in_last);
   for (;;)
   {
      int done = retro_atomic_load_acquire_int(&sent_all);
      if (midi_winmm.read(d, &ev))
      {
         /* Some are dropped where the queue was full, but in order. */
         int n = ev.data[1] | ev.data[2] << 7;
         CHECK(ev.data[0] == 0x90 && ev.data_size == 3 && n != last,
               "note %u: %02X %d after %d", got, ev.data[0], n, last);
         last = n;
         got++;
      }
      else if (done)
         break;
   }
   sthread_join(t);
   CHECK(got >= COREMIDI_QUEUE_SIZE - 1, "%u notes came through", got);

   midi_winmm.free(d);
   CHECK(!in_open && !out_open, "%u inputs, %u outputs left open", in_open, out_open);

   if (failures)
      return 1;
   puts("PASS");
   return 0;
}
