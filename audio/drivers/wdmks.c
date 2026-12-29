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

/* The WDM-KS audio driver.
 *
 * Kernel streaming: the audio path below DirectSound and beside
 * WASAPI, where the frontend writes to a filter's pin and the packets
 * reach the driver without a mixer between. On Windows 2000 and up;
 * where the system has no kernel streaming this enumerates nothing
 * and declines, so the frontend falls back.
 *
 * ---- the interface, declared here ---------------------------------
 *
 * The slice of the kernel-streaming interface this driver uses,
 * spelled here rather than taken from ks.h and ksmedia.h.
 *
 * Those headers ship with the driver kit, not with the Platform SDK -
 * the 2005 toolchain this project still builds with does not have
 * them, and neither do several of the cross toolchains. Nothing in the
 * tree includes them today, and starting to would mean a driver that
 * cannot be built where it most needs to be. So this is the same
 * arrangement audio/drivers/asio.c uses for the ASIO interface and
 * audio/drivers/openal.c for the OpenAL Soft extensions: declare what
 * is used, and nothing else.
 *
 * This is an ABI. Every field order, width and constant below is the
 * system's and not ours, taken from the published headers, and the
 * build-time assertions at the bottom fail the build rather than the
 * stream if any of it drifts. Names are prefixed so that a
 * translation unit which does include ks.h - a future microphone
 * path, say - does not collide, and so that the griffin build, which
 * puts every driver in one translation unit, has no name of ours to
 * clash with anything else in it.
 *
 * The types are the ones the DDK uses, so that a structure laid out
 * here is laid out the way the kernel writes it: ULONG is 32-bit on
 * both 32- and 64-bit Windows, and a GUID is 16 bytes on both. Nothing
 * here holds a pointer, which is what would have differed. */

#include <stdlib.h>
#include <string.h>

#include <windows.h>
/* WAVEFORMATEX and WAVEFORMATEXTENSIBLE. mmreg.h is where the plain
 * one lives; mmsystem.h drags in the rest of multimedia and is not
 * wanted here. */
#include <mmreg.h>

#include <boolean.h>
#include <features/features_cpu.h>
#include <retro_miscellaneous.h>
#include "../device_list.h"
#include <string/stdstring.h>

#include <formats/rac3.h>
#include <formats/iec61937.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif

#include "audio/common/capture_ring.h"
#include <audio/conversion/float_to_s32.h>

#include "../audio_upmix.h"
#include "../audio_driver.h"
#include "../microphone_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"

/* ---- identifiers ------------------------------------------------- */

/* The device interface classes an audio filter registers under.
 * KSCATEGORY_AUDIO is every audio filter; RENDER and CAPTURE are the
 * aliases that say which way a given one goes, which is how a render
 * device is told from a capture one without opening it. */
#define RA_KS_GUID(n, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
   static const GUID n = { a, b, c, { d0, d1, d2, d3, d4, d5, d6, d7 } }

RA_KS_GUID(ra_ks_category_audio,
      0x6994AD04, 0x93EF, 0x11D0, 0xA3, 0xCC, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96);
RA_KS_GUID(ra_ks_category_render,
      0x65E8773E, 0x8F56, 0x11D0, 0xA3, 0xB9, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96);
/* Capture is not used by this driver - it is here because the ABI
 * check compares it, and because a microphone path would want it. */
/* A filter carrying this alias streams WaveRT: its pins are driven
 * through a mapped buffer and a position register rather than by
 * submitting packets, and they refuse the standard streaming
 * interface this driver opens them with. Detected so that such a
 * device can say what it is instead of refusing every format for no
 * stated reason - which is what an NVIDIA HDMI output does. */
RA_KS_GUID(ra_ks_category_realtime,
      0xEB115FFC, 0x10C8, 0x4964, 0x83, 0x1D, 0x6D, 0xCB, 0x02, 0xE6, 0xF2, 0x3F);

RA_KS_GUID(ra_ks_category_capture,
      0x65E8773D, 0x8F56, 0x11D0, 0xA3, 0xB9, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96);

/* The property set every pin answers: how many pins there are, which
 * way each one flows, and what formats each will take. */
RA_KS_GUID(ra_ks_propsetid_pin,
      0x8C134960, 0x51AD, 0x11CF, 0x87, 0x8A, 0x94, 0xF8, 0x01, 0xC1, 0x00, 0x00);

/* Format identifiers. The subtypes are the WAVE format tags in the
 * 0000-0010-8000-00AA00389B71 family, the same family WASAPI's
 * WAVEFORMATEXTENSIBLE subtypes come from - 0x0001 integer PCM,
 * 0x0003 float - so audio/common/mmdevice_common_inline.h carries the
 * same two values for the same reason. */
