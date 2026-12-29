/* Stand-in: what gfx/drivers_context/qnx_ctx.c needs of the QNX SDK. The
 * constants only have to differ. */
#ifndef CTX_STAND_IN_QNX_H
#define CTX_STAND_IN_QNX_H
#include <stdbool.h>
typedef struct ctx_qnx_context *screen_context_t;
typedef struct ctx_qnx_window  *screen_window_t;
typedef struct ctx_qnx_display *screen_display_t;
typedef struct ctx_qnx_event   *screen_event_t;
typedef struct ctx_qnx_bps     *bps_event_t;
typedef struct { unsigned width, height; } screen_display_mode_t;
#define BPS_SUCCESS 0
enum
{
   SCREEN_FORMAT_RGBX8888 = 1, SCREEN_USAGE_OPENGL_ES2,
   SCREEN_USAGE_OPENGL_ES3, SCREEN_USAGE_ROTATION, SCREEN_PROPERTY_FORMAT,
   SCREEN_PROPERTY_USAGE, SCREEN_PROPERTY_DISPLAY, SCREEN_PROPERTY_SIZE,
   SCREEN_PROPERTY_MODE, SCREEN_PROPERTY_BUFFER_SIZE,
   SCREEN_PROPERTY_ROTATION, SCREEN_PROPERTY_DPI, SCREEN_PROPERTY_PHYSICAL_SIZE,
   SCREEN_PROPERTY_SWAP_INTERVAL
};
int screen_create_context(screen_context_t *ctx, int flags);
int screen_request_events(screen_context_t ctx);
int screen_stop_events(screen_context_t ctx);
int navigator_request_events(int flags);
int navigator_rotation_lock(bool locked);
int screen_create_window(screen_window_t *win, screen_context_t ctx);
int screen_create_window_buffers(screen_window_t win, int count);
int screen_set_window_property_iv(screen_window_t win, int name, const int *v);
int screen_get_window_property_iv(screen_window_t win, int name, int *v);
int screen_get_window_property_pv(screen_window_t win, int name, void **v);
int screen_get_display_property_iv(screen_display_t d, int name, int *v);
int screen_get_display_property_pv(screen_display_t d, int name, void **v);
#endif
