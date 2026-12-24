/* One language's packed message table as an object file, for the
 * build to cut a language pack from (see Makefile.psl1ght, lang-obj). */
#include <stdint.h>

#include "msg_hash.h"
#include LANG_HEADER

const uint32_t ps3_lang_pack_last      = (uint32_t)MSG_LAST;
const void *const ps3_lang_pack_keep[] = { LANG_IDS, &LANG_BLOB };