RA_KS_GUID(ra_ks_dataformat_type_audio,
      0x73647561, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
RA_KS_GUID(ra_ks_dataformat_subtype_pcm,
      0x00000001, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
RA_KS_GUID(ra_ks_dataformat_subtype_float,
      0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
/* AC-3 over IEC 61937: the subtype names the codec and the carrier is
 * two channels of 16-bit PCM at the encoded rate. It is a WAVE format
 * tag in the same family as PCM and float - 0x0092 - which is how
 * tools/wdmks_abi_guids.py checks it without a header to compare
 * against, since neither the mingw nor the SDK headers this build can
 * reach declare it. audio/common/mmdevice_common_inline.h carries the
 * same value for WASAPI. */
RA_KS_GUID(ra_ks_dataformat_subtype_ac3,
      0x00000092, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);

RA_KS_GUID(ra_ks_dataformat_specifier_wfx,
      0x05589F81, 0xC356, 0x11CE, 0xBF, 0x01, 0x00, 0xAA, 0x00, 0x55, 0x59, 0x5A);

/* ---- properties -------------------------------------------------- */

/* KSPROPERTY_PIN, in the header's order - the values are the
 * positions, so the whole enumeration is written out even though only
 * four members are asked for, because leaving a gap would renumber
 * everything after it. */
enum
{
   RA_KSPROPERTY_PIN_CINSTANCES = 0,
   RA_KSPROPERTY_PIN_CTYPES,
   RA_KSPROPERTY_PIN_DATAFLOW,
   RA_KSPROPERTY_PIN_DATARANGES,
   RA_KSPROPERTY_PIN_DATAINTERSECTION,
   RA_KSPROPERTY_PIN_INTERFACES,
   RA_KSPROPERTY_PIN_MEDIUMS,
   RA_KSPROPERTY_PIN_COMMUNICATION,
   RA_KSPROPERTY_PIN_GLOBALCINSTANCES,
   RA_KSPROPERTY_PIN_NECESSARYINSTANCES,
   RA_KSPROPERTY_PIN_PHYSICALCONNECTION,
   RA_KSPROPERTY_PIN_CATEGORY,
   RA_KSPROPERTY_PIN_NAME,
   RA_KSPROPERTY_PIN_CONSTRAINEDDATARANGES,
   RA_KSPROPERTY_PIN_PROPOSEDATAFORMAT
};

/* KSPIN_DATAFLOW. IN is into the filter, which for a render filter is
 * the direction audio is written - the pin this frontend wants. */
enum
{
   RA_KSPIN_DATAFLOW_IN = 1,
   RA_KSPIN_DATAFLOW_OUT
};

/* KSPIN_COMMUNICATION. A pin worth opening is one this side may be
 * the source for, which is SINK or BOTH. */
enum
{
   RA_KSPIN_COMMUNICATION_NONE = 0,
   RA_KSPIN_COMMUNICATION_SINK,
   RA_KSPIN_COMMUNICATION_SOURCE,
   RA_KSPIN_COMMUNICATION_BOTH,
   RA_KSPIN_COMMUNICATION_BRIDGE
};

/* KSSTATE, for the transitions a running pin is driven through. */
enum
{
   RA_KSSTATE_STOP = 0,
   RA_KSSTATE_ACQUIRE,
   RA_KSSTATE_PAUSE,
   RA_KSSTATE_RUN
};

/* KSPROPERTY_TYPE_*, the request flags. */
#define RA_KSPROPERTY_TYPE_GET      0x00000001
#define RA_KSPROPERTY_TYPE_SET      0x00000002
#define RA_KSPROPERTY_TYPE_TOPOLOGY 0x10000000

/* IOCTL_KS_PROPERTY, built the way the DDK builds it:
 * CTL_CODE(FILE_DEVICE_KS, 0x000, METHOD_NEITHER, FILE_ANY_ACCESS).
 * Spelled as the arithmetic rather than the number so it can be read
 * against the definition. */
/* CTL_CODE's own pieces. They live in winioctl.h, which windows.h
 * pulls in for some toolchains and not for others - the griffin build
 * under MSVC gets neither - and including it here would drag the whole
 * device-control surface into a translation unit that holds every
 * driver in the tree. Four constants is the smaller thing to carry,
 * under their own names so a unit that also sees winioctl.h holds one
 * definition of each. */
#define RA_METHOD_NEITHER    3
#define RA_FILE_ANY_ACCESS   0
#define RA_FILE_WRITE_ACCESS 0x0002
#define RA_FILE_READ_ACCESS  0x0001

#define RA_FILE_DEVICE_KS 0x0000002f
#define RA_KS_CTL_CODE(fn) \
   (((RA_FILE_DEVICE_KS) << 16) | ((RA_FILE_ANY_ACCESS) << 14) | ((fn) << 2) | (RA_METHOD_NEITHER))
#define RA_IOCTL_KS_PROPERTY RA_KS_CTL_CODE(0x000)

/* ---- structures -------------------------------------------------- */

/* KSIDENTIFIER, which KSPROPERTY is a typedef of: the set a request
 * belongs to, which member of it, and what kind of request. */
typedef struct
{
   GUID  Set;
   ULONG Id;
   ULONG Flags;
} ra_ksproperty_t;

/* KSP_PIN: a pin property carries the pin it is about. */
typedef struct
{
   ra_ksproperty_t Property;
   ULONG           PinId;
   ULONG           Reserved;
} ra_ksp_pin_t;

/* KSMULTIPLE_ITEM, the header on a list-valued property - the pin
 * data ranges come back behind one of these. */
typedef struct
{
   ULONG Size;
   ULONG Count;
} ra_ksmultiple_item_t;

/* KSDATAFORMAT, which KSDATARANGE is also a typedef of.
 *
 * The real declaration is a union of the fields with a LONGLONG, and
 * that LONGLONG is not decoration: it aligns the type to eight, which
 * pads anything embedding it. Declared as a plain struct this comes
 * out 84 bytes where the system says 88, and every field of a data
 * range past the first would have been read from four bytes off. The
 * union is kept for that reason and for no other - nothing reads
 * Alignment. */
typedef union
{
   struct
   {
      ULONG FormatSize;
      ULONG Flags;
      ULONG SampleSize;
      ULONG Reserved;
      GUID  MajorFormat;
      GUID  SubFormat;
      GUID  Specifier;
   } f;
   LONGLONG Alignment;
} ra_ksdataformat_t;

/* KSDATARANGE_AUDIO: what a pin will take, as a range rather than one
 * format. A pin may report several of these. */
typedef struct
{
   ra_ksdataformat_t DataRange;
   ULONG             MaximumChannels;
   ULONG             MinimumBitsPerSample;
   ULONG             MaximumBitsPerSample;
   ULONG             MinimumSampleFrequency;
   ULONG             MaximumSampleFrequency;
} ra_ksdatarange_audio_t;

/* KSIDENTIFIER again, under the names the connect request uses. */
typedef ra_ksproperty_t ra_kspin_interface_t;
typedef ra_ksproperty_t ra_kspin_medium_t;

typedef struct
{
   ULONG PriorityClass;
   ULONG PrioritySubClass;
} ra_kspriority_t;

/* KSPIN_CONNECT: the request that instantiates a pin. PinToHandle is
 * a HANDLE, so this structure is one of the few whose size differs
 * between 32- and 64-bit - the assertions compare it against the
 * system's rather than against a number. */
typedef struct
{
   ra_kspin_interface_t Interface;
   ra_kspin_medium_t    Medium;
   ULONG                PinId;
   HANDLE               PinToHandle;
   ra_kspriority_t      Priority;
} ra_kspin_connect_t;

/* The extended WAVEFORMATEXTENSIBLE an IEC 61937 stream is described
 * by: the carrier's format, then what the encoded stream inside it
 * is. Same shape as audio/common/mmdevice_common_inline.h's, which
 * WASAPI uses for the same purpose. */
#pragma pack(push, 1)
typedef struct
{
   WAVEFORMATEXTENSIBLE FormatExt;
   DWORD dwEncodedSamplesPerSec;
   DWORD dwEncodedChannelCount;
   DWORD dwAverageBytesPerSec;
} ra_iec61937_format_t;
#pragma pack(pop)

/* KSDATAFORMAT_WAVEFORMATEX, which the system declares inside
 * pshpack1.h - it is packed to one, not padded. A WAVEFORMATEX is 18
 * bytes, and unpacked this would come out 88 where the system says
 * 82, putting the format six bytes adrift of where the driver reads
 * it. The pragma is what the system does and is not optional. */
#pragma pack(push, 1)
typedef struct
{
   ra_ksdataformat_t DataFormat;
   WAVEFORMATEX      WaveFormatEx;
} ra_ksdataformat_wfx_t;
#pragma pack(pop)

/* The standard streaming interface and medium a render pin is opened
 * on, and the connection property set its state is driven through. */
RA_KS_GUID(ra_ks_interfacesetid_standard,
      0x1A8766A0, 0x62CE, 0x11CF, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00);
RA_KS_GUID(ra_ks_mediumsetid_standard,
      0x4747B320, 0x62CE, 0x11CF, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00);
RA_KS_GUID(ra_ks_propsetid_connection,
      0x1D58C920, 0xAC9B, 0x11CF, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00);

#define RA_KSINTERFACE_STANDARD_STREAMING        0
/* What a WaveRT pin offers instead: the buffer loops, and the caller
 * writes into it rather than handing packets over. */
#define RA_KSINTERFACE_STANDARD_LOOPED_STREAMING 1
#define RA_KSMEDIUM_TYPE_ANYINSTANCE      0
#define RA_KSPRIORITY_NORMAL              0x40000000
#define RA_KSPROPERTY_CONNECTION_STATE    0

/* KSTIME and KSSTREAM_HEADER: the packet handed to the pin.
 *
 * The header has a trailing Reserved on 64-bit only - the system
 * declares it inside #ifdef _WIN64 - so its size differs by word, and
 * the assertions compare it against the system's sizeof rather than a
 * number. Data is a pointer, which differs anyway. */
typedef struct
{
   LONGLONG Time;
   ULONG    Numerator;
   ULONG    Denominator;
} ra_kstime_t;

typedef struct
{
   ULONG       Size;
   ULONG       TypeSpecificFlags;
   ra_kstime_t PresentationTime;
   LONGLONG    Duration;
   ULONG       FrameExtent;
   ULONG       DataUsed;
   void       *Data;
   ULONG       OptionsFlags;
#ifdef _WIN64
   ULONG       Reserved;
#endif
} ra_ksstream_header_t;

/* IOCTL_KS_WRITE_STREAM, built as the DDK builds it:
 * CTL_CODE(FILE_DEVICE_KS, 0x004, METHOD_NEITHER, FILE_WRITE_ACCESS). */
#define RA_IOCTL_KS_WRITE_STREAM \
   (((RA_FILE_DEVICE_KS) << 16) | ((RA_FILE_WRITE_ACCESS) << 14) \
    | ((0x004) << 2) | (RA_METHOD_NEITHER))
/* IOCTL_KS_READ_STREAM:
 * CTL_CODE(FILE_DEVICE_KS, 0x005, METHOD_NEITHER, FILE_READ_ACCESS). */
#define RA_IOCTL_KS_READ_STREAM \
   (((RA_FILE_DEVICE_KS) << 16) | ((RA_FILE_READ_ACCESS) << 14) \
    | ((0x005) << 2) | (RA_METHOD_NEITHER))

/* The audio property set, for the pin's own position. PlayOffset is
 * what the device has played, in bytes, and it is the hardware's
 * count rather than a tally of what this driver submitted - which is
 * what makes it worth pairing with a clock. */
RA_KS_GUID(ra_ks_propsetid_audio,
      0x45FFAAA0, 0x6E1B, 0x11D0, 0xBC, 0xF2, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);

#define RA_KSPROPERTY_AUDIO_LATENCY  1
#define RA_KSPROPERTY_AUDIO_POSITION 5

typedef struct
{
   DWORDLONG PlayOffset;
   DWORDLONG WriteOffset;
} ra_ksaudio_position_t;

/* ---- WaveRT ------------------------------------------------------ */

/* The other streaming family: instead of submitting packets, the
 * driver hands over a buffer it owns, the frontend writes into it in
 * a loop, and a position register says where the hardware has got to.
 * Filters carrying KSCATEGORY_REALTIME stream this way and their pins
 * refuse the standard streaming interface - which is the
 * ERROR_NOT_FOUND that every format on an HDMI or Realtek output came
 * back with.
 *
 * These declarations are from a Windows SDK ksmedia.h, which is the
 * only place they exist - the mingw headers stop at
 * KSPROPERTY_RTAUDIO_GETPOSITIONFUNCTION, and PortAudio does not
 * carry them either, it takes them from the SDK. So unlike everything
 * above, samples/audio/wdmks_abi cannot cross-check these against a
 * system header; the assertions below are absolute sizes, taken from
 * that header and checked against it once by compiling the two side
 * by side. If a Windows SDK ever becomes available to the check, this
 * is the block to point it at.
 *
 * The 32-bit variants the header also declares are for a 64-bit
 * driver serving a 32-bit caller; nothing here needs them. */
RA_KS_GUID(ra_ks_propsetid_rtaudio,
      0xA855A48C, 0x2F78, 0x4729, 0x90, 0x51, 0x19, 0x68, 0x74, 0x6B, 0x9E, 0xEF);

enum
{
   RA_KSPROPERTY_RTAUDIO_GETPOSITIONFUNCTION = 0,
   RA_KSPROPERTY_RTAUDIO_BUFFER,
   RA_KSPROPERTY_RTAUDIO_HWLATENCY,
   RA_KSPROPERTY_RTAUDIO_POSITIONREGISTER,
   RA_KSPROPERTY_RTAUDIO_CLOCKREGISTER,
   RA_KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION,
   RA_KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT,
   RA_KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT,
   RA_KSPROPERTY_RTAUDIO_QUERY_NOTIFICATION_SUPPORT,
   RA_KSPROPERTY_RTAUDIO_PACKETCOUNT,
   RA_KSPROPERTY_RTAUDIO_PRESENTATION_POSITION
};

/* What this driver has been synthesising, offered directly where a
 * miniport is new enough: the position from the start of the stream,
 * which does not wrap, and the performance counter read by the
 * endpoint at the same instant it read that position.
 *
 * The cyclic register cannot give either. It wraps, so the count is
 * only right while it is sampled more often than it laps - a process
 * descheduled for five laps of an 8 ms buffer loses five and cannot
 * know it - and its QPC is read by this process afterwards rather
 * than by the device at the same moment. */
typedef struct
{
   UINT64 u64PositionInBlocks;
   UINT64 u64QPCPosition;
} ra_ksaudio_presentation_position_t;

/* What is asked for: a buffer of this size at this address (NULL to
 * let the driver choose), and for the notification form, how many
 * times per buffer the driver should signal. */
typedef struct
{
   ra_ksproperty_t Property;
   void           *BaseAddress;
   ULONG           RequestedBufferSize;
} ra_ksrtaudio_buffer_property_t;

typedef struct
{
   ra_ksproperty_t Property;
   void           *BaseAddress;
   ULONG           RequestedBufferSize;
   ULONG           NotificationCount;
} ra_ksrtaudio_buffer_property_notify_t;

/* What comes back: where the buffer is, how large it actually is, and
 * whether writes into it need a memory barrier before the hardware
 * will see them. */
typedef struct
{
   void *BufferAddress;
   ULONG ActualBufferSize;
   BOOL  CallMemoryBarrier;
} ra_ksrtaudio_buffer_t;

typedef struct
{
   ULONG FifoSize;
   ULONG ChipsetDelay;
   ULONG CodecDelay;
} ra_ksrtaudio_hwlatency_t;

/* The position register: a pointer the hardware updates, read rather
 * than asked for, which is what makes it worth having. */
typedef struct
{
   ra_ksproperty_t Property;
   void           *BaseAddress;
} ra_ksrtaudio_hwregister_property_t;

typedef struct
{
   void     *Register;
   ULONG     Width;
   ULONGLONG Numerator;
   ULONGLONG Denominator;
   ULONG     Accuracy;
} ra_ksrtaudio_hwregister_t;

typedef struct
{
   ra_ksproperty_t Property;
   HANDLE          NotificationEvent;
} ra_ksrtaudio_notification_event_property_t;

/* ---- the layout is the system's, and the build says so ------------ */

/* A wrong layout here does not misbehave visibly - it hands the kernel
 * a structure whose fields are in the wrong places, and reads its
 * answers out of the wrong offsets. These fail the build instead. The
 * sizes are the same on 32- and 64-bit Windows because nothing above
 * holds a pointer. */
typedef char ra_ks_assert_property[(sizeof(ra_ksproperty_t) == 24) ? 1 : -1];
typedef char ra_ks_assert_ksp_pin[(sizeof(ra_ksp_pin_t) == 32) ? 1 : -1];
typedef char ra_ks_assert_multiple[(sizeof(ra_ksmultiple_item_t) == 8) ? 1 : -1];
typedef char ra_ks_assert_dataformat[(sizeof(ra_ksdataformat_t) == 64) ? 1 : -1];
typedef char ra_ks_assert_range_audio[(sizeof(ra_ksdatarange_audio_t) == 88) ? 1 : -1];
typedef char ra_ks_assert_guid[(sizeof(GUID) == 16) ? 1 : -1];
typedef char ra_ks_assert_priority[(sizeof(ra_kspriority_t) == 8) ? 1 : -1];
typedef char ra_ks_assert_kstime[(sizeof(ra_kstime_t) == 16) ? 1 : -1];
typedef char ra_ks_assert_position[(sizeof(ra_ksaudio_position_t) == 16) ? 1 : -1];

/* WaveRT, against the SDK header rather than a system one this build
 * can see - so these are absolute, and they differ by word size
 * because four of the seven hold a pointer. */
#ifdef _WIN64
typedef char ra_ks_assert_rt_bufprop[(sizeof(ra_ksrtaudio_buffer_property_t) == 40) ? 1 : -1];
typedef char ra_ks_assert_rt_bufpropn[(sizeof(ra_ksrtaudio_buffer_property_notify_t) == 40) ? 1 : -1];
typedef char ra_ks_assert_rt_buffer[(sizeof(ra_ksrtaudio_buffer_t) == 16) ? 1 : -1];
typedef char ra_ks_assert_rt_hwregprop[(sizeof(ra_ksrtaudio_hwregister_property_t) == 32) ? 1 : -1];
typedef char ra_ks_assert_rt_hwreg[(sizeof(ra_ksrtaudio_hwregister_t) == 40) ? 1 : -1];
typedef char ra_ks_assert_rt_notify[(sizeof(ra_ksrtaudio_notification_event_property_t) == 32) ? 1 : -1];
#endif
typedef char ra_ks_assert_rt_hwlatency[(sizeof(ra_ksrtaudio_hwlatency_t) == 12) ? 1 : -1];
/* Packed, so 64 + 18 with nothing between or after. */
typedef char ra_ks_assert_wfx[(sizeof(ra_ksdataformat_wfx_t) == 82) ? 1 : -1];


/* ---- the setup interface, resolved rather than imported ----------- */

/* SetupAPI is how a filter is found: audio filters register a device
 * interface, and the render ones register an alias saying so, which is
 * how a playback device is told from a capture one without opening it.
 *
 * The entry points are resolved through LoadLibrary rather than
 * imported, and the structures are declared here rather than taken
 * from setupapi.h, for the same two reasons as the kernel-streaming
 * block above: this file has to build with toolchains whose SDK is
 * old, and the binary has to LOAD on a Windows that has none of this -
 * an import of a missing symbol stops the process before main, where a
 * resolve that fails is a driver that reports no devices and lets the
 * frontend fall back to DirectSound. */

#define RA_DIGCF_PRESENT         0x00000002
#define RA_DIGCF_DEVICEINTERFACE 0x00000010
#define RA_SPDRP_FRIENDLYNAME    0x0000000C
#define RA_SPDRP_DEVICEDESC      0x00000000

typedef struct
{
   DWORD     cbSize;
   GUID      InterfaceClassGuid;
   DWORD     Flags;
   ULONG_PTR Reserved;
} ra_sp_device_interface_data;

typedef struct
{
   DWORD     cbSize;
   GUID      ClassGuid;
   DWORD     DevInst;
   ULONG_PTR Reserved;
} ra_sp_devinfo_data;

typedef struct
{
   DWORD cbSize;
   WCHAR DevicePath[1];
} ra_sp_device_interface_detail_data_w;

typedef HANDLE (WINAPI *ra_setupdi_get_class_devs_w_t)(
      const GUID*, PCWSTR, HWND, DWORD);
typedef BOOL (WINAPI *ra_setupdi_enum_interfaces_t)(
      HANDLE, ra_sp_devinfo_data*, const GUID*, DWORD,
      ra_sp_device_interface_data*);
typedef BOOL (WINAPI *ra_setupdi_get_interface_detail_w_t)(
      HANDLE, ra_sp_device_interface_data*,
      ra_sp_device_interface_detail_data_w*, DWORD, DWORD*,
      ra_sp_devinfo_data*);
typedef BOOL (WINAPI *ra_setupdi_get_interface_alias_t)(
      HANDLE, ra_sp_device_interface_data*, const GUID*,
      ra_sp_device_interface_data*);
typedef BOOL (WINAPI *ra_setupdi_get_registry_property_w_t)(
      HANDLE, ra_sp_devinfo_data*, DWORD, DWORD*, PBYTE, DWORD, DWORD*);
typedef BOOL (WINAPI *ra_setupdi_destroy_list_t)(HANDLE);

typedef struct
{
   HMODULE                              lib;
   ra_setupdi_get_class_devs_w_t        get_class_devs;
   ra_setupdi_enum_interfaces_t         enum_interfaces;
   ra_setupdi_get_interface_detail_w_t  get_detail;
   ra_setupdi_get_interface_alias_t     get_alias;
   ra_setupdi_get_registry_property_w_t get_property;
   ra_setupdi_destroy_list_t            destroy_list;
} ra_setupapi_t;

static ra_setupapi_t g_setupapi;

/* GetProcAddress hands back a FARPROC, and turning that into the
 * function it actually is is a cast C has no clean spelling for:
 * straight through warns about the function type, through void* is
 * not allowed in C90, and a compound literal is not C90 either. A
 * plain union variable is, so the resolver below uses one. */
typedef union
{
   FARPROC proc;
   ra_setupdi_get_class_devs_w_t        get_class_devs;
   ra_setupdi_enum_interfaces_t         enum_interfaces;
   ra_setupdi_get_interface_detail_w_t  get_detail;
   ra_setupdi_get_interface_alias_t     get_alias;
   ra_setupdi_get_registry_property_w_t get_property;
   ra_setupdi_destroy_list_t            destroy_list;
} ra_wdmks_proc_t;

static bool wdmks_setupapi_init(void)
{
   ra_wdmks_proc_t p;

   if (g_setupapi.lib)
      return true;
   if (!(g_setupapi.lib = LoadLibraryA("setupapi.dll")))
      return false;

   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiGetClassDevsW");
   g_setupapi.get_class_devs = p.get_class_devs;
   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiEnumDeviceInterfaces");
   g_setupapi.enum_interfaces = p.enum_interfaces;
   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiGetDeviceInterfaceDetailW");
   g_setupapi.get_detail = p.get_detail;
   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiGetDeviceInterfaceAlias");
   g_setupapi.get_alias = p.get_alias;
   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiGetDeviceRegistryPropertyW");
   g_setupapi.get_property = p.get_property;
   p.proc = GetProcAddress(g_setupapi.lib, "SetupDiDestroyDeviceInfoList");
   g_setupapi.destroy_list = p.destroy_list;

   /* All or nothing: a partial set is a Windows this driver does not
    * know, and half an enumeration is worse than none. */
   if (     !g_setupapi.get_class_devs  || !g_setupapi.enum_interfaces
         || !g_setupapi.get_detail      || !g_setupapi.get_alias
         || !g_setupapi.get_property    || !g_setupapi.destroy_list)
   {
      FreeLibrary(g_setupapi.lib);
      memset(&g_setupapi, 0, sizeof(g_setupapi));
      return false;
   }
   return true;
}

/* The size SetupDiGetDeviceInterfaceDetailW wants in cbSize is not
 * sizeof this structure. The system's declaration is packed to 1 on
 * 32-bit, where it is six bytes - a DWORD and one WCHAR - while any
 * sane compiler pads ours to eight. On 64-bit both agree at eight.
 * Passing the wrong one fails the call with ERROR_INVALID_USER_BUFFER
 * and nothing else, which is a confusing way to find out. */
static DWORD wdmks_detail_cb_size(void)
{
   return (sizeof(void*) == 8) ? 8 : 6;
}

/* ---- properties -------------------------------------------------- */

/* One KS property request. The kernel-streaming property IOCTL is
 * METHOD_NEITHER, so the property goes in as the input buffer and the
 * answer comes back in the output buffer; there is no packing beyond
 * that. Returns the bytes written, or 0. */
static ULONG wdmks_property(HANDLE filter, const GUID *set, ULONG id,
      ULONG flags, void *prop, ULONG prop_size, void *out, ULONG out_size)
{
   DWORD written = 0;
   ra_ksproperty_t *p = (ra_ksproperty_t*)prop;

   if (!filter || filter == INVALID_HANDLE_VALUE)
      return 0;

   p->Set   = *set;
   p->Id    = id;
   p->Flags = flags;

   if (!DeviceIoControl(filter, RA_IOCTL_KS_PROPERTY,
            prop, prop_size, out, out_size, &written, NULL))
      return 0;
   return (ULONG)written;
}

/* A pin property, which carries the pin it asks about. */
static ULONG wdmks_pin_property(HANDLE filter, ULONG pin_id, ULONG id,
      void *out, ULONG out_size)
{
   ra_ksp_pin_t p;
   p.PinId    = pin_id;
   p.Reserved = 0;
   return wdmks_property(filter, &ra_ks_propsetid_pin, id,
         RA_KSPROPERTY_TYPE_GET, &p, sizeof(p), out, out_size);
}

/* A pin property whose answer is a list, which has to be asked for
 * twice: once for the size, once for the data. The caller frees. */
static ra_ksmultiple_item_t *wdmks_pin_property_multi(HANDLE filter,
      ULONG pin_id, ULONG id)
{
   ra_ksp_pin_t          p;
   ra_ksmultiple_item_t *item = NULL;
   ULONG                 size = 0;
   DWORD                 written = 0;

   p.PinId          = pin_id;
   p.Property.Set   = ra_ks_propsetid_pin;
   p.Property.Id    = id;
   p.Property.Flags = RA_KSPROPERTY_TYPE_GET;
   p.Reserved       = 0;

   /* A NULL output buffer asks how large the answer is. The call fails
    * either way - what is wanted is the length it reports. */
   DeviceIoControl(filter, RA_IOCTL_KS_PROPERTY,
         &p, sizeof(p), NULL, 0, &written, NULL);
   size = (ULONG)written;
   if (size < sizeof(ra_ksmultiple_item_t))
      return NULL;

   if (!(item = (ra_ksmultiple_item_t*)calloc(1, size)))
      return NULL;

   if (!DeviceIoControl(filter, RA_IOCTL_KS_PROPERTY,
            &p, sizeof(p), item, size, &written, NULL))
   {
      free(item);
      return NULL;
   }
   return item;
}

/* ---- what a pin will take ---------------------------------------- */

/* One data range a pin reports: a minimum and maximum rate, a minimum
 * and maximum width, a channel ceiling, and which sample type the
 * three bound together. */
typedef struct
{
   ULONG max_channels;
   ULONG min_bits;
   ULONG max_bits;
   ULONG min_rate;
   ULONG max_rate;
   bool  is_float;
} wdmks_range_t;

/* A render pin, and the formats it said it would accept. The ranges
 * are kept apart, because each one binds its bounds together: a pin
 * offering 44100-48000 stereo and 44100-192000 8-channel has not
 * offered 192000 stereo, and a candidate is in the pin only when one
 * range holds all of it at once. Past the cap the rest are folded into
 * the last one kept, which widens it to the box the whole list would
 * have been - still a pin the proposal settles. */
#define WDMKS_MAX_RANGES 12

typedef struct
{
   wdmks_range_t ranges[WDMKS_MAX_RANGES];
   ULONG         pin_id;
   unsigned      range_count;
} wdmks_pin_t;

/* One audio filter: the device path to open it by, the name to show,
 * and the render pins found on it. */
#define WDMKS_MAX_PINS 32

typedef struct
{
   WCHAR       *path;
   char        *name;
   wdmks_pin_t *pins;
   unsigned     pin_count;
   bool         wavert;
} wdmks_device_t;

/* Reads one pin's data ranges into the pin record, one kept per range.
 * Returns false where the pin reports nothing usable, which is the
 * normal answer for the many pins on a filter that are not audio
 * sinks at all. */
static bool wdmks_pin_fold_ranges(const ra_ksmultiple_item_t *item,
      wdmks_pin_t *pin)
{
   const unsigned char *walk = (const unsigned char*)(item + 1);
   const unsigned char *end  = (const unsigned char*)item + item->Size;
   ULONG                i;
   bool                 any  = false;

   for (i = 0; i < item->Count; i++)
   {
      const ra_ksdatarange_audio_t *r = (const ra_ksdatarange_audio_t*)walk;
      ULONG                         step;

      /* Each range says its own length, and the next follows it
       * aligned to eight. A length that does not fit inside what the
       * kernel returned is a malformed answer and ends the walk
       * rather than reading past the buffer. */
      if (     walk + sizeof(ra_ksdataformat_t) > end
            || r->DataRange.f.FormatSize < sizeof(ra_ksdataformat_t))
         break;
      step = (r->DataRange.f.FormatSize + 7) & ~7u;
      if (walk + step > end)
         break;

      /* Audio ranges only, and only the two subtypes this frontend
       * writes. A pin also reports ranges for things like MIDI and
       * for the WILDCARD subtype, which promises nothing. */
      if (!memcmp(&r->DataRange.f.MajorFormat, &ra_ks_dataformat_type_audio, sizeof(GUID))
            && walk + sizeof(ra_ksdatarange_audio_t) <= end)
      {
         bool pcm   = !memcmp(&r->DataRange.f.SubFormat,
               &ra_ks_dataformat_subtype_pcm, sizeof(GUID));
         bool flt   = !memcmp(&r->DataRange.f.SubFormat,
               &ra_ks_dataformat_subtype_float, sizeof(GUID));

         if ((pcm || flt) && r->MaximumChannels && r->MaximumSampleFrequency)
         {
            wdmks_range_t *k;

            if (pin->range_count < WDMKS_MAX_RANGES)
            {
               k               = &pin->ranges[pin->range_count++];
               k->max_channels = r->MaximumChannels;
               k->min_bits     = r->MinimumBitsPerSample;
               k->max_bits     = r->MaximumBitsPerSample;
               k->min_rate     = r->MinimumSampleFrequency;
               k->max_rate     = r->MaximumSampleFrequency;
               k->is_float     = flt;
            }
            else
            {
               unsigned j = WDMKS_MAX_RANGES;
               k          = NULL;
               while (j--)
                  if (pin->ranges[j].is_float == flt)
                  {
                     k = &pin->ranges[j];
                     break;
                  }
               if (k)
               {
                  if (r->MaximumChannels        > k->max_channels)
                     k->max_channels = r->MaximumChannels;
                  if (r->MinimumBitsPerSample   < k->min_bits)
                     k->min_bits     = r->MinimumBitsPerSample;
                  if (r->MaximumBitsPerSample   > k->max_bits)
                     k->max_bits     = r->MaximumBitsPerSample;
                  if (r->MinimumSampleFrequency < k->min_rate)
                     k->min_rate     = r->MinimumSampleFrequency;
                  if (r->MaximumSampleFrequency > k->max_rate)
                     k->max_rate     = r->MaximumSampleFrequency;
               }
            }
            any = true;
         }
      }
      walk += step;
   }
   return any;
}

static bool wdmks_pin_read_ranges(HANDLE filter, ULONG pin_id,
      wdmks_pin_t *pin)
{
   ra_ksmultiple_item_t *item;
   bool                  any;

   if (!(item = wdmks_pin_property_multi(filter, pin_id,
               RA_KSPROPERTY_PIN_DATARANGES)))
      return false;
   any = wdmks_pin_fold_ranges(item, pin);
   free(item);
   return any;
}

/* Finds the streaming pins on an open filter: the ones audio flows
 * through in the given direction - INTO a render filter, OUT of a
 * capture one - that this side may connect to, and that report a
 * usable audio range. */
static void wdmks_filter_read_pins(HANDLE filter, wdmks_device_t *dev,
      ULONG flow_wanted)
{
   ra_ksproperty_t prop;
   ULONG           pin_count = 0;
   ULONG           i;

   if (wdmks_property(filter, &ra_ks_propsetid_pin,
            RA_KSPROPERTY_PIN_CTYPES, RA_KSPROPERTY_TYPE_GET,
            &prop, sizeof(prop), &pin_count, sizeof(pin_count))
         != sizeof(pin_count))
      return;

   if (!(dev->pins = (wdmks_pin_t*)calloc(WDMKS_MAX_PINS, sizeof(*dev->pins))))
      return;

   for (i = 0; i < pin_count && dev->pin_count < WDMKS_MAX_PINS; i++)
   {
      ULONG        flow = 0;
      ULONG        comm = 0;
      wdmks_pin_t *pin  = &dev->pins[dev->pin_count];

      if (wdmks_pin_property(filter, i, RA_KSPROPERTY_PIN_DATAFLOW,
               &flow, sizeof(flow)) != sizeof(flow))
         continue;
      if (flow != flow_wanted)
         continue;

      if (wdmks_pin_property(filter, i, RA_KSPROPERTY_PIN_COMMUNICATION,
               &comm, sizeof(comm)) != sizeof(comm))
         continue;
      if (     comm != RA_KSPIN_COMMUNICATION_SINK
            && comm != RA_KSPIN_COMMUNICATION_BOTH)
         continue;

      memset(pin, 0, sizeof(*pin));
      pin->pin_id = i;
      if (!wdmks_pin_read_ranges(filter, i, pin))
         continue;

      dev->pin_count++;
   }
}

/* ---- enumeration -------------------------------------------------- */

/* Every audio filter that is present and registers the render alias,
 * opened, asked for its pins, and kept if it has any this frontend can
 * write to. The caller frees with wdmks_devices_free().
 *
 * A filter that will not open, or opens and offers no render pin, is
 * skipped without complaint: a machine has several of these - the
 * capture side of a card, a filter that is busy, a virtual device
 * whose driver declines - and they are not errors. */
static wdmks_device_t *wdmks_devices_scan(unsigned *count_out,
      bool capture)
{
   HANDLE          list;
   const GUID     *alias_guid = capture
      ? &ra_ks_category_capture : &ra_ks_category_render;
   wdmks_device_t *devices = NULL;
   unsigned        count   = 0;
   unsigned        cap     = 0;
   DWORD           index   = 0;

   *count_out = 0;
   if (!wdmks_setupapi_init())
      return NULL;

   list = g_setupapi.get_class_devs(&ra_ks_category_audio, NULL, NULL,
         RA_DIGCF_PRESENT | RA_DIGCF_DEVICEINTERFACE);
   if (!list || list == INVALID_HANDLE_VALUE)
      return NULL;

   for (;;)
   {
      ra_sp_device_interface_data           iface;
      ra_sp_device_interface_data           alias;
      ra_sp_devinfo_data                    info;
      ra_sp_device_interface_detail_data_w *detail;
      DWORD                                 needed = 0;
      HANDLE                                filter;
      wdmks_device_t                        dev;
      WCHAR                                 friendly[256];

      iface.cbSize = sizeof(iface);
      if (!g_setupapi.enum_interfaces(list, NULL, &ra_ks_category_audio,
               index++, &iface))
         break;

      /* The render alias is what says this filter plays rather than
       * records. A filter without it is a capture device or a
       * topology node, and is not asked anything further. */
      alias.cbSize = sizeof(alias);
      if (!g_setupapi.get_alias(list, &iface, alias_guid, &alias))
         continue;
      if (!(alias.Flags & 0x00000001) || (alias.Flags & 0x00000002))
         continue;   /* not active, or removed */

      /* Twice: once for the length, once for the path. */
      info.cbSize = sizeof(info);
      g_setupapi.get_detail(list, &iface, NULL, 0, &needed, NULL);
      if (needed < sizeof(DWORD) + sizeof(WCHAR))
         continue;
      if (!(detail = (ra_sp_device_interface_detail_data_w*)calloc(1, needed)))
         continue;
      detail->cbSize = wdmks_detail_cb_size();
      if (!g_setupapi.get_detail(list, &iface, detail, needed, NULL, &info))
      {
         free(detail);
         continue;
      }

      memset(&dev, 0, sizeof(dev));

      /* WaveRT or WaveCyclic - the realtime alias is what says which,
       * and only the second is streamed here. */
      {
         ra_sp_device_interface_data rt;
         rt.cbSize  = sizeof(rt);
         dev.wavert = g_setupapi.get_alias(list, &iface,
               &ra_ks_category_realtime, &rt) ? true : false;
      }

      filter = CreateFileW(detail->DevicePath,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
      if (filter == INVALID_HANDLE_VALUE)
      {
         /* Said rather than skipped in silence. A filter that will
          * not open is usually one something else holds, and a device
          * missing from this list for that reason looks exactly like
          * a device that is not there - which is how an enumeration
          * that found three filters one moment and one the next went
          * unexplained. */
         RARCH_DBG("[WDM-KS] A filter would not open: 0x%08lx.\n",
               (unsigned long)GetLastError());
         free(detail);
         continue;
      }
      wdmks_filter_read_pins(filter, &dev,
            capture ? RA_KSPIN_DATAFLOW_OUT : RA_KSPIN_DATAFLOW_IN);
      CloseHandle(filter);

      if (!dev.pin_count)
      {
         RARCH_DBG("[WDM-KS] A filter opened but offers no %s pin"
               " this driver can use.\n", capture ? "capture" : "render");
         free(dev.pins);
         free(detail);
         continue;
      }

      /* The name the user will see. The friendly name is what the
       * device manager shows; the description is the fallback, and a
       * filter with neither gets its path, which is ugly but is at
       * least selectable. */
      friendly[0] = 0;
      if (!g_setupapi.get_property(list, &info, RA_SPDRP_FRIENDLYNAME,
               NULL, (PBYTE)friendly, sizeof(friendly) - sizeof(WCHAR), NULL))
         g_setupapi.get_property(list, &info, RA_SPDRP_DEVICEDESC,
               NULL, (PBYTE)friendly, sizeof(friendly) - sizeof(WCHAR), NULL);

      if (friendly[0])
      {
         int len = WideCharToMultiByte(CP_UTF8, 0, friendly, -1,
               NULL, 0, NULL, NULL);
         if (len > 0 && (dev.name = (char*)calloc(1, (size_t)len)))
            WideCharToMultiByte(CP_UTF8, 0, friendly, -1, dev.name, len,
                  NULL, NULL);
      }

      {
         size_t chars = wcslen(detail->DevicePath) + 1;
         if ((dev.path = (WCHAR*)calloc(chars, sizeof(WCHAR))))
            memcpy(dev.path, detail->DevicePath, chars * sizeof(WCHAR));
      }
      free(detail);

      if (!dev.path)
      {
         free(dev.pins);
         free(dev.name);
         continue;
      }

      if (count == cap)
      {
         unsigned        next = cap ? cap * 2 : 8;
         wdmks_device_t *grow = (wdmks_device_t*)realloc(devices,
               next * sizeof(*devices));
         if (!grow)
         {
            free(dev.pins);
            free(dev.path);
            free(dev.name);
            break;
         }
         devices = grow;
         cap     = next;
      }
      devices[count++] = dev;
   }

   g_setupapi.destroy_list(list);
   RARCH_DBG("[WDM-KS] %u %s filter(s) usable of %u interface(s) seen.\n",
         count, capture ? "capture" : "render", (unsigned)index);
   *count_out = count;
   return devices;
}

static void wdmks_devices_free(wdmks_device_t *devices, unsigned count)
{
   unsigned i;
   if (!devices)
      return;
   for (i = 0; i < count; i++)
   {
      free(devices[i].pins);
      free(devices[i].path);
      free(devices[i].name);
   }
   free(devices);
}

/* ---- the device list the menu shows ------------------------------- */

static void *wdmks_device_list_new(void *data)
{
   struct audio_device_list *list;
   wdmks_device_t     *devices;
   unsigned            count = 0;
   unsigned            i;

   (void)data;
   if (!(list = audio_device_list_new()))
      return NULL;

   devices = wdmks_devices_scan(&count, false);

   for (i = 0; i < count; i++)
   {
      const char *name = devices[i].name ? devices[i].name : "WDM-KS device";
      audio_device_list_append(list, name, 0);
   }

   wdmks_devices_free(devices, count);
   return list;
}

static void wdmks_device_list_free(void *data, void *array_list_data)
{
   struct audio_device_list *s = (struct audio_device_list*)array_list_data;
   (void)data;
   if (s)
      audio_device_list_free(s);
}

/* ---- ksuser, for the one call that is not an ioctl ---------------- */

/* Instantiating a pin is KsCreatePin, which lives in ksuser.dll.
 * Resolved rather than imported, for the reason the SetupAPI block
 * gives: a missing import stops the process, a missing resolve is a
 * driver that declines. */
typedef DWORD (WINAPI *ra_kscreatepin_t)(HANDLE filter,
      ra_kspin_connect_t *connect, DWORD access, HANDLE *pin);

typedef union
{
   FARPROC          proc;
   ra_kscreatepin_t create_pin;
} ra_wdmks_ksuser_proc_t;

static HMODULE          g_ksuser;
static ra_kscreatepin_t g_ks_create_pin;

static bool wdmks_ksuser_init(void)
{
   ra_wdmks_ksuser_proc_t p;

   if (g_ks_create_pin)
      return true;
   if (!g_ksuser && !(g_ksuser = LoadLibraryA("ksuser.dll")))
      return false;

   p.proc          = GetProcAddress(g_ksuser, "KsCreatePin");
   g_ks_create_pin = p.create_pin;
   if (!g_ks_create_pin)
   {
      FreeLibrary(g_ksuser);
      g_ksuser = NULL;
      return false;
   }
   return true;
}

/* ---- choosing a format ------------------------------------------- */

/* What this frontend will ask a pin for. The pin reported ranges
 * rather than a list, so a rate inside the range is not a promise -
 * a pin saying 8000 to 192000 rarely means every rate between. The
 * format is therefore proposed and the pin's answer believed, which
 * is what wdmks_pin_open() does; this only narrows the candidates. */
typedef struct
{
   unsigned rate;
   unsigned channels;
   unsigned bits;            /* bits that carry signal */
   unsigned container_bits;  /* bits they are carried in: 24 rides in 32 */
   bool     is_float;
} wdmks_format_t;

/* The rates to try, in the order they are tried: what was asked for
 * first, then the common ones nearest it. A device that will not take
 * the requested rate is normal - the frontend resamples to whatever
 * comes back. */
static const unsigned wdmks_rate_order[] =
{ 48000, 44100, 96000, 88200, 192000, 32000, 22050, 16000, 11025, 8000 };

/* Whether one range holds every bound of a candidate at once. */
static bool wdmks_format_in_range(const wdmks_range_t *r,
      const wdmks_format_t *fmt)
{
   if (r->is_float != fmt->is_float)
      return false;
   if (fmt->rate < r->min_rate || fmt->rate > r->max_rate)
      return false;
   if (fmt->channels > r->max_channels || fmt->channels == 0)
      return false;
   if (fmt->bits < r->min_bits || fmt->bits > r->max_bits)
      return false;
   return true;
}

static bool wdmks_format_in_pin(const wdmks_pin_t *pin,
      const wdmks_format_t *fmt)
{
   unsigned i;
   for (i = 0; i < pin->range_count; i++)
      if (wdmks_format_in_range(&pin->ranges[i], fmt))
         return true;
   return false;
}

/* Fills a WAVEFORMATEX for a format. Mono and stereo go out as the
 * plain structure; anything wider, and anything above 16 bits, goes
 * out extensible - which is not a preference but what the interface
 * requires, since the plain form has nowhere to say which speaker a
 * channel is for and nowhere to say that 24 bits sit inside 32. */
static void wdmks_format_to_wfx(const wdmks_format_t *fmt, WAVEFORMATEX *wfx)
{
   wfx->wFormatTag      = (WORD)(fmt->is_float ? 3 : 1);
   wfx->nChannels       = (WORD)fmt->channels;
   wfx->nSamplesPerSec  = (DWORD)fmt->rate;
   wfx->wBitsPerSample  = (WORD)fmt->container_bits;
   wfx->nBlockAlign     = (WORD)(fmt->channels * (fmt->container_bits / 8));
   wfx->nAvgBytesPerSec = (DWORD)(fmt->rate * wfx->nBlockAlign);
   wfx->cbSize          = 0;
}

/* The frontend's own layout mask for a channel count, which is what
 * the layout hook reports so the mixer knows where each channel goes.
 * Kept beside the interface's mask below because the two have to
 * agree about what "six channels" means. */
static uint32_t wdmks_layout_for(unsigned channels)
{
   switch (channels)
   {
      case 1:  return AUDIO_SPEAKER_FRONT_CENTER;
      case 2:  return AUDIO_LAYOUT_STEREO;
      case 4:  return AUDIO_LAYOUT_QUAD;
      case 6:  return AUDIO_LAYOUT_5POINT1;
      case 8:  return AUDIO_LAYOUT_7POINT1;
      default: break;
   }
   return 0;
}

/* The channel mask for a count, in the order WAVEFORMATEXTENSIBLE
 * defines and the frontend's own layouts use. A device is entitled to
 * refuse a mask it does not have speakers for, which is one more
 * reason the format is proposed rather than assumed. */
static DWORD wdmks_channel_mask(unsigned channels)
{
   switch (channels)
   {
      case 1:  return 0x00004;                 /* front centre */
      case 2:  return 0x00003;                 /* front L,R */
      case 4:  return 0x00033;                 /* quad */
      case 6:  return 0x0003F;                 /* 5.1 */
      case 8:  return 0x0063F;                 /* 7.1 */
      default: break;
   }
   return 0;
}

/* Fills the extensible form. Samples is a union in the system's
 * declaration; what goes in it here is the valid bit count, which is
 * how 24-in-32 is expressed - wBitsPerSample says the container, this
 * says how much of it carries signal. */
static void wdmks_format_to_wfx_ext(const wdmks_format_t *fmt,
      WAVEFORMATEXTENSIBLE *ext)
{
   wdmks_format_to_wfx(fmt, &ext->Format);
   ext->Format.wFormatTag     = (WORD)0xFFFE;   /* EXTENSIBLE */
   ext->Format.cbSize         = (WORD)(sizeof(*ext) - sizeof(WAVEFORMATEX));
   ext->Samples.wValidBitsPerSample = (WORD)fmt->bits;
   ext->dwChannelMask         = wdmks_channel_mask(fmt->channels);
   memcpy(&ext->SubFormat, fmt->is_float
         ? &ra_ks_dataformat_subtype_float
         : &ra_ks_dataformat_subtype_pcm, sizeof(GUID));
}

/* ---- opening a pin ----------------------------------------------- */

typedef struct
{
   HANDLE handle;
   ULONG  pin_id;
   wdmks_format_t fmt;
   bool   looped;          /* opened on the WaveRT interface */
} wdmks_stream_t;

/* Asks the filter for one pin in one format. Returns the pin handle,
 * or INVALID_HANDLE_VALUE - which is the ordinary answer for a format
 * the device does not want, and is how the ranges are turned into
 * fact. */
static HANDLE wdmks_pin_try(HANDLE filter, ULONG pin_id,
      const wdmks_format_t *fmt, bool looped, DWORD access)
{
   /* Big enough for either form. The extensible one is a
    * WAVEFORMATEX with twenty-two bytes behind it, and the data
    * format's FormatSize is what says which was sent. */
   unsigned char         buf[sizeof(ra_kspin_connect_t)
                           + sizeof(ra_ksdataformat_t)
                           + sizeof(WAVEFORMATEXTENSIBLE) + 8];
   ra_kspin_connect_t    *connect = (ra_kspin_connect_t*)buf;
   ra_ksdataformat_wfx_t *format  = (ra_ksdataformat_wfx_t*)(connect + 1);
   HANDLE                 pin     = INVALID_HANDLE_VALUE;
   bool                   ext     = (fmt->channels > 2)
                                 || (fmt->container_bits > 16)
                                 || fmt->is_float;
   ULONG                  fmt_size;

   memset(buf, 0, sizeof(buf));

   connect->Interface.Set   = ra_ks_interfacesetid_standard;
   connect->Interface.Id    = looped
      ? RA_KSINTERFACE_STANDARD_LOOPED_STREAMING
      : RA_KSINTERFACE_STANDARD_STREAMING;
   connect->Interface.Flags = 0;
   connect->Medium.Set      = ra_ks_mediumsetid_standard;
   connect->Medium.Id       = RA_KSMEDIUM_TYPE_ANYINSTANCE;
   connect->Medium.Flags    = 0;
   connect->PinId           = pin_id;
   connect->PinToHandle     = NULL;
   connect->Priority.PriorityClass    = RA_KSPRIORITY_NORMAL;
   connect->Priority.PrioritySubClass = 1;

   format->DataFormat.f.Flags       = 0;
   format->DataFormat.f.Reserved    = 0;
   format->DataFormat.f.MajorFormat = ra_ks_dataformat_type_audio;
   format->DataFormat.f.SubFormat   = fmt->is_float
      ? ra_ks_dataformat_subtype_float : ra_ks_dataformat_subtype_pcm;
   format->DataFormat.f.Specifier   = ra_ks_dataformat_specifier_wfx;
   if (ext)
   {
      WAVEFORMATEXTENSIBLE wfe;
      wdmks_format_to_wfx_ext(fmt, &wfe);
      memcpy(&format->WaveFormatEx, &wfe, sizeof(wfe));
      fmt_size = (ULONG)(sizeof(ra_ksdataformat_t) + sizeof(wfe));
   }
   else
   {
      wdmks_format_to_wfx(fmt, &format->WaveFormatEx);
      fmt_size = (ULONG)sizeof(ra_ksdataformat_wfx_t);
   }
   format->DataFormat.f.FormatSize  = fmt_size;
   /* SampleSize is one frame, which is what the pin streams in. */
   format->DataFormat.f.SampleSize  = format->WaveFormatEx.nBlockAlign;

   if (!wdmks_ksuser_init())
      return INVALID_HANDLE_VALUE;

   {
      DWORD res = g_ks_create_pin(filter, connect, access, &pin);
      if (res != 0)
      {
         /* Only the first refusal per pin is said, and at a level
          * that is not in the way: a pin is asked for a dozen formats
          * and refusing most of them is the normal course. What
          * matters is that a pin refusing everything can be told
          * apart afterwards - a device already held by something else
          * fails with a busy status for every format, where a device
          * that simply does not do 96 kHz float fails only for that
          * one. */
         RARCH_DBG("[WDM-KS] Pin %u refused %u Hz, %u ch, %s: 0x%08lx.\n",
               (unsigned)pin_id, fmt->rate, fmt->channels,
               fmt->is_float ? "float" : "integer", (unsigned long)res);
         return INVALID_HANDLE_VALUE;
      }
   }
   return pin;
}

/* Asks a pin for AC-3 over IEC 61937. The carrier is always two
 * channels of 16-bit PCM at the encoded rate; what varies is what the
 * stream inside says it is. A refusal is the ordinary answer on a
 * device with no receiver behind it, and the caller has PCM to fall
 * back on. */
static HANDLE wdmks_pin_try_ac3(HANDLE filter, ULONG pin_id,
      unsigned rate, unsigned enc_channels, unsigned kbps)
{
   unsigned char          buf[sizeof(ra_kspin_connect_t)
                            + sizeof(ra_ksdataformat_t)
                            + sizeof(ra_iec61937_format_t) + 8];
   ra_kspin_connect_t    *connect = (ra_kspin_connect_t*)buf;
   ra_ksdataformat_wfx_t *format  = (ra_ksdataformat_wfx_t*)(connect + 1);
   ra_iec61937_format_t   wf;
   HANDLE                 pin     = INVALID_HANDLE_VALUE;
   DWORD                  res;

   memset(buf, 0, sizeof(buf));

   connect->Interface.Set   = ra_ks_interfacesetid_standard;
   connect->Interface.Id    = RA_KSINTERFACE_STANDARD_STREAMING;
   connect->Medium.Set      = ra_ks_mediumsetid_standard;
   connect->Medium.Id       = RA_KSMEDIUM_TYPE_ANYINSTANCE;
   connect->PinId           = pin_id;
   connect->PinToHandle     = NULL;
   connect->Priority.PriorityClass    = RA_KSPRIORITY_NORMAL;
   connect->Priority.PrioritySubClass = 1;

   wf.FormatExt.Format.wFormatTag      = (WORD)0xFFFE;
   wf.FormatExt.Format.nChannels       = 2;
   wf.FormatExt.Format.nSamplesPerSec  = rate;
   wf.FormatExt.Format.wBitsPerSample  = 16;
   wf.FormatExt.Format.nBlockAlign     = 4;
   wf.FormatExt.Format.nAvgBytesPerSec = rate * 4;
   wf.FormatExt.Format.cbSize          =
      (WORD)(sizeof(wf) - sizeof(WAVEFORMATEX));
   wf.FormatExt.Samples.wValidBitsPerSample = 16;
   wf.FormatExt.dwChannelMask          = 0x3;   /* FL FR: the carrier */
   memcpy(&wf.FormatExt.SubFormat, &ra_ks_dataformat_subtype_ac3,
         sizeof(GUID));
   wf.dwEncodedSamplesPerSec           = rate;
   wf.dwEncodedChannelCount            = enc_channels;
   wf.dwAverageBytesPerSec             = kbps * 1000 / 8;

   format->DataFormat.f.FormatSize  =
      (ULONG)(sizeof(ra_ksdataformat_t) + sizeof(wf));
   format->DataFormat.f.SampleSize  = 4;
   format->DataFormat.f.MajorFormat = ra_ks_dataformat_type_audio;
   format->DataFormat.f.SubFormat   = ra_ks_dataformat_subtype_ac3;
   format->DataFormat.f.Specifier   = ra_ks_dataformat_specifier_wfx;
   memcpy(&format->WaveFormatEx, &wf, sizeof(wf));

   if (!wdmks_ksuser_init())
      return INVALID_HANDLE_VALUE;

   if ((res = g_ks_create_pin(filter, connect, GENERIC_WRITE, &pin)) != 0)
   {
      RARCH_DBG("[WDM-KS] Pin %u refused AC-3 at %u Hz, %u channel(s),"
            " %u kbps: 0x%08lx.\n", (unsigned)pin_id, rate, enc_channels,
            kbps, (unsigned long)res);
      return INVALID_HANDLE_VALUE;
   }
   return pin;
}

/* The sample shapes proposed, in preference order: float first (the
 * frontend's own pipeline is float), then the integer widths this
 * driver converts into - 32, 24 in 32 - and 16 last. 24-in-32 and
 * 32-bit integer are the same size as float, so the conversion is a
 * copy that changes nothing else about a write or a read. */
typedef struct
{
   unsigned bits;
   unsigned container_bits;
   bool     is_float;
} wdmks_shape_t;

static const wdmks_shape_t wdmks_shape_order[] =
{
   { 32, 32, true  },
   { 32, 32, false },
   { 24, 32, false },
   { 16, 16, false }
};

/* Whether a 32-bit-wide range exists at all, of either type: a pin
 * advertising only 32-bit PCM has taken 32-bit float when proposed. */
static bool wdmks_pin_has_wide(const wdmks_pin_t *pin, unsigned rate,
      unsigned channels)
{
   unsigned i;
   for (i = 0; i < pin->range_count; i++)
   {
      const wdmks_range_t *r = &pin->ranges[i];
      if (     rate >= r->min_rate && rate <= r->max_rate
            && channels <= r->max_channels
            && r->min_bits <= 32 && r->max_bits >= 32)
         return true;
   }
   return false;
}

static const char *wdmks_shape_name(const wdmks_format_t *fmt)
{
   if (fmt->is_float)
      return "32-bit float";
   if (fmt->container_bits == 16)
      return "16-bit integer";
   return fmt->bits == 24 ? "24-in-32-bit integer" : "32-bit integer";
}

/* Opens the best format a pin will actually take, rather than the
 * best its ranges claim: the rate asked for before any other, and the
 * shapes in wdmks_shape_order. A pin whose ranges name no float
 * subtype is still offered float once, as a last resort where it has
 * a 32-bit-wide range: the ranges some class drivers report are
 * narrower than what their pins accept, and a refusal costs one call. */
static bool wdmks_pin_open(HANDLE filter, const wdmks_pin_t *pin,
      unsigned wanted_rate, unsigned channels, bool looped, DWORD access,
      wdmks_stream_t *out)
{
   unsigned r;
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   for (r = 0; r <= sizeof(wdmks_rate_order) / sizeof(*wdmks_rate_order); r++)
   {
      unsigned rate = (r == 0) ? wanted_rate : wdmks_rate_order[r - 1];
      unsigned b;

      if (!rate)
         continue;
      /* The requested rate is tried first and then skipped when it
       * comes round again in the list. */
      if (r > 0 && rate == wanted_rate)
         continue;

      for (b = 0; b < sizeof(wdmks_shape_order) / sizeof(*wdmks_shape_order); b++)
      {
         wdmks_format_t fmt;
         HANDLE         h;

         fmt.rate           = rate;
         fmt.channels       = channels;
         fmt.bits           = wdmks_shape_order[b].bits;
         fmt.container_bits = wdmks_shape_order[b].container_bits;
         fmt.is_float       = wdmks_shape_order[b].is_float;

         if (pass == 0)
         {
            if (!wdmks_format_in_pin(pin, &fmt))
               continue;
         }
         else if (     !fmt.is_float
                    || wdmks_format_in_pin(pin, &fmt)
                    || !wdmks_pin_has_wide(pin, rate, channels))
            continue;

         h = wdmks_pin_try(filter, pin->pin_id, &fmt, looped, access);
         if (h == INVALID_HANDLE_VALUE)
            continue;

         out->handle = h;
         out->pin_id = pin->pin_id;
         out->fmt    = fmt;
         out->looped = looped;
         RARCH_LOG("[WDM-KS] Pin %u opened %s at %u Hz, %u channel(s),"
               " %s, %u-byte frame%s.\n",
               (unsigned)pin->pin_id, looped ? "(WaveRT)" : "(WaveCyclic)",
               fmt.rate, fmt.channels, wdmks_shape_name(&fmt),
               fmt.channels * (fmt.container_bits / 8),
               pass ? ", outside the ranges it reported" : "");
         return true;
      }
   }
   return false;
}


/* The pin's state. A pin is driven STOP to ACQUIRE to PAUSE to RUN on
 * the way up and back down the same way: the transitions are ordered
 * and a driver is entitled to refuse a jump. */
static bool wdmks_pin_set_state(wdmks_stream_t *s, ULONG state)
{
   ra_ksproperty_t prop;
   ULONG           value = state;
   DWORD           written = 0;

   if (!s || s->handle == INVALID_HANDLE_VALUE)
      return false;

   prop.Set   = ra_ks_propsetid_connection;
   prop.Id    = RA_KSPROPERTY_CONNECTION_STATE;
   prop.Flags = RA_KSPROPERTY_TYPE_SET;

   return DeviceIoControl(s->handle, RA_IOCTL_KS_PROPERTY,
         &prop, sizeof(prop), &value, sizeof(value), &written, NULL)
      ? true : false;
}

static void wdmks_pin_close(wdmks_stream_t *s)
{
   if (!s || s->handle == INVALID_HANDLE_VALUE)
      return;
   wdmks_pin_set_state(s, RA_KSSTATE_PAUSE);
   wdmks_pin_set_state(s, RA_KSSTATE_ACQUIRE);
   wdmks_pin_set_state(s, RA_KSSTATE_STOP);
   CloseHandle(s->handle);
   s->handle = INVALID_HANDLE_VALUE;
}

/* ---- streaming ---------------------------------------------------- */

/* WaveCyclic: the packet path every kernel-streaming device supports.
 * A fixed set of buffers is kept, each with its own event and
 * OVERLAPPED; a write copies into a free one and hands it to the pin
 * with IOCTL_KS_WRITE_STREAM, which completes when the device has
 * taken it. Depth is what buys tolerance to a late frontend, and the
 * device is never left with fewer than one outstanding.
 *
 * WaveRT - mapping the device's own buffer and writing into it
 * directly - is the other family and is a later stage. It is where
 * the lowest latency lives, but it is not universal, and a driver
 * that only does WaveRT works on fewer machines than one that only
 * does this. */

#define WDMKS_PACKETS 4
/* How many bounded waits a write or a room request makes before it
 * gives up and returns what it has: a device that has stopped frees no
 * room however long it is waited on. */
#define WDMKS_WAIT_LAPS 4
/* The ring room set aside for the frontend's whole-pass handover
 * (wdmks_set_pass_bytes): a core frame of audio at 30 Hz, 48 kHz */
#define WDMKS_RT_PASS_FRAMES 1600

typedef struct
{
   ra_ksstream_header_t header;
   OVERLAPPED           overlapped;
   unsigned char       *data;
   bool                 pending;
} wdmks_packet_t;

/* Every packet the kernel was given back before the buffer it points at
 * and the OVERLAPPED it uses are freed - the device is writing out of
 * the one and into the other. CancelIo asks; the wait is what makes it
 * true: one wait on all their events, which the kernel signals as each
 * transfer completes or is cancelled, bounded at a second because a
 * device that has stopped answering never gives them back and this
 * runs on the frontend's thread. A packet still out keeps pending set,
 * which tells the caller to leave its memory alone. */
static void wdmks_packets_reclaim(HANDLE pin, wdmks_packet_t *packets,
      unsigned count)
{
   HANDLE   events[8];
   unsigned i, n = 0;

   CancelIo(pin);
   for (i = 0; i < count && n < sizeof(events) / sizeof(*events); i++)
      if (packets[i].pending && packets[i].overlapped.hEvent)
         events[n++] = packets[i].overlapped.hEvent;
   if (n)
      WaitForMultipleObjects(n, events, TRUE, 1000);
   for (i = 0; i < count; i++)
   {
      DWORD moved = 0;
      if (     packets[i].pending
            && (GetOverlappedResult(pin, &packets[i].overlapped, &moved,
                  FALSE) || GetLastError() == ERROR_OPERATION_ABORTED))
         packets[i].pending = false;
   }
}

/* The header and OVERLAPPED live in the enclosing stream object. */
static bool wdmks_packets_release(wdmks_packet_t *packets)
{
   unsigned i;
   bool all_returned = true;
   for (i = 0; i < WDMKS_PACKETS; i++)
   {
      if (packets[i].pending)
      {
         all_returned = false;
         continue;
      }
      if (packets[i].overlapped.hEvent)
         CloseHandle(packets[i].overlapped.hEvent);
      free(packets[i].data);
   }
   if (!all_returned)
      RARCH_WARN("[WDM-KS] Retaining stream state and outstanding packets after close.\n");
   return all_returned;
}

typedef struct
{
   wdmks_stream_t  stream;
   HANDLE          filter;
   wdmks_packet_t  packets[WDMKS_PACKETS];
   size_t          packet_bytes;
   size_t          device_played; /* last known absolute frame count */
   size_t          lend_packet_bytes; /* bytes lent from the next packet */
   /* write_begin lent the mapped loop itself, at rt_write: the looped
    * pin with no refill thread, where this thread owns the cursor */
   size_t          rt_lend_loop_bytes;
   unsigned        next;         /* the packet a write fills */
   unsigned        frame_bytes;
   unsigned        rate;
   /* WaveRT: the driver's own buffer, mapped here, and the register
    * it updates as the hardware plays out of it. rt_write is where
    * this side will put the next frame; the register says where the
    * hardware has got to, and the gap between them is what is safe to
    * fill. */
   unsigned char  *rt_buf;
   size_t          rt_size;
   /* How much audio is held ahead of the hardware's fetch point: the
    * latency setting.  The loop itself is larger - see the request in
    * wdmks_init - so that a late pass has laps to spare before the
    * position is ambiguous, and so the margin the FIFO needs fits. */
   size_t          rt_ahead;
   size_t          rt_write;
#ifdef HAVE_THREADS
   /* The refill thread's estate, threaded looped pins only. The
    * frontend writes rt_ring - the one frontend buffer; the mapped
    * loop is the device's - and parks on rt_park when it is full.
    * The thread waits the notification event, samples the position every
    * period - so the wrap window is never outrun however long the
    * frontend is descheduled - moves ring bytes into the loop, and
    * notifies. rt_write, rt_played*, rt_last*, clk_* and the
    * position reads all become the thread's own on this path; what
    * the frontend needs back is published through the atomics
    * below. */
   retro_spsc_t        rt_ring;
   unsigned char      *rt_lend;   /* the span write_begin lent */
   size_t              rt_lend_bytes;
   size_t              rt_ring_size;
   /* Room the frontend may use past rt_ring_size, for a whole pass at
    * once (wdmks_set_pass_bytes); set and read by the frontend's
    * thread only, the ring's producer. */
   retro_atomic_size_t rt_pass_room;
   /* The raw ring room a parked wait_writable() needs, 0 for any: the
    * refill thread notifies only once it is there, so a frontend
    * waiting for a pass is not woken at every fragment to find too
    * little. */
   retro_atomic_size_t rt_want;
   retro_eventcount_t  rt_park;
   sthread_t          *rt_thread;
   retro_atomic_int_t  rt_run;
   retro_atomic_int_t  rt_grant;   /* enum audio_thread_grant */
   /* How the thread woke, kept by it and read once it has joined: the
    * longest gap between two of its passes and how many gaps were a
    * loop or more, which is the count of laps the position could not
    * be followed across. */
   retro_perf_tick_t   rt_gap_max;    /* in perf counter marks */
   size_t              rt_gaps_over;
   size_t              rt_passes;
   const char         *rt_sched;   /* what the refill thread ran under */
   retro_atomic_64_t   rt_frames_pub;  /* absolute frames played */
   retro_atomic_int_t  clk_ppm_pub;   /* AUDIO_CLOCK_PPM_NONE until known */
#endif
   volatile ULONG *rt_pos;      /* byte position, updated by the device */
   bool            rt_pos_wide; /* the register is 64 bits, not 32 */
   bool            rt_presentation;
   bool            rt_clock_probed;
   /* When the cursor was last read, and the loop's span, as perf
    * counter marks; the span 0 until the counter's rate is known */
   retro_perf_tick_t rt_last_mark;
   retro_perf_tick_t rt_ring_marks;
   HANDLE          rt_event;    /* signalled per notification */
   /* The register wraps, so what it is worth as a count is the sum of
    * its steps - and that is only right while it is read more often
    * than it wraps. Every read of the play offset adds its step here,
    * and the play offset is read on every write, every write_avail
    * and every lap of the wait, which is far more often than once a
    * frame. It is still a poll, and a process the scheduler has
    * stopped favouring can outrun it; where threads are built the
    * refill thread reads it at the device's pace instead, and
    * wdmks_rt_advance() treats a gap of a lap or more as laps lost
    * rather than as one step. */
   uint64_t        rt_played;
   /* The count is kept in bytes and converted on demand: a position
    * that lands mid-frame would otherwise lose its remainder to the
    * division on every read, and every read of free room takes one. */
   uint64_t        rt_played_bytes;
   /* What has been placed in the loop, in the same units and against
    * the same count: while it is ahead of rt_played_bytes the
    * difference is what the hardware has still to play, and the
    * moment it falls behind the hardware has run past the write
    * cursor. That is the one condition the two positions cannot tell
    * apart by themselves - a cursor a frame behind the write cursor
    * is what a full loop looks like, and also what a loop the
    * hardware has just overrun looks like. */
   uint64_t        rt_written_bytes;
   ULONG           rt_last_pos;
   bool            rt_have_last;
   /* The next sample of the register is the first after the hardware
    * (re)started, so it says where the hardware is and nothing about
    * what it played: the model starts over from it. Set when the
    * buffer is mapped and on every start(), which takes the pin
    * through ACQUIRE and so back to the start of the loop. */
   bool            rt_origin;
   bool            rt_barrier;  /* writes need a barrier to be seen */
   size_t          rt_queue_limit; /* maximum bytes queued in the mapped loop */
   size_t          rt_margin; /* frame-aligned lead in bytes for this pin */
   /* Whether audio has been placed in the loop since the last resync:
    * the hardware running past the write cursor is a dropout only
    * when there was audio to run out of. Once it has, every further
    * sample of a pause finds it out again, and that is one gap in the
    * audio, not one per sample. */
   bool            rt_fed;
   /* Gaps in the audio: times the hardware ran past the write cursor,
    * or laps went by unobserved, while audio had been queued. One
    * atomic add where it happens; read by the statistics each frame. */
   retro_atomic_size_t rt_underruns;

   /* AC-3 over IEC 61937, where the device takes it and the frontend
    * asked for it: the frontend's float frames are gathered a block
    * at a time, encoded, wrapped in a burst and written as the
    * 16-bit stereo carrier the pin was opened for. */
   rac3_encoder_t *ac3;
   float          *ac3_in;
   unsigned        ac3_in_frames;
   unsigned        ac3_channels;
   unsigned        ac3_kbps;
   size_t          ac3_frame_size;
   size_t          ac3_encoded_capacity;
   /* What is left of a burst the pin took only part of.  A burst is
    * one frame to the receiver and has to go out whole. */
   size_t          ac3_burst_len;
   size_t          ac3_burst_capacity; /* whole packet space per burst */
   size_t          ac3_packed_bytes; /* preamble and payload before zero padding */
   size_t          ac3_pending_frame_bytes;
   size_t          ac3_burst_at;
   bool            convert_to_s32; /* float input for a wide integer PCM pin */
   bool            running;
   retro_atomic_int_t dead;   /* an I/O failed; stop writing, still reclaim */
   bool            nonblock;
   bool             thread_priority; /* audio_thread_priority */
   bool             mmcss;           /* audio_wasapi_mmcss: the Pro Audio class */
   bool            is_float;
   uint32_t        layout;

   /* The device clock - see wdmks_clock_sample(). Touched only from
    * the thread that calls frames_consumed(). */
   uint64_t        clk_freq;
   uint64_t        clk_anchor_frames;
   uint64_t        clk_anchor_ticks;
   uint64_t        clk_last_frames, clk_last_ticks;
   bool            clk_have_anchor;
   double          clk_sx, clk_sy, clk_sxx, clk_sxy, clk_n;
   int             clk_ppm;     /* AUDIO_CLOCK_PPM_NONE until known */
} wdmks_t;

/* ---- WaveRT: the mapped buffer and the position register ---------- */

/* The errors that say the device itself is gone, by value where the
 * older SDKs have no name for them. */
static bool wdmks_error_gone(DWORD error)
{
   return   error == ERROR_DEVICE_NOT_CONNECTED
         || error == 433    /* ERROR_NO_SUCH_DEVICE */
         || error == 1617;  /* ERROR_DEVICE_REMOVED */
}

static bool wdmks_position_bytes(HANDLE pin, uint64_t *bytes, retro_atomic_int_t *failed)
{
   ra_ksproperty_t       prop;
   ra_ksaudio_position_t pos;
   DWORD                 written = 0;

   prop.Set   = ra_ks_propsetid_audio;
   prop.Id    = RA_KSPROPERTY_AUDIO_POSITION;
   prop.Flags = RA_KSPROPERTY_TYPE_GET;

   if (!DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &prop, sizeof(prop), &pos, sizeof(pos), &written, NULL))
   {
      if (failed && wdmks_error_gone(GetLastError()))
         retro_atomic_store_release_int(failed, 1);
      return false;
   }
   if (written < sizeof(pos))
      return false;

   *bytes = pos.PlayOffset;
   return true;
}

/* A wait on a looped pin's event. A device that is gone signals
 * nothing, and its position register keeps its last value or reads as
 * ones: only a request to the driver says so, made when the event does
 * not come. */
static void wdmks_rt_event_wait(HANDLE pin, HANDLE event, DWORD ms,
      retro_atomic_int_t *failed)
{
   uint64_t bytes;
   if (     WaitForSingleObject(event, ms) == WAIT_TIMEOUT
         && !retro_atomic_load_acquire_int(failed))
      wdmks_position_bytes(pin, &bytes, failed);
}

/* Asks the pin for its buffer. The notification form is tried first
 * because a driver that supports it will also signal an event, which
 * a later revision can wait on; the plain form is what every WaveRT
 * driver has. The buffer belongs to the driver - it is not freed
 * here, it goes away with the pin. */
static bool wdmks_rt_buffer_request(HANDLE pin, size_t wanted,
      ra_ksrtaudio_buffer_t *out)
{
   ra_ksrtaudio_buffer_property_notify_t inn;
   ra_ksrtaudio_buffer_property_t        plain;
   DWORD                                 written = 0;

   inn.Property.Set      = ra_ks_propsetid_rtaudio;
   inn.Property.Id       = RA_KSPROPERTY_RTAUDIO_BUFFER_WITH_NOTIFICATION;
   inn.Property.Flags    = RA_KSPROPERTY_TYPE_GET;
   inn.BaseAddress       = NULL;   /* the driver chooses where */
   inn.RequestedBufferSize = (ULONG)wanted;
   inn.NotificationCount = 2;

   if (DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &inn, sizeof(inn), out, sizeof(*out), &written, NULL)
         && written >= sizeof(*out) && out->BufferAddress)
      return true;

   plain.Property.Set   = ra_ks_propsetid_rtaudio;
   plain.Property.Id    = RA_KSPROPERTY_RTAUDIO_BUFFER;
   plain.Property.Flags = RA_KSPROPERTY_TYPE_GET;
   plain.BaseAddress    = NULL;
   plain.RequestedBufferSize = (ULONG)wanted;

   written = 0;
   if (DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &plain, sizeof(plain), out, sizeof(*out), &written, NULL)
         && written >= sizeof(*out) && out->BufferAddress)
      return true;

   RARCH_ERR("[WDM-KS] The pin would not give a buffer: 0x%08lx.\n",
         (unsigned long)GetLastError());
   return false;
}

/* The position register, where the driver offers one: a pointer it
 * updates with the byte position the hardware has reached. Reading a
 * word is cheaper and steadier than an ioctl per query. Only a 32- or
 * 64-bit register is taken. */
static bool wdmks_rt_register_request(HANDLE pin,
      ra_ksrtaudio_hwregister_t *out)
{
   ra_ksrtaudio_hwregister_property_t inn;
   DWORD                              written = 0;

   inn.Property.Set   = ra_ks_propsetid_rtaudio;
   inn.Property.Id    = RA_KSPROPERTY_RTAUDIO_POSITIONREGISTER;
   inn.Property.Flags = RA_KSPROPERTY_TYPE_GET;
   inn.BaseAddress    = NULL;

   return DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &inn, sizeof(inn), out, sizeof(*out), &written, NULL)
         && written >= sizeof(*out) && out->Register
         && (out->Width == 32 || out->Width == 64);
}

