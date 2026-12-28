/* Switch 2 usb:ds adapter. The interface command numbers and descriptor
 * layout follow Craig Carnell's libounce work in RetroArch #20403. */
#include <switch.h>
#include <retro_atomic.h>
#include <string.h>
#include <stdlib.h>
#include "switch_mtp.h"
#include "../../verbosity.h"

#define DMA_SIZE 65536
#define MTP_SERIAL "0000000000000001"

struct mtp_usb
{
   Service interface;
   UsbDsEndpoint ep[3];
   unsigned packet;
   size_t cursor, received;
   uint32_t remaining;
   int connected;
};
static unsigned char dma[DMA_SIZE] __attribute__((aligned(4096)));
static Thread worker;
static UEvent changed;
static int started;
static retro_atomic_int_t request = RETRO_ATOMIC_INT_INITIALIZER(0);

static int stopping(void)
{
   return retro_atomic_load_acquire_int(&request) != 1;
}

/* On libounce the generic interface helper requests the Switch 1
 * control events. MTP uses only the three endpoint events. */
static Result open_endpoint(struct mtp_usb *usb, unsigned index, u8 address)
{
   UsbDsEndpoint *ep = &usb->ep[index];
   Handle h = INVALID_HANDLE;
   Result rc;
   serviceAssumeDomain(&usb->interface);
   rc = serviceDispatchIn(&usb->interface, 0, address, .out_num_objects = 1,
                          .out_objects = &ep->s);
   if (R_FAILED(rc))
      return rc;
   serviceAssumeDomain(&ep->s);
   rc = serviceDispatch(&ep->s, 2,
                        .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
                        .out_handles = &h);
   if (R_SUCCEEDED(rc))
   {
      eventLoadRemote(&ep->CompletionEvent, h, false);
      ep->initialized = true;
   }
   return rc;
}

static Result append(struct mtp_usb *usb, u32 speed, const void *ptr,
                     size_t size)
{
   /* AppendConfigurationData is command 6 on Switch 2. */
   serviceAssumeDomain(&usb->interface);
   return serviceDispatchIn(
       &usb->interface, 6, speed,
       .buffer_attrs = {SfBufferAttr_In | SfBufferAttr_HipcMapAlias},
       .buffers = {{ptr, size}});
}

#define USB_TRY(call)                                                          \
   do                                                                          \
   {                                                                           \
      Result status = (call);                                                  \
      if (R_FAILED(status))                                                    \
         return status;                                                        \
   } while (0)

static Result configure_speed(struct mtp_usb *usb, UsbDeviceSpeed speed,
                              u8 slot, u8 label)
{
   u8 interface_desc[] = {9, USB_DT_INTERFACE, 0, 0, 3, 6, 1, 1, 0};
   u8 ep[] = {7, USB_DT_ENDPOINT, 0, USB_TRANSFER_TYPE_BULK, 0, 0, 0};
   u8 companion[] = {6, USB_DT_SS_ENDPOINT_COMPANION, 0, 0, 0, 0};
   unsigned i;
   unsigned packet = speed == UsbDeviceSpeed_Super  ? 1024
                     : speed == UsbDeviceSpeed_High ? 512
                                                    : 64;
   interface_desc[2] = slot;
   interface_desc[8] = label;
   USB_TRY(append(usb, speed, interface_desc, sizeof(interface_desc)));
   for (i = 0; i < 3; i++)
   {
      ep[2] = (i == 1 ? 0 : USB_ENDPOINT_IN) + slot + 1 + (i == 2);
      if (i == 2)
      {
         packet = 24;
         ep[3] = USB_TRANSFER_TYPE_INTERRUPT;
         ep[6] = 6;
         companion[4] = 24;
      }
      ep[4] = (u8)packet;
      ep[5] = (u8)(packet >> 8);
      USB_TRY(append(usb, speed, ep, sizeof(ep)));
      if (speed == UsbDeviceSpeed_Super)
         USB_TRY(append(usb, speed, companion, sizeof(companion)));
   }
   return 0;
}

