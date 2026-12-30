#ifndef FAKE_MMSYSTEM_H
#define FAKE_MMSYSTEM_H
#include "windows.h"
typedef struct fake_in  *HMIDIIN;
typedef struct fake_out *HMIDISTRM, *HMIDIOUT;
typedef struct
{
   LPSTR     lpData;
   DWORD     dwBufferLength, dwBytesRecorded;
   DWORD_PTR dwUser;
   DWORD     dwFlags;
} MIDIHDR, *LPMIDIHDR;
typedef struct { char szPname[32]; } MIDIINCAPSA, MIDIOUTCAPSA;
typedef struct { DWORD cbStruct, dwTimeDiv; } MIDIPROPTIMEDIV;
typedef struct { DWORD cbStruct, dwTempo; } MIDIPROPTEMPO;
#define MMSYSERR_NOERROR  0
#define MIDIERR_STILLPLAYING 65
#define MHDR_DONE         1
#define MHDR_PREPARED     2
#define MHDR_INQUEUE      4
#define MIM_OPEN          0x3C1
#define MIM_CLOSE         0x3C2
#define MIM_DATA          0x3C3
#define MIM_LONGDATA      0x3C4
#define CALLBACK_NULL     0
#define CALLBACK_FUNCTION 0x30000
#define MIDIPROP_SET      0x80000000u
#define MIDIPROP_GET      0x40000000u
#define MIDIPROP_TIMEDIV  1
#define MIDIPROP_TEMPO    2
#define MEVT_F_SHORT      0u
#define MEVT_F_LONG       0x80000000u
#define MEVT_SHORTMSG     0u
#define MEVT_NOP          (2u << 24)
#define MEVT_LONGMSG      0x80u
UINT midiInGetNumDevs(void);
UINT midiOutGetNumDevs(void);
MMRESULT midiInGetDevCapsA(DWORD_PTR i, MIDIINCAPSA *c, UINT n);
MMRESULT midiOutGetDevCapsA(DWORD_PTR i, MIDIOUTCAPSA *c, UINT n);
MMRESULT midiInOpen(HMIDIIN *h, UINT i, DWORD_PTR cb, DWORD_PTR user, DWORD f);
MMRESULT midiInStart(HMIDIIN h);
MMRESULT midiInStop(HMIDIIN h);
MMRESULT midiInReset(HMIDIIN h);
MMRESULT midiInClose(HMIDIIN h);
MMRESULT midiInPrepareHeader(HMIDIIN h, LPMIDIHDR b, UINT n);
MMRESULT midiInUnprepareHeader(HMIDIIN h, LPMIDIHDR b, UINT n);
MMRESULT midiInAddBuffer(HMIDIIN h, LPMIDIHDR b, UINT n);
MMRESULT midiStreamOpen(HMIDISTRM *h, UINT *i, DWORD n, DWORD_PTR cb, DWORD_PTR user, DWORD f);
MMRESULT midiStreamProperty(HMIDISTRM h, LPBYTE p, DWORD f);
MMRESULT midiStreamRestart(HMIDISTRM h);
MMRESULT midiStreamStop(HMIDISTRM h);
MMRESULT midiStreamClose(HMIDISTRM h);
MMRESULT midiStreamOut(HMIDISTRM h, LPMIDIHDR b, UINT n);
MMRESULT midiOutPrepareHeader(HMIDIOUT h, LPMIDIHDR b, UINT n);
MMRESULT midiOutUnprepareHeader(HMIDIOUT h, LPMIDIHDR b, UINT n);
#endif
