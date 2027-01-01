#ifndef MENU_QR_H
#define MENU_QR_H

#include <boolean.h>
#include <stdint.h>
#include <stddef.h>

struct video_frame_info;
struct rqr_grid;

void menu_qr_enable(bool enabled);
bool menu_qr_active(void);
bool menu_qr_key(bool down, unsigned code, bool command, bool shift);
void menu_qr_poll(void);
/* A menu client can lend a writer or consume a scan under the session
 * lock. Neither callback may retain the buffer or re-enter the session. */
bool menu_qr_open(size_t (*write_text)(char *, size_t, void *), void *ctx);
void menu_qr_close(void);
bool menu_qr_consume(void (*receive)(char *, void *), void *ctx);
void menu_qr_request_paste(bool camera);
bool menu_qr_scan_pending(void);
void menu_qr_request_copy_image(void);
void menu_qr_draw(struct video_frame_info *info);

#ifdef __APPLE__
#include <defines/cocoa_defines.h>
#endif
#if defined(__APPLE__) && TARGET_OS_OSX && defined(HAVE_COCOA)
#define MENU_QR_COCOA
#endif
#if defined(HAVE_X11) || defined(HAVE_WAYLAND)
#define MENU_QR_SELECTION
#endif
#if defined(MENU_QR_SELECTION) || defined(MENU_QR_COCOA) || defined(ANDROID) || \
      (defined(_WIN32) && defined(HAVE_RPNG) && !defined(_XBOX) && !defined(__WINRT__))
#define MENU_QR_PACKED_PNG
/* Called with a drop loan. Success consumes the loan; on a layout
 * mismatch keep it for the ordinary image decoder. */
bool menu_qr_try_png_drop(const void *data, size_t size);
/* A NULL destination measures the exact native payload. An undersized
 * destination is rejected before the first byte is written. */
unsigned menu_qr_png_write(uint8_t *dst, size_t capacity,
      const struct rqr_grid *grid);
#endif
#ifdef MENU_QR_COCOA
bool cocoa_qr_copy_image(const struct rqr_grid *grid);
#endif
#if defined(MENU_QR_SELECTION) || defined(MENU_QR_COCOA) || defined(ANDROID) || \
      (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__))
#define MENU_QR_DRAG
/* The ticket identifies the symbol under the press. No frame or payload
 * is held across mouse tracking. Consume the view inside the callback. */
typedef struct menu_qr_export
{
   const struct rqr_grid *grid;
   const char *text;
   size_t length;
#ifdef ANDROID
   const uint16_t *wide;
   size_t units;
#endif
   unsigned side;
   void (*paint)(uint32_t *pixels, unsigned side);
} menu_qr_export_t;
#ifdef ANDROID
void *android_qr_payload(const menu_qr_export_t *view);
#endif

unsigned menu_qr_drag_hit(int x, int y, unsigned width, unsigned height);
void *menu_qr_drag_export(unsigned ticket, bool text,
      void *(*consume)(const menu_qr_export_t *view));

/* X11 and Wayland retain an immutable selection until the last send
 * completes. Only one outgoing QR drag may own this storage at a time. */
typedef struct menu_qr_transfer
{
   const uint8_t *bytes;
   unsigned length;
} menu_qr_transfer_t;

/* Desktop drag sources share the same immutable byte view. */
unsigned menu_core_drag_ticket(void);
const menu_qr_transfer_t *menu_core_drag_acquire(unsigned ticket, bool *text);
void menu_core_drag_release(const menu_qr_transfer_t *view);

#ifdef MENU_QR_SELECTION
const menu_qr_transfer_t *menu_qr_drag_acquire(unsigned ticket, bool text);
void menu_qr_drag_release(const menu_qr_transfer_t *transfer);
#endif
#endif
/* Acquire before decoding dropped files. A successful loan ends at
 * the call to menu_qr_text or menu_qr_image, including failed input. */
bool menu_qr_begin_drop(void);
#ifdef ANDROID
struct rqr_image;
bool menu_qr_scan_drop(const struct rqr_image *image);
void menu_qr_finish_drop(bool ok);
#endif
void menu_qr_text(const char *text, size_t length);
void menu_qr_image(const void *pixels, unsigned width, unsigned height);
void menu_qr_preview(const void *pixels, unsigned width, unsigned height,
      size_t pitch, bool planar);

#endif