static Result configure(struct mtp_usb *usb)
{
   static const u16 language = 0x409;
   static const u8 bos[] = {
       5, USB_DT_BOS, 22, 0, 2, 7,  USB_DT_DEVICE_CAPABILITY,
       2, 2,          0,  0, 0, 10, USB_DT_DEVICE_CAPABILITY,
       3, 0,          14, 0, 3, 0,  0,
       0};
   struct usb_device_descriptor dev = {0};
   Service *ds = usbDsGetServiceSession();
   u8 slot, label;
   Result rc;
   int super, full;
   dev.bLength = USB_DT_DEVICE_SIZE;
   dev.bDescriptorType = USB_DT_DEVICE;
   dev.bcdUSB = 0x200;
   dev.bMaxPacketSize0 = 64;
   dev.idVendor = 0x057e;
   dev.idProduct = 0x201d;
   dev.bcdDevice = 0x100;
   dev.bNumConfigurations = 1;
   USB_TRY(usbDsAddUsbLanguageStringDescriptor(NULL, &language, 1));
   USB_TRY(usbDsAddUsbStringDescriptor(&dev.iManufacturer, "Nintendo"));
   USB_TRY(usbDsAddUsbStringDescriptor(&dev.iProduct, "RetroArch Switch 2"));
   USB_TRY(usbDsAddUsbStringDescriptor(&dev.iSerialNumber, MTP_SERIAL));
   USB_TRY(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_High, &dev));
   dev.bcdUSB = 0x110;
   full = R_SUCCEEDED(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Full, &dev));
   dev.bcdUSB = 0x300;
   dev.bMaxPacketSize0 = 9;
   super = R_SUCCEEDED(usbDsSetBinaryObjectStore(bos, sizeof(bos))) &&
           R_SUCCEEDED(usbDsSetUsbDeviceDescriptor(UsbDeviceSpeed_Super, &dev));
   for (slot = 0; slot < 4; slot++)
   {
      serviceAssumeDomain(ds);
      rc = serviceDispatchIn(ds, 1, slot, .out_num_objects = 1,
                             .out_objects = &usb->interface);
      if (R_SUCCEEDED(rc))
         break;
   }
   if (R_FAILED(rc))
      return rc;
   USB_TRY(usbDsAddUsbStringDescriptor(&label, "MTP"));
   if (full)
      USB_TRY(configure_speed(usb, UsbDeviceSpeed_Full, slot, label));
   USB_TRY(configure_speed(usb, UsbDeviceSpeed_High, slot, label));
   if (super)
      USB_TRY(configure_speed(usb, UsbDeviceSpeed_Super, slot, label));
   USB_TRY(open_endpoint(usb, 0, USB_ENDPOINT_IN + slot + 1));
   USB_TRY(open_endpoint(usb, 1, slot + 1));
   USB_TRY(open_endpoint(usb, 2, USB_ENDPOINT_IN + slot + 2));
   return usbDsEnable();
}

static void detach(struct mtp_usb *usb)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      UsbDsEndpoint *ep = &usb->ep[i];
      if (ep->initialized)
         eventClose(&ep->CompletionEvent);
      if (serviceIsActive(&ep->s))
      {
         serviceAssumeDomain(&ep->s);
         serviceClose(&ep->s);
      }
   }
   if (serviceIsActive(&usb->interface))
   {
      serviceAssumeDomain(&usb->interface);
      serviceClose(&usb->interface);
   }
   usbDsExit();
}

static int connected(struct mtp_usb *usb)
{
   UsbState state;
   if (R_FAILED(usbDsGetState(&state)))
      return 0;
   if (state != UsbState_Suspended)
      usb->connected = state == UsbState_Configured;
   return usb->connected;
}

static int transfer(struct mtp_usb *usb, unsigned index, u32 size, u32 *got)
{
   UsbDsEndpoint *ep = &usb->ep[index];
   Event *link = usbDsGetStateChangeEvent();
   UsbDsReportData report;
   u32 urb;
   if (stopping() ||
       R_FAILED(usbDsEndpoint_PostBufferAsync(ep, dma, size, &urb)))
      return 0;
   for (;;)
   {
      s32 ready;
      Result rc =
          waitMulti(&ready, UINT64_MAX, waiterForUEvent(&changed),
                    waiterForEvent(&ep->CompletionEvent), waiterForEvent(link));
      if (R_FAILED(rc) || stopping())
         break;
      if (ready == 1)
      {
         eventClear(&ep->CompletionEvent);
         return R_SUCCEEDED(usbDsEndpoint_GetReportData(ep, &report)) &&
                R_SUCCEEDED(usbDsParseReportData(&report, urb, NULL, got)) &&
                *got <= size;
      }
      if (ready == 2)
      {
         eventClear(link);
         if (!connected(usb))
            break;
      }
   }
   usbDsEndpoint_Cancel(ep);
   if (R_SUCCEEDED(eventWait(&ep->CompletionEvent, 1000000000)))
   {
      eventClear(&ep->CompletionEvent);
      usbDsEndpoint_GetReportData(ep, &report);
   }
   return 0;
}

