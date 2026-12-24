#ifndef MENU_QR_H
#define MENU_QR_H

#include <boolean.h>
#include <stdint.h>
#include <stddef.h>

struct video_frame_info;

void menu_qr_enable(bool enabled);
bool menu_qr_active(void);
bool menu_qr_key(bool down, unsigned code, bool command, bool shift);
void menu_qr_poll(void);
void menu_qr_draw(struct video_frame_info *info);
/* Acquire before decoding dropped files. A successful loan ends at
 * the call to menu_qr_text or menu_qr_image, including failed input. */
bool menu_qr_begin_drop(void);
void menu_qr_text(const char *text, size_t length);
void menu_qr_image(const void *pixels, unsigned width, unsigned height);
void menu_qr_preview(const void *pixels, unsigned width, unsigned height,
      size_t pitch, bool planar);

#endif
