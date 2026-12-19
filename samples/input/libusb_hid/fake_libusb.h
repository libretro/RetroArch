#ifndef FAKE_LIBUSB_H
#define FAKE_LIBUSB_H

struct fake_dev { int present; unsigned short input_size; int input_only; int no_product; };

struct fake_stats
{
   int opens, closes, allocs, frees, freed_in_flight, double_submits, exits;
   int nsent, max_outs_in_flight;
   int manufacturer_reads;
   int descriptor_reads, config_reads, lists_freed;
   unsigned char sent[16][2]; /* first and last byte of each OUT */
   /* The first two bytes of every OUT submit, in order. */
   int nlog, nout;
   unsigned char log[16384][2];
   /* OUT submits waiting at the gate. */
   int gated;
};
/* Counters, copied out under the fake's lock. */
struct fake_stats fake_snapshot(void);

struct libusb_device *fake_new_device(unsigned short input_size, int input_only);
void fake_omit_product(struct libusb_device *dev);
void fake_plug(struct libusb_device *dev);
void fake_unplug(struct libusb_device *dev);
int  fake_report(struct libusb_device *dev, const unsigned char *d, int len);
int  fake_ack_out(struct libusb_device *dev);
int  fake_in_flight(struct libusb_device *dev, int in);
void fake_forget_devices(void);
void fake_scan_only(int fail_scan);
/* While held, an OUT submit waits before it reaches the device. */
void fake_hold_out_submits(int hold);

#endif
