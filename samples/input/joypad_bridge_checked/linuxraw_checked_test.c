/* The linuxraw joypad driver, held to what the snapshot bridge assumes
 * of a driver it serves (see bridge_view.h). The driver source is
 * included for its pad table. Its pads are filled as its poll fills
 * them: from js_event records written down a pipe and read by the
 * driver's own linuxraw_poll_pad(), so what the bridge is lent is what
 * the kernel's events said. */
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>

static unsigned poll_allocs;
static unsigned linuxraw_test_reads;

static ssize_t linuxraw_test_read(int fd, void *data, size_t size)
{
   linuxraw_test_reads++;
   return read(fd, data, size);
}

static void *count_calloc(size_t count, size_t size)
{
   poll_allocs++;
   return calloc(count, size);
}

static unsigned linuxraw_test_connects;
static unsigned linuxraw_test_disconnects;
static int linuxraw_test_source;
static int linuxraw_test_opened = -1;

#define access(path, mode) (strcmp(path, "/dev/input/js1") ? -1 : 0)
#define open(path, flags) (linuxraw_test_opened = dup(linuxraw_test_source))
#define inotify_init() (-1)
#define input_autoconfigure_connect linuxraw_test_connect
#define input_autoconfigure_disconnect linuxraw_test_disconnect
#define calloc count_calloc
#include <sys/ioctl.h>
static int test_map(unsigned long op, void *out);
#define ioctl(fd, op, out) test_map(op, out)
#define read linuxraw_test_read

#include "../../../input/drivers_joypad/linuxraw_joypad.c"

#undef ioctl
static int swap_xy;
static int test_map(unsigned long op, void *out)
{
   if (op == JSIOCGBUTTONS)
      *(unsigned char*)out = 11;
   else if (op == JSIOCGAXES)
      *(unsigned char*)out = 8;
   else if (op == JSIOCGBTNMAP)
   {
      memcpy(out, linux_xpad_buttons, sizeof(linux_xpad_buttons));
      if (swap_xy)
      {
         ((unsigned short*)out)[2] = BTN_Y;
         ((unsigned short*)out)[3] = BTN_X;
      }
   }
   else if (op == JSIOCGAXMAP)
      memcpy(out, linux_xpad_axes, sizeof(linux_xpad_axes));
   else
      return -1;
   return 0;
}
#undef read
#undef calloc
#undef access
#undef open
#undef inotify_init
#undef input_autoconfigure_connect
#undef input_autoconfigure_disconnect

bool linuxraw_test_connect(const char *name, const char *display_name,
      const char *phys, const char *driver, unsigned port,
      unsigned vid, unsigned pid)
{
   linuxraw_test_connects++;
   return true;
}

bool linuxraw_test_disconnect(unsigned port, const char *name)
{
   linuxraw_test_disconnects++;
   return true;
}

#include "bridge_view.h"

/* /dev/null cannot join epoll. A later attempt on the same slot
 * with a pollable descriptor must work and announce only that pad. */
static int check_registration(int source)
{
   int bad;
   linuxraw_test_source = open("/dev/null", O_RDONLY);
   if (linuxraw_test_source < 0 || !linuxraw_joypad_init(NULL))
      return 1;
   bad = linuxraw_test_opened < 0 || fcntl(linuxraw_test_opened, F_GETFD) != -1
      || linuxraw_test_connects || linuxraw_joypad_query_pad(1);
   close(linuxraw_test_source);
   linuxraw_test_source = source;
   if (!linuxraw_joypad_init_pad(1) || !linuxraw_joypad_query_pad(1)
         || linuxraw_test_connects != 1 || linuxraw_joypad_init_pad(1))
      bad = 1;
   linuxraw_joypad_destroy();
   return bad;
}

/* Reuse the drained pipe as an inotify queue. An overflow has no
 * name, and must not hide the disconnect in the same read. */