/* The event the driver signals as it passes each notification point,
 * or NULL where the pin offers none. */
static HANDLE wdmks_rt_event_register(HANDLE pin)
{
   ra_ksrtaudio_notification_event_property_t p;
   DWORD  written = 0;
   HANDLE ev;

   if (!(ev = CreateEvent(NULL, FALSE, FALSE, NULL)))
      return NULL;

   p.Property.Set        = ra_ks_propsetid_rtaudio;
   p.Property.Id         = RA_KSPROPERTY_RTAUDIO_REGISTER_NOTIFICATION_EVENT;
   p.Property.Flags      = RA_KSPROPERTY_TYPE_SET;
   p.NotificationEvent   = ev;

   if (DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &p, sizeof(p), &p, sizeof(p), &written, NULL))
      return ev;
   CloseHandle(ev);
   return NULL;
}

static void wdmks_rt_event_unregister(HANDLE pin, HANDLE ev)
{
   ra_ksrtaudio_notification_event_property_t p;
   DWORD written = 0;

   if (!ev)
      return;
   if (pin != INVALID_HANDLE_VALUE)
   {
      p.Property.Set      = ra_ks_propsetid_rtaudio;
      p.Property.Id       = RA_KSPROPERTY_RTAUDIO_UNREGISTER_NOTIFICATION_EVENT;
      p.Property.Flags    = RA_KSPROPERTY_TYPE_SET;
      p.NotificationEvent = ev;
      DeviceIoControl(pin, RA_IOCTL_KS_PROPERTY,
            &p, sizeof(p), &p, sizeof(p), &written, NULL);
   }
   CloseHandle(ev);
}