static int receive_data(void *ctx, void *dst, size_t size)
{
   struct mtp_usb *usb = (struct mtp_usb *)ctx;
   unsigned char *p = (unsigned char *)dst;
   while (size)
   {
      size_t n;
      if (usb->cursor == usb->received)
      {
         u32 got;
         if (!transfer(usb, 1, DMA_SIZE, &got))
            return 0;
         /* A host can send the 12-byte data header separately. Any
          * other early short transfer ends an incomplete container.
          * Never fill a truncated upload with the next command. */
         if (!usb->remaining)
         {
            if (!got)
               continue;
            if (got < 12)
               return 0;
            usb->remaining = dma[0] | ((uint32_t)dma[1] << 8)
                  | ((uint32_t)dma[2] << 16) | ((uint32_t)dma[3] << 24);
            if (got != 12 && got < DMA_SIZE && got < usb->remaining)
               return 0;
         }
         else if (got < DMA_SIZE && got < usb->remaining)
            return 0;
         if (got > usb->remaining)
            return 0;
         usb->remaining -= got;
         usb->cursor = 0;
         usb->received = got;
      }
      n = usb->received - usb->cursor;
      if (n > size)
         n = size;
      memcpy(p, dma + usb->cursor, n);
      p += n;
      usb->cursor += n;
      size -= n;
   }
   return 1;
}

static int send_data(void *ctx, const void *src, size_t size, int final)
{
   struct mtp_usb *usb = (struct mtp_usb *)ctx;
   const unsigned char *p = (const unsigned char *)src;
   u32 got;
   int terminate = final && !(size % usb->packet);
   if (usb->cursor != usb->received || usb->remaining)
      return 0;
   while (size)
   {
      u32 n = size > DMA_SIZE ? DMA_SIZE : (u32)size;
      memcpy(dma, p, n);
      if (!transfer(usb, 0, n, &got) || got != n)
         return 0;
      size -= n;
      p += n;
   }
   return !terminate || transfer(usb, 0, 0, &got);
}

static void serve(struct mtp_usb *usb)
{
   struct mtp_store store;
   struct mtp_server *server;
   struct mtp_io io;
   UsbDeviceSpeed speed;
   io.userdata = usb;
   io.send = send_data;
   io.receive = receive_data;
   if (R_FAILED(usbDsGetSpeed(&speed)))
      return;
   usb->packet = speed == UsbDeviceSpeed_Super  ? 1024
                 : speed == UsbDeviceSpeed_Full ? 64
                                                : 512;
   if (!switch_mtp_store_init(&store, "sdmc:", stopping))
      return;
   store.serial = MTP_SERIAL;
   server = mtp_server_new(&store);
   if (server)
   {
      while (!stopping() && mtp_server_step(server, &io))
      {
      }
      mtp_server_free(server);
   }
   switch_mtp_store_free(&store);
}

static void usb_worker(void *arg)
{
   (void)arg;
   for (;;)
   {
      struct mtp_usb usb;
      Result rc;
      Event *link;
      int mode = retro_atomic_load_acquire_int(&request);
      if (mode < 0)
         return;
      if (!mode)
      {
         waitSingle(waiterForUEvent(&changed), UINT64_MAX);
         continue;
      }
      memset(&usb, 0, sizeof(usb));
      rc = usbDsInitialize();
      if (R_SUCCEEDED(rc))
      {
         rc = configure(&usb);
         if (R_SUCCEEDED(rc))
         {
            link = usbDsGetStateChangeEvent();
            while (!stopping() && !connected(&usb))
            {
               s32 ready;
               rc = waitMulti(&ready, UINT64_MAX, waiterForUEvent(&changed),
                              waiterForEvent(link));
               if (R_FAILED(rc))
                  break;
               if (ready == 1)
                  eventClear(link);
            }
            if (!stopping() && usb.connected)
               serve(&usb);
         }
         detach(&usb);
      }
      if (R_FAILED(rc))
      {
         RARCH_ERR("[MTP] USB setup failed (0x%x).\n", rc);
         waitSingle(waiterForUEvent(&changed), UINT64_MAX);
      }
      else if (!stopping())
         /* Allow the host to observe a detach before re-registering. */
         waitSingle(waiterForUEvent(&changed), 250000000);
   }
}

void switch_mtp_enable(int enabled)
{
   if (!started)
   {
      if (!enabled)
         return;
      ueventCreate(&changed, true);
      retro_atomic_store_release_int(&request, 1);
      if (R_FAILED(threadCreate(&worker, usb_worker, NULL, NULL, 128 * 1024,
                                0x3b, -2)))
      {
         RARCH_ERR("[MTP] Cannot create USB worker.\n");
         return;
      }
      if (R_FAILED(threadStart(&worker)))
      {
         threadClose(&worker);
         RARCH_ERR("[MTP] Cannot start USB worker.\n");
         return;
      }
      started = 1;
      return;
   }
   retro_atomic_store_release_int(&request, enabled ? 1 : 0);
   ueventSignal(&changed);
}

void switch_mtp_exit(void)
{
   if (!started)
      return;
   retro_atomic_store_release_int(&request, -1);
   ueventSignal(&changed);
   threadWaitForExit(&worker);
   threadClose(&worker);
   started = 0;
}
