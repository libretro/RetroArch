/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef _MMDEVICE_COMMON_INLINE_H
#define _MMDEVICE_COMMON_INLINE_H

#include <stdlib.h>

/* Fix for MSYS2 increasing _WIN32_WINNT to 0x0603 */
#if defined(__MINGW32__) || defined(__MINGW64__)
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winerror.h>
#include <propidl.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <audioclient.h>

#include <retro_common_api.h>
#include <retro_atomic.h>

/* One statement, so that a RELEASE() under an unbraced if or else
 * behaves the way it reads. It was two - the test-and-release, then
 * the assignment - and the assignment sat outside whatever guarded
 * the macro: written under an if, the interface was released
 * conditionally and the pointer cleared regardless, which is a
 * feature silently switched off rather than a crash, and the
 * compiler's -Wmultistatement-macros is the only thing that says so. */
#if defined(__cplusplus) && !defined(CINTERFACE)
#define RELEASE(x) \
   do { \
      if (x) \
         (x)->Release(); \
      (x) = NULL; \
   } while (0)
#else
#define RELEASE(x) \
   do { \
      if (x) \
         (x)->lpVtbl->Release(x); \
      (x) = NULL; \
   } while (0)
#endif

#if defined(__cplusplus) && !defined(CINTERFACE)
typedef struct IMMNotificationClientVtbl {
    BEGIN_INTERFACE

    /*** IUnknown methods ***/
    HRESULT (STDMETHODCALLTYPE *IMM_QueryInterface)(
        IMMNotificationClient *This,
        REFIID riid,
        void **ppvObject);

    ULONG (STDMETHODCALLTYPE *IMM_AddRef)(
        IMMNotificationClient *This);

    ULONG (STDMETHODCALLTYPE *IMM_Release)(
        IMMNotificationClient *This);

    /*** IMMNotificationClient methods ***/
    HRESULT (STDMETHODCALLTYPE *OnDeviceStateChanged)(
        IMMNotificationClient *This,
        LPCWSTR pwstrDeviceId,
        DWORD dwNewState);

    HRESULT (STDMETHODCALLTYPE *OnDeviceAdded)(
        IMMNotificationClient *This,
        LPCWSTR pwstrDeviceId);

    HRESULT (STDMETHODCALLTYPE *OnDeviceRemoved)(
        IMMNotificationClient *This,
        LPCWSTR pwstrDeviceId);

    HRESULT (STDMETHODCALLTYPE *OnDefaultDeviceChanged)(
        IMMNotificationClient *This,
        EDataFlow flow,
        ERole role,
        LPCWSTR pwstrDeviceId);

    HRESULT (STDMETHODCALLTYPE *OnPropertyValueChanged)(
        IMMNotificationClient *This,
        LPCWSTR pwstrDeviceId,
        const PROPERTYKEY key);

    END_INTERFACE
} IMMNotificationClientVtbl;
#endif

#if !defined(_XBOX) && !defined(__WINRT__)
typedef struct MyNotificationClient {
    IMMNotificationClientVtbl *lpVtbl;
    retro_atomic_int_t refCount;
    HANDLE changed;
} MyNotificationClient;
#endif