#ifdef HAVE_THREADS
static size_t wdmks_rt_ring_bytes(size_t ahead);
#endif

/* The device notifies twice a loop and nothing else says it has moved
 * on, so what is held ahead is at least half the loop it gave: each
 * notification then finds the refill due */
static void wdmks_rt_ahead_for_loop(wdmks_t *w)
{
   if (w->rt_ahead > w->rt_size - w->frame_bytes)
   {
      w->rt_ahead = w->rt_size - w->frame_bytes;
      return;
   }
   if (w->rt_size / 2 <= w->rt_ahead)
      return;
   w->rt_ahead = w->rt_size / 2 - (w->rt_size / 2) % w->frame_bytes;
   RARCH_WARN("[WDM-KS] The driver gave a %u-byte loop; %u ms is held"
         " ahead, half of it, as often as it notifies.\n",
         (unsigned)w->rt_size,
         (unsigned)(w->rt_ahead * 1000 / (w->frame_bytes * w->rate)));
}

static bool wdmks_rt_get_buffer(wdmks_t *w, size_t wanted)
{
   ra_ksrtaudio_buffer_t out;

   if (!wdmks_rt_buffer_request(w->stream.handle, wanted, &out))
      return false;

   w->rt_buf     = (unsigned char*)out.BufferAddress;
   w->rt_size    = (size_t)out.ActualBufferSize;
   w->rt_ring_marks = 0;
   w->rt_barrier = out.CallMemoryBarrier ? true : false;

   /* The ring is the driver's and wraps where the driver wraps it, so
    * the size is used as given: trimming it to whole frames would
    * make this side wrap at N-r while the hardware kept wrapping at
    * N, the two diverging by r bytes every lap.
    *
    * A WaveRT driver is supposed to return a size aligned to the
    * format it accepted, so this should never fire. If one does not,
    * saying so and declining is the honest answer: there is no
    * arithmetic here that makes a ring with a partial frame in it
    * play correctly. */
   if (w->rt_size % w->frame_bytes)
   {
      RARCH_ERR("[WDM-KS] The pin returned a %u-byte buffer, which is"
            " not a whole number of %u-byte frames.\n",
            (unsigned)w->rt_size, (unsigned)w->frame_bytes);
      return false;
   }
   if (!w->rt_size)
      return false;
   wdmks_rt_ahead_for_loop(w);

   w->rt_write    = 0;
   w->rt_played   = 0;
   w->rt_played_bytes  = 0;
   w->rt_written_bytes = 0;
   w->rt_have_last = false;
   w->rt_origin    = true;
   w->rt_fed       = false;
   retro_atomic_size_init(&w->rt_underruns, 0);
#ifdef HAVE_THREADS
   /* One device loop's worth of frontend ring: the only frontend
    * buffer, per the notes - packets or the mapped loop stay the
    * device's. */
   /* Two fragments of ring, not one: the refill moves the ring into
    * the loop once per notification, so a ring of one fragment feeds
    * exactly what a fragment plays and a pass that comes late leaves
    * a deficit nothing repays - every fourth pass short, for good.
    * With two, a pass can move the fragment and the deficit. */
   w->rt_ring_size = wdmks_rt_ring_bytes(w->rt_ahead);
   retro_atomic_store_release_size(&w->rt_pass_room, 0);
   retro_atomic_size_init(&w->rt_want, 0);
   /* and a pass's worth on top, for set_pass_bytes() to allow */
   if (WDMKS_RT_PASS_FRAMES > (SIZE_MAX - w->rt_ring_size) / w->frame_bytes
         || !retro_spsc_init_mirrored(&w->rt_ring, w->rt_ring_size
            + (size_t)WDMKS_RT_PASS_FRAMES * w->frame_bytes)
         || !retro_eventcount_init(&w->rt_park))
   {
      retro_spsc_free(&w->rt_ring);
      RARCH_WARN("[WDM-KS] Refill queue unavailable; using direct WaveRT writes.\n");
   }
   retro_atomic_int_init(&w->rt_run, 0);
   retro_atomic_64_init(&w->rt_frames_pub, 0);
   retro_atomic_int_init(&w->clk_ppm_pub, AUDIO_CLOCK_PPM_NONE);
#endif
   return true;
}

/* The position register, where the driver offers one: a pointer it
 * updates with the byte offset the hardware has reached. Reading a
 * word is cheaper and steadier than an ioctl per query, which is the
 * whole point of WaveRT. */
/* The presentation position, where the miniport offers it: an absolute
 * block count and the performance counter the endpoint read it at.
 * Both halves come from the device in one call, which is what the
 * cyclic register and a local QueryPerformanceCounter cannot be. */
static bool wdmks_rt_presentation(wdmks_t *w, uint64_t *frames,
      uint64_t *qpc)
{
   ra_ksproperty_t                    inn;
   ra_ksaudio_presentation_position_t out;
   DWORD                              written = 0;

   if (!w->rt_presentation)
      return false;

   inn.Set   = ra_ks_propsetid_rtaudio;
   inn.Id    = RA_KSPROPERTY_RTAUDIO_PRESENTATION_POSITION;
   inn.Flags = RA_KSPROPERTY_TYPE_GET;

   if (     !DeviceIoControl(w->stream.handle, RA_IOCTL_KS_PROPERTY,
               &inn, sizeof(inn), &out, sizeof(out), &written, NULL)
         || written < sizeof(out) || !out.u64QPCPosition)
      return false;

   *frames = out.u64PositionInBlocks;
   *qpc    = out.u64QPCPosition;
   return true;
}

/* Asked once at init: a miniport that answers it is one whose position
 * never has to be inferred from a wrapping cursor again. */
static void wdmks_rt_probe_presentation(wdmks_t *w)
{
   uint64_t frames = 0, qpc = 0;

   w->rt_presentation = true;
   if (wdmks_rt_presentation(w, &frames, &qpc))
   {
      RARCH_LOG("[WDM-KS] Presentation position: available, and the"
            " device timestamps it - the wrapping cursor is not used"
            " for the count or the clock.\n");
      return;
   }
   w->rt_presentation = false;
   RARCH_LOG("[WDM-KS] No presentation position; the count comes from"
         " the cyclic cursor, which is only right while it is read"
         " more often than it wraps.\n");
}

static void wdmks_rt_get_position_register(wdmks_t *w)
{
   ra_ksrtaudio_hwregister_t out;

   if (wdmks_rt_register_request(w->stream.handle, &out))
   {
      w->rt_pos      = (volatile ULONG*)out.Register;
      w->rt_pos_wide = (out.Width == 64);
   }
   else
      RARCH_LOG("[WDM-KS] No position register; asking the pin instead.\n");
}

static ULONG wdmks_rt_byte_offset(uint64_t position, size_t loop)
{
   return (ULONG)(position < loop ? position : position % loop);
}

/* A register's value, brought into the loop. A 64-bit register is a
 * byte count the low word alone cannot place once it passes 2^32 on a
 * loop that is not a power of two, so the whole of it is read; the
 * high word is taken twice so a 32-bit build cannot see it torn. */
static ULONG wdmks_rt_register_value(volatile ULONG *reg, bool wide,
      size_t loop)
{
   ULONG lo, hi, hi2;

   if (!wide)
   {
      lo = *reg;
      return lo < loop ? lo : lo % (ULONG)loop;
   }
   do
   {
      hi  = reg[1];
      lo  = reg[0];
      hi2 = reg[1];
   } while (hi != hi2);
   return wdmks_rt_byte_offset(((uint64_t)hi << 32) | lo, loop);
}

static ULONG wdmks_rt_register_read(const wdmks_t *w)
{
   return wdmks_rt_register_value(w->rt_pos, w->rt_pos_wide, w->rt_size);
}

/* What the hardware adds after this driver's buffer: the FIFO the
 * device reads through, plus whatever the chipset and codec hold.
 *
 * The 8 ms the statistics line has been showing is this driver's own
 * loop and nothing else, which is why it never matched what WASAPI
 * reports - that figure includes the device's share. This is where
 * kernel streaming keeps it. FifoSize is in bytes, so it divides by
 * the frame to give what the frontend wants; the chipset and codec
 * figures are in different units again and are read only to be
 * logged, because a wrong conversion added to a latency figure is
 * worse than an absent one.
 *
 * It is a WaveRT property: the packet path has no equivalent, and
 * asking for it there gets a refusal, so it is asked for only where
 * it exists. */
static size_t wdmks_rt_report_latency(wdmks_t *w)
{
   ra_ksproperty_t          inn;
   ra_ksrtaudio_hwlatency_t out;
   DWORD                    written = 0;

   inn.Set   = ra_ks_propsetid_rtaudio;
   inn.Id    = RA_KSPROPERTY_RTAUDIO_HWLATENCY;
   inn.Flags = RA_KSPROPERTY_TYPE_GET;

   if (     !DeviceIoControl(w->stream.handle, RA_IOCTL_KS_PROPERTY,
               &inn, sizeof(inn), &out, sizeof(out), &written, NULL)
         || written < sizeof(out))
   {
      RARCH_LOG("[WDM-KS] The pin reports no hardware latency.\n");
      return 0;
   }

   RARCH_LOG("[WDM-KS] Hardware latency: %u-byte FIFO (%u frames),"
         " chipset %u, codec %u.\n",
         (unsigned)out.FifoSize,
         (unsigned)(w->frame_bytes ? out.FifoSize / w->frame_bytes : 0),
         (unsigned)out.ChipsetDelay, (unsigned)out.CodecDelay);

   if (w->frame_bytes && out.FifoSize)
      audio_driver_set_device_latency(
            (size_t)(out.FifoSize / w->frame_bytes));
   return out.FifoSize;
}

static size_t wdmks_rt_free(wdmks_t *w);
static size_t wdmks_rt_room(const wdmks_t *w);
static bool   wdmks_rt_play_offset(wdmks_t *w, ULONG *offset);
static DWORD  wdmks_watchdog_ms(const wdmks_t *w, size_t bytes);
static void   wdmks_clock_sample_qpc(wdmks_t *w, uint64_t frames,
      uint64_t ticks);
static void   wdmks_clock_sample(wdmks_t *w, uint64_t frames);
#ifdef HAVE_THREADS
static size_t wdmks_rt_ring_room(wdmks_t *w);
#endif

/* Waits for the device to free room: its notification event, the
 * device saying it has moved on, under the stream-scaled watchdog. A
 * looped pin always has one - one that offers none is not opened. */
static void wdmks_rt_wait_room(wdmks_t *w)
{
   wdmks_rt_event_wait(w->stream.handle, w->rt_event,
         wdmks_watchdog_ms(w, w->rt_size), &w->dead);
}

/* The event the driver signals as it passes each notification point:
 * the only thing that says when the hardware has moved on, so every
 * wait on a looped pin is on it. A pin that offers none is not opened;
 * the buffer request above asks for the notification form so that
 * those which offer one accept it. */
static bool wdmks_rt_register_event(wdmks_t *w)
{
   if ((w->rt_event = wdmks_rt_event_register(w->stream.handle)))
      return true;
   RARCH_ERR("[WDM-KS] The WaveRT pin offers no notification event, and"
         " nothing else says when the hardware has moved on.\n");
   return false;
}

static void wdmks_rt_unregister_event(wdmks_t *w)
{
   wdmks_rt_event_unregister(w->stream.handle, w->rt_event);
   w->rt_event = NULL;
}

/* Silence in the loop from one offset forward to another, wrapping
 * where the loop wraps. What the hardware has played is spent, and
 * the loop is a loop: a byte that is not overwritten before the
 * cursor comes round again is played again. The frontend stops
 * writing on every pause, every menu the core is silent behind and
 * every stall, and it does so on the understanding that a device with
 * nothing to play plays nothing - which is what a packet pin does and
 * what a mapped loop does not. So every byte is cleared as soon as it
 * has been played: from then until it is written again it holds
 * silence, and whatever the hardware reads past the end of the audio
 * is silence rather than the last loop of it, over and over. */
static void wdmks_rt_scrub(wdmks_t *w, ULONG from, ULONG to)
{
   if (from == to)
      return;
   if (from < to)
      memset(w->rt_buf + from, 0, to - from);
   else
   {
      memset(w->rt_buf + from, 0, w->rt_size - from);
      if (to)
         memset(w->rt_buf, 0, to);
   }
   if (w->rt_barrier)
      MemoryBarrier();
}

/* How far ahead of the cursor a write lands after the hardware has
 * run past the write cursor: enough that the bytes are in place before
 * the hardware fetches them. The register says where the DMA is
 * reading; the FIFO the pin reports is how far past that it has
 * already fetched, so a write inside it is a write into bytes that
 * are gone. The margin is that FIFO and half a millisecond for the
 * write itself. Where the pin reports no FIFO it is two milliseconds,
 * a guess that covers what the reports seen so far say - and this is
 * also the floor the reported latency can reach on the loop, so a
 * guess is only as good as the hardware it stays above. Kept under
 * half the loop so a fragment is left to fill, and whole frames. */
static void wdmks_rt_set_limits(wdmks_t *w, size_t fifo_bytes)
{
   uint64_t bytes;
   uint64_t limit;

   if (fifo_bytes)
      bytes = (uint64_t)fifo_bytes + (size_t)w->rate / 2000 * w->frame_bytes;
   else
      bytes = (size_t)w->rate * 2 / 1000 * w->frame_bytes;
   /* Under half the loop: a margin past that leaves less than a
    * fragment to hold, but a quarter cut it under the FIFO on a loop
    * of two small fragments, and a resync then wrote into bytes the
    * hardware had already fetched. */
   if (bytes > w->rt_size / 2)
      bytes = w->rt_size / 2;
   bytes -= bytes % w->frame_bytes;
   if (bytes < w->frame_bytes)
      bytes = w->frame_bytes;
   w->rt_margin = (size_t)bytes;
   limit = bytes + w->rt_ahead;
   w->rt_queue_limit = limit < w->rt_size - w->frame_bytes
      ? (size_t)limit : w->rt_size - w->frame_bytes;
}

/* The hardware has run past the write cursor. Writing on at the
 * cursor where it was would put the next audio behind the hardware,
 * to be played when it comes round again - a whole loop late, and
 * for good, because nothing after that closes the gap. The cursor is
 * moved to a little ahead of the hardware instead, and the count is
 * taken up with it. The bytes between are silence: on an overrun the
 * scrub has already cleared everything played, and on lost laps -
 * where the cursor could not be watched round - the whole loop is
 * cleared, because what played in the meantime was never seen. */
static void wdmks_rt_resync(wdmks_t *w, ULONG v, bool whole)
{
   size_t margin = w->rt_margin;
   size_t partial = v % w->frame_bytes;

   /* The register counts bytes. Start the new PCM stream on the next
    * frame boundary and include the alignment gap in the silence. */
   if (partial)
      margin += w->frame_bytes - partial;

   if (whole)
   {
      memset(w->rt_buf, 0, w->rt_size);
      if (w->rt_barrier)
         MemoryBarrier();
   }
   w->rt_write         = wdmks_rt_byte_offset((uint64_t)v + margin, w->rt_size);
   w->rt_written_bytes = w->rt_played_bytes + margin;
   /* The margin is silence, not audio: it does not count as fed. */
   w->rt_fed           = false;
}

/* First whole microsecond at which the cursor can have wrapped. */
static retro_perf_tick_t wdmks_rt_lap_marks(size_t bytes, size_t frame_bytes,
      unsigned rate)
{
   retro_time_t frames = (retro_time_t)(bytes / frame_bytes);
   return CPU_FEATURES_USEC_TO_MARK((frames * 1000000 + rate - 1) / rate);
}

/* Where the hardware is, as a byte offset into the buffer. The
 * register if there is one, the pin's own position otherwise - which
 * is an ioctl, but correct. */
/* Every read advances the count, which is what makes the count usable:
 * a wrap between two reads is one wrap, and reads are frequent because
 * everything that asks about room comes through here.
 *
 * What is accumulated is the byte distance, not frames: a driver whose
 * position lands mid-frame gives a distance that is not a whole number
 * of frames, and dividing each one on its own discards the remainder
 * every time. At a read per write_avail that is a count running slow
 * by up to a frame per read, which the sink estimate reads as drift. */