static int check_hotplug(int *fds)
{
   struct epoll_event ready;
   struct inotify_event event;
   char name[16] = "js1";
   char unrelated[16] = "js1.tmp";
   static char ident[] = "pad";
   struct linuxraw_joypad *pad = &linuxraw_pads[1];

   linuxraw_hotplug = true;
   linuxraw_epoll   = epoll_create(1);
   linuxraw_inotify = fds[0];
   memset(&ready, 0, sizeof(ready));
   ready.events = EPOLLIN;
   if (epoll_ctl(linuxraw_epoll, EPOLL_CTL_ADD, fds[0], &ready) < 0)
      return 1;

   pad->ident        = ident;
   pad->fd           = dup(fds[0]);
   pad->view.axes[0] = 123;
   poll_allocs = 0;
   /* An unrelated file sharing the slot prefix must not unplug it. */
   memset(&event, 0, sizeof(event));
   event.mask = IN_DELETE;
   event.len  = sizeof(name);
   if (write(fds[1], &event, sizeof(event)) != sizeof(event)
         || write(fds[1], unrelated, sizeof(unrelated)) != sizeof(unrelated))
      return 1;
   linuxraw_joypad_poll();
   if (pad->fd < 0 || !*ident || pad->view.axes[0] != 123)
      return 1;

   memset(&event, 0, sizeof(event));
   event.mask = IN_Q_OVERFLOW;
   if (write(fds[1], &event, sizeof(event)) != sizeof(event))
      return 1;
   event.mask = IN_DELETE;
   event.len  = sizeof(name);
   if (write(fds[1], &event, sizeof(event)) != sizeof(event)
         || write(fds[1], name, sizeof(name)) != sizeof(name))
      return 1;

   linuxraw_joypad_poll();
   close(linuxraw_epoll);
   return poll_allocs || pad->fd != -1 || *ident || pad->view.axes[0]
      || linuxraw_test_connects != 1 || linuxraw_test_disconnects != 1;
}

int main(void)
{
   unsigned n, i, bad = 0;
   int fds[2];
   uint32_t want_buttons[3] = { 0, 0, 0 };
   int16_t  want_axes[3][NUM_AXES];

   memset(want_axes, 0, sizeof(want_axes));
   if (pipe(fds) != 0)
      return 1;
   fcntl(fds[0], F_SETFL, O_NONBLOCK);

   bad += check_registration(fds[0]);
   linuxraw_pads[0].fd = fds[0];
   bad += !linuxraw_joypad_is_xpad(0);
   swap_xy = 1;
   bad += linuxraw_joypad_is_xpad(0);
   for (n = 0; n < 4000; n++)
   {
      unsigned p                  = n % 3;
      struct linuxraw_joypad *pad = &linuxraw_pads[p];
      unsigned events             = n ? 1 + bv_rand() % 12 : 65;

      /* a few events, as the kernel sends them, some past the 32
       * buttons and 32 axes the driver keeps */
      for (i = 0; i < events; i++)
      {
         struct js_event e;
         memset(&e, 0, sizeof(e));
         e.number = (uint8_t)(bv_rand() % 40);
         if (bv_rand() & 1)
         {
            e.type  = JS_EVENT_BUTTON;
            e.value = (int16_t)(bv_rand() & 1);
            if (e.number < NUM_BUTTONS)
               want_buttons[p] = e.value
                  ? (want_buttons[p] |  (1u << e.number))
                  : (want_buttons[p] & ~(1u << e.number));
         }
         else
         {
            e.type  = JS_EVENT_AXIS;
            e.value = bv_rand_axis();
            if (e.number < NUM_AXES)
               want_axes[p][e.number] = e.value;
         }
         if (!n && i < 32)
            e.type |= JS_EVENT_INIT;
         if (write(fds[1], &e, sizeof(e)) != (ssize_t)sizeof(e))
            return 1;
      }
      pad->fd = fds[0];
      linuxraw_test_reads = 0;
      linuxraw_poll_pad(pad);
      if (!n && linuxraw_test_reads > 4)
      {
         printf("65 events took %u reads including the empty read\n",
               linuxraw_test_reads);
         bad++;
      }

      /* what the events said */
      for (i = 0; i < NUM_BUTTONS; i++)
         if (     (linuxraw_joypad.button(p, (uint16_t)i) != 0)
               != (((want_buttons[p] >> i) & 1) != 0))
            bad++;
      for (i = 0; i < NUM_AXES; i++)
         if ((int16_t)(linuxraw_joypad.axis(p, AXIS_POS(i))
                  + linuxraw_joypad.axis(p, AXIS_NEG(i))) != want_axes[p][i])
            bad++;

      bad += bv_compare(&linuxraw_joypad, p);
      bad += bv_compare_view(&linuxraw_joypad, p);
   }

   bad += check_hotplug(fds);
   close(fds[0]);
   close(fds[1]);
   if (bad)
   {
      printf("FAIL linuxraw_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS linuxraw_checked_test: 4000 random pads; what the bridge would"
         " read is what the driver says\n");
   return 0;
}
