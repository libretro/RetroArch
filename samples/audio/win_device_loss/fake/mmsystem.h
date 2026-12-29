#include <windows.h>
#ifndef FAKE_MMSYSTEM_H
#define FAKE_MMSYSTEM_H
typedef struct
{
   WORD  wFormatTag, nChannels;
   DWORD nSamplesPerSec, nAvgBytesPerSec;
   WORD  nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX;
typedef struct
{
   WAVEFORMATEX Format;
   union { WORD wValidBitsPerSample; } Samples;
   DWORD dwChannelMask;
   GUID  SubFormat;
} WAVEFORMATEXTENSIBLE;
typedef struct
{
   LPSTR lpData;
   DWORD dwBufferLength, dwBytesRecorded;
   volatile DWORD dwFlags;
} WAVEHDR;
typedef HANDLE HWAVEOUT, HWAVEIN;
#define WAVE_FORMAT_PCM        1
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE
#define WAVE_MAPPER            ((UINT)-1)
#define CALLBACK_EVENT         0
#define MMSYSERR_NOERROR       0
#define WHDR_DONE              1
#define WHDR_PREPARED          2
#define waveOutOpen(h, id, f, cb, inst, fl)     ((void)(id), *(h) = (HWAVEOUT)1, 0)
#define waveOutPrepareHeader(h, hdr, n)         ((hdr)->dwFlags |= WHDR_PREPARED, 0)
#define waveOutUnprepareHeader(h, hdr, n)       ((void)0)
#define waveOutReset(h)                         ((void)0)
#define waveOutClose(h)                         ((void)0)
#define waveOutPause(h)                         ((void)0)
#define waveOutRestart(h)                       ((void)0)
UINT waveOutWrite(HWAVEOUT h, WAVEHDR *hdr, UINT n);
#define waveInGetNumDevs()                      1
#define waveInOpen(h, id, f, cb, inst, fl)      ((void)(id), *(h) = (HWAVEIN)1, 0)
#define waveInPrepareHeader(h, hdr, n)          ((hdr)->dwFlags |= WHDR_PREPARED, 0)
#define waveInUnprepareHeader(h, hdr, n)        ((void)0)
#define waveInReset(h)                          ((void)0)
#define waveInClose(h)                          0
#define waveInStart(h)                          0
#define waveInStop(h)                           0
UINT waveInAddBuffer(HWAVEIN h, WAVEHDR *hdr, UINT n);
#endif
