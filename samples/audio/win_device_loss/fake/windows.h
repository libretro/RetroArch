/* As much of the Windows headers as asio.c, waveout.c and the pieces of
 * wdmks.c in this test name, for a build that runs anywhere. */
#ifndef FAKE_WINDOWS_H
#define FAKE_WINDOWS_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wchar.h>

typedef uint32_t DWORD, UINT, ULONG;
typedef uint16_t WORD;
typedef int32_t  LONG, HRESULT, BOOL;
typedef uintptr_t DWORD_PTR;
typedef void *HANDLE, *HWND, *HKEY, *LPVOID;
typedef char *LPSTR;
typedef unsigned char *LPBYTE;
typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
typedef GUID CLSID;
#define __cdecl
#define TRUE  1
#define FALSE 0
#define ERROR_SUCCESS              0
#define ERROR_DEVICE_NOT_CONNECTED 1167
#define WAIT_OBJECT_0              0
#define WAIT_TIMEOUT               258
#define HKEY_LOCAL_MACHINE         ((HKEY)1)
#define KEY_READ                   0
#define CP_ACP                     0
#define CLSCTX_INPROC_SERVER       1
#define SUCCEEDED(hr) ((hr) >= 0)
#define FAILED(hr)    ((hr) < 0)

LONG    RegOpenKeyExA(HKEY key, const char *name, DWORD opt, DWORD sam, HKEY *out);
LONG    RegEnumKeyExA(HKEY key, DWORD i, char *name, DWORD *len, void *a, void *b, void *c, void *d);
LONG    RegQueryValueExA(HKEY key, const char *name, void *a, void *b, LPBYTE out, DWORD *len);
#define RegCloseKey(k) ((void)0)
int     MultiByteToWideChar(UINT cp, DWORD flags, const char *s, int n, wchar_t *out, int size);
HRESULT CLSIDFromString(const wchar_t *s, CLSID *out);
#define CoInitialize(x)  0
#define CoUninitialize() ((void)0)
#define CoCreateInstance(clsid, outer, ctx, iid, out) fake_create_instance(clsid, out)
HRESULT fake_create_instance(const CLSID *clsid, void **out);
#define GetForegroundWindow() ((HWND)1)
#define GetDesktopWindow()    ((HWND)1)

HANDLE  CreateEvent(void *sec, BOOL manual, BOOL set, const char *name);
#define CloseHandle(h) ((void)(h))
#define SetEvent(h)    ((void)(h))
DWORD   WaitForSingleObject(HANDLE h, DWORD ms);
BOOL    DeviceIoControl(HANDLE h, DWORD code, void *in, DWORD in_size,
      void *out, DWORD out_size, DWORD *returned, void *ov);
DWORD   GetLastError(void);
#endif
