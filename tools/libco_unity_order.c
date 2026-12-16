/* libco.h included before libco.c defines LIBCO_C, as griffin does
 * through core_session_bus.h: the backend still has its thread_local */
#include <link/link_sched.h>
#include "../libretro-common/libco/libco.c"
