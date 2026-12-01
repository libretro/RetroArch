/* Host stand-in for libctru's 3ds/types.h: the few names the crypto's
 * random path and the HID stub use, with
 * result.h's success tests. */
#ifndef PLATFORM_STUB_3DS_TYPES_H
#define PLATFORM_STUB_3DS_TYPES_H
#include <stdint.h>
typedef int32_t Result;
#define R_SUCCEEDED(res) ((res) >= 0)
#define R_FAILED(res)    ((res) < 0)
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint16_t u16;
typedef int16_t s16;
#endif