static void wdmks_rt_advance(wdmks_t *w, ULONG v)
{
   bool lost = false;

   if (w->rt_origin)
   {
      /* Nothing before this sample counts: the hardware started, or
       * started again from the top of the loop, and whatever the loop
       * held was for the cursor as it was. A start is not a gap in
       * the audio, so it is not counted as one below. */
      w->rt_have_last = false;
      w->rt_fed       = false;
   }

   /* How long since the last read, against how long the ring takes to
    * go round. At that point, the step between two cursor readings is
    * ambiguous - the hardware may have gone round once or five times
    * and a position modulo the ring cannot say which.
    *
    * The laps that went by unobserved are lost either way; nothing
    * reconstructs them from a cursor. What this prevents is worse
    * than the loss: a delta that looks like a normal step, is not
    * one, and lands in a ten-second least-squares window as though it
    * were measured. One stall would otherwise move the fitted rate by
    * as much as the stall was long. */
   {
      retro_perf_tick_t now = CPU_FEATURES_MARK();
      if (!w->rt_ring_marks && w->frame_bytes && w->rate)
         w->rt_ring_marks   = wdmks_rt_lap_marks(w->rt_size, w->frame_bytes, w->rate);

      if (     w->rt_have_last && w->rt_ring_marks
            && now - w->rt_last_mark >= w->rt_ring_marks)
      {
         w->rt_have_last = false;
         /* A missed lap breaks only the register-derived frame count. */
         if (!w->rt_presentation)
         {
            w->clk_have_anchor = false;
            w->clk_ppm         = AUDIO_CLOCK_PPM_NONE;
         }
         lost = true;
      }
      w->rt_last_mark = now;
   }

   if (!w->rt_have_last)
   {
      w->rt_last_pos  = v;
      w->rt_have_last = true;
   }
   else if (v == w->rt_last_pos)
      return;
   else if (v > w->rt_last_pos)
      w->rt_played_bytes += (uint64_t)(v - w->rt_last_pos);
   else
      w->rt_played_bytes += (uint64_t)(v + w->rt_size - w->rt_last_pos);

   /* What was just played is cleared behind the cursor, before any
    * write this sample leads to lands on top of it. */
   wdmks_rt_scrub(w, w->rt_last_pos, v);

   w->rt_last_pos = v;
   w->rt_played   = w->rt_played_bytes / w->frame_bytes;

   /* Round more than once unobserved is an overrun whatever the loop
    * held, since it held less than one lap; the count says the rest. */
   if (w->rt_origin || lost || w->rt_written_bytes < w->rt_played_bytes)
   {
      if (w->rt_fed)
         retro_atomic_fetch_add_size(&w->rt_underruns, 1);
      wdmks_rt_resync(w, v, lost);
      w->rt_origin = false;
   }
}

static bool wdmks_rt_play_offset(wdmks_t *w, ULONG *offset)
{
   ULONG v;
   if (w->rt_pos)
      v = wdmks_rt_register_read(w);
   else
   {
      uint64_t bytes;
      if (!wdmks_position_bytes(w->stream.handle, &bytes, &w->dead))
         return false;
      v = wdmks_rt_byte_offset(bytes, w->rt_size);
   }
   wdmks_rt_advance(w, v);
   *offset = v;
   return true;
}

/* Free space, from the count rather than from the two positions: the
 * loop less what has been placed in it and not yet played, with one
 * frame kept back so the write cursor never comes round onto the
 * hardware's. The positions alone could not say which of full and
 * empty a loop with the two cursors together was - which is how the
 * loop started life full in the model's eyes, so the first audio was
 * only ever placed behind the hardware as it moved off, one loop late.
 * As read here it is what the last sample of the register left; the
 * sample itself is taken by wdmks_rt_free(). */
static size_t wdmks_rt_room(const wdmks_t *w)
{
   uint64_t queued = w->rt_written_bytes - w->rt_played_bytes;
   /* Held ahead of the hardware: the margin its FIFO needs and the
    * latency setting's worth of audio beyond it, never the loop - the
    * loop is larger than that on purpose. */
   size_t   limit  = w->rt_queue_limit;
   if (queued >= limit)
      return 0;
   limit -= (size_t)queued;
   return limit - limit % w->frame_bytes;
}

static size_t wdmks_rt_free(wdmks_t *w)
{
   ULONG play = 0;

   if (!w->rt_buf || !wdmks_rt_play_offset(w, &play))
      return 0;
   return wdmks_rt_room(w);
}

static void wdmks_store_pcm(wdmks_t *w, unsigned char *dst,
      const unsigned char *src, size_t bytes)
{
   if (w->convert_to_s32)
      convert_float_to_s32((int32_t*)dst, (const float*)src,
            bytes / sizeof(float), w->stream.fmt.bits);
   else
      memcpy(dst, src, bytes);
}

/* Each write fits within one lap of the mapped buffer. */
static void wdmks_rt_commit_write(wdmks_t *w, size_t bytes)
{
   size_t tail = w->rt_size - w->rt_write;
   w->rt_write = bytes < tail ? w->rt_write + bytes : bytes - tail;
   w->rt_written_bytes += bytes;
   w->rt_fed = true;
}

static ssize_t wdmks_rt_write(wdmks_t *w, const unsigned char *src,
      size_t size)
{
   size -= size % w->frame_bytes;
#ifdef HAVE_THREADS
   /* The refill thread owns the register, the accounting and the
    * mapped loop; this side owns the ring. The park is on ring room
    * - the frontend's own buffer - never on the pin, whose waits are
    * the thread's. */
   if (w->rt_thread)
   {
      size_t   done = 0;
      unsigned laps = WDMKS_WAIT_LAPS;
      while (done < size)
      {
         size_t room = wdmks_rt_ring_room(w);
         size_t take = size - done;
         if (!room)
         {
            int key;
            if (w->nonblock)
               break;
            if (!laps-- || !retro_atomic_load_acquire_int(&w->rt_run))
               break;
            key = retro_eventcount_prepare_wait(&w->rt_park);
            if (   wdmks_rt_ring_room(w)
                || !retro_atomic_load_acquire_int(&w->rt_run))
            {
               retro_eventcount_cancel_wait(&w->rt_park);
               continue;
            }
            /* Room arrives at the fragment cadence, not the write size. */
            retro_eventcount_commit_wait_timeout(&w->rt_park, key,
                  (int64_t)wdmks_watchdog_ms(w, w->rt_ahead) * 1000);
            continue;
         }
         if (take > room)
         {
            take = room - room % w->frame_bytes;
            if (!take)
               break;
         }
         if (w->convert_to_s32)
         {
            /* Room for the whole frame-aligned take is available. A
             * physical wrap can split a frame, but never a 32-bit sample.
             * The refill thread consumes only complete frames. */
            while (take)
            {
               void *dst;
               size_t n = take;
               /* The logical room check covers take. Only a physical
                * wrap can require a shorter contiguous reservation. */
               if (!retro_spsc_write_reserve(&w->rt_ring, &dst, take))
                  n = retro_spsc_write_begin(&w->rt_ring, &dst);
               wdmks_store_pcm(w, (unsigned char*)dst, src + done, n);
               retro_spsc_write_end(&w->rt_ring, n);
               done += n;
               take -= n;
            }
         }
         else
         {
            retro_spsc_write(&w->rt_ring, src + done, take);
            done += take;
         }
      }
      return (ssize_t)done;
   }
#endif
   {
   size_t done = 0;
   /* Asked for once and then spent, rather than asked again on every
    * lap. The device only ever frees more room as it plays, so room
    * read a moment ago is a lower bound and writing against it is
    * safe; it is re-read when it runs out, which is when the answer
    * would have changed. On a pin with no position register that read
    * is an ioctl, and a frontend write of a video frame's worth takes
    * several laps of this loop. */
   size_t room = 0;
   /* The waits are bounded and so is the number of them: a device that
    * has stopped playing frees no room however long this waits on it,
    * and an audio thread held here for good is a frozen frontend. What
    * was taken is returned instead, which is a short write. */
   unsigned laps = WDMKS_WAIT_LAPS;

   while (done < size)
   {
      size_t chunk;
      size_t first;

      if (!room && !(room = wdmks_rt_free(w)))
      {
         if (w->nonblock)
            break;
         if (!laps--)
            break;
         /* The notification event, which is what keeps this fed
          * when the process is not in the foreground */
         wdmks_rt_wait_room(w);
         continue;
      }

      chunk = size - done;
      if (chunk > room)
         chunk = room;

      first = w->rt_size - w->rt_write;
      if (first > chunk)
         first = chunk;
      wdmks_store_pcm(w, w->rt_buf + w->rt_write, src + done, first);
      if (chunk > first)
         wdmks_store_pcm(w, w->rt_buf, src + done + first, chunk - first);

      /* Where the driver said one is needed, the write has to be
       * visible to the hardware before the cursor moves past it. */
      if (w->rt_barrier)
         MemoryBarrier();

      wdmks_rt_commit_write(w, chunk);
      done                += chunk;
      room                -= chunk;
   }
   return (ssize_t)done;
   }
}

/* The loop's geometry from the latency setting, in one place so the
 * harness runs the numbers the driver runs.  ahead is what is held
 * ahead of the hardware - the setting, floored at 64 frames; loop is
 * what is asked of the driver - two fragments of that.  The ring the
 * frontend writes is two fragments too (wdmks_rt_ring_bytes): the
 * refill moves it once per notification, and a ring of one fragment
 * feeds exactly what a fragment plays, so a late pass leaves a deficit
 * nothing repays. */
static bool wdmks_rt_geometry(unsigned latency, unsigned rate,
      unsigned frame_bytes, size_t *ahead, size_t *loop)
{
   uint64_t frames = (uint64_t)latency * rate / 1000;
   if (frames < 64)
      frames = 64;
   /* The pin accepts a 32-bit byte count for the two fragments. */
   if (!frame_bytes || frames > UINT32_MAX / 2 / frame_bytes)
      return false;
   *ahead = (size_t)frames * frame_bytes;
   *loop  = *ahead * 2;
   return true;
}

#ifdef HAVE_THREADS
/* Copy one contiguous queue span and return the next device offset. */
static size_t wdmks_rt_copy_span(wdmks_t *w, size_t offset,
      const unsigned char *src, size_t bytes)
{
   size_t tail = w->rt_size - offset;
   if (bytes < tail)
   {
      memcpy(w->rt_buf + offset, src, bytes);
      return offset + bytes;
   }
   memcpy(w->rt_buf + offset, src, tail);
   if (bytes > tail)
      memcpy(w->rt_buf, src + tail, bytes - tail);
   return bytes - tail;
}

/* One pass of the refill thread: sample the position (the accounting
 * and the clock fit live here now, sampled every period, so the wrap
 * window is never outrun), move what the ring has into the loop, and
 * wake a parked writer. Returns how many bytes moved. */
static size_t wdmks_rt_pump_once(wdmks_t *w)
{
   size_t room;
   size_t have, first;
   const void *src, *wrapped;
   bool sampled_loop = false;

   /* The absolute position where the miniport gives one - it cannot
    * wrap - and the register's accumulation otherwise. Both feed the
    * fit; the published count is what frames_consumed answers with. */
   {
      uint64_t abs_frames = 0, abs_qpc = 0;
      ULONG    now        = 0;
      if (wdmks_rt_presentation(w, &abs_frames, &abs_qpc))
      {
         wdmks_clock_sample_qpc(w, abs_frames, abs_qpc);
         retro_atomic_store_release_64(&w->rt_frames_pub,
               (int64_t)abs_frames);
      }
      else if (!w->rt_presentation && wdmks_rt_play_offset(w, &now))
      {
         sampled_loop = true;
         wdmks_clock_sample(w, w->rt_played);
         retro_atomic_store_release_64(&w->rt_frames_pub,
               (int64_t)w->rt_played);
      }
   }
   retro_atomic_store_release_int(&w->clk_ppm_pub, w->clk_ppm);

   /* The cyclic clock read also supplies room. On failure, leave the
    * queued audio for the next refill notification. */
   if (!w->rt_presentation && !sampled_loop)
      return 0;
   room = sampled_loop ? wdmks_rt_room(w) : wdmks_rt_free(w);
   if (!room)
      return 0;
   have = retro_spsc_read_begin_pair(&w->rt_ring, &src, &first, &wrapped, room);
   if (have < room)
      have -= have % w->frame_bytes;

   if (!have)
   {
      retro_spsc_read_end(&w->rt_ring, 0);
      return 0;
   }
   {
      size_t want;
      size_t next = wdmks_rt_copy_span(w, w->rt_write, (const uint8_t*)src, first < have ? first : have);
      if (have > first)
         wdmks_rt_copy_span(w, next, (const uint8_t*)wrapped, have - first);
      if (w->rt_barrier)
         MemoryBarrier();
      wdmks_rt_commit_write(w, have);
      retro_spsc_read_end(&w->rt_ring, have);

      /* Against a parked wait_writable(): its store of what it needs
       * and its look at the ring, here the ring moved and then the
       * look at what it needs - each pair ordered, so one of the two
       * sees the other. */
      retro_atomic_thread_fence_seq_cst();
      want = retro_atomic_load_acquire_size(&w->rt_want);
      if (!want || retro_spsc_write_avail(&w->rt_ring) >= want)
         retro_eventcount_notify(&w->rt_park);
   }
   return have;
}

/* The Pro Audio scheduling class, from avrt.dll by name: the DLL is
 * Vista and newer, and the driver runs on older systems than that.
 * NULL where it is not asked for, not present, or refused. */
typedef HANDLE (WINAPI *wdmks_av_set_t)(LPCWSTR, LPDWORD);
typedef BOOL   (WINAPI *wdmks_av_revert_t)(HANDLE);

static HANDLE wdmks_mmcss_begin(HMODULE *avrt, bool enable)
{
   wdmks_av_set_t set;
   HANDLE         task = NULL;
   DWORD          idx  = 0;

   *avrt = NULL;
   if (!enable)
      return NULL;
   if (!(*avrt = LoadLibraryA("avrt.dll")))
      return NULL;
   if ((set = (wdmks_av_set_t)GetProcAddress(*avrt,
               "AvSetMmThreadCharacteristicsW")))
      task = set(L"Pro Audio", &idx);
   if (!task || task == INVALID_HANDLE_VALUE)
   {
      FreeLibrary(*avrt);
      *avrt = NULL;
      return NULL;
   }
   return task;
}

static void wdmks_mmcss_end(HMODULE avrt, HANDLE task)
{
   if (avrt)
   {
      wdmks_av_revert_t revert = (wdmks_av_revert_t)GetProcAddress(
            avrt, "AvRevertMmThreadCharacteristics");
      if (revert && task)
         revert(task);
      FreeLibrary(avrt);
   }
}

static size_t wdmks_rt_ring_bytes(size_t ahead)
{
   return ahead * 2;
}

/* The thread the register was waiting for: it samples and refills at
 * the device's pace however long the frontend is descheduled. Its one
 * wait is the device's - the notification event under the
 * stream-scaled watchdog. Never the eventcount: that parks the
 * frontend on ring room, not this side on the pin. */
static void wdmks_rt_refill_thread(void *data)
{
   wdmks_t     *w          = (wdmks_t*)data;
   retro_time_t loop_usec  = 0;
   retro_perf_tick_t last  = 0;
   retro_perf_tick_t loop  = 0;
   HMODULE      avrt       = NULL;
   HANDLE       mmtask     = NULL;
   DWORD        watchdog_ms = wdmks_watchdog_ms(w, w->rt_size);

   /* A pass a loop late is a lap the position cannot be followed
    * across, and at a loop of a few milliseconds that is one ordinary
    * scheduling delay next to a busy core.  So this thread is raised
    * where the setting asks for the audio thread to be, as the WASAPI
    * pump is under the same settings: it is the one thread here with
    * a deadline the hardware sets.  The Pro Audio class where that
    * setting is on too - time-critical is 15 in the normal class, and
    * a display driver's workers sit above it; the class runs in the
    * twenties - and time-critical otherwise, or where the class is
    * refused. */
   w->rt_sched = "normal priority";
   retro_atomic_store_release_int(&w->rt_grant, AUDIO_THREAD_GRANT_NORMAL);
   if (w->thread_priority)
   {
      HANDLE task = wdmks_mmcss_begin(&avrt, w->mmcss);
      int grant   = AUDIO_THREAD_GRANT_REFUSED;
      if (task)
      {
         w->rt_sched = "Pro Audio";
         grant       = AUDIO_THREAD_GRANT_MMCSS;
      }
      else if (SetThreadPriority(GetCurrentThread(),
               THREAD_PRIORITY_TIME_CRITICAL))
      {
         w->rt_sched = "time-critical";
         grant       = AUDIO_THREAD_GRANT_RAISED;
      }
      retro_atomic_store_release_int(&w->rt_grant, grant);
      mmtask = task;
   }

   /* The loop's span, which a gap between two passes is held
    * against */
   if (w->frame_bytes && w->rate)
      loop_usec = (retro_time_t)(w->rt_size / w->frame_bytes)
            * 1000000 / w->rate;

   while (retro_atomic_load_acquire_int(&w->rt_run))
   {
      retro_perf_tick_t now;
      wdmks_rt_event_wait(w->stream.handle, w->rt_event, watchdog_ms,
            &w->dead);
      if (!retro_atomic_load_acquire_int(&w->rt_run))
         break;
      /* The gap since the last pass, which is what the position's
       * wrap window is measured against. */
      now = CPU_FEATURES_MARK();
      if (!loop && loop_usec)
         loop = CPU_FEATURES_USEC_TO_MARK(loop_usec);
      if (last)
      {
         retro_perf_tick_t gap = now - last;
         if (gap > w->rt_gap_max)
            w->rt_gap_max = gap;
         if (loop && gap >= loop)
            w->rt_gaps_over++;
      }
      last = now;
      w->rt_passes++;
      wdmks_rt_pump_once(w);
   }
   wdmks_mmcss_end(avrt, mmtask);
   retro_atomic_store_release_int(&w->rt_grant, AUDIO_THREAD_GRANT_NONE);
}

/* Producer-side ring room, capped to the size that was asked for
 * (retro_spsc rounds capacity up to a power of two). */
static size_t wdmks_rt_ring_room_for(wdmks_t *w, size_t limit)
{
   size_t excess = w->rt_ring.capacity - limit;
   size_t room   = retro_spsc_write_avail(&w->rt_ring);
   return room > excess ? room - excess : 0;
}

static size_t wdmks_rt_ring_room(wdmks_t *w)
{
   return wdmks_rt_ring_room_for(w, w->rt_ring_size
         + retro_atomic_load_acquire_size(&w->rt_pass_room));
}
#endif

/* How long to wait for something that should take one period, in
 * milliseconds: twice its duration, with ends on it.
 *
 * Every wait in this driver is a watchdog rather than a schedule -
 * the event or the packet normally arrives first - so what it wants
 * is a bound that scales with the stream instead of a number. Twice
 * is enough to be certain something is wrong without being so tight
 * that ordinary scheduling trips it. The floor keeps a very small
 * buffer from producing a watchdog that fires on a busy machine; the
 * ceiling keeps a very large one from producing a watchdog that never
 * fires at all.
 *
 * bytes is the thing being waited for: one packet on the packet path,
 * the whole ring on the WaveRT one. */
static DWORD wdmks_watchdog_ms(const wdmks_t *w, size_t bytes)
{
   uint64_t ms;

   if (!w->frame_bytes || !w->rate || !bytes)
      return 100;

   ms = (uint64_t)(bytes / w->frame_bytes) * 2 * 1000 / w->rate;
   if (ms < 4)
      ms = 4;
   else if (ms > 100)
      ms = 100;
   return (DWORD)ms;
}

/* Has this packet come back? A packet the device still holds is not
 * free to refill. GetOverlappedResult without waiting is the question
 * being asked; the event is what a blocking write waits on. */
static bool wdmks_packet_done(wdmks_t *w, wdmks_packet_t *p)
{
   DWORD moved = 0;

   if (!p->pending)
      return true;
   if (GetOverlappedResult(w->stream.handle, &p->overlapped, &moved, FALSE))
   {
      p->pending = false;
      return true;
   }
   if (GetLastError() != ERROR_IO_INCOMPLETE)
   {
      /* An error is not a completion. The packet stays pending,
       * because the kernel may still own its buffer and its
       * OVERLAPPED - and if it does, clearing the flag here is what
       * lets the write path refill the buffer and reuse the
       * OVERLAPPED underneath it, and lets teardown free both while
       * the device is still reading out of them. The corruption that
       * follows lands wherever the heap put something else, which is
       * why it showed up in an unrelated thread.
       *
       * The stream is marked dead instead: writes stop, and teardown
       * cancels and waits for every packet that was ever submitted,
       * this one included. */
      retro_atomic_store_release_int(&w->dead, 1);
   }
   return false;
}

/* A completed packet may carry metadata from the previous request. */
static void wdmks_prepare_packet(wdmks_packet_t *p, size_t capacity, size_t used)
{
   memset(&p->header, 0, sizeof(p->header));
   p->header.Size        = sizeof(p->header);
   p->header.Data        = p->data;
   p->header.FrameExtent = (ULONG)capacity;
   p->header.DataUsed    = (ULONG)used;
}

static bool wdmks_packet_submit(wdmks_t *w, wdmks_packet_t *p, size_t bytes)
{
   DWORD written = 0;
   DWORD error;

   wdmks_prepare_packet(p, w->packet_bytes, bytes);

   /* The I/O manager clears the event as it takes the request and sets
    * it when the packet comes back, inline or not. */
   if (DeviceIoControl(w->stream.handle, RA_IOCTL_KS_WRITE_STREAM,
            NULL, 0, &p->header, sizeof(p->header), &written,
            &p->overlapped))
   {
      /* Completed inline, which a device is allowed to do. */
      p->pending = false;
      return true;
   }
   error = GetLastError();
   if (error == ERROR_IO_PENDING)
   {
      p->pending = true;
      return true;
   }
   if (wdmks_error_gone(error))
      retro_atomic_store_release_int(&w->dead, 1);
   return false;
}

/* Only consecutive free packets starting at next can take a write. */
static size_t wdmks_free_bytes(wdmks_t *w, wdmks_packet_t **blocked)
{
   unsigned i;
   for (i = 0; i < WDMKS_PACKETS; i++)
   {
      wdmks_packet_t *p = &w->packets[(w->next + i) % WDMKS_PACKETS];
      if (!wdmks_packet_done(w, p))
      {
         if (retro_atomic_load_acquire_int(&w->dead))
            return 0;
         if (blocked)
            *blocked = p;
         break;
      }
   }
   return i * w->packet_bytes;
}

/* Wait only for the next packet, then verify completion before reuse. */
static bool wdmks_packet_writable(wdmks_t *w, wdmks_packet_t *p)
{
   if (wdmks_packet_done(w, p))
      return true;
   if (w->nonblock || retro_atomic_load_acquire_int(&w->dead))
      return false;
   if (WaitForSingleObject(p->overlapped.hEvent,
            wdmks_watchdog_ms(w, w->packet_bytes)) != WAIT_OBJECT_0)
      return false;
   return wdmks_packet_done(w, p);
}

static ssize_t wdmks_write_packets(wdmks_t *w, const unsigned char *src,
      size_t size, size_t data_bytes);

/* Encoding advances the frame history. Once its burst is lost, the
 * caller cannot retry that PCM on this encoder. */
static ssize_t wdmks_ac3_write_error(wdmks_t *w, size_t accepted_frames)
{
   retro_atomic_store_release_int(&w->dead, 1);
   return accepted_frames ? (ssize_t)(accepted_frames * w->ac3_frame_size) : -1;
}

