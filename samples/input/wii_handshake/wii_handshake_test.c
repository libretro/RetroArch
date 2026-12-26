/* Regression test for the Wiimote extension handshake in
 * input/connect/connect_wii.c.
 *
 * The extension-init sequence slept 100 ms after each of its two
 * register writes and before reading the calibration, on the thread
 * that delivered the packet: the main thread under iohidmanager, and
 * libusb's single event thread shared by every pad. It now sends each
 * write and goes on when the Wiimote acknowledges it (report 0x22),
 * with a fallback for a remote that never does.
 *
 * The contract this pins, by feeding reports and capturing what the
 * handshake sends:
 *
 *   status with an attachment -> first init write, and nothing else
 *   its acknowledgement       -> second init write
 *   that acknowledgement      -> the extension id read
 *   classic controller id     -> the calibration read, at once
 *   no acknowledgement        -> a later packet moves it on, but only
 *                                once the old 100 ms have passed
 *   and no call takes more than a few milliseconds
 *
 * and that the view the remote keeps says what its getters said when
 * they read its state.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

#include "input/connect/connect_wii.c"

/* ---- capture what the handshake sends ---- */

static uint8_t sent[32][32];
static size_t  sent_len[32];
static int     nsent;

static void capture(void *handle, uint8_t *s, size_t len)
{
   if (nsent < 32)
   {
      sent_len[nsent] = len;
      memcpy(sent[nsent++], s, len < 32 ? len : 32);
   }
}

static hid_driver_t fake_driver;
static void *changing_remote;

static void change_player(void *handle, uint8_t *s, size_t len)
{
   capture(handle, s, len);
   pad_connection_wii.set_player(changing_remote, 2);
}

/* sent[i][1] is the output report; for 0x16/0x17 bytes 2-5 are the
 * big-endian address and, for writes, byte 7 the first data byte. */
static uint32_t sent_addr(int i)
{
   return ((uint32_t)sent[i][2] << 24) | ((uint32_t)sent[i][3] << 16)
        | ((uint32_t)sent[i][4] << 8)  |  (uint32_t)sent[i][5];
}

static unsigned failures = 0;

static void check(bool cond, const char *what)
{
   printf("  [%s] %s\n", cond ? "pass" : "FAIL", what);
   if (!cond)
      failures++;
}

