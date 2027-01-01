#ifndef RETROARCH_CLIPBOARD_H
#define RETROARCH_CLIPBOARD_H

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#if defined(__APPLE__) && defined(__MACH__)
#include <TargetConditionals.h>
#endif

RETRO_BEGIN_DECLS

/* Plain UTF-8 text. Call from the platform UI/event thread.
 * The caller frees the returned string. NULL indicates unavailable text. */
char *frontend_clipboard_get_text(void);
bool frontend_clipboard_set_text(const char *text);

/* Transfer one reference to immutable, NUL-terminated UTF-8. Its owner
 * must keep text valid until release(owner). Success calls release once,
 * immediately or when the selection is replaced/destroyed. A failed
 * offer leaves the reference with the caller. All on the event thread. */
typedef void (*frontend_clipboard_release_t)(void *owner);
bool frontend_clipboard_offer_text(const char *text, void *owner,
      frontend_clipboard_release_t release);

/* A successful call consumes malloc-owned text. On failure it remains
 * owned by the caller. Useful when a formatter already allocated it. */
bool frontend_clipboard_take_text(char *text);

/* The UTF-8 bytes are NUL terminated. The view expires when the callback
 * returns. Consume it synchronously without re-entering the frontend or
 * pumping events. The return value reports the consumer's result. */
typedef bool (*frontend_clipboard_reader_t)(const char *text, size_t length,
      void *userdata);
bool frontend_clipboard_read_text(frontend_clipboard_reader_t reader,
      void *userdata);

#if (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)) || \
      ((defined(HAVE_X11) || (defined(HAVE_WAYLAND) && defined(HAVE_THREADS))) && \
       defined(HAVE_RPNG) && !defined(__APPLE__) && !defined(ANDROID))
#define HAVE_CLIPBOARD_BINARY
bool frontend_clipboard_read_binary(const char *mime,
      frontend_clipboard_reader_t reader, void *userdata);
bool frontend_clipboard_set_binary(const char *mime, const void *data, size_t size);
#endif

/* A single native file reference, returned as a malloc-owned UTF-8 path. */
char *frontend_clipboard_get_file(void);

#if !defined(_XBOX) && !defined(__WINRT__) && \
      (!(defined(__APPLE__) && defined(__MACH__)) || TARGET_OS_OSX || \
       (TARGET_OS_IPHONE && !TARGET_OS_TV))
#define HAVE_CLIPBOARD_FILE_LIST
/* Native file selection as malloc-owned UTF-8 paths, separated by LF. */
char *frontend_clipboard_get_files(void);
#endif

#define CLIPBOARD_MAX_PIXELS (64u * 1024u * 1024u)

struct clipboard_image
{
   /* Caller owns these top-down XRGB8888 or straight ARGB8888 pixels. */
   uint32_t *pixels;
   unsigned width;
   unsigned height;
   bool has_alpha; /* PNG decoder supplies alpha. */
};

#if defined(HAVE_RPNG) && !defined(ANDROID) && !defined(_WIN32) && \
      (defined(HAVE_X11) || (defined(HAVE_WAYLAND) && defined(HAVE_THREADS)) || (defined(__APPLE__) && TARGET_OS_OSX))
#define HAVE_CLIPBOARD_PNG_WRITE
#endif

#if defined(HAVE_CLIPBOARD_PNG_WRITE) || \
      (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__))
#define HAVE_CLIPBOARD_IMAGE_WRITE
struct texture_image;
bool frontend_clipboard_set_image(const struct texture_image *image);
#if defined(_WIN32) && defined(HAVE_RQR)
/* Convert Unicode directly into caller storage including a terminator.
 * Returns zero if empty, invalid, unavailable or too large. */
size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity);
/* Top-down BGRX view. Consume inside the call, without pumping events
 * or opening the clipboard. Returns true if the callback was invoked. */
bool frontend_clipboard_visit_bgrx(void (*visit)(const void *pixels,
      unsigned width, unsigned height, void *ctx), void *ctx);
bool frontend_clipboard_draw_square(unsigned side,
      void (*paint)(uint32_t *pixels, unsigned side));
#endif
#ifdef HAVE_CLIPBOARD_PNG_WRITE
#if !defined(__APPLE__)
/* Takes ownership even if no selection backend accepts the PNG. */
bool frontend_clipboard_offer_png(uint8_t *png, size_t size);
/* Consumes one reference even on failure. Wayland may release on a
 * sender thread once the last outstanding write completes. */
bool frontend_clipboard_offer_png_ref(uint8_t *png, size_t size,
      frontend_clipboard_release_t release);
#endif
uint8_t *frontend_clipboard_encode_image(const struct texture_image *image, size_t *size);
#endif
#endif

#ifdef HAVE_RPNG
bool frontend_clipboard_decode_png(const char *data, size_t len, void *userdata);
#endif
#if defined(HAVE_RQR) && (defined(ANDROID) || (defined(__APPLE__) && defined(HAVE_COCOA)) || \
      (defined(HAVE_RPNG) && (defined(HAVE_X11) || defined(HAVE_WAYLAND) || \
      (defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)))))
#define HAVE_CLIPBOARD_PNG_VISIT
#ifdef ANDROID
struct rqr_image;
struct rqr_grid;
bool frontend_clipboard_copy_qr_text(const uint16_t *text, size_t units);
bool frontend_clipboard_copy_qr(const struct rqr_grid *grid);
size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity);
/* Returns true when an image was visited, including a failed scan. */
bool frontend_clipboard_visit_qr(bool (*png)(const void *, size_t),
      bool (*scan)(const struct rqr_image *), bool *result);
#else
/* Try a borrowed PNG before decoding the same pasteboard data. On
 * success a NULL pixels field means the visitor consumed the image. */
bool frontend_clipboard_get_image_or_visit_png(struct clipboard_image *image,
      bool (*visit)(const void *, size_t));
#endif
#endif
bool frontend_clipboard_get_image(struct clipboard_image *image);

RETRO_END_DECLS

#endif
