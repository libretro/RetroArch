/* As much of Windows as midi/drivers/winmm_midi.c is written against. */
#ifndef FAKE_WINDOWS_H
#define FAKE_WINDOWS_H
#include <stdint.h>
#include <stddef.h>
typedef uint32_t  DWORD, UINT, MMRESULT;
typedef uintptr_t DWORD_PTR;
typedef uint8_t   BYTE, *LPBYTE;
typedef char     *LPSTR;
#define CALLBACK
#endif