#ifdef _MSC_VER
DEFINE_GUID(IID_IAudioClient, 0x1CB9AD4C, 0xDBFA, 0x4C32, 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2);
DEFINE_GUID(IID_IAudioRenderClient, 0xF294ACFC, 0x3146, 0x4483, 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2);
DEFINE_GUID(IID_IAudioCaptureClient, 0xC8ADBD64, 0xE71E, 0x48A0, 0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17);
DEFINE_GUID(IID_IMMNotificationClient, 0x7991EEC9, 0x7E89, 0x4D85, 0x83, 0x90, 0x6C, 0x70, 0x3C, 0xEC, 0x60, 0xC0);
DEFINE_GUID(IID_IMMDeviceEnumerator, 0xA95664D2, 0x9614, 0x4F35, 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6);
DEFINE_GUID(CLSID_MMDeviceEnumerator, 0xBCDE0395, 0xE52F, 0x467C, 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E);
#undef KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
DEFINE_GUID(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
/* The PCM subtype, for a WAVEFORMATEXTENSIBLE of integer samples
 * wider than stereo; defined here for the same reason the float one
 * is - MSVC's headers declare it without an instance to link. */
#undef KSDATAFORMAT_SUBTYPE_PCM
DEFINE_GUID(KSDATAFORMAT_SUBTYPE_PCM, 0x00000001, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
#endif

/* IEC 61937 over WASAPI: a compressed stream is an exclusive-mode
 * WAVEFORMATEXTENSIBLE whose subtype names the codec, extended with
 * the encoded rate, channel count and byte rate; the carrier is
 * 2-channel 16-bit PCM. Neither MinGW's headers nor MSVC's give an
 * instance of the subtype GUID to link, and MinGW lacks the struct,
 * so both are here under our own names. The Dolby Digital subtype is
 * KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_DIGITAL, 00000092-0000-0010-
 * 8000-00aa00389b71. */
typedef struct
{
   WAVEFORMATEXTENSIBLE FormatExt;
   DWORD dwEncodedSamplesPerSec;
   DWORD dwEncodedChannelCount;
   DWORD dwAverageBytesPerSec;
} mmdevice_iec61937_format_t;
static const GUID mmdevice_SUBTYPE_IEC61937_DOLBY_DIGITAL =
   { 0x00000092, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

DEFINE_PROPERTYKEY(PKEY_Device_FriendlyName, 0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0, 14); /* DEVPROP_TYPE_STRING */

/* IAudioClient3 (Windows 10 1607+): shared-mode streams at an engine
 * period smaller than the default. Only compiled where the SDK declares
 * the interface; older SDKs take the IAudioClient path unchanged. The
 * IID is defined here under our own name rather than relying on the
 * SDK's IID_IAudioClient3 export, which mingw's libuuid does not carry. */
#ifdef __IAudioClient3_INTERFACE_DEFINED__
static const GUID mmdevice_IID_IAudioClient3 =
   { 0x7ed4ee07, 0x8e67, 0x4cd4, { 0x8c, 0x1a, 0x2b, 0x7a, 0x59, 0x87, 0xad, 0x42 } };
#endif

/* IAudioClock and IAudioClock2: the device's own playback position,
 * which is what a sink-rate estimate wants and what counting service
 * events only approximates. IAudioClock reports a position in units
 * of its own frequency, paired with the QPC value it was sampled at;
 * IAudioClock2 reports the hardware's position in frames directly and
 * is shared-mode only. Their IIDs are defined here for the same
 * reason IAudioClient3's is: mingw's libuuid does not export them. */
static const GUID mmdevice_IID_IAudioClock =
   { 0xcd63314f, 0x3fba, 0x4a1b, { 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7 } };
static const GUID mmdevice_IID_IAudioClock2 =
   { 0x6f49ff73, 0x6727, 0x49ac, { 0xa0, 0x08, 0xd9, 0x8c, 0xf5, 0xe7, 0x00, 0x48 } };

#if defined(__cplusplus) && !defined(CINTERFACE)
#define _IMMDeviceCollection_Item(This,nDevice,ppdevice) (This)->Item(nDevice,ppdevice)
#define _IAudioClient_Start(This)	( (This)->Start() )
#define _IAudioClient_Stop(This)	( (This)->Stop() )
#define _IAudioClient_Reset(This)	( (This)->Reset() )
#define _IAudioClient_GetCurrentPadding(This,pNumPaddingFrames)	\
   ( (This)->GetCurrentPadding(pNumPaddingFrames) )
#define _IAudioRenderClient_GetBuffer(This,NumFramesRequested,ppData)	\
   ( (This)->GetBuffer(NumFramesRequested,ppData) )
#define _IAudioRenderClient_ReleaseBuffer(This,NumFramesWritten,dwFlags)	\
   ( (This)->ReleaseBuffer(NumFramesWritten,dwFlags) )
#define _IAudioClient_GetService(This,riid,ppv) ( (This)->GetService(riid,ppv) )
#define _IAudioClock_GetFrequency(This,p) ( (This)->GetFrequency(p) )
#define _IAudioClock_GetPosition(This,p,q) ( (This)->GetPosition(p,q) )
#define _IAudioClock_QueryInterface(This,riid,ppv) ( (This)->QueryInterface(riid,ppv) )
#define _IAudioClock2_GetDevicePosition(This,p,q) ( (This)->GetDevicePosition(p,q) )
#define _IAudioClient_SetEventHandle(This,eventHandle)	( (This)->SetEventHandle(eventHandle) )
#define _IAudioClient_GetBufferSize(This,pNumBufferFrames) ( (This)->GetBufferSize(pNumBufferFrames) )
#define _IAudioClient_GetStreamLatency(This,phnsLatency)	( (This)->GetStreamLatency(phnsLatency) )
#define _IAudioClient_GetDevicePeriod(This,phnsDefaultDevicePeriod,phnsMinimumDevicePeriod)	( (This)->GetDevicePeriod(phnsDefaultDevicePeriod,phnsMinimumDevicePeriod) )
#define _IAudioClient_Initialize(This,ShareMode,StreamFlags,hnsBufferDuration,hnsPeriodicity,pFormat,AudioSessionGuid) \
   ( (This)->Initialize(ShareMode,StreamFlags,hnsBufferDuration,hnsPeriodicity,pFormat,AudioSessionGuid))
#define _IAudioClient_QueryInterface(This,riid,ppv) ( (This)->QueryInterface(*(riid),ppv) )
#ifdef __IAudioClient3_INTERFACE_DEFINED__
#define _IAudioClient3_GetSharedModeEnginePeriod(This,pFormat,pDefault,pFundamental,pMin,pMax) \
   ( (This)->GetSharedModeEnginePeriod(pFormat,pDefault,pFundamental,pMin,pMax) )
#define _IAudioClient3_InitializeSharedAudioStream(This,StreamFlags,PeriodInFrames,pFormat,AudioSessionGuid) \
   ( (This)->InitializeSharedAudioStream(StreamFlags,PeriodInFrames,pFormat,AudioSessionGuid) )
#define _IAudioClient3_GetCurrentSharedModeEnginePeriod(This,ppFormat,pCurrentPeriodInFrames) \
   ( (This)->GetCurrentSharedModeEnginePeriod(ppFormat,pCurrentPeriodInFrames) )
#define _IAudioClient3_Release(This) ( (This)->Release() )
#endif
#define _IAudioClient_IsFormatSupported(This,ShareMode,pFormat,ppClosestMatch) \
   ( (This)->IsFormatSupported(ShareMode,pFormat,ppClosestMatch))
#define _IAudioClient_GetMixFormat(This,ppDeviceFormat) ( (This)->GetMixFormat(ppDeviceFormat) )
#define _IMMDevice_Activate(This,iid,dwClsCtx,pActivationParams,ppv) ((This)->Activate(iid,(dwClsCtx),pActivationParams,ppv))
#define _IMMDeviceEnumerator_EnumAudioEndpoints(This,dataFlow,dwStateMask,ppDevices) (This)->EnumAudioEndpoints(dataFlow,dwStateMask,ppDevices)
#define _IMMDeviceEnumerator_GetDefaultAudioEndpoint(This,dataFlow,role,ppEndpoint) (This)->GetDefaultAudioEndpoint(dataFlow,role,ppEndpoint)
#define _IMMDeviceEnumerator_RegisterEndpointNotificationCallback(This,client) (This)->RegisterEndpointNotificationCallback(client)
#define _IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(This,client) (This)->UnregisterEndpointNotificationCallback(client)
#define _IMMDevice_OpenPropertyStore(This,stgmAccess,ppProperties) (This)->OpenPropertyStore(stgmAccess,ppProperties)
#define _IMMDevice_GetId(This,ppstrId) ((This)->GetId(ppstrId))
#define _IPropertyStore_GetValue(This,key,pv) ( (This)->GetValue(key,pv) )
#define _IMMDeviceCollection_GetCount(This,cProps) ( (This)->GetCount(cProps) )
#define _IAudioCaptureClient_GetBuffer(This,ppData,pNumFramesToRead,pdwFlags,pu64DevicePosition,pu64QPCPosition)	\
   ( (This) -> GetBuffer(ppData,pNumFramesToRead,pdwFlags,pu64DevicePosition,pu64QPCPosition) )
#define _IAudioCaptureClient_ReleaseBuffer(This,NumFramesRead)	\
   ( (This) -> ReleaseBuffer(NumFramesRead) )
#define _IAudioCaptureClient_GetNextPacketSize(This,pNumFramesInNextPacket)	\
   ( (This) -> GetNextPacketSize(pNumFramesInNextPacket) )
#else
#ifdef __cplusplus
#define MMDEVICE_REF(value) (value)
#else
#define MMDEVICE_REF(value) (&(value))
#endif
#define _IMMDeviceCollection_Item(This,nDevice,ppdevice) (This)->lpVtbl->Item(This,nDevice,ppdevice)
#define _IAudioClient_Start(This)	( (This)->lpVtbl -> Start(This) )
#define _IAudioClient_Stop(This)	( (This)->lpVtbl -> Stop(This) )
#define _IAudioClient_Reset(This)	( (This)->lpVtbl -> Reset(This) )
#define _IAudioClient_GetCurrentPadding(This,pNumPaddingFrames)	\
   ( (This)->lpVtbl -> GetCurrentPadding(This,pNumPaddingFrames) )
#define _IAudioRenderClient_GetBuffer(This,NumFramesRequested,ppData)	\
   ( (This)->lpVtbl -> GetBuffer(This,NumFramesRequested,ppData) )
#define _IAudioRenderClient_ReleaseBuffer(This,NumFramesWritten,dwFlags)	\
   ( (This)->lpVtbl -> ReleaseBuffer(This,NumFramesWritten,dwFlags) )
#define _IAudioClient_GetService(This,riid,ppv)	( (This)->lpVtbl -> GetService(This,MMDEVICE_REF(riid),ppv) )
#define _IAudioClock_GetFrequency(This,p)	( (This)->lpVtbl -> GetFrequency(This,p) )
#define _IAudioClock_GetPosition(This,p,q)	( (This)->lpVtbl -> GetPosition(This,p,q) )
#define _IAudioClock_QueryInterface(This,riid,ppv)	( (This)->lpVtbl -> QueryInterface(This,MMDEVICE_REF(riid),ppv) )
#define _IAudioClock2_GetDevicePosition(This,p,q)	( (This)->lpVtbl -> GetDevicePosition(This,p,q) )
#define _IAudioClient_SetEventHandle(This,eventHandle)	( (This)->lpVtbl -> SetEventHandle(This,eventHandle) )
#define _IAudioClient_GetBufferSize(This,pNumBufferFrames) ( (This)->lpVtbl -> GetBufferSize(This,pNumBufferFrames) )
#define _IAudioClient_GetStreamLatency(This,phnsLatency)	( (This)->lpVtbl -> GetStreamLatency(This,phnsLatency) )
#define _IAudioClient_GetDevicePeriod(This,phnsDefaultDevicePeriod,phnsMinimumDevicePeriod)	( (This)->lpVtbl -> GetDevicePeriod(This,phnsDefaultDevicePeriod,phnsMinimumDevicePeriod) )
#define _IAudioClient_Initialize(This,ShareMode,StreamFlags,hnsBufferDuration,hnsPeriodicity,pFormat,AudioSessionGuid) \
   ( (This)->lpVtbl->Initialize(This,ShareMode,StreamFlags,hnsBufferDuration,hnsPeriodicity,pFormat,AudioSessionGuid))
#define _IAudioClient_QueryInterface(This,riid,ppv) ( (This)->lpVtbl->QueryInterface(This,riid,ppv) )
#ifdef __IAudioClient3_INTERFACE_DEFINED__
#define _IAudioClient3_GetSharedModeEnginePeriod(This,pFormat,pDefault,pFundamental,pMin,pMax) \
   ( (This)->lpVtbl->GetSharedModeEnginePeriod(This,pFormat,pDefault,pFundamental,pMin,pMax) )
#define _IAudioClient3_InitializeSharedAudioStream(This,StreamFlags,PeriodInFrames,pFormat,AudioSessionGuid) \
   ( (This)->lpVtbl->InitializeSharedAudioStream(This,StreamFlags,PeriodInFrames,pFormat,AudioSessionGuid))
#define _IAudioClient3_GetCurrentSharedModeEnginePeriod(This,ppFormat,pCurrentPeriodInFrames) \
   ( (This)->lpVtbl->GetCurrentSharedModeEnginePeriod(This,ppFormat,pCurrentPeriodInFrames) )
#define _IAudioClient3_Release(This) ( (This)->lpVtbl->Release(This) )
#endif
#define _IAudioClient_IsFormatSupported(This,ShareMode,pFormat,ppClosestMatch) \
   ( (This)->lpVtbl->IsFormatSupported(This,ShareMode,pFormat,ppClosestMatch))
#define _IAudioClient_GetMixFormat(This,ppDeviceFormat) ( (This)->lpVtbl->GetMixFormat(This,ppDeviceFormat) )
#define _IMMDevice_Activate(This,iid,dwClsCtx,pActivationParams,ppv) ((This)->lpVtbl->Activate(This,MMDEVICE_REF(iid),dwClsCtx,pActivationParams,ppv))
#define _IMMDeviceEnumerator_EnumAudioEndpoints(This,dataFlow,dwStateMask,ppDevices) (This)->lpVtbl->EnumAudioEndpoints(This,dataFlow,dwStateMask,ppDevices)
#define _IMMDeviceEnumerator_GetDefaultAudioEndpoint(This,dataFlow,role,ppEndpoint) (This)->lpVtbl->GetDefaultAudioEndpoint(This,dataFlow,role,ppEndpoint)
#define _IMMDeviceEnumerator_RegisterEndpointNotificationCallback(This,client) (This)->lpVtbl->RegisterEndpointNotificationCallback(This,client)
#define _IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(This,client) (This)->lpVtbl->UnregisterEndpointNotificationCallback(This,client)
#define _IMMDevice_OpenPropertyStore(This,stgmAccess,ppProperties) (This)->lpVtbl->OpenPropertyStore(This,stgmAccess,ppProperties)
#define _IMMDevice_GetId(This,ppstrId) (This)->lpVtbl->GetId(This,ppstrId)
#define _IPropertyStore_GetValue(This,key,pv) ( (This)->lpVtbl -> GetValue(This,MMDEVICE_REF(key),pv) )
#define _IMMDeviceCollection_GetCount(This,cProps) ( (This)->lpVtbl -> GetCount(This,cProps) )
#define _IAudioCaptureClient_GetBuffer(This,ppData,pNumFramesToRead,pdwFlags,pu64DevicePosition,pu64QPCPosition)	\
   ( (This)->lpVtbl -> GetBuffer(This,ppData,pNumFramesToRead,pdwFlags,pu64DevicePosition,pu64QPCPosition) )
#define _IAudioCaptureClient_ReleaseBuffer(This,NumFramesRead)	\
   ( (This)->lpVtbl -> ReleaseBuffer(This,NumFramesRead) )
#define _IAudioCaptureClient_GetNextPacketSize(This,pNumFramesInNextPacket)	\
   ( (This)-> lpVtbl -> GetNextPacketSize(This,pNumFramesInNextPacket) )
#endif

#endif