static ssize_t wdmks_write(void *data, const void *buf, size_t size)
{
   wdmks_t       *w    = (wdmks_t*)data;
   const unsigned char *src = (const unsigned char*)buf;

   if (!w || w->stream.handle == INVALID_HANDLE_VALUE)
      return -1;
   if (retro_atomic_load_acquire_int(&w->dead))
      return -1;

   if (w->stream.looped)
      return wdmks_rt_write(w, src, size);

   /* The bit-stream path. What arrives is float frames in the encoded
    * layout, not the carrier's samples, so nothing here is written
    * through until a whole A/52 frame's worth has been gathered. */
   if (w->ac3)
   {
      /* After encoding, the gather buffer is free until the next input.
       * Even mono holds 1536 floats, enough for a 6144-byte burst. */
      uint8_t *burst = (uint8_t*)w->ac3_in;
      /* Every input frame advances by a whole number of floats. */
      const bool aligned = (uintptr_t)src % sizeof(float) == 0;
      const bool fits = w->packet_bytes >= IEC61937_AC3_BURST_BYTES;
      size_t frames = size / w->ac3_frame_size;
      size_t at     = 0;
      bool submitted_payload = false;

      /* Keep the encoded frame until the first packet can take its payload. */
      if (w->ac3_pending_frame_bytes)
      {
         wdmks_packet_t *p = &w->packets[w->next];
         const uint8_t *frame = burst + 1536 * w->ac3_frame_size;
         size_t b;
         if (!wdmks_packet_writable(w, p))
            return retro_atomic_load_acquire_int(&w->dead) ? -1 : 0;
         b = iec61937_burst(IEC61937_AC3, frame, w->ac3_pending_frame_bytes, true,
               fits ? IEC61937_AC3_BURST_BYTES : w->packet_bytes, p->data, w->packet_bytes);
         if (!b)
            return wdmks_ac3_write_error(w, 0);
         if (!wdmks_packet_submit(w, p, b))
            return -1;
         w->next = (w->next + 1) % WDMKS_PACKETS;
         w->ac3_pending_frame_bytes = 0;
         if (!fits)
         {
            /* Only padding remains. Resume it through the short-write path. */
            submitted_payload = true;
            w->ac3_packed_bytes = 0;
            w->ac3_burst_at = b;
            w->ac3_burst_len = IEC61937_AC3_BURST_BYTES;
         }
      }

      /* A burst the pin took only part of last time goes first, and
       * nothing new is encoded until it is out: a receiver handed the
       * front of one burst and then the front of the next has lost
       * the stream, so a short write here is a short write upward
       * rather than a hole in the bit stream. */
      if (w->ac3_burst_at < w->ac3_burst_len)
      {
         ssize_t sent = wdmks_write_packets(w,
               burst + w->ac3_burst_at,
               w->ac3_burst_len - w->ac3_burst_at,
               w->ac3_packed_bytes > w->ac3_burst_at
                  ? w->ac3_packed_bytes - w->ac3_burst_at : 0);
         if (sent < 0)
            return submitted_payload && !retro_atomic_load_acquire_int(&w->dead) ? 0 : -1;
         w->ac3_burst_at += (size_t)sent;
         if (w->ac3_burst_at < w->ac3_burst_len)
            return retro_atomic_load_acquire_int(&w->dead) ? -1 : 0;
         w->ac3_burst_at  = 0;
         w->ac3_burst_len = 0;
      }

      while (at < frames)
      {
         const float *pcm = w->ac3_in;
         size_t needed = 1536 - w->ac3_in_frames;
         size_t take = needed;
         if (take > frames - at)
            take = frames - at;

         /* A complete block is borrowed only for this synchronous encode. */
         if (take == 1536 && aligned)
            pcm = (const float*)(src + at * w->ac3_frame_size);
         else
            memcpy((uint8_t*)w->ac3_in
                     + (size_t)w->ac3_in_frames * w->ac3_frame_size,
                  src + at * w->ac3_frame_size, take * w->ac3_frame_size);
         at += take;
         if (take < needed)
         {
            w->ac3_in_frames += (unsigned)take;
            break;
         }

         {
            uint8_t *frame = burst + 1536 * w->ac3_frame_size;
            size_t  n = rac3_encode_frame(w->ac3, pcm,
                  frame, w->ac3_encoded_capacity);
            wdmks_packet_t *p = &w->packets[w->next];
            size_t packed = 8 + n + (n & 1);
            bool payload_fits = packed <= w->packet_bytes;
            bool direct = n && payload_fits && wdmks_packet_writable(w, p);
            size_t b;
            ssize_t written;

            w->ac3_in_frames = 0;
            if (!n || (payload_fits && !direct && retro_atomic_load_acquire_int(&w->dead)))
               return wdmks_ac3_write_error(w, at - take);
            if (payload_fits && !direct)
            {
               w->ac3_pending_frame_bytes = n;
               return (ssize_t)(at * w->ac3_frame_size);
            }
            if (fits)
            {
               b = iec61937_wrap_ac3(frame, n, 0, p->data, IEC61937_AC3_BURST_BYTES);
               if (!b || !wdmks_packet_submit(w, p, b))
                  return wdmks_ac3_write_error(w, at - take);
               w->next = (w->next + 1) % WDMKS_PACKETS;
               continue;
            }

            /* Only the four preamble words and the word-aligned frame
             * need storage. The remaining packets carry zeros. */
            b = IEC61937_AC3_BURST_BYTES;
            w->ac3_packed_bytes = packed;
            if (direct)
            {
               size_t first = w->packet_bytes;
               if (!iec61937_burst(IEC61937_AC3, frame, n, true,
                        first, p->data, first)
                     || !wdmks_packet_submit(w, p, first))
                  return wdmks_ac3_write_error(w, at - take);
               w->next = (w->next + 1) % WDMKS_PACKETS;
               written = wdmks_write_packets(w, burst, b - first, 0);
               /* The first packet was accepted even if the next failed. */
               written = (ssize_t)first + (written > 0 ? written : 0);
            }
            else
            {
               if (!iec61937_burst(IEC61937_AC3, frame, n, true,
                        w->ac3_packed_bytes, burst, b))
                  return wdmks_ac3_write_error(w, at - take);
               written = wdmks_write_packets(w, burst, b, packed);
               if (written < 0)
                  return wdmks_ac3_write_error(w, at - take);
            }
            if ((size_t)written < b)
            {
               /* The rest is held for the next call, and the input
                * that made this burst counts as taken - it is in the
                * burst. */
               w->ac3_burst_len = b;
               w->ac3_burst_at  = (size_t)written;
               return (ssize_t)(at * w->ac3_frame_size);
            }
         }
      }
      return (ssize_t)(at * w->ac3_frame_size);
   }

   /* Drop any incomplete PCM frame. IEC 61937 bursts and their packet
    * offsets are already aligned to the carrier frame size. */
   size -= size % w->frame_bytes;
   return wdmks_write_packets(w, src, size, size);
}

/* The packet path proper, split out so the bit-stream path above can
 * hand it a burst: what goes to the device is the carrier's samples
 * either way. */
static ssize_t wdmks_write_packets(wdmks_t *w, const unsigned char *src,
      size_t size, size_t data_bytes)
{
   size_t done = 0;

   if (retro_atomic_load_acquire_int(&w->dead))
      return -1;
   while (done < size)
   {
      wdmks_packet_t *p     = &w->packets[w->next];
      size_t          chunk;

      chunk = size - done;
      if (chunk > w->packet_bytes)
         chunk = w->packet_bytes;

      if (!wdmks_packet_writable(w, p))
      {
         if (!done && retro_atomic_load_acquire_int(&w->dead))
            return -1;
         break;
      }

      if (done + chunk <= data_bytes)
         wdmks_store_pcm(w, p->data, src + done, chunk);
      else
      {
         size_t copy = data_bytes > done ? data_bytes - done : 0;
         if (copy)
            memcpy(p->data, src + done, copy);
         memset(p->data + copy, 0, chunk - copy);
      }
      if (!wdmks_packet_submit(w, p, chunk))
         return done ? (ssize_t)done : -1;

      done   += chunk;
      w->next = (w->next + 1) % WDMKS_PACKETS;
   }

   return (ssize_t)done;
}

/* ---- the device clock -------------------------------------------- */

/* KSPROPERTY_AUDIO_POSITION gives PlayOffset: what the device has
 * played, in bytes, counted by the hardware. That is the half worth
 * having - it is the device's own progress and not a tally of what
 * this driver submitted, so pairing it with a clock says what the
 * hardware is really doing rather than restating our own accounting.
 *
 * The other half is QueryPerformanceCounter, read next to it. That is
 * this process's clock rather than a timestamp the device handed
 * over, which is weaker than WASAPI, where the position and its QPC
 * instant come back from one call, and weaker than ALSA's kernel
 * htstamp. What sits between the two reads here is a single ioctl -
 * tens of microseconds - against a fit that tolerated two
 * milliseconds of jitter in the harness, so it is noise and not bias.
 *
 * The fit is least squares over every sample rather than two points:
 * noise on a single anchor divides by the window and reads as drift,
 * fifty parts per million for half a millisecond at a ten-second
 * window. Sums are kept in seconds and frames relative to the anchor,
 * because a fit on raw counter values loses its answer to
 * cancellation. Nothing acts on this; it is logged and offered to the
 * overlay so it can be compared against the sink estimate that does
 * drive rate control. */
/* frames is what the caller has just read, so this does not read it
 * again. On a pin with no position register that read is an ioctl,
 * and doing it twice a frame for two consumers of the same number is
 * the plainest waste on this path. */
/* The fit proper. ticks is a performance-counter value: the device's
 * own where it timestamps its position, this thread's otherwise. The
 * first is better by exactly the gap between the two reads. */
static void wdmks_clock_sample_qpc(wdmks_t *w, uint64_t frames,
      uint64_t ticks)
{
   double x, y, d;

   if (!w->clk_freq || !w->rate || !ticks)
      return;

   if (!frames)
   {
      /* A reset can leave the pin at zero until playback advances. */
      w->clk_have_anchor = false;
      w->clk_ppm         = AUDIO_CLOCK_PPM_NONE;
      return;
   }

   if (w->clk_have_anchor && ticks == w->clk_last_ticks && frames == w->clk_last_frames)
      return;

   if (!w->clk_have_anchor || ticks <= w->clk_last_ticks
         || frames < w->clk_last_frames)
   {
      w->clk_anchor_frames = w->clk_last_frames = frames;
      w->clk_anchor_ticks  = w->clk_last_ticks  = ticks;
      w->clk_have_anchor   = true;
      w->clk_ppm           = AUDIO_CLOCK_PPM_NONE;
      w->clk_sx = w->clk_sy = w->clk_sxx = w->clk_sxy = w->clk_n = 0.0;
      return;
   }

   w->clk_last_frames = frames;
   w->clk_last_ticks  = ticks;
   x = (double)(ticks - w->clk_anchor_ticks)
      / (double)w->clk_freq;
   y = (double)(frames - w->clk_anchor_frames);

   w->clk_sx  += x;
   w->clk_sy  += y;
   w->clk_sxx += x * x;
   w->clk_sxy += x * y;
   w->clk_n   += 1.0;

   d = w->clk_n * w->clk_sxx - w->clk_sx * w->clk_sx;
   if (x >= 1.0 && d > 0.0)
   {
      double slope = (w->clk_n * w->clk_sxy - w->clk_sx * w->clk_sy) / d;
      double ppm   = (slope / (double)w->rate - 1.0) * 1000000.0;
      if (ppm > -100000.0 && ppm < 100000.0)
      {
         w->clk_ppm = (int)ppm;
      }
   }
}

/* Takes this thread's performance counter, for the sources that do
 * not carry one of their own. */
static void wdmks_clock_sample(wdmks_t *w, uint64_t frames)
{
   LARGE_INTEGER now;
   if (!QueryPerformanceCounter(&now))
      return;
   wdmks_clock_sample_qpc(w, frames, (uint64_t)now.QuadPart);
}


/* What the device has played. The hardware's own count, sampled with
 * the clock so the two are taken together. */
static size_t wdmks_frames_consumed(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   uint64_t bytes;

   if (!w || w->stream.handle == INVALID_HANDLE_VALUE)
      return 0;

   /* The register first on a looped pin, not the property.
    *
    * A WaveRT driver exposes its position through the register it
    * mapped; the older position property it may answer, may refuse,
    * or may answer with nothing in it - and the last of those is the
    * one that bites, because asking the property first and falling
    * back only when it FAILS means a property that succeeds with a
    * standing zero is believed for ever. That is the sink estimate
    * reading a million ppm out while the register sitting next to it
    * was right the whole time. */
   /* Everything on a looped pin goes through the play offset, whether
    * that comes from a register or from the position property, and
    * what it returns is the accumulated count rather than the offset.
    *
    * Because on a WaveRT pin the property's PlayOffset is a position
    * WITHIN the loop and wraps with it - it is not the count since
    * the stream started that the same property gives on a packet pin.
    * Reading it as though it were is the whole of why this estimate
    * has been dead on an HDMI output: the number goes round every
    * 8 ms, and a count that goes backwards is no count at all. This
    * device has no position register, so that path was never taken
    * and the accumulation never happened. */
   if (w->stream.looped)
   {
      ULONG    now = 0;
      uint64_t abs_frames = 0, abs_qpc = 0;

#ifdef HAVE_THREADS
      /* The refill thread samples every period and owns the fit;
       * this side takes the published count and touches nothing. */
      if (w->rt_thread)
         return (size_t)retro_atomic_load_acquire_64(&w->rt_frames_pub);
#endif

      /* The absolute position where the miniport gives one: it does
       * not wrap, so nothing is lost to a process that missed several
       * laps, and its timestamp was taken by the device rather than
       * by this thread afterwards. */
      if (w->rt_presentation)
      {
         if (wdmks_rt_presentation(w, &abs_frames, &abs_qpc))
         {
            wdmks_clock_sample_qpc(w, abs_frames, abs_qpc);
            w->device_played = (size_t)abs_frames;
         }
         return w->device_played;
      }
      if (!wdmks_rt_play_offset(w, &now))
         return (size_t)w->rt_played;
      wdmks_clock_sample(w, w->rt_played);
      return (size_t)w->rt_played;
   }
   if (w->frame_bytes && !retro_atomic_load_acquire_int(&w->dead)
         && wdmks_position_bytes(w->stream.handle, &bytes, &w->dead))
   {
      uint64_t frames = bytes / w->frame_bytes;
      wdmks_clock_sample(w, frames);
      w->device_played = (size_t)frames;
   }
   return w->device_played;
}

/* Gaps in the audio on the loop. The packet path has nothing to say:
 * a packet the device found nothing behind is the port driver's to
 * fill, and it does not report doing so. */
static size_t wdmks_underruns(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w || !w->stream.looped)
      return 0;
   return retro_atomic_load_acquire_size(&w->rt_underruns);
}

static enum audio_thread_grant wdmks_thread_grant(void *data)
{
#ifdef HAVE_THREADS
   wdmks_t *w = (wdmks_t*)data;
   if (w)
      return (enum audio_thread_grant)retro_atomic_load_acquire_int(
            &w->rt_grant);
#endif
   return AUDIO_THREAD_GRANT_NONE;
}

static bool wdmks_device_clock_ppm(void *data, double *ppm)
{
   wdmks_t *w = (wdmks_t*)data;
   int v;
   if (!w || retro_atomic_load_acquire_int(&w->dead))
      return false;
#ifdef HAVE_THREADS
   if (w->rt_thread)
      v = retro_atomic_load_acquire_int(&w->clk_ppm_pub);
   else
#endif
      v = w->clk_ppm;
   if (v == AUDIO_CLOCK_PPM_NONE)
      return false;
   *ppm = (double)v;
   return true;
}

static uint32_t wdmks_layout(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w)
      return 0;
   return w->layout;
}

/* Room and size are answered in the units the caller writes in.  On
 * the bit-stream path those are the encoder's float frames and not the
 * carrier's samples: 1536 input frames become one burst, so an input
 * frame is worth one carrier frame and the two differ by the width of
 * a float frame. Answering in carrier bytes understates the queue by
 * that factor - six times over on 5.1 - and the fill the frontend
 * steers by is the one it wrote. */
static size_t wdmks_caller_bytes(wdmks_t *w, size_t carrier_bytes)
{
   if (!w->ac3 || !w->frame_bytes)
      return carrier_bytes;
   return carrier_bytes / w->frame_bytes * w->ac3_frame_size;
}

/* Lets the ring take a whole pass of the frontend's more than the two
 * fragments it holds otherwise: see set_pass_bytes in audio_driver.h.
 * The refill thread feeds the loop a fragment at a time whatever the
 * ring holds, so this moves where the audio in flight waits, not how
 * much there is. write_avail() leaves it out. The frontend's thread,
 * the ring's producer, is the only caller. AC-3 passthrough, whose
 * bytes are not the caller's, keeps the fragments. */
static size_t wdmks_set_pass_bytes(void *data, size_t bytes)
{
#ifdef HAVE_THREADS
   wdmks_t *w = (wdmks_t*)data;
   size_t   max;
   if (!w || !w->stream.looped || !w->rt_thread || w->ac3 || !w->frame_bytes)
      return 0;
   max      = (size_t)WDMKS_RT_PASS_FRAMES * w->frame_bytes;
   if (bytes > max)
      bytes = max;
   bytes   -= bytes % w->frame_bytes;
   retro_atomic_store_release_size(&w->rt_pass_room, bytes);
   return bytes;
#else
   (void)data; (void)bytes;
   return 0;
#endif
}

static size_t wdmks_write_avail(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w || retro_atomic_load_acquire_int(&w->dead))
      return 0;
#ifdef HAVE_THREADS
   if (w->stream.looped && w->rt_thread)
   {
      /* the ring as rate control knows it: without the pass room */
      return wdmks_rt_ring_room_for(w, w->rt_ring_size);
   }
#endif
   return wdmks_caller_bytes(w, w->stream.looped
         ? wdmks_rt_free(w) : wdmks_free_bytes(w, NULL));
}

/* Blocks until at least len bytes will fit, and returns what fits.
 *
 * The frontend calls this before a write so it can skip a pass rather
 * than have the write block inside the audio path. What is waited on
 * is the packet the next write will fill, because that is the one
 * whose return actually frees room - waiting on whichever completes
 * first returns at a moment the write cannot use.
 *
 * Every wait is bounded and the loop is too: a device that has
 * stopped taking packets returns nothing, which the frontend reads as
 * a pass to skip, rather than holding the audio thread for good. The
 * request is capped at half the queue so a caller asking for more
 * than can ever fit is not waited on for ever. */
static size_t wdmks_wait_writable(void *data, size_t len)
{
   wdmks_t *w    = (wdmks_t*)data;
   unsigned laps = WDMKS_WAIT_LAPS;
   size_t   cap;
   DWORD    watchdog_ms = 0;

   if (   !w || w->stream.handle == INVALID_HANDLE_VALUE
       || retro_atomic_load_acquire_int(&w->dead))
      return 0;

   cap = (w->stream.looped ? w->rt_ahead : w->packet_bytes * WDMKS_PACKETS) / 2;
#ifdef HAVE_THREADS
   /* a whole pass, where the frontend was allowed one */
   if (w->stream.looped && w->rt_thread)
   {
      size_t pass = (size_t)retro_atomic_load_acquire_size(&w->rt_pass_room);
      if (pass > cap)
         cap = pass;
   }
#endif
   cap = wdmks_caller_bytes(w, cap);
   if (len > cap)
      len = cap;

   for (;;)
   {
      size_t          avail;
      wdmks_packet_t *p = NULL;

#ifdef HAVE_THREADS
      if (w->stream.looped && w->rt_thread)
      {
         /* Ring room, and the park the write path uses: the pin's
          * waits belong to the refill thread now. */
         int key;
         avail = wdmks_rt_ring_room(w);
         if (avail >= len)
            return avail;
         if (!laps-- || !retro_atomic_load_acquire_int(&w->rt_run))
            return 0;
         /* What the ring must have free, raw, for this to return:
          * published before the look below, so the refill thread's
          * notify, gated on it, cannot be missed. */
         retro_atomic_store_release_size(&w->rt_want,
               len + (w->rt_ring.capacity - w->rt_ring_size
                  - (size_t)retro_atomic_load_acquire_size(&w->rt_pass_room)));
         key = retro_eventcount_prepare_wait(&w->rt_park);
         if (   wdmks_rt_ring_room(w) >= len
             || !retro_atomic_load_acquire_int(&w->rt_run))
         {
            retro_eventcount_cancel_wait(&w->rt_park);
            retro_atomic_store_release_size(&w->rt_want, 0);
            continue;
         }
         /* a pass's room takes a pass to come, not a fragment */
         if (!watchdog_ms)
            watchdog_ms = wdmks_watchdog_ms(w, len > w->rt_ahead ? len : w->rt_ahead);
         retro_eventcount_commit_wait_timeout(&w->rt_park, key,
               (int64_t)watchdog_ms * 1000);
         retro_atomic_store_release_size(&w->rt_want, 0);
         continue;
      }
#endif
      avail = w->stream.looped ? wdmks_rt_free(w) : wdmks_free_bytes(w, &p);
      if (w->ac3 && (avail || p))
      {
         size_t remaining = w->ac3_pending_frame_bytes
               ? IEC61937_AC3_BURST_BYTES : w->ac3_burst_len - w->ac3_burst_at;
         if (avail >= remaining)
         {
            size_t blocks = (avail - remaining) / w->ac3_burst_capacity;
            /* One further block can be gathered. Its final frame can
             * trigger a packet wait unless the write is nonblocking. */
            size_t frames = (blocks + 1) * 1536 - w->ac3_in_frames;
            /* If a burst spans more than the entire queue, the writer
             * must start it before any more packets can come back. */
            if (!w->nonblock && (p || w->ac3_burst_capacity <= w->packet_bytes * WDMKS_PACKETS))
               frames--;
            avail = frames * w->ac3_frame_size;
            if (!p)
               return avail;
         }
         else if (remaining > w->packet_bytes * WDMKS_PACKETS)
            /* Let the writer advance a tail larger than the queue. */
            avail = wdmks_caller_bytes(w, avail);
         else
            avail = 0;
      }
      else
         avail = wdmks_caller_bytes(w, avail);

      if (avail >= len)
         return avail;
      if (!laps--)
         return 0;
      if (!watchdog_ms)
         watchdog_ms = wdmks_watchdog_ms(w, w->stream.looped ? w->rt_size : w->packet_bytes);
      if (w->stream.looped)
      {
         /* The notification event - which is what the frontend's
          * audio thread ends up blocked on, so it waits until the
          * device has actually freed room. The same wait the write
          * path uses, and bounded: a device that has stopped returns
          * nothing rather than holding the audio thread. */
         wdmks_rt_event_wait(w->stream.handle, w->rt_event, watchdog_ms,
               &w->dead);
         if (retro_atomic_load_acquire_int(&w->dead))
            return 0;
         continue;
      }

      if (!p || retro_atomic_load_acquire_int(&w->dead))
         return 0;

      WaitForSingleObject(p->overlapped.hEvent, watchdog_ms);
      /* Recheck the completion result on the next scan. */
   }
}

static size_t wdmks_buffer_size(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w)
      return 0;
   return wdmks_caller_bytes(w, w->stream.looped
         ? w->rt_ahead : w->packet_bytes * WDMKS_PACKETS);
}

static void wdmks_rt_prepare_start(wdmks_t *w)
{
   memset(w->rt_buf, 0, w->rt_size);
   if (w->rt_barrier)
      MemoryBarrier();
   w->rt_origin = true;
}

static bool wdmks_start(void *data, bool is_shutdown)
{
   wdmks_t *w = (wdmks_t*)data;
   (void)is_shutdown;
   if (!w || retro_atomic_load_acquire_int(&w->dead))
      return false;
   if (w->running)
      return true;
   if (     !wdmks_pin_set_state(&w->stream, RA_KSSTATE_ACQUIRE)
         || !wdmks_pin_set_state(&w->stream, RA_KSSTATE_PAUSE))
      return false;
   /* The device can read the mapped loop as soon as RUN succeeds,
    * before the first cursor sample or refill notification. */
   if (w->stream.looped)
      wdmks_rt_prepare_start(w);
   if (!wdmks_pin_set_state(&w->stream, RA_KSSTATE_RUN))
      return false;
   /* Through ACQUIRE the pin is back at the top of its loop, so
    * where the hardware is now has nothing to do with where the
    * write cursor was left: the model starts over from the first
    * sample after this. */
   /* The performance counter also advanced while the pin was paused. */
   w->clk_have_anchor = false;
   w->clk_ppm = AUDIO_CLOCK_PPM_NONE;
   w->device_played = 0;
   if (w->stream.looped)
   {
      if (!w->rt_clock_probed)
      {
         /* Select the clock while the pin runs, before the refill thread reads it. */
         wdmks_rt_probe_presentation(w);
         wdmks_rt_get_position_register(w);
         w->rt_clock_probed = true;
      }
   }
#ifdef HAVE_THREADS
   if (w->stream.looped && w->rt_ring.buffer && !w->rt_thread)
   {
      retro_atomic_store_release_int(&w->clk_ppm_pub, AUDIO_CLOCK_PPM_NONE);
      /* Direct writes may have advanced the cyclic count before restart. */
      retro_atomic_store_release_64(&w->rt_frames_pub,
            w->rt_presentation ? 0 : (int64_t)w->rt_played);
      retro_atomic_store_release_int(&w->rt_run, 1);
      if (!(w->rt_thread = sthread_create(wdmks_rt_refill_thread, w)))
         retro_atomic_store_release_int(&w->rt_run, 0);
   }
#endif
   w->running = true;
   return true;
}

static bool wdmks_stop(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w)
      return false;
   if (!w->running)
      return true;
   /* Keep servicing queued audio if the pin refuses to pause. */
   if (!wdmks_pin_set_state(&w->stream, RA_KSSTATE_PAUSE))
      return false;
#ifdef HAVE_THREADS
   if (w->rt_thread)
   {
      retro_atomic_store_release_int(&w->rt_run, 0);
      /* The thread may be inside the event's watchdog; the manual
       * set wakes it now rather than two rings from now. */
      if (w->rt_event)
         SetEvent(w->rt_event);
      sthread_join(w->rt_thread);
      w->rt_thread = NULL;
      if (w->rt_presentation)
         w->device_played = (size_t)retro_atomic_load_acquire_64(&w->rt_frames_pub);
      /* A writer parked on ring room must see the stream go. */
      retro_eventcount_notify(&w->rt_park);
   }
