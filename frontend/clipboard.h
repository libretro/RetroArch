#ifndef RETROARCH_CLIPBOARD_H
#define RETROARCH_CLIPBOARD_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Plain UTF-8 text. Call from the platform UI/event thread.
 * The caller frees the returned string. NULL indicates unavailable text. */
char *frontend_clipboard_get_text(void);
bool frontend_clipboard_set_text(const char *text);

RETRO_END_DECLS

#endif
