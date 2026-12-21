/* The parallel port driver reads simulated data and status registers.
 * No host parallel port is opened. */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/ppdev.h>

static unsigned parport_test_connects;
static unsigned parport_test_reads;
static unsigned parport_test_controls;
static unsigned parport_test_closes;
static int parport_test_fail_status;
static uint8_t parport_test_data, parport_test_status;

static int parport_test_open(const char *path, int flags)
{
   if (!strcmp(path, "/dev/parport0"))
      return 100;
   if (!strcmp(path, "/dev/parport1"))
      return 101;
   if (!strcmp(path, "/dev/parport2"))
      return 102;
   return -1;
}

static int parport_test_ioctl(int fd, unsigned long request, ...)
{
   va_list args;
   uint8_t *reg;
   if (request == PPCLAIM)
      return fd == 100 ? -1 : 0;
   if (request == PPWCONTROL)
      parport_test_controls++;
   if (request != PPRDATA && request != PPRSTATUS && request != PPRCONTROL)
      return 0;
   if (request == PPRSTATUS && parport_test_fail_status)
      return -1;
   va_start(args, request);
   reg = (uint8_t*)va_arg(args, void*);
   va_end(args);
   parport_test_reads++;
   if (request == PPRCONTROL)
      *reg = 0;
   else if (request == PPRDATA)
      *reg = fd == 101 ? 0 : parport_test_data;
   else
      *reg = fd == 101 ? 0x80 : parport_test_status;
   return 0;
}

#define access(path, mode) 0
#define open parport_test_open
#define close(fd) ((void)parport_test_closes++)
#define ioctl parport_test_ioctl
#define input_autoconfigure_connect parport_test_connect
#include "../../../input/drivers_joypad/parport_joypad.c"
#undef input_autoconfigure_connect
#undef ioctl
#undef close
#undef open
#undef access

bool parport_test_connect(const char *name, const char *display_name,
      const char *phys, const char *driver, unsigned port,
      unsigned vid, unsigned pid)
{
   parport_test_connects |= 1u << port;
   return true;
}

#include "bridge_view.h"

static unsigned check_parport_registers(void)
{
   unsigned n, i, bad = 0;
   parport_test_data = 0xff;
   parport_test_status = 0x78;
   parport_joypad_init(NULL);
   if (parport_test_connects != 4 || parport_joypad_query_pad(0)
         || parport_joypad_query_pad(1) || !parport_joypad_query_pad(2)
         || parport_joypad_button(1, 0))
      bad++;
   parport_test_reads = 0;
   for (n = 0; n < 65536; n++)
   {
      parport_test_data = (uint8_t)n;
      parport_test_status = (uint8_t)(n >> 8);
      parport_joypad_poll();
      for (i = 0; i < 13; i++)
      {
         unsigned bit = i < 8 ? i : i + 3;
         unsigned pressed = ((n >> bit) & 1) == (i == 12);
         if (!!parport_joypad_button(2, i) != pressed)
            bad++;
      }
   }
   if (parport_test_reads != 2 * 65536)
      bad++;
   parport_test_fail_status = 1;
   parport_test_data = 0;
   parport_joypad_poll();
   if (parport_joypad_button(2, 0))
      bad++;
   parport_test_fail_status = 0;
   parport_joypad_destroy();
   if (parport_test_controls != 2 || parport_test_closes != 3)
      bad++;

   /* Both pin polarities must stay masked after startup. */
   parport_test_data = 0xfe;
   parport_test_status = 0xf8;
   parport_joypad_init(NULL);
   parport_joypad_poll();
   if (parport_joypad_button(2, 0) || parport_joypad_button(2, 12))
      bad++;
   parport_joypad_destroy();

   parport_test_connects = 0;
   parport_test_fail_status = 1;
   parport_joypad_init(NULL);
   if (parport_test_connects || parport_joypad_query_pad(2))
      bad++;
   parport_joypad_destroy();
   parport_test_fail_status = 0;
   return bad;
}

int main(void)
{
   unsigned n, i, bad = check_parport_registers();

   for (n = 0; n < 4000; n++)
   {
      struct parport_joypad *pad = &parport_pads[n % 3];

      pad->fd      = 1;
      /* the thirteen the poll fills */
      bv_fill_view(&pad->view, PARPORT_NUM_BUTTONS, 0);
      bad += bv_compare(&parport_joypad, n % 3);
      bad += bv_compare_view(&parport_joypad, n % 3);
   }

   /* a port button() reads none of has no buttons, and no view */
   {
      input_bits_t bits;
      if (parport_joypad.view(DEFAULT_MAX_PADS))
         bad++;
      memset(&bits, 0xff, sizeof(bits));
      parport_joypad_get_buttons(DEFAULT_MAX_PADS, &bits);
      for (i = 0; i < 256; i++)
         if (BIT256_GET(bits, i))
            bad++;
   }

   if (bad)
   {
      printf("FAIL parport_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS parport_checked_test: 65536 register pairs and 4000 random pads; what the bridge would"
         " read is what the driver says\n");
   return 0;
}