#endif
   w->running = false;
   return true;
}

static bool wdmks_alive(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   return w && w->running && !retro_atomic_load_acquire_int(&w->dead);
}

static void wdmks_set_nonblock_state(void *data, bool state)
{
   wdmks_t *w = (wdmks_t*)data;
   if (w)
      w->nonblock = state;
}

static bool wdmks_use_float(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   if (!w)
      return false;
   /* On the bit-stream path what the frontend hands over is float
    * frames in the encoded layout - the encoder's input - and not the
    * carrier's 16-bit samples, so this answers for the encoder rather
    * than for the pin. */
   return w->ac3 ? true : w->is_float;
}

static void wdmks_free(void *data)
{
   wdmks_t *w = (wdmks_t*)data;
   bool all_returned;

   if (!w)
      return;

   /* What the device clock was doing against the rate the pin runs
    * at. Logged, never acted on, as in the other drivers. */
#ifdef HAVE_THREADS
   /* Free without stop: the thread has to be gone before the pin -
    * it reads the register and writes the mapped loop. */
   if (w->rt_thread)
   {
      retro_atomic_store_release_int(&w->rt_run, 0);
      if (w->rt_event)
         SetEvent(w->rt_event);
      sthread_join(w->rt_thread);
      w->rt_thread = NULL;
      retro_eventcount_notify(&w->rt_park);
   }
   /* How the refill thread woke, said once the thread is gone: the
    * worst gap between two passes against the loop it was following,
    * and which scheduling it ran under, so two runs can be put beside
    * each other. */
   if (w->rt_passes)
      RARCH_LOG("[WDM-KS] Refill (%s): %u pass%s, %.2f ms between two at"
            " worst, %u a loop or more apart.\n",
            w->rt_sched ? w->rt_sched : "normal priority",
            (unsigned)w->rt_passes, w->rt_passes == 1 ? "" : "es",
            (double)CPU_FEATURES_MARK_TO_USEC(w->rt_gap_max) / 1000.0,
            (unsigned)w->rt_gaps_over);
#endif

   if (w->clk_ppm != AUDIO_CLOCK_PPM_NONE)
      RARCH_LOG("[WDM-KS] Device clock, fitted from the pin's position:"
            " %+d ppm against %u Hz.\n", w->clk_ppm, w->rate);

   if (w->stream.handle != INVALID_HANDLE_VALUE && w->stream.looped)
   {
      /* The buffer is the driver's - closing the pin is what releases
       * it, and nothing here may touch it afterwards. */
      wdmks_rt_unregister_event(w);
      wdmks_pin_close(&w->stream);
      w->rt_buf = NULL;
      w->rt_pos = NULL;
#ifdef HAVE_THREADS
      retro_spsc_free(&w->rt_ring);
      retro_eventcount_free(&w->rt_park);
#endif
   }
   else if (w->stream.handle != INVALID_HANDLE_VALUE)
   {
      wdmks_packets_reclaim(w->stream.handle, w->packets, WDMKS_PACKETS);
      wdmks_pin_close(&w->stream);
   }

   all_returned = wdmks_packets_release(w->packets);
   if (w->ac3)
      rac3_encoder_free(w->ac3);
   free(w->ac3_in);

   if (w->filter && w->filter != INVALID_HANDLE_VALUE)
      CloseHandle(w->filter);
   if (all_returned)
      free(w);
}

/* The latency setting is the whole queue, divided between the
 * packets, and a packet is never below one millisecond - a device
 * asked for packets smaller than it can turn round spends its time
 * in completions rather than in audio. */
static size_t wdmks_render_packet_bytes(unsigned latency, unsigned rate,
      size_t frame_bytes, bool ac3)
{
   uint64_t frames = (uint64_t)latency * rate / 1000 / WDMKS_PACKETS;

   if (!frame_bytes)
      return 0;
   if (frames < rate / 1000)
      frames = rate / 1000;
   if (!frames)
      frames = 1;
   /* Each AC-3 burst is submitted separately. Apply its cap before
    * checking whether the uncapped PCM packet would fit. */
   if (ac3 && frames > IEC61937_AC3_BURST_BYTES / frame_bytes)
      return IEC61937_AC3_BURST_BYTES;
   if (frames > UINT32_MAX / frame_bytes
         || frames > SIZE_MAX / WDMKS_PACKETS / frame_bytes)
      return 0;
   return (size_t)frames * frame_bytes;
}

static bool wdmks_set_render_packet_bytes(wdmks_t *w, size_t bytes)
{
   if (!bytes)
      return false;
   w->packet_bytes = bytes;
   if (w->ac3)
   {
      /* A short final submission still consumes a whole packet. */
      size_t packets = 1 + (IEC61937_AC3_BURST_BYTES - 1) / bytes;
      w->ac3_burst_capacity = packets * bytes;
   }
   return true;
}