static double now_ms(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static double worst_ms;

static void feed(void *dev, uint8_t *pkt, uint16_t len)
{
   double t0 = now_ms(), took;
   pad_connection_wii.packet_handler(dev, pkt, len);
   took = now_ms() - t0;
   if (took > worst_ms)
      worst_ms = took;
}

static void *new_remote(int slot)
{
   /* The connection is only handed back to send_control() as a
    * handle, which the capture ignores. */
   static char conn[64];
   nsent = 0;
   return pad_connection_wii.init(conn, slot, &fake_driver);
}

/* Keep the old axis calculation independent of the handler's view. */
struct reference_axis
{
   int min, center, max;
   float value;
};

static void reference_move(struct reference_axis *a, int raw)
{
   if (!a->max)
   {
      a->center = raw;
      /* The original unsigned minimum wraps below two, then the
       * first sample immediately brings it back to raw. */
      a->min = raw < 2 ? raw : raw - 2;
      a->max = raw + 2;
   }
   if (raw < a->min)
      a->min = raw;
   if (raw > a->max)
      a->max = raw;
   a->value = (float)(raw - a->center) /
      (raw < a->center ? a->center - a->min : a->max - a->center);
}

static unsigned view_mismatches(void *wm, uint32_t b,
      const struct reference_axis *axes)
{
   input_bits_t bits, want;
   unsigned k, bad = 0;
   BIT256_CLEAR_ALL(want);
   BITS_COPY32_PTR(&want, b);
   BIT256_CLEAR_ALL(bits);
   pad_connection_wii.get_buttons(wm, &bits);
   if (memcmp(&bits, &want, sizeof(bits)))
      bad++;
   if (memcmp(&bits, &pad_connection_wii.view(wm)->buttons, sizeof(bits)))
      bad++;
   for (k = 0; k < 16; k++)
   {
      int16_t old = axes && k < 4 ? (int16_t)(axes[k].value * 0x7fff) : 0;
      if (     pad_connection_wii.get_axis(wm, k) != old
            || pad_connection_wii.view(wm)->axes[k] != old)
         bad++;
   }
   return bad + (pad_connection_wii.view(wm)->hats != 0);
}

int main(void)
{
   uint8_t status[8]  = { WM_RPT_CTRL_STATUS, 0, 0, WM_CTRL_STATUS_BYTE1_ATTACHMENT, 0, 0, 0, 0 };
   uint8_t ack[6]     = { WM_RPT_WRITE, 0, 0, WM_CMD_WRITE_DATA, 0, 0 };
   uint8_t btn[4]     = { WM_RPT_BTN, 0, 0, 0 };
   uint8_t id_cc[22]  = { WM_RPT_READ, 0, 0, 0x30, 0, 0xFA, 0xA4, 0x20, 0x01, 0x01 };
   void *wm;
   int base;

   static const uint8_t init_write[23] = {
      0x52, 0x16, 0x04, 0xa4, 0x00, 0xf0, 1, 0x55 };
   static const uint8_t id_read[] = {
      0x52, 0x17, 0x04, 0xa4, 0x00, 0xfc, 0, 4 };

   check(!new_remote(0), "reject a driver without send_control");
   fake_driver.send_control = capture;

   printf("acknowledged writes\n");
   wm = new_remote(0);
   check(wm != NULL, "remote initialises");
   base = nsent;
   feed(wm, status, sizeof(status));
   check(nsent == base + 1 && sent_len[base] == sizeof(init_write)
      && !memcmp(sent[base], init_write, sizeof(init_write)),
         "status with an attachment sends the first init write only");
   feed(wm, ack, sizeof(ack));
   check(nsent == base + 2 && sent[base + 1][1] == WM_CMD_WRITE_DATA
      && sent_addr(base + 1) == 0x04A400FB && sent[base + 1][7] == 0x00,
         "its acknowledgement sends the second");
   feed(wm, ack, sizeof(ack));
   check(nsent == base + 3 && sent_len[base + 2] == sizeof(id_read)
      && !memcmp(sent[base + 2], id_read, sizeof(id_read)),
         "that acknowledgement reads the extension id");
   feed(wm, id_cc, sizeof(id_cc));
   check(nsent == base + 4 && sent[base + 3][1] == WM_CMD_READ_DATA
      && sent_addr(base + 3) == WM_EXP_MEM_CALIBR,
         "a classic controller id reads the calibration at once");
   pad_connection_wii.deinit(wm);

   printf("an acknowledgement that never comes\n");
   wm   = new_remote(1);
   base = nsent;
   feed(wm, status, sizeof(status));
   feed(wm, btn, sizeof(btn));
   check(nsent == base + 1, "a packet within 100 ms does not move it on");
   usleep(110000);
   feed(wm, btn, sizeof(btn));
   check(nsent == base + 2 && sent_addr(base + 1) == 0x04A400FB,
         "a packet after 100 ms sends the second write");
   usleep(110000);
   feed(wm, btn, sizeof(btn));
   check(nsent == base + 3 && sent[base + 2][1] == WM_CMD_READ_DATA,
         "and then the id read");
   pad_connection_wii.deinit(wm);

   printf("an acknowledgement of something else\n");
   wm   = new_remote(2);
   base = nsent;
   feed(wm, status, sizeof(status));
   ack[3] = WM_CMD_LED;
   feed(wm, ack, sizeof(ack));
   check(nsent == base + 1, "is not taken for the write's");
   pad_connection_wii.deinit(wm);

   check(worst_ms < 5.0, "no packet blocks the thread that delivers it");

   printf("a driver that takes reports with their ID first\n");
   fake_driver.ident = "hidraw";
   wm   = new_remote(4);
   base = nsent;
   feed(wm, status, sizeof(status));
   check(nsent == base + 1 && sent_len[base] == sizeof(init_write) - 1
      && !memcmp(sent[base], init_write + 1, sizeof(init_write) - 1),
         "the write goes as its report, with no HIDP header");
   pad_connection_wii.deinit(wm);
   fake_driver.ident = NULL;

   printf("a report behind a Bluetooth stack's header\n");
   {
      uint8_t hdr[9] = { 0xa1, WM_RPT_CTRL_STATUS, 0, 0,
         WM_CTRL_STATUS_BYTE1_ATTACHMENT, 0, 0, 0, 0 };
      wm   = new_remote(5);
      base = nsent;
      feed(wm, hdr, sizeof(hdr));
      check(nsent == base + 1 && sent[base][1] == WM_CMD_WRITE_DATA,
            "is read as the report after it");
      pad_connection_wii.deinit(wm);
   }

   {
      uint8_t detached[] = { WM_RPT_CTRL_STATUS, 0, 0, 0, 0, 0, 0 };
      uint8_t error[] = { WM_RPT_READ, 0, 0, 7, 0, 0xfc };
      uint8_t cal[22] = { WM_RPT_READ, 0, 0, 0xf0, 0, 0x20 };
      uint8_t exp[22] = { WM_RPT_BTN_EXP };
      unsigned n, i, bad = 0;
      uint32_t classic = 0;
      struct reference_axis axes[4] = {{0}};
      bool attached = false;
      ack[3] = WM_CMD_WRITE_DATA;
      wm = new_remote(3);
      base = nsent;
      feed(wm, status, 3);
      check(nsent == base, "short status leaves setup alone");
      feed(wm, status, sizeof(status));
      feed(wm, detached, sizeof(detached));
      check(sent[nsent - 1][1] == WM_CMD_LED && sent[nsent - 1][2] == WIIMOTE_LED_4,
            "unplug during setup returns to remote-only reporting");
      base = nsent;
      changing_remote = wm;
      fake_driver.send_control = change_player;
      pad_connection_wii.set_player(wm, 1);
      feed(wm, btn, sizeof(btn));
      fake_driver.send_control = capture;
      changing_remote = NULL;
      feed(wm, btn, sizeof(btn));
      check(nsent == base + 2 && sent[base][2] == WIIMOTE_LED_1
            && sent[base + 1][2] == WIIMOTE_LED_2,
            "a player change during output survives until the next report");
      pad_connection_wii.set_player(wm, 0);
      pad_connection_wii.set_player(wm, 2);
      feed(wm, btn, sizeof(btn));
      check(nsent == base + 2, "cancelled player change sends nothing");
      pad_connection_wii.deinit(wm);

      wm = new_remote(3);
      feed(wm, status, sizeof(status));
      feed(wm, ack, sizeof(ack));
      feed(wm, ack, sizeof(ack));
      base = nsent;
      feed(wm, error, sizeof(error));
      check(nsent == base + 2 && sent[base][3] == WM_RPT_BTN,
            "a failed extension ID read restores remote-only reporting");
      pad_connection_wii.deinit(wm);

      wm = new_remote(3);
      srand(5);
      for (n = 0; n < 20000; n++)
      {
         if (n % 5000 == 0)
         {
            attached = !attached;
            classic = 0;
            memset(axes, 0, sizeof(axes));
            if (attached)
            {
               feed(wm, status, sizeof(status));
               feed(wm, ack, sizeof(ack));
               feed(wm, ack, sizeof(ack));
               base = nsent;
               feed(wm, id_cc, 9);
               check(nsent == base, "truncated extension ID ignored");
               feed(wm, id_cc, sizeof(id_cc));
               feed(wm, cal, sizeof(cal));
               exp[0] = WM_RPT_BTN_EXP;
               exp[1] = 1;
               feed(wm, exp, 8);
               check(!view_mismatches(wm, 0, NULL), "short expansion report ignored");
            }
            else
            {
               feed(wm, detached, sizeof(detached));
               check(!view_mismatches(wm, 0, NULL), "unplug releases buttons and sticks");
            }
         }
         for (i = 0; i < sizeof(exp); i++)
            exp[i] = (uint8_t)rand();
         exp[0] = (rand() & 3) ? WM_RPT_BTN_EXP : WM_RPT_BTN;
         if (attached && exp[0] == WM_RPT_BTN_EXP)
         {
            classic = (uint32_t)(~((exp[7] << 8) | exp[8]) & CLASSIC_CTRL_BUTTON_ALL) << 16;
            reference_move(&axes[0], exp[3] & 63);
            reference_move(&axes[1], exp[4] & 63);
            reference_move(&axes[2], ((exp[3] >> 6) << 3) | ((exp[4] >> 6) << 1) | (exp[5] >> 7));
            reference_move(&axes[3], exp[5] & 31);
         }
         feed(wm, exp, sizeof(exp));
         bad += view_mismatches(wm, classic | (((exp[1] << 8) | exp[2])
                  & WIIMOTE_BUTTON_ALL), axes);
      }
      check(!bad, "buttons and sticks match across 20000 reports and hotplug");
      pad_connection_wii.deinit(wm);
   }

   if (failures)
   {
      printf("\n%u failure(s)\n", failures);
      return 1;
   }
   printf("\nall passed\n");
   return 0;
}