static void *wdmks_init(const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   wdmks_t        *w;
   wdmks_device_t *devices;
   unsigned        count = 0;
   unsigned        i;
   unsigned        chosen = 0;
   bool            opened = false;

   if (!(devices = wdmks_devices_scan(&count, false)) || !count)
   {
      RARCH_LOG("[WDM-KS] No kernel-streaming render device.\n");
      wdmks_devices_free(devices, count);
      return NULL;
   }

   /* By name where one was asked for; the first that opens otherwise.
    * A named device that will not open is an error rather than a
    * reason to pick another - the user asked for that one. */
   if (device && *device)
   {
      bool found = false;
      for (i = 0; i < count; i++)
         if (devices[i].name && string_is_equal(devices[i].name, device))
         {
            chosen = i;
            found  = true;
            break;
         }
      if (!found)
      {
         RARCH_ERR("[WDM-KS] No device named \"%s\".\n", device);
         wdmks_devices_free(devices, count);
         return NULL;
      }
   }

   if (!(w = (wdmks_t*)calloc(1, sizeof(*w))))
   {
      wdmks_devices_free(devices, count);
      return NULL;
   }
   w->stream.handle = INVALID_HANDLE_VALUE;
   w->filter        = INVALID_HANDLE_VALUE;
   w->clk_ppm       = AUDIO_CLOCK_PPM_NONE;
   w->thread_priority = config_get_ptr()->bools.audio_thread_priority;
#ifdef HAVE_WASAPI
   /* The same knob the WASAPI pump uses for the class; the two run
    * on the same machines and the choice is about the machine. */
   w->mmcss           = config_get_ptr()->bools.audio_wasapi_mmcss;
#endif

   for (i = chosen; i < count && !opened; i++)
   {
      unsigned p;

      /* Which device this pass is on, before anything can go wrong
       * with it. Two runs on the same machine visited six devices and
       * two, against an enumeration that reported six usable both
       * times, and none of the failure paths said a word - so the
       * question is no longer why a device failed but which ones the
       * loop reached at all. */
      RARCH_DBG("[WDM-KS] Trying device %u of %u: \"%s\"%s.\n",
            i + 1, count,
            devices[i].name ? devices[i].name : "unnamed device",
            devices[i].wavert ? " (WaveRT)" : "");

      w->filter = CreateFileW(devices[i].path,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
      if (w->filter == INVALID_HANDLE_VALUE)
      {
         /* Enumeration opened this filter a moment ago - it is in the
          * list because it did - so a failure here is something
          * taking it in between, and the likeliest something is this
          * driver's own previous instance not yet torn down across a
          * reinit. Said, because silence here is what made a run that
          * skipped one WaveRT device and then failed look like a run
          * that had no other device to try. */
         RARCH_WARN("[WDM-KS] \"%s\" would not open: 0x%08lx.\n",
               devices[i].name ? devices[i].name : "unnamed device",
               (unsigned long)GetLastError());
         if (device && *device)
            break;
         continue;
      }

      /* The layout the frontend asked for, then narrower ones: a pin
       * that will not take 7.1 usually takes 5.1, and one that takes
       * neither takes stereo. Falling back here rather than refusing
       * is what keeps a multichannel setting from silencing a stereo
       * card. */
      {
         static const unsigned widths[] = { 8, 6, 4, 2 };
         uint32_t wanted = audio_driver_requested_layout();
         unsigned want_ch =
              (wanted == AUDIO_LAYOUT_7POINT1) ? 8
            : (wanted == AUDIO_LAYOUT_5POINT1) ? 6
            : (wanted == AUDIO_LAYOUT_QUAD)    ? 4 : 2;
         unsigned c;

         for (c = 0; c < sizeof(widths) / sizeof(*widths) && !opened; c++)
         {
            if (widths[c] > want_ch)
               continue;
            for (p = 0; p < devices[i].pin_count && !opened; p++)
               opened = wdmks_pin_open(w->filter, &devices[i].pins[p],
                     rate, widths[c], devices[i].wavert, GENERIC_WRITE,
                     &w->stream);

            /* A wider layout the pin will not take as PCM is tried as
             * AC-3 over IEC 61937 before narrowing, which is what the
             * WASAPI driver does and for the same reason: an HDMI
             * output to a receiver commonly advertises stereo PCM and
             * decodes Dolby Digital, so the layout survives as a bit
             * stream where it would otherwise be folded away. A/52
             * carries 1.0 to 5.1, so 7.1 goes as 5.1. */
            if (!opened && widths[c] > 2 && !devices[i].wavert)
            {
               unsigned enc_ch  = widths[c] > 6 ? 6 : widths[c];
               unsigned kbps    = enc_ch >= 5 ? 640 : enc_ch >= 3 ? 448 : 256;
               unsigned enc_rate = (rate == 44100 || rate == 32000)
                  ? rate : 48000;

               for (p = 0; p < devices[i].pin_count && !opened; p++)
               {
                  HANDLE h = wdmks_pin_try_ac3(w->filter,
                        devices[i].pins[p].pin_id, enc_rate, enc_ch, kbps);
                  if (h == INVALID_HANDLE_VALUE)
                     continue;

                  w->stream.handle         = h;
                  w->stream.pin_id         = devices[i].pins[p].pin_id;
                  w->stream.looped         = false;
                  w->stream.fmt.rate       = enc_rate;
                  w->stream.fmt.channels   = 2;    /* the carrier */
                  w->stream.fmt.bits       = 16;
                  w->stream.fmt.container_bits = 16;
                  w->stream.fmt.is_float   = false;
                  w->ac3_channels          = enc_ch;
                  w->ac3_kbps              = kbps;
                  opened                   = true;
                  RARCH_LOG("[WDM-KS] Pin %u opened for AC-3 over IEC 61937:"
                        " %u channel(s) at %u kbps, %u Hz carrier.\n",
                        (unsigned)w->stream.pin_id, enc_ch, kbps, enc_rate);
               }
            }
         }
      }

      if (!opened)
      {
         CloseHandle(w->filter);
         w->filter = INVALID_HANDLE_VALUE;
         if (device && *device)
            break;
      }
      else
         RARCH_LOG("[WDM-KS] Using \"%s\".\n",
               devices[i].name ? devices[i].name : "unnamed device");
   }

   wdmks_devices_free(devices, count);

   if (!opened)
   {
      RARCH_ERR("[WDM-KS] No render pin would take a format after"
            " trying every device. Set log"
            " verbosity to debug to see what each pin refused and"
            " why - a device held by another program refuses every"
            " format alike.\n");
      free(w);
      return NULL;
   }

   {
      LARGE_INTEGER f;
      w->clk_freq = QueryPerformanceFrequency(&f)
         ? (uint64_t)f.QuadPart : 0;
   }
   /* The encoder, where a pin took AC-3. The frontend will hand over
    * float frames in the layout the hook reports; each block of 1536
    * becomes one A/52 frame, one burst, and one write of the carrier. */
   if (w->ac3_channels)
   {
      uint32_t enc_layout = wdmks_layout_for(w->ac3_channels);

      w->ac3            = rac3_encoder_new(w->stream.fmt.rate, enc_layout,
            w->ac3_kbps);
      w->ac3_frame_size = (size_t)w->ac3_channels * sizeof(float);
      w->ac3_encoded_capacity = rac3_encoder_frame_bytes(w->ac3);
      /* Keep the encoder output immediately after the gathered PCM. */
      if (w->ac3)
         w->ac3_in = (float*)malloc(1536 * w->ac3_frame_size
               + w->ac3_encoded_capacity);
      if (!w->ac3 || !w->ac3_in)
      {
         RARCH_ERR("[WDM-KS] The AC-3 encoder would not start.\n");
         wdmks_free(w);
         return NULL;
      }
      w->layout = enc_layout;
   }

   w->rate        = w->stream.fmt.rate;
   /* An integer pin wider than 16 is fed float and converted here, so
    * the frontend is told float either way. */
   w->is_float    = w->stream.fmt.is_float
      || w->stream.fmt.container_bits == 32;
   w->frame_bytes = w->stream.fmt.channels
      * (w->stream.fmt.container_bits / 8);
   w->convert_to_s32 = !w->ac3 && w->is_float && !w->stream.fmt.is_float;
   if (w->convert_to_s32)
      convert_float_to_s32_init_simd();
   /* The pin's own channel count, except on the bit-stream path, where
    * what the frontend hands over is the encoder's layout and the pin
    * only carries it. */
   if (!w->ac3)
      w->layout   = wdmks_layout_for(w->stream.fmt.channels);
   if (new_rate)
      *new_rate   = w->rate;

   if (w->stream.looped)
   {
      /* Two fragments, each the latency setting's worth: what is held
       * ahead of the hardware is one fragment, the loop is both.  The
       * driver's two notifications a loop then land once a fragment,
       * as the hardware leaves it, and the refill fills what it left
       * - the hardware's own clock, no timer - so the position it
       * reports can be stale by no more than a fragment, and a pass
       * late by up to a fragment is still inside the lap.  A loop the
       * size of the setting alone had none of that: a 2 ms setting on
       * a 2 ms loop lost a lap to one pass 2.5 ms late, and a loop
       * four times the setting put the notification two settings'
       * worth apart. */
      size_t ahead, wanted;
      if (!wdmks_rt_geometry(latency, w->rate, w->frame_bytes, &ahead, &wanted))
      {
         RARCH_ERR("[WDM-KS] Requested WaveRT playback buffer is too large.\n");
         wdmks_free(w);
         return NULL;
      }
      w->rt_ahead = ahead;
      if (!wdmks_rt_get_buffer(w, wanted))
      {
         RARCH_ERR("[WDM-KS] The WaveRT pin would not start.\n");
         wdmks_free(w);
         return NULL;
      }
      /* Before the pin runs: the first sample after a start resyncs
       * the write cursor a margin ahead of the hardware, and the
       * margin is sized from the FIFO this reports. */
      wdmks_rt_set_limits(w, wdmks_rt_report_latency(w));
      /* The event before the pin runs, as the refill thread starts
       * with it and waits on nothing else */
      if (!wdmks_rt_register_event(w) || !wdmks_start(w, false))
      {
         RARCH_ERR("[WDM-KS] The WaveRT pin would not start.\n");
         wdmks_free(w);
         return NULL;
      }

      {
         uint64_t probe = 0;
         RARCH_LOG("[WDM-KS] WaveRT position: register %s, position"
               " property %s.\n",
               w->rt_pos ? "yes" : "no",
               wdmks_position_bytes(w->stream.handle, &probe, NULL) ? "yes" : "no");
      }
      RARCH_LOG("[WDM-KS] WaveRT loop of %u bytes, %u ms; %u ms held"
            " ahead of the hardware%s.\n",
            (unsigned)w->rt_size,
            (unsigned)(w->rt_size * 1000 / (w->frame_bytes * w->rate)),
            (unsigned)(w->rt_ahead * 1000 / (w->frame_bytes * w->rate)),
            w->rt_barrier ? ", writes need a barrier" : "");
      return w;
   }

   if (!wdmks_set_render_packet_bytes(w, wdmks_render_packet_bytes(
               latency, w->rate, w->frame_bytes, w->ac3 != NULL)))
   {
      RARCH_ERR("[WDM-KS] Requested playback packet size is out of range.\n");
      wdmks_free(w);
      return NULL;
   }

   for (i = 0; i < WDMKS_PACKETS; i++)
   {
      w->packets[i].data = (unsigned char*)calloc(1, w->packet_bytes);
      w->packets[i].overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
      if (!w->packets[i].data || !w->packets[i].overlapped.hEvent)
      {
         wdmks_free(w);
         return NULL;
      }
   }

   RARCH_LOG("[WDM-KS] %u packet(s) of %u bytes, %u ms in all.\n",
         (unsigned)WDMKS_PACKETS, (unsigned)w->packet_bytes,
         (unsigned)((uint64_t)w->packet_bytes * WDMKS_PACKETS * 1000
            / (w->frame_bytes * w->rate)));

   if (!wdmks_start(w, false))
   {
      RARCH_ERR("[WDM-KS] The pin would not run.\n");
      wdmks_free(w);
      return NULL;
   }
   return w;
}

/* The limit already ends on a frame boundary. */
static size_t wdmks_lend_bytes(size_t len, size_t limit, size_t frame_bytes)
{
   return len >= limit ? limit : len - len % frame_bytes;
}

/* The lend pair: the ring the refill thread drains, handed out span by
 * span, on a threaded looped pin only. An integer pin is fed float of
 * the same size, so the lent span is converted in place at the end.
 * AC-3 frames are gathered and encapsulated inside write(). */
static size_t wdmks_write_begin(void *data, size_t len, void **region)
{
   wdmks_t *w = (wdmks_t*)data;
   *region    = NULL;
   if (!w || w->ac3 || !w->frame_bytes || len < w->frame_bytes
         || w->stream.handle == INVALID_HANDLE_VALUE
         || retro_atomic_load_acquire_int(&w->dead))
      return 0;

   if (!w->stream.looped)
   {
      /* The packet next to go, once the device has given it back */
      wdmks_packet_t *p = &w->packets[w->next];
      size_t span       = wdmks_lend_bytes(len, w->packet_bytes, w->frame_bytes);
      if (!span || !wdmks_packet_done(w, p))
         return 0;
      w->lend_packet_bytes = span;
      *region              = p->data;
      return span;
   }
   /* A looped pin the refill thread is not feeding (it could not be
    * started, or there are no threads): wdmks_rt_write() would copy
    * into the mapped loop at rt_write, on this thread, against room
    * this thread samples - so the loop is lent there instead, up to
    * its wrap. Not where the pin needs float made s32: the convert
    * runs over the span at write_end, and until it has, the loop the
    * hardware is playing would hold float bits; the copy puts only
    * finished samples there. */
   if (!w->convert_to_s32 && w->rt_buf
#ifdef HAVE_THREADS
         && !w->rt_thread
#endif
      )
   {
      /* Sampling the register first: it may resync rt_write */
      size_t room = wdmks_rt_free(w);
      size_t span = w->rt_size - w->rt_write;
      if (span > len)
         span = len;
      span = wdmks_lend_bytes(span, room, w->frame_bytes);
      if (!span)
         return 0;
      w->rt_lend_loop_bytes = span;
      *region               = w->rt_buf + w->rt_write;
      return span;
   }
#ifdef HAVE_THREADS
   if (!w->running || !w->rt_thread)
      return 0;
   {
      void *ptr;
      size_t span;
      size_t room = wdmks_rt_ring_room(w);
      if (room < w->frame_bytes)
         return 0;
      span = retro_spsc_write_begin(&w->rt_ring, &ptr);
      if (span > room)
         span = room;
      if (span > len)
         span = len;
      span -= span % w->frame_bytes;
      if (!span || !ptr)
      {
         retro_spsc_write_end(&w->rt_ring, 0);
         return 0;
      }
      w->rt_lend       = (unsigned char*)ptr;
      w->rt_lend_bytes = span;
      *region          = ptr;
      return span;
   }
#else
   (void)w;
   (void)len;
   return 0;
#endif
}

static ssize_t wdmks_write_end(void *data, size_t len)
{
   wdmks_t *w = (wdmks_t*)data;
   if (w->lend_packet_bytes)
   {
      wdmks_packet_t *p = &w->packets[w->next];
      len = wdmks_lend_bytes(len, w->lend_packet_bytes, w->frame_bytes);
      w->lend_packet_bytes = 0;
      if (!len)
         return 0;
      if (retro_atomic_load_acquire_int(&w->dead))
         return -1;
      if (w->convert_to_s32)
         convert_float_to_s32((int32_t*)p->data, (const float*)p->data,
               len / sizeof(float), w->stream.fmt.bits);
      if (!wdmks_packet_submit(w, p, len))
         return -1;
      w->next = (w->next + 1) % WDMKS_PACKETS;
      return (ssize_t)len;
   }
   if (w->rt_lend_loop_bytes)
   {
      size_t span = w->rt_lend_loop_bytes;
      w->rt_lend_loop_bytes = 0;
      len = wdmks_lend_bytes(len, span, w->frame_bytes);
      /* The device reads the mapped loop even beyond the committed
       * prefix. Restore silence wherever the caller discarded data. */
      if (len < span)
         memset(w->rt_buf + w->rt_write + len, 0, span - len);
      if (w->rt_barrier)
         MemoryBarrier();
      if (!len)
         return 0;
      wdmks_rt_commit_write(w, len);
      return (ssize_t)len;
   }
#ifdef HAVE_THREADS
   if (!w->rt_lend)
      return 0;
   len = wdmks_lend_bytes(len, w->rt_lend_bytes, w->frame_bytes);
   if (len && w->convert_to_s32)
      convert_float_to_s32((int32_t*)w->rt_lend, (const float*)w->rt_lend,
            len / sizeof(float), w->stream.fmt.bits);
   retro_spsc_write_end(&w->rt_ring, len);
   w->rt_lend       = NULL;
   w->rt_lend_bytes = 0;
   return (ssize_t)len;
#else
   (void)w;
   (void)len;
   return 0;
#endif
}

static bool wdmks_lost(void *data)
{
   return retro_atomic_load_acquire_int(&((wdmks_t*)data)->dead) != 0;
}

audio_driver_t audio_wdmks = {
   wdmks_init,
   wdmks_write,
   wdmks_stop,
   wdmks_start,
   wdmks_alive,
   wdmks_set_nonblock_state,
   wdmks_free,
   wdmks_use_float,
   "wdmks",
   wdmks_device_list_new,
   wdmks_device_list_free,
   wdmks_write_avail,
   wdmks_buffer_size,
   NULL, /* write_raw */
   wdmks_wait_writable,
   wdmks_frames_consumed,
   wdmks_underruns,
   wdmks_layout,
   NULL, /* frames_consumed_fallback */
   wdmks_device_clock_ppm,
   wdmks_thread_grant,
   wdmks_write_begin,
   wdmks_write_end,
   NULL, /* presentation_position */
   wdmks_set_pass_bytes,
   false, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   wdmks_lost
};

/* ---- capture ------------------------------------------------------ */

/* The microphone driver: the same filters, enumerated under the
 * capture alias, and a pin audio flows OUT of, opened for reading.
 * WaveCyclic pins are read with IOCTL_KS_READ_STREAM packets;
 * WaveRT pins through the mapped loop the hardware fills, read from
 * behind its position. What the frontend takes is mono, so a pin that
 * only captures stereo is folded on the way into the fifo. */

typedef struct
{
   bool nonblock;
} wdmks_mic_driver_t;

typedef struct
{
   wdmks_stream_t   stream;
   HANDLE           filter;
   capture_ring_t  fifo;          /* mono, in the frontend's format */
   wdmks_packet_t   packets[WDMKS_PACKETS];
   /* WaveRT: the loop the hardware fills and the register that says
    * how far it has got; rt_read is where this side reads on from. */
   unsigned char   *rt_buf;
   volatile ULONG  *rt_pos;
   HANDLE           rt_event;
   size_t           packet_bytes;
   size_t           packet_read;     /* bytes consumed from the completed packet */
   size_t           rt_size;
   size_t           rt_read;
   uint64_t         rt_captured;   /* bytes the hardware has written */
   uint64_t         rt_taken;      /* of those, bytes read out */
   retro_perf_tick_t rt_last_mark;
   retro_perf_tick_t rt_ring_marks;
   ULONG            rt_last_pos;
   unsigned         next;          /* the packet that completes next */
   unsigned         frame_bytes;   /* the pin's frame */
   unsigned         out_bytes;     /* one mono sample as handed over */
   unsigned         rate;
   bool             rt_have_last;
   bool             rt_pos_wide;
   bool             rt_barrier;
   retro_atomic_int_t capture_failed;
   retro_atomic_int_t discard_pending; /* set by a start, taken by the reader */
   bool             retry_capture_packet; /* consumed packet still needs resubmission */
   bool             prepared; /* pin has reached PAUSE at least once */
   bool             running;
   bool             is_float;   /* what is handed over */
   bool             pin_s32;    /* the pin's integer samples become float */
} wdmks_mic_t;

static void *wdmks_mic_init(void)
{
   wdmks_mic_driver_t *d = (wdmks_mic_driver_t*)calloc(1, sizeof(*d));
   if (!d)
      return NULL;
   d->nonblock = !config_get_ptr()->bools.audio_sync;
   return d;
}

static void wdmks_mic_free(void *driver_context)
{
   free(driver_context);
}

static struct audio_device_list *wdmks_mic_device_list_new(const void *driver_context)
{
   struct audio_device_list *list;
   wdmks_device_t     *devices;
   unsigned            count = 0;
   unsigned            i;

   (void)driver_context;
   if (!(list = audio_device_list_new()))
      return NULL;

   devices = wdmks_devices_scan(&count, true);
   for (i = 0; i < count; i++)
      audio_device_list_append(list,
            devices[i].name ? devices[i].name : "WDM-KS device", 0);
   wdmks_devices_free(devices, count);
   return list;
}

static void wdmks_mic_device_list_free(const void *driver_context,
      struct audio_device_list *devices)
{
   (void)driver_context;
   if (devices)
      audio_device_list_free(devices);
}

/* Moves captured frames into the fifo in the frontend's shape: the
 * pin's sample width is kept, a stereo pin is averaged down. Whole
 * output samples only; returns the pin bytes consumed. */
static size_t wdmks_mic_fold(wdmks_mic_t *m, const unsigned char *src,
      size_t bytes)
{
   size_t room = (m->fifo.size - m->fifo.used);
   size_t frames, at;

   if (m->frame_bytes == m->out_bytes && !m->pin_s32)
   {
      if (bytes > room)
         bytes = room;
      bytes -= bytes % m->out_bytes;
      if (bytes)
         capture_ring_write(&m->fifo, src, bytes);
      return bytes;
   }

   frames = bytes / m->frame_bytes;
   room /= m->out_bytes;
   if (frames > room)
      frames = room;

   for (at = 0; at < frames; )
   {
      size_t tail = m->fifo.size - m->fifo.first;
      size_t pos  = m->fifo.used < tail ? m->fifo.first + m->fifo.used :
            m->fifo.used - tail;
      unsigned char *dst = m->fifo.buffer + pos;
      size_t count = MIN(frames - at, (m->fifo.size - pos) / m->out_bytes);
      size_t i;
      if (m->pin_s32 && m->frame_bytes == sizeof(int32_t))
      {
         for (i = 0; i < count; i++, src += sizeof(int32_t))
         {
            int32_t sample;
            memcpy(&sample, src, sizeof(sample));
            ((float*)dst)[i] = (float)sample * (1.0f / 2147483648.0f);
         }
      }
      else if (m->pin_s32)
      {
         for (i = 0; i < count; i++, src += 2 * sizeof(int32_t))
         {
            int32_t pair[2];
            memcpy(pair, src, sizeof(pair));
            ((float*)dst)[i] = ((float)pair[0] + (float)pair[1]) * (0.5f / 2147483648.0f);
         }
      }
      else if (m->is_float)
      {
         for (i = 0; i < count; i++, src += 2 * sizeof(float))
         {
            float pair[2];
            memcpy(pair, src, sizeof(pair));
            ((float*)dst)[i] = (pair[0] + pair[1]) * 0.5f;
         }
      }
      else
      {
         for (i = 0; i < count; i++, src += 2 * sizeof(int16_t))
         {
            int16_t pair[2];
            memcpy(pair, src, sizeof(pair));
            ((int16_t*)dst)[i] = (int16_t)(((int)pair[0] + (int)pair[1]) / 2);
         }
      }
      m->fifo.used += count * m->out_bytes;
      at += count;
   }
   return frames * m->frame_bytes;
}

/* ---- capture, packets --------------------------------------------- */

static bool wdmks_mic_packet_submit(wdmks_mic_t *m, wdmks_packet_t *p)
{
   DWORD written = 0;
   DWORD error;

   wdmks_prepare_packet(p, m->packet_bytes, 0);

   /* The event is the I/O manager's: cleared as it takes the request,
    * set when it completes, inline or not. */
   if (DeviceIoControl(m->stream.handle, RA_IOCTL_KS_READ_STREAM,
            NULL, 0, &p->header, sizeof(p->header), &written,
            &p->overlapped))
   {
      /* Completed inline: the data is there to take on the next look. */
      p->pending = true;
      return true;
   }
   error = GetLastError();
   if (error == ERROR_IO_PENDING)
   {
      p->pending = true;
      return true;
   }
   if (wdmks_error_gone(error))
      retro_atomic_store_release_int(&m->capture_failed, 1);
   return false;
}

static bool wdmks_mic_requeue(wdmks_mic_t *m)
{
   if (!wdmks_mic_packet_submit(m, &m->packets[m->next]))
   {
      m->retry_capture_packet = true;
      return false;
   }
   m->retry_capture_packet = false;
   m->next = (m->next + 1) % WDMKS_PACKETS;
   return true;
}

/* Takes what the packets that have come back hold, in order, and hands
 * each one back to the pin. Stops at the first still out, or when the
 * fifo fills. Resume a partially consumed packet after a read. */
static bool wdmks_mic_packets_drain(wdmks_mic_t *m)
{
   unsigned i;

   if (retro_atomic_load_acquire_int(&m->capture_failed))
      return false;
   if (m->retry_capture_packet && !wdmks_mic_requeue(m))
      return false;

   for (i = 0; i < WDMKS_PACKETS; i++)
   {
      wdmks_packet_t *p     = &m->packets[m->next];
      DWORD           moved = 0;
      size_t          bytes;

      if (!p->pending)
         return false;
      if (!m->packet_read && !GetOverlappedResult(m->stream.handle,
               &p->overlapped, &moved, FALSE))
      {
         if (GetLastError() == ERROR_IO_INCOMPLETE)
            return true;
         /* Leave the packet pending for cancellation and reclaim at close. */
         retro_atomic_store_release_int(&m->capture_failed, 1);
         return false;
      }
      bytes = p->header.DataUsed;
      if (bytes > m->packet_bytes)
         bytes = m->packet_bytes;
      bytes -= m->packet_read;
      if (bytes >= m->frame_bytes)
      {
         size_t took = wdmks_mic_fold(m, p->data + m->packet_read, bytes);
         if (bytes - took >= m->frame_bytes)
         {
            m->packet_read += took;
            return true;
         }
      }
      m->packet_read = 0;
      p->pending = false;
      if (!wdmks_mic_requeue(m))
         return false;
      if (!(m->fifo.size - m->fifo.used))
         break;
   }
   return true;
}

/* ---- capture, WaveRT ---------------------------------------------- */

/* Where the hardware has written to. Every read advances the count, and
 * a gap longer than the loop between two reads means laps went by
 * unseen: what they held is gone, so the read cursor is moved up to
 * the hardware and the count with it. */
static bool wdmks_mic_rt_sample(wdmks_mic_t *m)
{
   ULONG             v;
   retro_perf_tick_t now  = CPU_FEATURES_MARK();
   bool              lost = false;

   if (m->rt_pos)
      v = wdmks_rt_register_value(m->rt_pos, m->rt_pos_wide, m->rt_size);
   else
   {
      uint64_t bytes;
      if (retro_atomic_load_acquire_int(&m->capture_failed)
            || !wdmks_position_bytes(m->stream.handle, &bytes, &m->capture_failed))
         return false;
      v = wdmks_rt_byte_offset(bytes, m->rt_size);
   }
   /* Keep the read origin and every resync on a complete frame. */
   v -= v % m->frame_bytes;

   if (!m->rt_ring_marks)
      m->rt_ring_marks = wdmks_rt_lap_marks(m->rt_size, m->frame_bytes, m->rate);
   if (     m->rt_have_last && m->rt_ring_marks
         && now - m->rt_last_mark >= m->rt_ring_marks)
      lost = true;
   m->rt_last_mark = now;

   if (!m->rt_have_last)
   {
      m->rt_last_pos  = v;
      m->rt_have_last = true;
      m->rt_read      = v;
      m->rt_captured  = m->rt_taken = 0;
      return true;
   }
   if (v >= m->rt_last_pos)
      m->rt_captured += (uint64_t)(v - m->rt_last_pos);
   else
      m->rt_captured += (uint64_t)(v + m->rt_size - m->rt_last_pos);
   m->rt_last_pos = v;

   /* Unread bytes cannot exceed the loop: past it the hardware has
    * written over what was not yet read, and only what is behind the
    * cursor now is real. */
   if (lost || m->rt_captured - m->rt_taken >= m->rt_size)
   {
      m->rt_taken = m->rt_captured;
      m->rt_read  = v;
   }
   return true;
}

/* Moves what the hardware has written and this side has not read into
 * the fifo, as much as the fifo will take. */
static bool wdmks_mic_rt_drain(wdmks_mic_t *m)
{
   size_t unread;
   size_t first;
   size_t took;

   if (!wdmks_mic_rt_sample(m))
      return false;
   /* The sampled cursor and all completed reads are frame-aligned. */
   unread = (size_t)(m->rt_captured - m->rt_taken);
   if (!unread)
      return true;

   if (m->rt_barrier)
      MemoryBarrier();
   first = m->rt_size - m->rt_read;
   took = wdmks_mic_fold(m, m->rt_buf + m->rt_read,
         unread < first ? unread : first);
   if (took == first)
   {
      m->rt_read = 0;
      if (unread > first)
         m->rt_read = wdmks_mic_fold(m, m->rt_buf, unread - first);
      took += m->rt_read;
   }
   else
      m->rt_read += took;
   m->rt_taken += took;
   return true;
}

/* Waits for the device to deliver, bounded: the notification event, or
 * the packet that completes next. */
static DWORD wdmks_mic_watchdog_ms(const wdmks_mic_t *m, size_t bytes)
{
   uint64_t ms = (uint64_t)(bytes / m->frame_bytes) * 2000 / m->rate;
   if (ms < 4)
      ms = 4;
   else if (ms > 100)
      ms = 100;
   return (DWORD)ms;
}

static void wdmks_mic_wait(wdmks_mic_t *m)
{
   if (m->stream.looped)
   {
      wdmks_rt_event_wait(m->stream.handle, m->rt_event,
            wdmks_mic_watchdog_ms(m, m->rt_size), &m->capture_failed);
      return;
   }
   {
      wdmks_packet_t *p = &m->packets[m->next];
      if (p->pending)
         WaitForSingleObject(p->overlapped.hEvent,
               wdmks_mic_watchdog_ms(m, m->packet_bytes));
   }
}

static bool wdmks_mic_drain(wdmks_mic_t *m)
{
   return m->stream.looped
      ? wdmks_mic_rt_drain(m) : wdmks_mic_packets_drain(m);
}

/* What was captured before the last start goes. The fifo and the packets
 * are the reader's, so a start only asks for it. */
static void wdmks_mic_retire(wdmks_mic_t *m)
{
   if (     retro_atomic_load_acquire_int(&m->discard_pending)
         && retro_atomic_exchange_int(&m->discard_pending, 0))
   {
      m->fifo.first = 0;
      m->fifo.used  = 0;
      /* Empty, the fifo takes every packet that completed meanwhile. The
       * loop needs no such pass: a start has it read on from the cursor. */
      if (!m->stream.looped)
      {
         wdmks_mic_packets_drain(m);
         m->fifo.first = 0;
         m->fifo.used  = 0;
      }
   }
}

static size_t wdmks_mic_wait_readable(void *driver_context,
      void *mic_context, size_t len)
{
   wdmks_mic_t *m    = (wdmks_mic_t*)mic_context;
   unsigned     laps = WDMKS_WAIT_LAPS;
   size_t       avail;

   (void)driver_context;
   if (!m || !m->running)
      return 0;

   /* Only a read can make space once the capture FIFO is full. */
   if (len > m->fifo.size)
      len = m->fifo.size;

   wdmks_mic_retire(m);
   avail = m->fifo.used;
   if (avail && avail >= len)
      return avail;

   for (;;)
   {
      bool drained = wdmks_mic_drain(m);
      avail = m->fifo.used;
      if (!drained || avail >= len)
         return avail;
      if (!laps--)
         return avail;
      wdmks_mic_wait(m);
   }
}

static int wdmks_mic_read(void *driver_context, void *mic_context,
      void *buffer, size_t len)
{
   wdmks_mic_driver_t *d    = (wdmks_mic_driver_t*)driver_context;
   wdmks_mic_t        *m    = (wdmks_mic_t*)mic_context;
   unsigned char      *dst  = (unsigned char*)buffer;
   size_t              done = 0;
   unsigned            laps = WDMKS_WAIT_LAPS;

   if (!d || !m || !buffer || m->stream.handle == INVALID_HANDLE_VALUE)
      return -1;

   wdmks_mic_retire(m);
   len -= len % m->out_bytes;
   while (done < len)
   {
      size_t avail = m->fifo.used;
      if (!avail)
      {
         bool drained = wdmks_mic_drain(m);
         avail = m->fifo.used;
         if (!avail && !drained)
            return done ? (int)done : -1;
      }
      if (avail)
      {
         size_t take = len - done;
         if (take > avail)
            take = avail;
         /* Both the request and buffered capture contain whole samples. */
         capture_ring_read(&m->fifo, dst + done, take);
         done += take;
         continue;
      }
      if (d->nonblock || !m->running || !laps--)
         break;
      wdmks_mic_wait(m);
   }
   return (int)done;
}

/* Only the capture reader drains the pin and advances this FIFO.
 * Pausing the pin leaves queued samples intact. Its packet and WaveRT
 * buffers can therefore be reused independently of a FIFO loan. */
static const void *wdmks_mic_borrow(void *context, size_t len)
{
   wdmks_mic_t *m = (wdmks_mic_t*)context;
   if (!m || !len)
      return NULL;
   wdmks_mic_retire(m);
   if (len > m->fifo.used || len > m->fifo.size - m->fifo.first)
      return NULL;
   return m->fifo.buffer + m->fifo.first;
}

static void wdmks_mic_release(void *context, size_t len)
{
   wdmks_mic_t *m = (wdmks_mic_t*)context;
   capture_ring_consume(&m->fifo, len);
}

static bool wdmks_mic_start(void *driver_context, void *mic_context)
{
   wdmks_mic_t *m = (wdmks_mic_t*)mic_context;
   unsigned     i;

   (void)driver_context;
   if (!m || retro_atomic_load_acquire_int(&m->capture_failed))
      return false;
   if (m->running)
      return true;
   if (!m->prepared)
   {
      if (     !wdmks_pin_set_state(&m->stream, RA_KSSTATE_ACQUIRE)
            || !wdmks_pin_set_state(&m->stream, RA_KSSTATE_PAUSE))
         return false;
      m->prepared = true;
   }
   if (m->stream.looped)
      m->rt_have_last = false;
   else
   {
      if (m->retry_capture_packet && !wdmks_mic_requeue(m))
         return false;
      /* Queue destinations while paused so a failed submission cannot
       * leave a partially primed microphone capturing. */
      for (i = 0; i < WDMKS_PACKETS; i++)
         if (!m->packets[i].pending && !wdmks_mic_packet_submit(m, &m->packets[i]))
            return false;
   }
   if (!wdmks_pin_set_state(&m->stream, RA_KSSTATE_RUN))
      return false;
   retro_atomic_store_release_int(&m->discard_pending, 1);
   m->running = true;
   return true;
}

static bool wdmks_mic_stop(void *driver_context, void *mic_context)
{
   wdmks_mic_t *m = (wdmks_mic_t*)mic_context;

   (void)driver_context;
   if (!m)
      return false;
   if (!m->running)
      return true;
   if (!wdmks_pin_set_state(&m->stream, RA_KSSTATE_PAUSE))
      return false;
   m->running = false;
   return true;
}

static bool wdmks_mic_alive(const void *driver_context, const void *mic_context)
{
   const wdmks_mic_t *m = (const wdmks_mic_t*)mic_context;
   (void)driver_context;
   return m && m->running && !retro_atomic_load_acquire_int(&m->capture_failed);
}

static bool wdmks_mic_use_float(const void *driver_context,
      const void *mic_context)
{
   const wdmks_mic_t *m = (const wdmks_mic_t*)mic_context;
   (void)driver_context;
   return m && m->is_float;
}

static void wdmks_mic_close(void *driver_context, void *mic_context)
{
   wdmks_mic_t *m = (wdmks_mic_t*)mic_context;
   bool all_returned;

   (void)driver_context;
   if (!m)
      return;

   if (m->stream.handle != INVALID_HANDLE_VALUE && m->stream.looped)
   {
      wdmks_rt_event_unregister(m->stream.handle, m->rt_event);
      wdmks_pin_close(&m->stream);
   }
   else if (m->stream.handle != INVALID_HANDLE_VALUE)
   {
      wdmks_packets_reclaim(m->stream.handle, m->packets, WDMKS_PACKETS);
      wdmks_pin_close(&m->stream);
   }

   all_returned = wdmks_packets_release(m->packets);
   free(m->fifo.buffer);
   if (m->filter != INVALID_HANDLE_VALUE)
      CloseHandle(m->filter);
   if (all_returned)
      free(m);
}

static bool wdmks_mic_geometry(const wdmks_mic_t *m, unsigned latency,
      size_t *fifo_bytes, size_t *pin_bytes)
{
   uint64_t frames = (uint64_t)latency * m->rate / 1000;
   uint64_t fifo_frames = frames < 64 ? 64 : frames;
   uint64_t pin_frames = fifo_frames;

   if (!m->stream.looped)
   {
      pin_frames = frames / WDMKS_PACKETS;
      if (pin_frames < m->rate / 1000)
         pin_frames = m->rate / 1000;
      if (!pin_frames)
         pin_frames = 1;
   }

   /* The FIFO adds one sentinel byte. The pin takes a ULONG byte count. */
   if (!m->out_bytes || !m->frame_bytes
         || fifo_frames > (SIZE_MAX - 1) / 4 / m->out_bytes
         || pin_frames > UINT32_MAX / m->frame_bytes)
      return false;
   *fifo_bytes = (size_t)fifo_frames * 4 * m->out_bytes;
   *pin_bytes  = (size_t)pin_frames * m->frame_bytes;
   return true;
}

static void *wdmks_mic_open(void *driver_context, const char *device,
      unsigned rate, unsigned latency, unsigned *new_rate)
{
   wdmks_mic_t    *m;
   wdmks_device_t *devices;
   unsigned        count  = 0;
   unsigned        chosen = 0;
   unsigned        i;
   bool            opened = false;

   size_t fifo_bytes, pin_bytes;

   (void)driver_context;
   if (!(devices = wdmks_devices_scan(&count, true)) || !count)
   {
      RARCH_LOG("[WDM-KS] No kernel-streaming capture device.\n");
      wdmks_devices_free(devices, count);
      return NULL;
   }

   if (device && *device)
   {
      bool found = false;
      for (i = 0; i < count; i++)
         if (devices[i].name && string_is_equal(devices[i].name, device))
         {
            chosen = i;
            found  = true;
            break;
         }
      if (!found)
      {
         RARCH_ERR("[WDM-KS] No capture device named \"%s\".\n", device);
         wdmks_devices_free(devices, count);
         return NULL;
      }
   }

   if (!(m = (wdmks_mic_t*)calloc(1, sizeof(*m))))
   {
      wdmks_devices_free(devices, count);
      return NULL;
   }
   retro_atomic_int_init(&m->capture_failed, 0);
   retro_atomic_int_init(&m->discard_pending, 0);
   m->stream.handle = INVALID_HANDLE_VALUE;
   m->filter        = INVALID_HANDLE_VALUE;

   for (i = chosen; i < count && !opened; i++)
   {
      unsigned p, c;

      m->filter = CreateFileW(devices[i].path,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
      if (m->filter == INVALID_HANDLE_VALUE)
      {
         RARCH_WARN("[WDM-KS] \"%s\" would not open: 0x%08lx.\n",
               devices[i].name ? devices[i].name : "unnamed device",
               (unsigned long)GetLastError());
         if (device && *device)
            break;
         continue;
      }

      /* Mono first, since that is what is wanted; stereo folded down
       * where the pin will not capture mono. */
      for (c = 1; c <= 2 && !opened; c++)
         for (p = 0; p < devices[i].pin_count && !opened; p++)
            opened = wdmks_pin_open(m->filter, &devices[i].pins[p],
                  rate, c, devices[i].wavert, GENERIC_READ, &m->stream);

      if (!opened)
      {
         CloseHandle(m->filter);
         m->filter = INVALID_HANDLE_VALUE;
         if (device && *device)
            break;
      }
      else
         RARCH_LOG("[WDM-KS] Capturing from \"%s\".\n",
               devices[i].name ? devices[i].name : "unnamed device");
   }
   wdmks_devices_free(devices, count);

   if (!opened)
   {
      RARCH_ERR("[WDM-KS] No capture pin would take a format.\n");
      free(m);
      return NULL;
   }

   m->rate        = m->stream.fmt.rate;
   m->pin_s32     = !m->stream.fmt.is_float
      && m->stream.fmt.container_bits == 32;
   m->is_float    = m->stream.fmt.is_float || m->pin_s32;
   m->frame_bytes = m->stream.fmt.channels * (m->stream.fmt.container_bits / 8);
   m->out_bytes   = m->stream.fmt.container_bits / 8;
   if (new_rate)
      *new_rate   = m->rate;

   /* The fifo holds several latencies' worth so a late reader loses
    * nothing the device still has to deliver. */
   if (!wdmks_mic_geometry(m, latency, &fifo_bytes, &pin_bytes)
         || !capture_ring_init(&m->fifo, fifo_bytes))
   {
      wdmks_mic_close(NULL, m);
      return NULL;
   }

   if (m->stream.looped)
   {
      ra_ksrtaudio_buffer_t     buf;
      ra_ksrtaudio_hwregister_t reg;
      if (!wdmks_rt_buffer_request(m->stream.handle, pin_bytes, &buf)
            || !buf.ActualBufferSize
            || buf.ActualBufferSize % m->frame_bytes)
      {
         RARCH_ERR("[WDM-KS] The WaveRT capture pin would not start.\n");
         wdmks_mic_close(NULL, m);
         return NULL;
      }
      m->rt_buf     = (unsigned char*)buf.BufferAddress;
      m->rt_size    = (size_t)buf.ActualBufferSize;
      m->rt_ring_marks = 0;
      m->rt_barrier = buf.CallMemoryBarrier ? true : false;
      if (wdmks_rt_register_request(m->stream.handle, &reg))
      {
         m->rt_pos      = (volatile ULONG*)reg.Register;
         m->rt_pos_wide = (reg.Width == 64);
      }
      if (!(m->rt_event = wdmks_rt_event_register(m->stream.handle)))
      {
         RARCH_ERR("[WDM-KS] The WaveRT capture pin offers no"
               " notification event.\n");
         wdmks_mic_close(NULL, m);
         return NULL;
      }
      RARCH_LOG("[WDM-KS] WaveRT capture loop of %u bytes, %u ms;"
            " register %s, event %s.\n",
            (unsigned)m->rt_size,
            (unsigned)(m->rt_size * 1000 / (m->frame_bytes * m->rate)),
            m->rt_pos ? "yes" : "no", m->rt_event ? "yes" : "no");
      return m;
   }

   m->packet_bytes = pin_bytes;
   for (i = 0; i < WDMKS_PACKETS; i++)
   {
      m->packets[i].data = (unsigned char*)calloc(1, m->packet_bytes);
      m->packets[i].overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
      if (!m->packets[i].data || !m->packets[i].overlapped.hEvent)
      {
         wdmks_mic_close(NULL, m);
         return NULL;
      }
   }
   RARCH_LOG("[WDM-KS] Capture: %u packet(s) of %u bytes.\n",
         (unsigned)WDMKS_PACKETS, (unsigned)m->packet_bytes);
   return m;
}

microphone_driver_t microphone_wdmks = {
   wdmks_mic_init,
   wdmks_mic_free,
   wdmks_mic_read,
   "wdmks",
   wdmks_mic_device_list_new,
   wdmks_mic_device_list_free,
   wdmks_mic_open,
   wdmks_mic_close,
   wdmks_mic_alive,
   wdmks_mic_start,
   wdmks_mic_stop,
   wdmks_mic_use_float,
   wdmks_mic_wait_readable,
   wdmks_mic_borrow,
   wdmks_mic_release
};
