/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018 - Krzysztof Haładyn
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

/* The Windows Runtime is reached through its C ABI: every interface is
 * a COM vtable, declared by the SDK's own headers. Their interface IDs
 * are only declared there, never defined for C, so the ones used are
 * defined in this file. */
#ifndef CONST_VTABLE
#define CONST_VTABLE
#endif

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <windows.h>
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>
#include <asyncinfo.h>
#include <windows.foundation.h>
#include <windows.foundation.collections.h>
#include <windows.applicationmodel.h>
#include <windows.applicationmodel.activation.h>
#include <windows.applicationmodel.core.h>
#include <windows.applicationmodel.datatransfer.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.input.h>
#include <windows.graphics.display.h>
#include <windows.graphics.display.core.h>
#include <windows.storage.h>
#include <windows.storage.streams.h>
#include <windows.system.h>
#include <windows.system.profile.h>
#include <windows.system.userprofile.h>
#include <windows.ui.core.h>
#include <windows.ui.input.h>
#include <windows.ui.viewmanagement.h>
#include <gamingdeviceinformation.h>
#include <wincodec.h>
#include <shcore.h>

#include <boolean.h>
#include <compat/strl.h>
#include <encodings/utf.h>
#include <string/stdstring.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

#include "../../command.h"
#include "../../configuration.h"
#include "../../paths.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../frontend/frontend.h"
#include "../../frontend/frontend_driver.h"
#include "../../defaults.h"
#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#include "../../frontend/clipboard.h"
#include "../../gfx/video_defines.h"
#include "../../gfx/video_driver.h"
#include "../../gfx/video_display_server.h"
#include "../../gfx/common/win32_common.h"
#include "../../input/input_driver.h"
#include "../../input/input_keymaps.h"
#include "uwp_func.h"

#define UWP_MAX_TOUCH 16

/* How long a thread that owns a CoreWindow parks between two rounds of
 * its dispatcher while it waits on an asynchronous operation. */
#define UWP_ASYNC_PUMP_US 1000

/* Taken from DirectX UWP samples - on Xbox, everything is scaled 200%,
 * so getting the DPI calculation correct is crucial */
#define UWP_DIPS_TO_PIXELS(dips, dpi) ((float)floor((dips) * (dpi) / 96.0f + 0.5f))

#define UWP_RELEASE(p) \
   if (p) \
      (p)->lpVtbl->Release(p)

#define UWP_STRLEN(lit) ((UINT32)(sizeof(lit) / sizeof(WCHAR) - 1))

/* An activation factory of the runtime class named by a wide literal. */
#define UWP_FACTORY(cls, iid) uwp_get_factory(cls, UWP_STRLEN(cls), iid)

/* How many waits on an asynchronous operation can be under way without
 * one of them allocating its state. */
#define UWP_AWAIT_POOL 4

/* The CoreWindow, lent to the thread that owns it; NULL on any other,
 * which has none. Not counted. */
#define UWP_THREAD_WINDOW() \
   ((uwp_app.window && GetCurrentThreadId() == uwp_app.window_thread) \
    ? uwp_app.window : NULL)

#define UWP_KEY_DOWN(win, key) \
   (uwp_key_state(win, key) & CoreVirtualKeyStates_Down)
#define UWP_KEY_LOCKED(win, key) \
   (uwp_key_state(win, key) & CoreVirtualKeyStates_Locked)

typedef __x_ABI_CWindows_CApplicationModel_CCore_CICoreApplication uwp_ICoreApplication;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CICoreApplication2 uwp_ICoreApplication2;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CICoreApplicationExit uwp_ICoreApplicationExit;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CICoreImmersiveApplication uwp_ICoreImmersiveApplication;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CICoreApplicationView uwp_ICoreApplicationView;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CIFrameworkView uwp_IFrameworkView;
typedef __x_ABI_CWindows_CApplicationModel_CCore_CIFrameworkViewSource uwp_IFrameworkViewSource;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageStatics uwp_IPackageStatics;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage uwp_IPackage;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage2 uwp_IPackage2;
typedef __x_ABI_CWindows_CApplicationModel_CIPackage4 uwp_IPackage4;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageCatalogStatics uwp_IPackageCatalogStatics;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageCatalog uwp_IPackageCatalog;
typedef __x_ABI_CWindows_CApplicationModel_CIPackageInstallingEventArgs uwp_IPackageInstallingEventArgs;
typedef __x_ABI_CWindows_CApplicationModel_CISuspendingEventArgs uwp_ISuspendingEventArgs;
typedef __x_ABI_CWindows_CApplicationModel_CISuspendingOperation uwp_ISuspendingOperation;
typedef __x_ABI_CWindows_CApplicationModel_CISuspendingDeferral uwp_ISuspendingDeferral;
typedef __x_ABI_CWindows_CApplicationModel_CActivation_CIActivatedEventArgs uwp_IActivatedEventArgs;
typedef __x_ABI_CWindows_CApplicationModel_CActivation_CIProtocolActivatedEventArgs uwp_IProtocolActivatedEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CICoreWindow uwp_ICoreWindow;
typedef __x_ABI_CWindows_CUI_CCore_CICoreDispatcher uwp_ICoreDispatcher;
typedef __x_ABI_CWindows_CUI_CCore_CICoreAcceleratorKeys uwp_ICoreAcceleratorKeys;
typedef __x_ABI_CWindows_CUI_CCore_CIAcceleratorKeyEventArgs uwp_IAcceleratorKeyEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CIPointerEventArgs uwp_IPointerEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CIWindowActivatedEventArgs uwp_IWindowActivatedEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CIVisibilityChangedEventArgs uwp_IVisibilityChangedEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CISystemNavigationManagerStatics uwp_ISystemNavigationManagerStatics;
typedef __x_ABI_CWindows_CUI_CCore_CISystemNavigationManager uwp_ISystemNavigationManager;
typedef __x_ABI_CWindows_CUI_CCore_CIBackRequestedEventArgs uwp_IBackRequestedEventArgs;
typedef __x_ABI_CWindows_CUI_CCore_CICoreCursorFactory uwp_ICoreCursorFactory;
typedef __x_ABI_CWindows_CUI_CCore_CICoreCursor uwp_ICoreCursor;
typedef __x_ABI_CWindows_CUI_CCore_CIDispatchedHandler uwp_IDispatchedHandler;
typedef __x_ABI_CWindows_CUI_CInput_CIPointerPoint uwp_IPointerPoint;
typedef __x_ABI_CWindows_CUI_CInput_CIPointerPointProperties uwp_IPointerPointProperties;
typedef __x_ABI_CWindows_CDevices_CInput_CIPointerDevice uwp_IPointerDevice;
typedef __x_ABI_CWindows_CUI_CViewManagement_CIApplicationView uwp_IApplicationView;
typedef __x_ABI_CWindows_CUI_CViewManagement_CIApplicationView2 uwp_IApplicationView2;
typedef __x_ABI_CWindows_CUI_CViewManagement_CIApplicationView3 uwp_IApplicationView3;
typedef __x_ABI_CWindows_CUI_CViewManagement_CIApplicationViewStatics2 uwp_IApplicationViewStatics2;
typedef __x_ABI_CWindows_CUI_CViewManagement_CIApplicationViewStatics3 uwp_IApplicationViewStatics3;
typedef __x_ABI_CWindows_CGraphics_CDisplay_CIDisplayInformationStatics uwp_IDisplayInformationStatics;
typedef __x_ABI_CWindows_CGraphics_CDisplay_CIDisplayInformation uwp_IDisplayInformation;
typedef __x_ABI_CWindows_CGraphics_CDisplay_CCore_CIHdmiDisplayInformationStatics uwp_IHdmiDisplayInformationStatics;
typedef __x_ABI_CWindows_CGraphics_CDisplay_CCore_CIHdmiDisplayInformation uwp_IHdmiDisplayInformation;
typedef __x_ABI_CWindows_CGraphics_CDisplay_CCore_CIHdmiDisplayMode uwp_IHdmiDisplayMode;
typedef __x_ABI_CWindows_CSystem_CILauncherStatics uwp_ILauncherStatics;
typedef __x_ABI_CWindows_CSystem_CProfile_CIAnalyticsInfoStatics uwp_IAnalyticsInfoStatics;
typedef __x_ABI_CWindows_CSystem_CProfile_CIAnalyticsVersionInfo uwp_IAnalyticsVersionInfo;
typedef __x_ABI_CWindows_CSystem_CUserProfile_CIGlobalizationPreferencesStatics uwp_IGlobalizationPreferencesStatics;
typedef __x_ABI_CWindows_CFoundation_CIUriRuntimeClassFactory uwp_IUriRuntimeClassFactory;
typedef __x_ABI_CWindows_CFoundation_CIUriRuntimeClass uwp_IUriRuntimeClass;
typedef __x_ABI_CWindows_CFoundation_CIWwwFormUrlDecoderRuntimeClass uwp_IWwwFormUrlDecoderRuntimeClass;
typedef __x_ABI_CWindows_CFoundation_CIWwwFormUrlDecoderEntry uwp_IWwwFormUrlDecoderEntry;
typedef __x_ABI_CWindows_CFoundation_CIPropertyValue uwp_IPropertyValue;
typedef __x_ABI_CWindows_CFoundation_CIAsyncAction uwp_IAsyncAction;
typedef __x_ABI_CWindows_CStorage_CIApplicationDataStatics uwp_IApplicationDataStatics;
typedef __x_ABI_CWindows_CStorage_CIApplicationData uwp_IApplicationData;
typedef __x_ABI_CWindows_CStorage_CIStorageFolder uwp_IStorageFolder;
typedef __x_ABI_CWindows_CStorage_CIStorageItem uwp_IStorageItem;
typedef __x_ABI_CWindows_CStorage_CIStorageFolderStatics uwp_IStorageFolderStatics;
typedef __x_ABI_CWindows_CDevices_CEnumeration_CIDeviceInformationStatics uwp_IDeviceInformationStatics;
typedef __x_ABI_CWindows_CDevices_CEnumeration_CIDeviceInformationStatics2 uwp_IDeviceInformationStatics2;
typedef __x_ABI_CWindows_CDevices_CEnumeration_CIDeviceInformation uwp_IDeviceInformation;
typedef __x_ABI_CWindows_CApplicationModel_CDataTransfer_CIClipboardStatics uwp_IClipboardStatics;
typedef __x_ABI_CWindows_CApplicationModel_CDataTransfer_CIDataPackageView uwp_IDataPackageView;
typedef __x_ABI_CWindows_CApplicationModel_CDataTransfer_CIDataPackage uwp_IDataPackage;
typedef __x_ABI_CWindows_CApplicationModel_CDataTransfer_CIStandardDataFormatsStatics uwp_IStandardDataFormatsStatics;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference uwp_IRandomAccessStreamReference;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamWithContentType uwp_IRandomAccessStreamWithContentType;
typedef __FITypedEventHandler_2_Windows__CApplicationModel__CCore__CCoreApplicationView_Windows__CApplicationModel__CActivation__CIActivatedEventArgs uwp_H_Activated;
typedef __FIEventHandler_1_Windows__CApplicationModel__CSuspendingEventArgs uwp_H_Suspending;
typedef __FIEventHandler_1_Windows__CApplicationModel__CEnteredBackgroundEventArgs uwp_H_EnteredBackground;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CWindowSizeChangedEventArgs uwp_H_SizeChanged;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CVisibilityChangedEventArgs uwp_H_VisibilityChanged;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CWindowActivatedEventArgs uwp_H_WindowActivated;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CCoreWindowEventArgs uwp_H_WindowClosed;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CPointerEventArgs uwp_H_Pointer;
typedef __FITypedEventHandler_2_Windows__CUI__CCore__CCoreDispatcher_Windows__CUI__CCore__CAcceleratorKeyEventArgs uwp_H_AcceleratorKey;
typedef __FIEventHandler_1_Windows__CUI__CCore__CBackRequestedEventArgs uwp_H_BackRequested;
typedef __FITypedEventHandler_2_Windows__CGraphics__CDisplay__CDisplayInformation_IInspectable uwp_H_DisplayInfo;
typedef __FITypedEventHandler_2_Windows__CApplicationModel__CPackageCatalog_Windows__CApplicationModel__CPackageInstallingEventArgs uwp_H_PackageInstalling;
typedef __FIVectorView_1_Windows__CFoundation__CIWwwFormUrlDecoderEntry uwp_V_UrlDecoderEntry;
typedef __FIVectorView_1_Windows__CApplicationModel__CPackage uwp_V_Package;
typedef __FIVectorView_1_HSTRING uwp_V_String;
typedef __FIVectorView_1_Windows__CDevices__CEnumeration__CDeviceInformation uwp_V_DeviceInformation;
typedef __FIVectorView_1_Windows__CStorage__CIStorageItem uwp_V_StorageItem;
typedef __FIMapView_2_HSTRING_IInspectable uwp_M_StringInspectable;

static const GUID uwp_iid_ICoreApplication =
   {0x0aacf7a4,0x5e1d,0x49df,{0x80,0x34,0xfb,0x6a,0x68,0xbc,0x5e,0xd1}};
static const GUID uwp_iid_ICoreApplication2 =
   {0x998681fb,0x1ab6,0x4b7f,{0xbe,0x4a,0x9a,0x06,0x45,0x22,0x4c,0x04}};
static const GUID uwp_iid_ICoreApplicationExit =
   {0xcf86461d,0x261e,0x4b72,{0x9a,0xcd,0x44,0xed,0x2a,0xce,0x6a,0x29}};
static const GUID uwp_iid_ICoreImmersiveApplication =
   {0x1ada0e3e,0xe4a2,0x4123,{0xb4,0x51,0xdc,0x96,0xbf,0x80,0x04,0x19}};
static const GUID uwp_iid_IFrameworkView =
   {0xfaab5cd0,0x8924,0x45ac,{0xad,0x0f,0xa0,0x8f,0xae,0x5d,0x03,0x24}};
static const GUID uwp_iid_IFrameworkViewSource =
   {0xcd770614,0x65c4,0x426c,{0x94,0x94,0x34,0xfc,0x43,0x55,0x48,0x62}};
static const GUID uwp_iid_IPackageStatics =
   {0x4e534bdf,0x2960,0x4878,{0x97,0xa4,0x96,0x24,0xde,0xb7,0x2f,0x2d}};
static const GUID uwp_iid_IPackage2 =
   {0xa6612fb6,0x7688,0x4ace,{0x95,0xfb,0x35,0x95,0x38,0xe7,0xaa,0x01}};
static const GUID uwp_iid_IPackage4 =
   {0x65aed1ae,0xb95b,0x450c,{0x88,0x2b,0x62,0x55,0x18,0x7f,0x39,0x7e}};
static const GUID uwp_iid_IPackageCatalogStatics =
   {0xa18c9696,0xe65b,0x4634,{0xba,0x21,0x5e,0x63,0xeb,0x72,0x44,0xa7}};
static const GUID uwp_iid_IProtocolActivatedEventArgs =
   {0x6095f4dd,0xb7c0,0x46ab,{0x81,0xfe,0xd9,0x0f,0x36,0xd0,0x0d,0x24}};
static const GUID uwp_iid_ICoreAcceleratorKeys =
   {0x9ffdf7f5,0xb8c9,0x4ef0,{0xb7,0xd2,0x1d,0xe6,0x26,0x56,0x1f,0xc8}};
static const GUID uwp_iid_ISystemNavigationManagerStatics =
   {0xdc52b5ce,0xbee0,0x4305,{0x8c,0x54,0x68,0x22,0x8e,0xd6,0x83,0xb5}};
static const GUID uwp_iid_ICoreCursorFactory =
   {0xf6359621,0xa79d,0x4ed3,{0x8c,0x32,0xa9,0xef,0x9d,0x6b,0x76,0xa4}};
static const GUID uwp_iid_IDispatchedHandler =
   {0xd1f276c4,0x98d8,0x4636,{0xbf,0x49,0xeb,0x79,0x50,0x75,0x48,0xe9}};
static const GUID uwp_iid_IApplicationView2 =
   {0xe876b196,0xa545,0x40dc,{0xb5,0x94,0x45,0x0c,0xba,0x68,0xcc,0x00}};
static const GUID uwp_iid_IApplicationView3 =
   {0x903c9ce5,0x793a,0x4fdf,{0xa2,0xb2,0xaf,0x1a,0xc2,0x1e,0x31,0x08}};
static const GUID uwp_iid_IApplicationViewStatics2 =
   {0xaf338ae5,0xcf64,0x423c,{0x85,0xe5,0xf3,0xe7,0x24,0x48,0xfb,0x23}};
static const GUID uwp_iid_IApplicationViewStatics3 =
   {0xa28d7594,0x8c41,0x4e13,{0x97,0x19,0x51,0x64,0x79,0x6f,0xe4,0xc7}};
static const GUID uwp_iid_IDisplayInformationStatics =
   {0xc6a02a6c,0xd452,0x44dc,{0xba,0x07,0x96,0xf3,0xc6,0xad,0xf9,0xd1}};
static const GUID uwp_iid_IHdmiDisplayInformationStatics =
   {0x6ce6b260,0xf42a,0x4a15,{0x91,0x4c,0x7b,0x8e,0x2a,0x5a,0x65,0xdf}};
static const GUID uwp_iid_ILauncherStatics =
   {0x277151c3,0x9e3e,0x42f6,{0x91,0xa4,0x5d,0xfd,0xeb,0x23,0x24,0x51}};
static const GUID uwp_iid_IAnalyticsInfoStatics =
   {0x1d5ee066,0x188d,0x5ba9,{0x43,0x87,0xac,0xae,0xb0,0xe7,0xe3,0x05}};
static const GUID uwp_iid_IGlobalizationPreferencesStatics =
   {0x01bf4326,0xed37,0x4e96,{0xb0,0xe9,0xc1,0x34,0x0d,0x1e,0xa1,0x58}};
static const GUID uwp_iid_IUriRuntimeClassFactory =
   {0x44a9796f,0x723e,0x4fdf,{0xa2,0x18,0x03,0x3e,0x75,0xb0,0xc0,0x84}};
static const GUID uwp_iid_IPropertyValue =
   {0x4bd682dd,0x7554,0x40e9,{0x9a,0x9b,0x82,0x65,0x4e,0xde,0x7e,0x62}};
static const GUID uwp_iid_IAsyncActionCompletedHandler =
   {0xa4ed5c81,0x76c9,0x40bd,{0x8b,0xe6,0xb1,0xd9,0x0f,0xb2,0x0a,0xe7}};
static const GUID uwp_iid_IApplicationDataStatics =
   {0x5612147b,0xe843,0x45e3,{0x94,0xd8,0x06,0x16,0x9e,0x3c,0x8e,0x17}};
static const GUID uwp_iid_IStorageItem =
   {0x4207a996,0xca2f,0x42f7,{0xbd,0xe8,0x8b,0x10,0x45,0x7a,0x7f,0x30}};
static const GUID uwp_iid_IStorageFolderStatics =
   {0x08f327ff,0x85d5,0x48b9,{0xae,0xe9,0x28,0x51,0x1e,0x33,0x9f,0x9f}};
static const GUID uwp_iid_IDeviceInformationStatics =
   {0xc17f100e,0x3a46,0x4a78,{0x80,0x13,0x76,0x9d,0xc9,0xb9,0x73,0x90}};
static const GUID uwp_iid_IDeviceInformationStatics2 =
   {0x493b4f34,0xa84f,0x45fd,{0x91,0x67,0x15,0xd1,0xcb,0x1b,0xd1,0xf9}};
static const GUID uwp_iid_IClipboardStatics =
   {0xc627e291,0x34e2,0x4963,{0x8e,0xed,0x93,0xcb,0xb0,0xea,0x3d,0x70}};
static const GUID uwp_iid_IDataPackage =
   {0x61ebf5c7,0xefea,0x4346,{0x95,0x54,0x98,0x1d,0x7e,0x19,0x8f,0xfe}};
static const GUID uwp_iid_IStandardDataFormatsStatics =
   {0x7ed681a1,0xa880,0x40c9,{0xb4,0xed,0x0b,0xee,0x1e,0x15,0xf5,0x49}};
static const GUID uwp_iid_H_Activated =
   {0xcf193a96,0xeb13,0x5e3b,{0x8b,0xdf,0x87,0xb6,0xef,0xae,0x83,0x39}};
static const GUID uwp_iid_H_Suspending =
   {0x338579bf,0x1a35,0x5cc4,{0xa6,0x22,0xa6,0xf3,0x84,0xfd,0x89,0x2c}};
static const GUID uwp_iid_H_EnteredBackground =
   {0xe0739c32,0xfc14,0x5361,{0xa8,0xb3,0x08,0x09,0x69,0x9f,0xbc,0xbd}};
static const GUID uwp_iid_H_SizeChanged =
   {0x318dbb67,0x4089,0x5690,{0x90,0x40,0x1d,0x45,0x4f,0xb2,0xf6,0x86}};
static const GUID uwp_iid_H_VisibilityChanged =
   {0x14b7f692,0x5583,0x52a1,{0xaa,0x42,0xfc,0x18,0x43,0xc0,0xf7,0x48}};
static const GUID uwp_iid_H_WindowActivated =
   {0x26a73b35,0xa7f9,0x52db,{0x88,0xd6,0x15,0x72,0x6d,0xeb,0x25,0x23}};
static const GUID uwp_iid_H_WindowClosed =
   {0xd08e4f66,0x3457,0x57f2,{0xba,0x0c,0xcb,0x34,0x71,0x33,0xbd,0x15}};
static const GUID uwp_iid_H_Pointer =
   {0x420e1bb6,0xe99d,0x5e64,{0x8e,0x25,0x07,0x46,0x7e,0x3c,0xae,0x9e}};
static const GUID uwp_iid_H_AcceleratorKey =
   {0x136dff0d,0xf7e8,0x5153,{0xb3,0x1c,0x86,0x39,0x0c,0x70,0x18,0x80}};
static const GUID uwp_iid_H_BackRequested =
   {0xca821060,0x002b,0x526d,{0x81,0x22,0x98,0x26,0x30,0xd7,0xcd,0xbe}};
static const GUID uwp_iid_H_DisplayInfo =
   {0x86c4f619,0x67b6,0x51c7,{0xb3,0x0d,0xd8,0xcf,0x13,0x62,0x53,0x27}};
static const GUID uwp_iid_H_PackageInstalling =
   {0xa8a900c6,0xda0b,0x5bcc,{0xa7,0x1a,0xbe,0x0b,0x92,0x65,0xd8,0x7a}};
static const GUID uwp_iid_C_StorageFolder =
   {0xc211026e,0x9e63,0x5452,{0xba,0x54,0x3a,0x07,0xd6,0xa9,0x68,0x74}};
static const GUID uwp_iid_C_Boolean =
   {0xc1d3d1a2,0xae17,0x5a5f,{0xb5,0xa2,0xbd,0xcc,0x88,0x44,0x88,0x9a}};
static const GUID uwp_iid_C_String =
   {0xb79a741f,0x7fb5,0x50ae,{0x9e,0x99,0x91,0x12,0x01,0xec,0x3d,0x41}};
static const GUID uwp_iid_C_DeviceCollection =
   {0x4a458732,0x527e,0x5c73,{0x9a,0x68,0xa7,0x3d,0xa3,0x70,0xf7,0x82}};
static const GUID uwp_iid_C_StorageItems =
   {0x51436e75,0xace1,0x5a68,{0xb2,0x60,0xf8,0x43,0xb8,0x46,0xf0,0xdb}};
static const GUID uwp_iid_C_StreamReference =
   {0x3d203732,0xded7,0x5d32,{0x87,0xe6,0xc1,0x79,0x78,0x1f,0x79,0x1f}};
static const GUID uwp_iid_C_StreamWithContentType =
   {0x3dddecf4,0x1d39,0x58e8,{0x83,0xb1,0xdb,0xed,0x54,0x1c,0x7f,0x35}};
static const GUID uwp_iid_V_UrlDecoderEntry =
   {0xb1f00d3b,0x1f06,0x5117,{0x93,0xea,0x2a,0x0d,0x79,0x11,0x67,0x01}};

typedef struct uwp_handler uwp_handler_t;
typedef struct uwp_await uwp_await_t;
typedef struct uwp_async_op uwp_async_op_t;
typedef struct uwp_display_query uwp_display_query_t;

/* Every event handler delegate has this shape: IUnknown and an Invoke
 * that takes the sender and the event's arguments. */
struct uwp_handler_vtbl
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(uwp_handler_t*, REFIID, void**);
   ULONG   (STDMETHODCALLTYPE *AddRef)(uwp_handler_t*);
   ULONG   (STDMETHODCALLTYPE *Release)(uwp_handler_t*);
   HRESULT (STDMETHODCALLTYPE *Invoke)(uwp_handler_t*, void*, void*);
};

/* The handlers live as long as the process: they are not counted. */
struct uwp_handler
{
   const struct uwp_handler_vtbl *lpVtbl;
   const GUID *iid;
   void (*fn)(void *sender, void *args);
};

/* The completion delegate of an asynchronous operation or action. */
struct uwp_await_vtbl
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(uwp_await_t*, REFIID, void**);
   ULONG   (STDMETHODCALLTYPE *AddRef)(uwp_await_t*);
   ULONG   (STDMETHODCALLTYPE *Release)(uwp_await_t*);
   HRESULT (STDMETHODCALLTYPE *Invoke)(uwp_await_t*, void*, AsyncStatus);
};

/* The operation may still hold the delegate after the waiter has
 * returned, so the waiter's state is counted and outlives the wait: a
 * slot of uwp_await_pool, or an allocation when all of them are held. */
struct uwp_await
{
   const struct uwp_await_vtbl *lpVtbl;
   const GUID *iid;
   retro_eventcount_t ec;
   retro_atomic_int_t refs;
   retro_atomic_int_t done;
   retro_atomic_int_t claimed;   /* a pool slot in use */
   int status;
   bool pooled;
   bool ec_ready;                /* a pool slot's ec, made on first use */
};

/* IAsyncOperation<T> has one layout whatever T is, and IAsyncAction
 * shares it up to GetResults(), which takes no result there. */
struct uwp_async_op_vtbl
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(uwp_async_op_t*, REFIID, void**);
   ULONG   (STDMETHODCALLTYPE *AddRef)(uwp_async_op_t*);
   ULONG   (STDMETHODCALLTYPE *Release)(uwp_async_op_t*);
   HRESULT (STDMETHODCALLTYPE *GetIids)(uwp_async_op_t*, ULONG*, IID**);
   HRESULT (STDMETHODCALLTYPE *GetRuntimeClassName)(uwp_async_op_t*, HSTRING*);
   HRESULT (STDMETHODCALLTYPE *GetTrustLevel)(uwp_async_op_t*, TrustLevel*);
   HRESULT (STDMETHODCALLTYPE *put_Completed)(uwp_async_op_t*, uwp_await_t*);
   HRESULT (STDMETHODCALLTYPE *get_Completed)(uwp_async_op_t*, uwp_await_t**);
   HRESULT (STDMETHODCALLTYPE *GetResults)(uwp_async_op_t*, void*);
};

struct uwp_async_op
{
   const struct uwp_async_op_vtbl *lpVtbl;
};

/* A DispatchedHandler that reads the display on the thread that owns
 * the CoreWindow, and carries the answer back. */
struct uwp_display_query_vtbl
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(uwp_display_query_t*, REFIID, void**);
   ULONG   (STDMETHODCALLTYPE *AddRef)(uwp_display_query_t*);
   ULONG   (STDMETHODCALLTYPE *Release)(uwp_display_query_t*);
   HRESULT (STDMETHODCALLTYPE *Invoke)(uwp_display_query_t*);
};

struct uwp_display_query
{
   const struct uwp_display_query_vtbl *lpVtbl;
   retro_atomic_int_t refs;
   unsigned dims;       /* VIDEO_SCALE_PACK, 0 if it could not be read */
   float refresh_rate;
   float dpi;
};

enum uwp_handler_id
{
   UWP_HANDLER_ACTIVATED = 0,
   UWP_HANDLER_SUSPENDING,
   UWP_HANDLER_ENTERED_BACKGROUND,
   UWP_HANDLER_SIZE_CHANGED,
   UWP_HANDLER_VISIBILITY_CHANGED,
   UWP_HANDLER_WINDOW_ACTIVATED,
   UWP_HANDLER_WINDOW_CLOSED,
   UWP_HANDLER_POINTER,
   UWP_HANDLER_ACCELERATOR_KEY,
   UWP_HANDLER_DISPLAY_CHANGED,
   UWP_HANDLER_BACK_REQUESTED,
   UWP_HANDLER_PACKAGE_INSTALLING,
   UWP_HANDLER_LAST
};

struct uwp_input_pointer
{
   int id;
   uint32_t pos;        /* x, y in the viewport: VIDEO_POS_PACK */
   uint32_t full_pos;   /* x, y in the whole screen */
   bool in_contact;
};

struct uwp_input_state
{
   struct uwp_input_pointer touch[UWP_MAX_TOUCH]; /* int alignment */
   unsigned touch_count;
   int16_t mouse_screen_x;
   int16_t mouse_screen_y;
   int16_t mouse_rel_x;
   int16_t mouse_rel_y;
   int16_t mouse_wheel_left;
   int16_t mouse_wheel_up;
   bool mouse_left;
   bool mouse_right;
   bool mouse_middle;
   bool mouse_button4;
   bool mouse_button5;
};

/* The application: one view, one window, for the life of the process. */
struct uwp_app
{
   uwp_handler_t handlers[UWP_HANDLER_LAST];
   uwp_ICoreWindow *window;
   uwp_ICoreDispatcher *dispatcher;
   uwp_IDisplayInformation *display_info;
   uwp_IPackageCatalog *package_catalog;
   HSTRING launch_on_exit;
   DWORD window_thread;     /* the thread window and dispatcher belong to */
   unsigned display_dims;   /* VIDEO_SCALE_PACK, 0 until read */
   float display_dpi;       /* 0 until read, and when the display changes */
   bool is_xbox;
   bool initialized;
   bool window_closed;
   bool window_visible;
   bool window_focused;
   bool window_resized;
   bool launch_on_exit_shutdown;
   bool had_left_shift;
   bool had_right_shift;
};

static HRESULT STDMETHODCALLTYPE uwp_handler_query_interface(
      uwp_handler_t *self, REFIID riid, void **out);
static ULONG STDMETHODCALLTYPE uwp_handler_add_ref(uwp_handler_t *self);
static ULONG STDMETHODCALLTYPE uwp_handler_release(uwp_handler_t *self);
static HRESULT STDMETHODCALLTYPE uwp_handler_invoke(
      uwp_handler_t *self, void *sender, void *args);

static HRESULT STDMETHODCALLTYPE uwp_await_query_interface(
      uwp_await_t *self, REFIID riid, void **out);
static ULONG STDMETHODCALLTYPE uwp_await_add_ref(uwp_await_t *self);
static ULONG STDMETHODCALLTYPE uwp_await_release(uwp_await_t *self);
static HRESULT STDMETHODCALLTYPE uwp_await_invoke(
      uwp_await_t *self, void *op, AsyncStatus status);

static HRESULT STDMETHODCALLTYPE uwp_display_query_query_interface(
      uwp_display_query_t *self, REFIID riid, void **out);
static ULONG STDMETHODCALLTYPE uwp_display_query_add_ref(
      uwp_display_query_t *self);
static ULONG STDMETHODCALLTYPE uwp_display_query_release(
      uwp_display_query_t *self);
static HRESULT STDMETHODCALLTYPE uwp_display_query_invoke(
      uwp_display_query_t *self);

static HRESULT STDMETHODCALLTYPE uwp_view_query_interface(
      uwp_IFrameworkView *self, REFIID riid, void **out);
static ULONG STDMETHODCALLTYPE uwp_view_add_ref(uwp_IFrameworkView *self);
static ULONG STDMETHODCALLTYPE uwp_view_release(uwp_IFrameworkView *self);
static HRESULT STDMETHODCALLTYPE uwp_view_get_iids(
      uwp_IFrameworkView *self, ULONG *count, IID **iids);
static HRESULT STDMETHODCALLTYPE uwp_view_get_runtime_class_name(
      uwp_IFrameworkView *self, HSTRING *name);
static HRESULT STDMETHODCALLTYPE uwp_view_get_trust_level(
      uwp_IFrameworkView *self, TrustLevel *level);
static HRESULT STDMETHODCALLTYPE uwp_view_initialize(
      uwp_IFrameworkView *self, uwp_ICoreApplicationView *view);
static HRESULT STDMETHODCALLTYPE uwp_view_set_window(
      uwp_IFrameworkView *self, uwp_ICoreWindow *window);
static HRESULT STDMETHODCALLTYPE uwp_view_load(
      uwp_IFrameworkView *self, HSTRING entry_point);
static HRESULT STDMETHODCALLTYPE uwp_view_run(uwp_IFrameworkView *self);
static HRESULT STDMETHODCALLTYPE uwp_view_uninitialize(
      uwp_IFrameworkView *self);

static HRESULT STDMETHODCALLTYPE uwp_source_query_interface(
      uwp_IFrameworkViewSource *self, REFIID riid, void **out);
static ULONG STDMETHODCALLTYPE uwp_source_add_ref(
      uwp_IFrameworkViewSource *self);
static ULONG STDMETHODCALLTYPE uwp_source_release(
      uwp_IFrameworkViewSource *self);
static HRESULT STDMETHODCALLTYPE uwp_source_get_iids(
      uwp_IFrameworkViewSource *self, ULONG *count, IID **iids);
static HRESULT STDMETHODCALLTYPE uwp_source_get_runtime_class_name(
      uwp_IFrameworkViewSource *self, HSTRING *name);
static HRESULT STDMETHODCALLTYPE uwp_source_get_trust_level(
      uwp_IFrameworkViewSource *self, TrustLevel *level);
static HRESULT STDMETHODCALLTYPE uwp_source_create_view(
      uwp_IFrameworkViewSource *self, uwp_IFrameworkView **view);

static void frontend_uwp_env_get(int *argc, char *argv[],
      void *args, void *params_data);
static void frontend_uwp_init(void *data);
static size_t frontend_uwp_get_os(char *s, size_t len, int *major, int *minor);
static enum frontend_architecture frontend_uwp_get_arch(void);
static enum frontend_powerstate frontend_uwp_get_powerstate(
      int *seconds, int *percent);
static int frontend_uwp_parse_drive_list(void *data, bool load_content);
static const char *frontend_uwp_get_cpu_model_name(void);
static enum retro_language frontend_uwp_get_language(void);
static enum rarch_display_type frontend_uwp_get_display_type(void);
#ifdef HAVE_DYNAMIC
static const char *frontend_uwp_core_name(bool salamander);
#endif

static void *uwp_display_server_init(void);
static void uwp_display_server_destroy(void *data);
static float uwp_display_server_get_refresh_rate(void *data);
static void uwp_display_server_get_video_output_size(void *data,
      unsigned *dims, char *s, size_t len);
static bool uwp_display_server_get_metrics(void *data,
      enum display_metric_types type, float *value);

static void *uwp_input_init(const char *joypad_driver);
static void uwp_input_poll(void *data);
static int16_t uwp_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned index, unsigned id);
static void uwp_input_free(void *data);
static uint64_t uwp_input_get_capabilities(void *data);
static void uwp_input_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down);
static unsigned uwp_input_bind_mouse_buttons(void *data, unsigned port);

static const GUID uwp_iid_IUnknown =
   {0x00000000,0x0000,0x0000,{0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};
static const GUID uwp_iid_IInspectable =
   {0xaf86e2e0,0xb12d,0x4c6a,{0x9c,0x5a,0xd7,0xaa,0x65,0x10,0x1e,0x90}};
static const GUID uwp_iid_IAgileObject =
   {0x94ea2b94,0xe9cc,0x49e0,{0xc0,0xff,0xee,0x64,0xca,0x8f,0x5b,0x90}};
static const GUID uwp_iid_IStream =
   {0x0000000c,0x0000,0x0000,{0xc0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}};

/* The Windows Imaging Component: its factory, and BGRA of 32 bits */
static const GUID uwp_clsid_WICImagingFactory =
   {0x317d06e8,0x5f24,0x433d,{0xbd,0xf7,0x79,0xce,0x68,0xd8,0xab,0xc2}};
static const GUID uwp_iid_IWICImagingFactory =
   {0xec5ec8a9,0xc395,0x4314,{0x9c,0x77,0x54,0xd7,0xa9,0x35,0xff,0x70}};
static const GUID uwp_wic_format_bgra =
   {0x6fddc324,0x4e03,0x4bfe,{0xb1,0x85,0x3d,0x77,0x76,0x8d,0xc9,0x0f}};

static const struct uwp_handler_vtbl uwp_handler_vtbl =
{
   uwp_handler_query_interface,
   uwp_handler_add_ref,
   uwp_handler_release,
   uwp_handler_invoke
};

static const struct uwp_await_vtbl uwp_await_vtbl =
{
   uwp_await_query_interface,
   uwp_await_add_ref,
   uwp_await_release,
   uwp_await_invoke
};

static const struct uwp_display_query_vtbl uwp_display_query_vtbl =
{
   uwp_display_query_query_interface,
   uwp_display_query_add_ref,
   uwp_display_query_release,
   uwp_display_query_invoke
};

static const __x_ABI_CWindows_CApplicationModel_CCore_CIFrameworkViewVtbl
   uwp_view_vtbl =
{
   uwp_view_query_interface,
   uwp_view_add_ref,
   uwp_view_release,
   uwp_view_get_iids,
   uwp_view_get_runtime_class_name,
   uwp_view_get_trust_level,
   uwp_view_initialize,
   uwp_view_set_window,
   uwp_view_load,
   uwp_view_run,
   uwp_view_uninitialize
};

static const __x_ABI_CWindows_CApplicationModel_CCore_CIFrameworkViewSourceVtbl
   uwp_source_vtbl =
{
   uwp_source_query_interface,
   uwp_source_add_ref,
   uwp_source_release,
   uwp_source_get_iids,
   uwp_source_get_runtime_class_name,
   uwp_source_get_trust_level,
   uwp_source_create_view
};

/* The view and its source are not counted either: there is one of
 * each, and CoreApplication holds them until the process ends. */
static uwp_IFrameworkView uwp_view               = { &uwp_view_vtbl };
static uwp_IFrameworkViewSource uwp_view_source  = { &uwp_source_vtbl };

static struct uwp_app uwp_app;
static uwp_await_t uwp_await_pool[UWP_AWAIT_POOL];
static struct uwp_input_state uwp_current_input;
static struct uwp_input_state uwp_next_input;
static char uwp_cpu_model_name[128];

char uwp_dir_install[DIR_MAX_LENGTH]  = { 0 };
char uwp_dir_data[DIR_MAX_LENGTH]     = { 0 };
char uwp_device_family[128]           = { 0 };

/* Some keys are unavailable in the VirtualKey enum (wtf) but the old-style
 * constants work */
static const struct rarch_key_map rarch_key_map_uwp[] = {
   { VirtualKey_Back, RETROK_BACKSPACE },
   { VirtualKey_Tab, RETROK_TAB },
   { VirtualKey_Clear, RETROK_CLEAR },
   { VirtualKey_Enter, RETROK_RETURN },
   { VirtualKey_Pause, RETROK_PAUSE },
   { VirtualKey_Escape, RETROK_ESCAPE },
   { VirtualKey_ModeChange, RETROK_MODE },
   { VirtualKey_Space, RETROK_SPACE },
   { VirtualKey_PageUp, RETROK_PAGEUP },
   { VirtualKey_PageDown, RETROK_PAGEDOWN },
   { VirtualKey_End, RETROK_END },
   { VirtualKey_Home, RETROK_HOME },
   { VirtualKey_Left, RETROK_LEFT },
   { VirtualKey_Up, RETROK_UP },
   { VirtualKey_Right, RETROK_RIGHT },
   { VirtualKey_Down, RETROK_DOWN },
   { VirtualKey_Print, RETROK_PRINT },
   { VirtualKey_Insert, RETROK_INSERT },
   { VirtualKey_Delete, RETROK_DELETE },
   { VirtualKey_Help, RETROK_HELP },
   { VirtualKey_Number0, RETROK_0 },
   { VirtualKey_Number1, RETROK_1 },
   { VirtualKey_Number2, RETROK_2 },
   { VirtualKey_Number3, RETROK_3 },
   { VirtualKey_Number4, RETROK_4 },
   { VirtualKey_Number5, RETROK_5 },
   { VirtualKey_Number6, RETROK_6 },
   { VirtualKey_Number7, RETROK_7 },
   { VirtualKey_Number8, RETROK_8 },
   { VirtualKey_Number9, RETROK_9 },
   { VirtualKey_A, RETROK_a },
   { VirtualKey_B, RETROK_b },
   { VirtualKey_C, RETROK_c },
   { VirtualKey_D, RETROK_d },
   { VirtualKey_E, RETROK_e },
   { VirtualKey_F, RETROK_f },
   { VirtualKey_G, RETROK_g },
   { VirtualKey_H, RETROK_h },
   { VirtualKey_I, RETROK_i },
   { VirtualKey_J, RETROK_j },
   { VirtualKey_K, RETROK_k },
   { VirtualKey_L, RETROK_l },
   { VirtualKey_M, RETROK_m },
   { VirtualKey_N, RETROK_n },
   { VirtualKey_O, RETROK_o },
   { VirtualKey_P, RETROK_p },
   { VirtualKey_Q, RETROK_q },
   { VirtualKey_R, RETROK_r },
   { VirtualKey_S, RETROK_s },
   { VirtualKey_T, RETROK_t },
   { VirtualKey_U, RETROK_u },
   { VirtualKey_V, RETROK_v },
   { VirtualKey_W, RETROK_w },
   { VirtualKey_X, RETROK_x },
   { VirtualKey_Y, RETROK_y },
   { VirtualKey_Z, RETROK_z },
   { VirtualKey_LeftWindows, RETROK_LSUPER },
   { VirtualKey_RightWindows, RETROK_RSUPER },
   { VirtualKey_Application, RETROK_MENU },
   { VirtualKey_NumberPad0, RETROK_KP0 },
   { VirtualKey_NumberPad1, RETROK_KP1 },
   { VirtualKey_NumberPad2, RETROK_KP2 },
   { VirtualKey_NumberPad3, RETROK_KP3 },
   { VirtualKey_NumberPad4, RETROK_KP4 },
   { VirtualKey_NumberPad5, RETROK_KP5 },
   { VirtualKey_NumberPad6, RETROK_KP6 },
   { VirtualKey_NumberPad7, RETROK_KP7 },
   { VirtualKey_NumberPad8, RETROK_KP8 },
   { VirtualKey_NumberPad9, RETROK_KP9 },
   { VirtualKey_Multiply, RETROK_KP_MULTIPLY },
   { VirtualKey_Add, RETROK_KP_PLUS },
   { VirtualKey_Subtract, RETROK_KP_MINUS },
   { VirtualKey_Decimal, RETROK_KP_PERIOD },
   { VirtualKey_Divide, RETROK_KP_DIVIDE },
   { VirtualKey_F1, RETROK_F1 },
   { VirtualKey_F2, RETROK_F2 },
   { VirtualKey_F3, RETROK_F3 },
   { VirtualKey_F4, RETROK_F4 },
   { VirtualKey_F5, RETROK_F5 },
   { VirtualKey_F6, RETROK_F6 },
   { VirtualKey_F7, RETROK_F7 },
   { VirtualKey_F8, RETROK_F8 },
   { VirtualKey_F9, RETROK_F9 },
   { VirtualKey_F10, RETROK_F10 },
   { VirtualKey_F11, RETROK_F11 },
   { VirtualKey_F12, RETROK_F12 },
   { VirtualKey_F13, RETROK_F13 },
   { VirtualKey_F14, RETROK_F14 },
   { VirtualKey_F15, RETROK_F15 },
   { VirtualKey_NumberKeyLock, RETROK_NUMLOCK },
   { VirtualKey_Scroll, RETROK_SCROLLOCK },
   { VirtualKey_LeftShift, RETROK_LSHIFT },
   { VirtualKey_RightShift, RETROK_RSHIFT },
   { VirtualKey_LeftControl, RETROK_LCTRL },
   { VirtualKey_RightControl, RETROK_RCTRL },
   { VirtualKey_LeftMenu, RETROK_LALT },
   { VirtualKey_RightMenu, RETROK_RALT },
   { VirtualKey_CapitalLock, RETROK_CAPSLOCK },
   { VK_OEM_1, RETROK_SEMICOLON },
   { VK_OEM_PLUS, RETROK_EQUALS },
   { VK_OEM_COMMA, RETROK_COMMA },
   { VK_OEM_MINUS, RETROK_MINUS },
   { VK_OEM_PERIOD, RETROK_PERIOD },
   { VK_OEM_2, RETROK_SLASH },
   { VK_OEM_3, RETROK_BACKQUOTE },
   { VK_OEM_4, RETROK_LEFTBRACKET },
   { VK_OEM_5, RETROK_BACKSLASH },
   { VK_OEM_6, RETROK_RIGHTBRACKET },
   { VK_OEM_7, RETROK_QUOTE },
   { 0, RETROK_UNKNOWN }
};

const video_display_server_t dispserv_uwp = {
   uwp_display_server_init,
   uwp_display_server_destroy,
   NULL, /* set_window_opacity */
   NULL, /* set_window_progress */
   NULL, /* set_window_decorations */
   NULL, /* set_resolution */
   NULL, /* get_resolution_list */
   NULL, /* get_output_options */
   NULL, /* set_screen_orientation */
   NULL, /* get_screen_orientation */
   uwp_display_server_get_refresh_rate,
   uwp_display_server_get_video_output_size,
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   uwp_display_server_get_metrics,
   NULL, /* get_flags */
   NULL, /* get_scanline */
   NULL, /* wait_vblank */
   NULL, /* modeline_list_outputs */
   NULL, /* modeline_open */
   NULL, /* modeline_close */
   NULL, /* modeline_caps */
   NULL, /* modeline_enum */
   NULL, /* modeline_add */
   NULL, /* modeline_update */
   NULL, /* modeline_delete */
   NULL, /* modeline_set */
   NULL, /* modeline_flush */
   NULL, /* get_edid */
   NULL /* idle_wait: CoreDispatcher wait, a later round */,
   "uwp"
};

frontend_ctx_driver_t frontend_ctx_uwp = {
   frontend_uwp_env_get,           /* env_get */
   frontend_uwp_init,              /* init    */
   NULL,                           /* deinit */
   NULL,                           /* exitspawn */
   NULL,                           /* process_args */
   NULL,                           /* exec */
   NULL,                           /* set_fork */
   NULL,                           /* shutdown */
   NULL,                           /* get_name */
   frontend_uwp_get_os,
   NULL,                            /* content_loaded */
   frontend_uwp_get_arch,           /* get_architecture       */
   frontend_uwp_get_powerstate,
   frontend_uwp_parse_drive_list,
   NULL,                            /* install_signal_handler */
   NULL,                            /* get_sighandler_state */
   NULL,                            /* set_sighandler_state */
   NULL,                            /* destroy_sighandler_state */
   NULL,                            /* attach_console */
   NULL,                            /* detach_console */
   NULL,                            /* get_lakka_version */
   NULL,                            /* set_screen_brightness */
   NULL,                            /* set_sustained_performance_mode */
   frontend_uwp_get_cpu_model_name, /* get_cpu_model_name  */
   frontend_uwp_get_language,       /* get_user_language   */
   NULL,                            /* is_narrator_running */
   NULL,                            /* accessibility_speak */
   NULL,                            /* set_gamemode        */
   frontend_uwp_get_display_type,
   "uwp",                           /* ident               */
   NULL,                             /* get_video_driver    */
   NULL, /* root_in_drive_list */
   NULL, /* set_power_plan */
#ifdef HAVE_DYNAMIC
   frontend_uwp_core_name
#endif
};

/* TODO: Add support for multiple mice and multiple touch */
input_driver_t input_uwp = {
   uwp_input_init,
   uwp_input_poll,
   uwp_input_state,
   uwp_input_free,
   NULL,
   NULL,
   uwp_input_get_capabilities,
   "uwp",
   NULL,                         /* grab_mouse */
   NULL,
   NULL,
   NULL,                         /* survives_video */
   uwp_input_keys_down,
   uwp_input_bind_mouse_buttons
};

/* String and factory helpers */

static void *uwp_get_factory(const WCHAR *name, UINT32 len, const GUID *iid)
{
   HSTRING_HEADER hdr;
   HSTRING str  = NULL;
   void *factory = NULL;
   if (     FAILED(WindowsCreateStringReference(name, len, &hdr, &str))
         || FAILED(RoGetActivationFactory(str, iid, &factory)))
      return NULL;
   return factory;
}

static bool uwp_hstring_equal(HSTRING str, const WCHAR *other, UINT32 other_len)
{
   UINT32 len       = 0;
   const WCHAR *buf = WindowsGetStringRawBuffer(str, &len);
   return   len == other_len
         && !memcmp(buf, other, len * sizeof(WCHAR));
}

/* Writes @str to @s as UTF-8, cut to fit, and returns its length. */
static size_t uwp_hstring_to_utf8(HSTRING str, char *s, size_t len)
{
   UINT32 wlen      = 0;
   const WCHAR *buf = WindowsGetStringRawBuffer(str, &wlen);
   int n            = 0;
   if (!len)
      return 0;
   if (wlen)
      n = WideCharToMultiByte(CP_UTF8, 0, buf, (int)wlen,
            s, (int)(len - 1), NULL, NULL);
   if (n < 0)
      n = 0;
   s[n] = '\0';
   return (size_t)n;
}

/* @str as malloc-owned UTF-8 with room for @extra more bytes, or NULL if
 * it is empty. */
static char *uwp_hstring_to_utf8_alloc(HSTRING str, size_t extra)
{
   UINT32 wlen      = 0;
   const WCHAR *buf = WindowsGetStringRawBuffer(str, &wlen);
   char *s          = NULL;
   int n            = 0;
   if (wlen)
      n = WideCharToMultiByte(CP_UTF8, 0, buf, (int)wlen,
            NULL, 0, NULL, NULL);
   if (n <= 0 || !(s = (char*)malloc((size_t)n + extra + 1)))
      return NULL;
   WideCharToMultiByte(CP_UTF8, 0, buf, (int)wlen, s, n, NULL, NULL);
   s[n] = '\0';
   return s;
}

/* The path of a storage folder, which the caller deletes. */
static HSTRING uwp_folder_path(uwp_IStorageFolder *folder)
{
   uwp_IStorageItem *item = NULL;
   HSTRING path           = NULL;
   if (     folder
         && SUCCEEDED(folder->lpVtbl->QueryInterface(folder,
               &uwp_iid_IStorageItem, (void**)&item)))
   {
      item->lpVtbl->get_Path(item, &path);
      item->lpVtbl->Release(item);
   }
   return path;
}

static int uwp_key_state(uwp_ICoreWindow *window, int key)
{
   enum __x_ABI_CWindows_CUI_CCore_CCoreVirtualKeyStates state =
      CoreVirtualKeyStates_None;
   if (FAILED(window->lpVtbl->GetKeyState(window,
               (enum __x_ABI_CWindows_CSystem_CVirtualKey)key, &state)))
      return 0;
   return (int)state;
}

static void uwp_exit(void)
{
   uwp_ICoreApplicationExit *app = (uwp_ICoreApplicationExit*)UWP_FACTORY(
         L"Windows.ApplicationModel.Core.CoreApplication",
         &uwp_iid_ICoreApplicationExit);
   if (app)
   {
      app->lpVtbl->Exit(app);
      app->lpVtbl->Release(app);
   }
}

/* Event handler delegates */

static HRESULT STDMETHODCALLTYPE uwp_handler_query_interface(
      uwp_handler_t *self, REFIID riid, void **out)
{
   if (!out)
      return E_POINTER;
   if (     IsEqualGUID(riid, self->iid)
         || IsEqualGUID(riid, &uwp_iid_IUnknown)
         || IsEqualGUID(riid, &uwp_iid_IAgileObject))
   {
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE uwp_handler_add_ref(uwp_handler_t *self)
{
   return 2;
}

static ULONG STDMETHODCALLTYPE uwp_handler_release(uwp_handler_t *self)
{
   return 1;
}

static HRESULT STDMETHODCALLTYPE uwp_handler_invoke(
      uwp_handler_t *self, void *sender, void *args)
{
   self->fn(sender, args);
   return S_OK;
}

static uwp_handler_t *uwp_handler(enum uwp_handler_id id, const GUID *iid,
      void (*fn)(void *sender, void *args))
{
   uwp_handler_t *handler = &uwp_app.handlers[id];
   handler->lpVtbl        = &uwp_handler_vtbl;
   handler->iid           = iid;
   handler->fn            = fn;
   return handler;
}

/* Asynchronous operations
 *
 * Dear Microsoft
 * I really appreciate all the effort you took to not provide any
 * synchronous file APIs and block all attempts to synchronously
 * wait for the results of async tasks for "smooth user experience",
 * but I'm not going to run and rewrite all RetroArch cores for
 * async I/O. I hope you like this hack I made instead.
 */

static HRESULT STDMETHODCALLTYPE uwp_await_query_interface(
      uwp_await_t *self, REFIID riid, void **out)
{
   if (!out)
      return E_POINTER;
   if (     IsEqualGUID(riid, self->iid)
         || IsEqualGUID(riid, &uwp_iid_IUnknown)
         || IsEqualGUID(riid, &uwp_iid_IAgileObject))
   {
      retro_atomic_fetch_add_int(&self->refs, 1);
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE uwp_await_add_ref(uwp_await_t *self)
{
   return (ULONG)(retro_atomic_fetch_add_int(&self->refs, 1) + 1);
}

static ULONG STDMETHODCALLTYPE uwp_await_release(uwp_await_t *self)
{
   int refs = retro_atomic_fetch_sub_int(&self->refs, 1) - 1;
   if (!refs)
   {
      if (self->pooled)
         retro_atomic_store_release_int(&self->claimed, 0);
      else
      {
         retro_eventcount_free(&self->ec);
         free(self);
      }
   }
   return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE uwp_await_invoke(
      uwp_await_t *self, void *op, AsyncStatus status)
{
   self->status = (int)status;
   /* Publish the status before the waiter observes completion. */
   retro_atomic_store_release_int(&self->done, 1);
   retro_eventcount_notify(&self->ec);
   return S_OK;
}

/* A waiter's state, holding the one reference its waiter has. */
static uwp_await_t *uwp_await_new(const GUID *handler_iid)
{
   uwp_await_t *self = NULL;
   unsigned i;

   for (i = 0; i < UWP_AWAIT_POOL && !self; i++)
   {
      uwp_await_t *slot = &uwp_await_pool[i];
      if (     retro_atomic_load_acquire_int(&slot->claimed)
            || !retro_atomic_cas_int(&slot->claimed, 0, 1))
         continue;
      if (!slot->ec_ready && !(slot->ec_ready = retro_eventcount_init(&slot->ec)))
      {
         retro_atomic_store_release_int(&slot->claimed, 0);
         break;
      }
      slot->pooled = true;
      self         = slot;
   }

   if (!self)
   {
      if (!(self = (uwp_await_t*)malloc(sizeof(*self))))
         return NULL;
      if (!retro_eventcount_init(&self->ec))
      {
         free(self);
         return NULL;
      }
      self->pooled   = false;
      self->ec_ready = true;
   }

   self->lpVtbl = &uwp_await_vtbl;
   self->iid    = handler_iid;
   self->status = (int)Started;
   retro_atomic_store_release_int(&self->refs, 1);
   retro_atomic_store_release_int(&self->done, 0);
   return self;
}

/**
 * uwp_async_wait:
 * @async       : an IAsyncOperation<T> or an IAsyncAction. Released here.
 * @handler_iid : interface ID of its completion handler delegate.
 * @result      : where GetResults() writes for an operation; NULL for
 *                an action, and for an operation whose result is not
 *                wanted.
 *
 * Blocks until @async has finished. A thread without a CoreWindow parks
 * until the completion handler wakes it. The thread that owns one must
 * keep dispatching meanwhile - prevents a deadlock - so it parks for
 * UWP_ASYNC_PUMP_US at most between two rounds of its dispatcher.
 *
 * @return true if @async ran to completion and its result was read.
 **/
static bool uwp_async_wait(void *async, const GUID *handler_iid, void *result)
{
   uwp_async_op_t *op = (uwp_async_op_t*)async;
   uwp_await_t *self;
   bool ret           = false;

   if (!op)
      return false;

   if (!(self = uwp_await_new(handler_iid)))
   {
      op->lpVtbl->Release(op);
      return false;
   }

   if (SUCCEEDED(op->lpVtbl->put_Completed(op, self)))
   {
      /* Lent by the window's thread to itself: not counted */
      uwp_ICoreDispatcher *dispatcher = UWP_THREAD_WINDOW()
         ? uwp_app.dispatcher : NULL;

      for (;;)
      {
         int key;
         if (dispatcher)
            dispatcher->lpVtbl->ProcessEvents(dispatcher,
                  CoreProcessEventsOption_ProcessAllIfPresent);
         key = retro_eventcount_prepare_wait(&self->ec);
         if (retro_atomic_load_acquire_int(&self->done))
         {
            retro_eventcount_cancel_wait(&self->ec);
            break;
         }
         if (dispatcher)
            retro_eventcount_commit_wait_timeout(&self->ec, key,
                  UWP_ASYNC_PUMP_US);
         else
            retro_eventcount_commit_wait(&self->ec, key);
      }

      if (self->status == (int)Completed)
         ret = !result || SUCCEEDED(op->lpVtbl->GetResults(op, result));
   }

   uwp_await_release(self);
   op->lpVtbl->Release(op);
   return ret;
}

/* Display queries */

static HRESULT STDMETHODCALLTYPE uwp_display_query_query_interface(
      uwp_display_query_t *self, REFIID riid, void **out)
{
   if (!out)
      return E_POINTER;
   if (     IsEqualGUID(riid, &uwp_iid_IDispatchedHandler)
         || IsEqualGUID(riid, &uwp_iid_IUnknown)
         || IsEqualGUID(riid, &uwp_iid_IAgileObject))
   {
      retro_atomic_fetch_add_int(&self->refs, 1);
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE uwp_display_query_add_ref(
      uwp_display_query_t *self)
{
   return (ULONG)(retro_atomic_fetch_add_int(&self->refs, 1) + 1);
}

static ULONG STDMETHODCALLTYPE uwp_display_query_release(
      uwp_display_query_t *self)
{
   int refs = retro_atomic_fetch_sub_int(&self->refs, 1) - 1;
   if (!refs)
      free(self);
   return (ULONG)refs;
}

/* Runs on the thread that owns the CoreWindow. */
static HRESULT STDMETHODCALLTYPE uwp_display_query_invoke(
      uwp_display_query_t *self)
{
   uwp_IDisplayInformation *info = uwp_app.display_info;
   int width                     = -1;
   int height                    = -1;

   if (info)
      info->lpVtbl->AddRef(info);
   else
   {
      uwp_IDisplayInformationStatics *statics =
         (uwp_IDisplayInformationStatics*)UWP_FACTORY(
               L"Windows.Graphics.Display.DisplayInformation",
               &uwp_iid_IDisplayInformationStatics);
      if (statics)
      {
         statics->lpVtbl->GetForCurrentView(statics, &info);
         statics->lpVtbl->Release(statics);
      }
   }

   if (is_running_on_xbox())
   {
      uwp_IHdmiDisplayInformationStatics *statics =
         (uwp_IHdmiDisplayInformationStatics*)UWP_FACTORY(
               L"Windows.Graphics.Display.Core.HdmiDisplayInformation",
               &uwp_iid_IHdmiDisplayInformationStatics);
      uwp_IHdmiDisplayInformation *hdmi = NULL;
      uwp_IHdmiDisplayMode *mode        = NULL;

      if (statics)
      {
         statics->lpVtbl->GetForCurrentView(statics, &hdmi);
         statics->lpVtbl->Release(statics);
      }

      if (hdmi)
      {
         hdmi->lpVtbl->GetCurrentDisplayMode(hdmi, &mode);
         hdmi->lpVtbl->Release(hdmi);
      }

      if (mode)
      {
         UINT32 mode_width  = 0;
         UINT32 mode_height = 0;
         DOUBLE refresh     = 0.0;
         if (SUCCEEDED(mode->lpVtbl->get_ResolutionWidthInRawPixels(
                     mode, &mode_width)))
            width  = (int)mode_width;
         if (SUCCEEDED(mode->lpVtbl->get_ResolutionHeightInRawPixels(
                     mode, &mode_height)))
            height = (int)mode_height;
         if (SUCCEEDED(mode->lpVtbl->get_RefreshRate(mode, &refresh)))
            self->refresh_rate = (float)refresh;
         mode->lpVtbl->Release(mode);
      }
   }

   if (info)
   {
      FLOAT dpi = 0.0f;

      if (width == -1 || height == -1)
      {
         uwp_ICoreWindow *window = UWP_THREAD_WINDOW();
         enum __x_ABI_CWindows_CGraphics_CDisplay_CResolutionScale scale =
            ResolutionScale_Invalid;
         info->lpVtbl->get_ResolutionScale(info, &scale);
         if (window)
         {
            __x_ABI_CWindows_CFoundation_CRect bounds;
            float surface_scale = (float)(int)scale / 100.0f;
            if (SUCCEEDED(window->lpVtbl->get_Bounds(window, &bounds)))
            {
               if (width == -1)
                  width  = (int)(bounds.Width  * surface_scale);
               if (height == -1)
                  height = (int)(bounds.Height * surface_scale);
            }
         }
      }

      if (SUCCEEDED(info->lpVtbl->get_RawDpiX(info, &dpi)))
         self->dpi = dpi;
      info->lpVtbl->Release(info);
   }

   if (width > 0 && height > 0)
      self->dims = VIDEO_SCALE_PACK(width, height);
   return S_OK;
}

/* The display has to be read on the thread that owns the CoreWindow,
 * otherwise it will cause a crash in specific cases
 * https://github.com/libretro/RetroArch/issues/13491 */
static bool uwp_display_query(unsigned *dims, float *refresh_rate, float *dpi)
{
   uwp_ICoreDispatcher *dispatcher = uwp_app.dispatcher;
   uwp_display_query_t *query;
   uwp_IAsyncAction *action        = NULL;
   bool ret                        = false;

   /* The window's own thread reads it in place, with nothing allocated */
   if (UWP_THREAD_WINDOW())
   {
      uwp_display_query_t local;
      local.dims         = 0;
      local.refresh_rate = 0.0f;
      local.dpi          = 0.0f;
      uwp_display_query_invoke(&local);
      if (dims)
         *dims           = local.dims;
      if (refresh_rate)
         *refresh_rate   = local.refresh_rate;
      if (dpi)
         *dpi            = local.dpi;
      return true;
   }

   if (dispatcher)
      dispatcher->lpVtbl->AddRef(dispatcher);
   else
   {
      uwp_ICoreImmersiveApplication *app =
         (uwp_ICoreImmersiveApplication*)UWP_FACTORY(
               L"Windows.ApplicationModel.Core.CoreApplication",
               &uwp_iid_ICoreImmersiveApplication);
      uwp_ICoreApplicationView *view = NULL;
      uwp_ICoreWindow *window        = NULL;

      if (app)
      {
         app->lpVtbl->get_MainView(app, &view);
         app->lpVtbl->Release(app);
      }
      if (view)
      {
         view->lpVtbl->get_CoreWindow(view, &window);
         view->lpVtbl->Release(view);
      }
      if (window)
      {
         window->lpVtbl->get_Dispatcher(window, &dispatcher);
         window->lpVtbl->Release(window);
      }
      if (!dispatcher)
         return false;
   }

   /* Any other thread has the window's thread run it. The dispatcher
    * holds the query for as long as it may still run it. */
   if ((query = (uwp_display_query_t*)calloc(1, sizeof(*query))))
   {
      query->lpVtbl = &uwp_display_query_vtbl;
      retro_atomic_int_init(&query->refs, 1);

      if (     SUCCEEDED(dispatcher->lpVtbl->RunAsync(dispatcher,
                  CoreDispatcherPriority_Normal,
                  (uwp_IDispatchedHandler*)query, &action))
            && uwp_async_wait(action,
               &uwp_iid_IAsyncActionCompletedHandler, NULL))
      {
         if (dims)
            *dims         = query->dims;
         if (refresh_rate)
            *refresh_rate = query->refresh_rate;
         if (dpi)
            *dpi          = query->dpi;
         ret              = true;
      }

      uwp_display_query_release(query);
   }

   dispatcher->lpVtbl->Release(dispatcher);
   return ret;
}

static bool uwp_launch_uri(HSTRING str, __FIAsyncOperation_1_boolean **op)
{
   uwp_IUriRuntimeClassFactory *uri_factory =
      (uwp_IUriRuntimeClassFactory*)UWP_FACTORY(
            L"Windows.Foundation.Uri", &uwp_iid_IUriRuntimeClassFactory);
   uwp_ILauncherStatics *launcher           = NULL;
   uwp_IUriRuntimeClass *uri                = NULL;
   bool ret                                 = false;

   if (uri_factory)
   {
      uri_factory->lpVtbl->CreateUri(uri_factory, str, &uri);
      uri_factory->lpVtbl->Release(uri_factory);
   }

   if (uri)
   {
      if ((launcher = (uwp_ILauncherStatics*)UWP_FACTORY(
                  L"Windows.System.Launcher", &uwp_iid_ILauncherStatics)))
      {
         ret = SUCCEEDED(launcher->lpVtbl->LaunchUriAsync(launcher, uri, op));
         launcher->lpVtbl->Release(launcher);
      }
      uri->lpVtbl->Release(uri);
   }

   return ret;
}

/* Application lifecycle event handlers. */

/**
 * uwp_split_args:
 * @s    : command line, split in place.
 * @argv : receives pointers into @s.
 *
 * Splits on whitespace. An argument that starts with a double quote
 * runs to the next one instead, and nothing inside it is an escape, so
 * the backslashes of a quoted path are kept. One whose quote is never
 * closed is dropped.
 *
 * @return the number of arguments.
 **/
static int uwp_split_args(char *s, char **argv)
{
   int argc = 0;
   for (;;)
   {
      while (*s == ' ' || (*s >= '\t' && *s <= '\r'))
         s++;
      if (!*s)
         break;
      if (*s == '"')
      {
         char *end = strchr(++s, '"');
         if (!end)
            break;
         argv[argc++] = s;
         *end         = '\0';
         s            = end + 1;
      }
      else
      {
         argv[argc++] = s;
         while (*s && !(*s == ' ' || (*s >= '\t' && *s <= '\r')))
            s++;
         if (!*s)
            break;
         *s++ = '\0';
      }
   }
   return argc;
}

/* If the app is activated using protocol,
 * it is expected to be in this format:
 * "retroarch:?cmd=<RetroArch CLI arguments>&launchOnExit=<app to launch on exit>"
 * For example:
 * retroarch:?cmd=retroarch -L cores\core_libretro.dll "c:\mypath\path with spaces\game.rom"&launchOnExit=LaunchApp:
 * "cmd" and "launchOnExit" are optional. If none specified,
 * it will normally launch into menu
 *
 * Returns the "cmd" value as malloc-owned UTF-8, or NULL.
 */
static char *uwp_parse_protocol_args(uwp_IActivatedEventArgs *args)
{
   enum __x_ABI_CWindows_CApplicationModel_CActivation_CActivationKind kind =
      ActivationKind_Launch;
   uwp_IProtocolActivatedEventArgs *protocol_args = NULL;
   uwp_IUriRuntimeClass *uri                      = NULL;
   uwp_IWwwFormUrlDecoderRuntimeClass *query      = NULL;
   uwp_V_UrlDecoderEntry *entries                 = NULL;
   char *cmd                                      = NULL;
   unsigned size                                  = 0;
   unsigned i;

   if (     FAILED(args->lpVtbl->get_Kind(args, &kind))
         || kind != ActivationKind_Protocol
         || FAILED(args->lpVtbl->QueryInterface(args,
               &uwp_iid_IProtocolActivatedEventArgs, (void**)&protocol_args)))
      return NULL;

   protocol_args->lpVtbl->get_Uri(protocol_args, &uri);
   protocol_args->lpVtbl->Release(protocol_args);
   if (!uri)
      return NULL;

   uri->lpVtbl->get_QueryParsed(uri, &query);
   uri->lpVtbl->Release(uri);
   if (!query)
      return NULL;

   query->lpVtbl->QueryInterface(query,
         &uwp_iid_V_UrlDecoderEntry, (void**)&entries);
   query->lpVtbl->Release(query);
   if (!entries)
      return NULL;

   entries->lpVtbl->get_Size(entries, &size);

   for (i = 0; i < size; i++)
   {
      uwp_IWwwFormUrlDecoderEntry *entry = NULL;
      HSTRING name                       = NULL;
      HSTRING value                      = NULL;

      if (FAILED(entries->lpVtbl->GetAt(entries, i, &entry)) || !entry)
         continue;

      entry->lpVtbl->get_Name(entry, &name);
      entry->lpVtbl->get_Value(entry, &value);
      entry->lpVtbl->Release(entry);

      /* This allows a frotend to quit RetroArch, which in turn allows it
       * to launch a different game. */
      if (uwp_hstring_equal(name, L"forceExit", UWP_STRLEN(L"forceExit")))
         uwp_exit();
      /* Parse RetroArch command line string */
      else if (uwp_hstring_equal(name, L"cmd", UWP_STRLEN(L"cmd")))
      {
         char *arg = uwp_app.initialized
            ? NULL : uwp_hstring_to_utf8_alloc(value, 0);
         if (arg && cmd)
         {
            /* One "cmd" after another adds to the command line */
            size_t cmd_len = strlen(cmd);
            size_t arg_len = strlen(arg);
            char *joined   = (char*)realloc(cmd, cmd_len + arg_len + 2);
            if (joined)
            {
               joined[cmd_len] = ' ';
               memcpy(joined + cmd_len + 1, arg, arg_len + 1);
               cmd             = joined;
            }
            free(arg);
         }
         else if (arg)
            cmd = arg;
      }
      /* If RetroArch UWP app is started using protocol
       * with argument "launchOnExit", this gives an option
       * to launch another app on RA exit,
       * making it easy to integrate RA with other UWP frontends */
      else if (uwp_hstring_equal(name, L"launchOnExit",
               UWP_STRLEN(L"launchOnExit")))
      {
         WindowsDeleteString(uwp_app.launch_on_exit);
         uwp_app.launch_on_exit = value;
         value                  = NULL;
      }

      WindowsDeleteString(name);
      WindowsDeleteString(value);
   }

   entries->lpVtbl->Release(entries);
   return cmd;
}

static void uwp_on_activated(void *sender, void *data)
{
   static char *no_argv[1]       = { NULL };
   uwp_IActivatedEventArgs *args = (uwp_IActivatedEventArgs*)data;
   char *cmd                     = uwp_parse_protocol_args(args);
   char **argv                   = no_argv;
   char **cmd_argv               = NULL;
   int argc                      = 0;

   /* Start only if not already initialized.
    * If there is a game in progress, just return */
   if (uwp_app.initialized)
   {
      free(cmd);
      return;
   }

   /* An argument takes a character and what ends it at least, and the
    * list ends in a NULL */
   if (     cmd
         && (cmd_argv = (char**)malloc(
               (strlen(cmd) / 2 + 2) * sizeof(char*))))
   {
      argc           = uwp_split_args(cmd, cmd_argv);
      cmd_argv[argc] = NULL;
      argv           = cmd_argv;
   }

   if (rarch_main(argc, argv, NULL) != 0)
   {
      RARCH_ERR("[UWP] Init failed.\n");
      free(cmd_argv);
      free(cmd);
      uwp_exit();
      return;
   }
   uwp_app.initialized = true;

   if (is_running_on_xbox())
   {
      bool reset                 = false;
      unsigned dims              = uwp_get_dims();
      unsigned width             = VIDEO_SCALE_W(dims);
      unsigned height            = VIDEO_SCALE_H(dims);
      /* Reset driver to D3D11 if set to OpenGL on boot as cores can
       * just set to 'gl' when needed and there is no good reason to
       * use 'gl' for the menus
       * Do not change the default driver if the content is already
       * initialized through arguments, as this would crash RA for
       * cores that use only ANGLE */
      settings_t *settings       = config_get_ptr();
      content_state_t *p_content = content_state_get_ptr();
      char *currentdriver        = settings->arrays.video_driver;
      if (     string_is_equal_noncase(currentdriver, "gl")
            && !(p_content->flags & CONTENT_ST_FLAG_IS_INITED))
      {
         /* Set driver to default */
         configuration_set_string(settings,
               settings->arrays.video_driver,
               config_get_default_video());
         reset = true; /* Reset needed */
      }
      if (     dims
            && (     (settings->uints.video_fullscreen_x != width)
                  || (settings->uints.video_fullscreen_y != height)))
      {
         /* Get width and height from display again */
         configuration_set_int(settings,
               settings->uints.video_fullscreen_x,
               width);
         configuration_set_int(settings,
               settings->uints.video_fullscreen_y,
               height);
         reset = true; /* Reset needed */
      }
      if (reset) /* Restart driver */
         command_event(CMD_EVENT_REINIT, NULL);
   }

   /* Run() won't start until the CoreWindow is activated. */
   if (uwp_app.window)
      uwp_app.window->lpVtbl->Activate(uwp_app.window);

   free(cmd_argv);
   free(cmd);
}

/* Saves the configuration, then lets the suspension go ahead. */
static void uwp_suspend_thread(void *data)
{
   uwp_ISuspendingDeferral *deferral = (uwp_ISuspendingDeferral*)data;
   /* TODO: Maybe creating a save state here would be a good idea? */
   settings_t *settings              = config_get_ptr();

   if (     settings->bools.config_save_on_exit
         && !path_is_empty(RARCH_PATH_CONFIG))
   {
      const char *config_path = path_get(RARCH_PATH_CONFIG);

      if (config_path && *config_path)
      {
         if (config_save_file(config_path))
            RARCH_LOG("[UWP] %s \"%s\".\n",
                  msg_hash_to_str(MSG_SAVED_NEW_CONFIG_TO),
                  config_path);
         else
            RARCH_ERR("[UWP] %s \"%s\".\n",
                  msg_hash_to_str(MSG_FAILED_SAVING_CONFIG_TO),
                  config_path);
      }
   }

   deferral->lpVtbl->Complete(deferral);
   deferral->lpVtbl->Release(deferral);
}

static void uwp_on_suspending(void *sender, void *data)
{
   /* This function will ensure that configs are saved in case the app
    * is sent to background or terminated. On quit they are saved in
    * retroarch_main_quit instead.
    *
    * Save app state asynchronously after requesting a deferral.
    * Holding a deferral indicates that the application is busy
    * performing suspending operations. Be aware that a deferral may
    * not be held indefinitely. After about five seconds, the app will
    * be forced to exit. */
   uwp_ISuspendingEventArgs *args      = (uwp_ISuspendingEventArgs*)data;
   uwp_ISuspendingOperation *operation = NULL;
   uwp_ISuspendingDeferral *deferral   = NULL;
   sthread_t *thread;

   if (FAILED(args->lpVtbl->get_SuspendingOperation(args, &operation)))
      return;
   operation->lpVtbl->GetDeferral(operation, &deferral);
   operation->lpVtbl->Release(operation);
   if (!deferral)
      return;

   if ((thread = sthread_create(uwp_suspend_thread, deferral)))
      sthread_detach(thread);
   else
      uwp_suspend_thread(deferral);
}

static void uwp_on_entered_background(void *sender, void *args)
{
   /* RetroArch entered background because another app/frontend
    * was launched on exit, so properly quit */
   if (uwp_app.launch_on_exit_shutdown)
      uwp_exit();
}

static void uwp_on_back_requested(void *sender, void *data)
{
   /* Prevent the B controller button on Xbox One from quitting the app */
   uwp_IBackRequestedEventArgs *args = (uwp_IBackRequestedEventArgs*)data;
   args->lpVtbl->put_Handled(args, TRUE);
}

/* Window event handlers. */

/* The window's size changing ends in a resize, as the display's DPI
 * and orientation do. */
static void uwp_on_resized(void *sender, void *args)
{
   uwp_app.window_resized = true;
}

static void uwp_on_display_changed(void *sender, void *args)
{
   uwp_app.display_dpi    = 0.0f;
   uwp_app.window_resized = true;
}

static void uwp_on_visibility_changed(void *sender, void *data)
{
   uwp_IVisibilityChangedEventArgs *args =
      (uwp_IVisibilityChangedEventArgs*)data;
   boolean visible                       = TRUE;
   if (SUCCEEDED(args->lpVtbl->get_Visible(args, &visible)))
      uwp_app.window_visible = visible ? true : false;
}

static void uwp_on_window_activated(void *sender, void *data)
{
   uwp_ICoreWindow *window            = (uwp_ICoreWindow*)sender;
   uwp_IWindowActivatedEventArgs *args = (uwp_IWindowActivatedEventArgs*)data;
   enum __x_ABI_CWindows_CUI_CCore_CCoreWindowActivationState state =
      CoreWindowActivationState_CodeActivated;

   args->lpVtbl->get_WindowActivationState(args, &state);
   uwp_app.window_focused = state != CoreWindowActivationState_Deactivated;

   if (!uwp_app.window_focused)
   {
      /* When deactivating the window, send key up events for anything
       * still held down */
      const struct rarch_key_map *key;
      for (key = rarch_key_map_uwp; key->rk != RETROK_UNKNOWN; key++)
      {
         if (UWP_KEY_DOWN(window, key->sym))
            input_keyboard_event(false, key->rk, 0, 0, RETRO_DEVICE_KEYBOARD);
      }
   }
}

static void uwp_on_window_closed(void *sender, void *args)
{
   uwp_app.window_closed = true;
}

static void uwp_on_accelerator_key(void *sender, void *data)
{
   uwp_IAcceleratorKeyEventArgs *args = (uwp_IAcceleratorKeyEventArgs*)data;
   uwp_ICoreWindow *window            = uwp_app.window;
   enum __x_ABI_CWindows_CUI_CCore_CCoreAcceleratorKeyEventType type =
      CoreAcceleratorKeyEventType_Character;
   enum __x_ABI_CWindows_CSystem_CVirtualKey vkey = VirtualKey_None;
   __x_ABI_CWindows_CUI_CCore_CCorePhysicalKeyStatus status;
   unsigned keycode                   = RETROK_UNKNOWN;
   uint16_t mod                       = 0;
   bool down;

   if (     !window
         || FAILED(args->lpVtbl->get_EventType(args, &type))
         || (     type != CoreAcceleratorKeyEventType_KeyDown
               && type != CoreAcceleratorKeyEventType_KeyUp
               && type != CoreAcceleratorKeyEventType_SystemKeyDown
               && type != CoreAcceleratorKeyEventType_SystemKeyUp)
         || FAILED(args->lpVtbl->get_KeyStatus(args, &status))
         || FAILED(args->lpVtbl->get_VirtualKey(args, &vkey)))
      return;

   /* Unlike CoreWindow::KeyDown/KeyUp events, this callback gets called
    * for all keys including F10, Alt and any keys pressed in addition to
    * while Alt is being held down. */
   down = !status.IsKeyReleased;

   /* Some keys we need to specify via the extended flag */
   switch (vkey)
   {
      case VirtualKey_Enter:
         keycode = status.IsExtendedKey ? RETROK_KP_ENTER : RETROK_RETURN;
         break;
      case VirtualKey_Control:
         keycode = status.IsExtendedKey ? RETROK_RCTRL : RETROK_LCTRL;
         break;
      case VirtualKey_Menu:
         keycode = status.IsExtendedKey ? RETROK_RALT : RETROK_LALT;
         break;
      case VirtualKey_Shift:
         {
            /* Shift is just sent generic, we need to query for and
             * remember left or right */
            bool left_down  = UWP_KEY_DOWN(window, VirtualKey_LeftShift)
               ? true : false;
            bool right_down = UWP_KEY_DOWN(window, VirtualKey_RightShift)
               ? true : false;
            if (down != uwp_app.had_left_shift && down == left_down)
            {
               uwp_app.had_left_shift  = down;
               keycode                 = RETROK_LSHIFT;
            }
            else if (down != uwp_app.had_right_shift && down == right_down)
            {
               uwp_app.had_right_shift = down;
               keycode                 = RETROK_RSHIFT;
            }
         }
         break;
      default:
         keycode = input_keymaps_translate_keysym_to_rk((unsigned)vkey);
         break;
   }

   if (keycode == RETROK_UNKNOWN)
      return;

   if (UWP_KEY_DOWN(window, VirtualKey_Shift))
      mod |= RETROKMOD_SHIFT;
   if (UWP_KEY_DOWN(window, VirtualKey_Control))
      mod |= RETROKMOD_CTRL;
   if (UWP_KEY_DOWN(window, VirtualKey_Menu))
      mod |= RETROKMOD_ALT;
   if (UWP_KEY_LOCKED(window, VirtualKey_CapitalLock))
      mod |= RETROKMOD_CAPSLOCK;
   if (UWP_KEY_LOCKED(window, VirtualKey_Scroll))
      mod |= RETROKMOD_SCROLLOCK;
   if (UWP_KEY_LOCKED(window, VirtualKey_NumberKeyLock))
      mod |= RETROKMOD_NUMLOCK;
   if (     UWP_KEY_DOWN(window, VirtualKey_LeftWindows)
         || UWP_KEY_DOWN(window, VirtualKey_RightWindows))
      mod |= RETROKMOD_META;

   input_keyboard_event(down, keycode, 0, mod, RETRO_DEVICE_KEYBOARD);
}

static void uwp_on_pointer(void *sender, void *data)
{
   uwp_IPointerEventArgs *args       = (uwp_IPointerEventArgs*)data;
   uwp_IPointerPoint *point          = NULL;
   uwp_IPointerDevice *device        = NULL;
   uwp_IPointerPointProperties *prop = NULL;
   enum __x_ABI_CWindows_CDevices_CInput_CPointerDeviceType device_type =
      PointerDeviceType_Touch;
   __x_ABI_CWindows_CFoundation_CPoint position;
   FLOAT dpi                         = 96.0f;

   if (FAILED(args->lpVtbl->get_CurrentPoint(args, &point)) || !point)
      return;

   position.X = 0.0f;
   position.Y = 0.0f;

   if (uwp_app.display_info)
      uwp_app.display_info->lpVtbl->get_LogicalDpi(uwp_app.display_info, &dpi);

   if (SUCCEEDED(point->lpVtbl->get_PointerDevice(point, &device)) && device)
   {
      device->lpVtbl->get_PointerDeviceType(device, &device_type);
      device->lpVtbl->Release(device);
   }

   point->lpVtbl->get_Position(point, &position);

   if (device_type == PointerDeviceType_Mouse)
   {
      if (SUCCEEDED(point->lpVtbl->get_Properties(point, &prop)) && prop)
      {
         boolean left       = FALSE;
         boolean middle     = FALSE;
         boolean right      = FALSE;
         boolean button4    = FALSE;
         boolean button5    = FALSE;
         boolean horizontal = FALSE;
         INT32 wheel_delta  = 0;

         prop->lpVtbl->get_IsLeftButtonPressed(prop, &left);
         prop->lpVtbl->get_IsMiddleButtonPressed(prop, &middle);
         prop->lpVtbl->get_IsRightButtonPressed(prop, &right);
         prop->lpVtbl->get_IsXButton1Pressed(prop, &button4);
         prop->lpVtbl->get_IsXButton2Pressed(prop, &button5);
         prop->lpVtbl->get_IsHorizontalMouseWheel(prop, &horizontal);
         prop->lpVtbl->get_MouseWheelDelta(prop, &wheel_delta);
         prop->lpVtbl->Release(prop);

         uwp_next_input.mouse_left     = left    ? true : false;
         uwp_next_input.mouse_middle   = middle  ? true : false;
         uwp_next_input.mouse_right    = right   ? true : false;
         uwp_next_input.mouse_button4  = button4 ? true : false;
         uwp_next_input.mouse_button5  = button5 ? true : false;
         uwp_next_input.mouse_screen_x = (int16_t)UWP_DIPS_TO_PIXELS(position.X, dpi);
         uwp_next_input.mouse_screen_y = (int16_t)UWP_DIPS_TO_PIXELS(position.Y, dpi);
         uwp_next_input.mouse_rel_x    = uwp_next_input.mouse_screen_x
                                       - uwp_current_input.mouse_screen_x;
         uwp_next_input.mouse_rel_y    = uwp_next_input.mouse_screen_y
                                       - uwp_current_input.mouse_screen_y;
         if (horizontal)
            uwp_next_input.mouse_wheel_left += (int16_t)wheel_delta;
         else
            uwp_next_input.mouse_wheel_up   += (int16_t)wheel_delta;
      }
   }
   else
   {
      struct video_viewport vp;
      unsigned i;
      unsigned free_index = UWP_MAX_TOUCH;
      UINT32 id           = 0;
      boolean in_contact  = FALSE;

      point->lpVtbl->get_PointerId(point, &id);
      point->lpVtbl->get_IsInContact(point, &in_contact);

      for (i = 0; i < uwp_next_input.touch_count; i++)
      {
         if (uwp_next_input.touch[i].id == (int)id)
            break;
         if (     !uwp_next_input.touch[i].in_contact
               && free_index == UWP_MAX_TOUCH)
            free_index = i;
      }

      /* A new pointer takes a slot whose pointer has lifted, or else
       * the next one */
      if (i == uwp_next_input.touch_count)
      {
         if (free_index != UWP_MAX_TOUCH)
            i = free_index;
         else if (uwp_next_input.touch_count < UWP_MAX_TOUCH)
            uwp_next_input.touch_count++;
         else
            i = UWP_MAX_TOUCH;
      }

      if (i < UWP_MAX_TOUCH)
      {
         uwp_next_input.touch[i].id = (int)id;

         /* convert from event coordinates to core and screen coordinates */
         vp.pos       = VIDEO_POS_PACK(0, 0);
         vp.dims      = 0;
         vp.full_dims = 0;

         video_driver_translate_coord_viewport_wrap(
               &vp,
               (int)UWP_DIPS_TO_PIXELS(position.X, dpi),
               (int)UWP_DIPS_TO_PIXELS(position.Y, dpi),
               &uwp_next_input.touch[i].pos,
               &uwp_next_input.touch[i].full_pos);

         uwp_next_input.touch[i].in_contact = in_contact ? true : false;
      }
   }

   point->lpVtbl->Release(point);
}

static void uwp_on_package_installing(void *sender, void *data)
{
   uwp_IPackageInstallingEventArgs *args =
      (uwp_IPackageInstallingEventArgs*)data;
   boolean complete                      = FALSE;
   uwp_IPackage *package                 = NULL;
   uwp_IPackage2 *package2               = NULL;
   HSTRING name                          = NULL;
   char name_utf8[256];
   char msg[512];
   size_t _len;

   if (     FAILED(args->lpVtbl->get_IsComplete(args, &complete))
         || !complete)
      return;

   if (SUCCEEDED(args->lpVtbl->get_Package(args, &package)) && package)
   {
      if (SUCCEEDED(package->lpVtbl->QueryInterface(package,
                  &uwp_iid_IPackage2, (void**)&package2)))
      {
         package2->lpVtbl->get_DisplayName(package2, &name);
         package2->lpVtbl->Release(package2);
      }
      package->lpVtbl->Release(package);
   }

   uwp_hstring_to_utf8(name, name_utf8, sizeof(name_utf8));
   WindowsDeleteString(name);

   _len = snprintf(msg, sizeof(msg),
         "Package \"%s\" installed, a restart may be necessary",
         name_utf8);
   runloop_msg_queue_push(msg, _len, 1, 5 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* IFrameworkView: connects the app with the Windows shell and handles
 * application lifecycle events. */

static HRESULT STDMETHODCALLTYPE uwp_view_query_interface(
      uwp_IFrameworkView *self, REFIID riid, void **out)
{
   if (!out)
      return E_POINTER;
   if (     IsEqualGUID(riid, &uwp_iid_IFrameworkView)
         || IsEqualGUID(riid, &uwp_iid_IInspectable)
         || IsEqualGUID(riid, &uwp_iid_IUnknown)
         || IsEqualGUID(riid, &uwp_iid_IAgileObject))
   {
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE uwp_view_add_ref(uwp_IFrameworkView *self)
{
   return 2;
}

static ULONG STDMETHODCALLTYPE uwp_view_release(uwp_IFrameworkView *self)
{
   return 1;
}

static HRESULT STDMETHODCALLTYPE uwp_view_get_iids(
      uwp_IFrameworkView *self, ULONG *count, IID **iids)
{
   if (!count || !iids)
      return E_POINTER;
   *count = 0;
   if (!(*iids = (IID*)CoTaskMemAlloc(sizeof(IID))))
      return E_OUTOFMEMORY;
   **iids = uwp_iid_IFrameworkView;
   *count = 1;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE uwp_view_get_runtime_class_name(
      uwp_IFrameworkView *self, HSTRING *name)
{
   if (!name)
      return E_POINTER;
   return WindowsCreateString(
         L"Windows.ApplicationModel.Core.IFrameworkView",
         UWP_STRLEN(L"Windows.ApplicationModel.Core.IFrameworkView"), name);
}

static HRESULT STDMETHODCALLTYPE uwp_view_get_trust_level(
      uwp_IFrameworkView *self, TrustLevel *level)
{
   if (!level)
      return E_POINTER;
   *level = BaseTrust;
   return S_OK;
}

/* The first method called when the IFrameworkView is being created. */
static HRESULT STDMETHODCALLTYPE uwp_view_initialize(
      uwp_IFrameworkView *self, uwp_ICoreApplicationView *view)
{
   EventRegistrationToken token;
   uwp_ICoreApplication *app   = (uwp_ICoreApplication*)UWP_FACTORY(
         L"Windows.ApplicationModel.Core.CoreApplication",
         &uwp_iid_ICoreApplication);
   uwp_ICoreApplication2 *app2 = NULL;

   /* Register event handlers for app lifecycle. This includes
    * Activated, so that we can make the CoreWindow active and start
    * rendering on the window. */
   view->lpVtbl->add_Activated(view, (uwp_H_Activated*)uwp_handler(
            UWP_HANDLER_ACTIVATED, &uwp_iid_H_Activated,
            uwp_on_activated), &token);

   if (app)
   {
      app->lpVtbl->add_Suspending(app, (uwp_H_Suspending*)uwp_handler(
               UWP_HANDLER_SUSPENDING, &uwp_iid_H_Suspending,
               uwp_on_suspending), &token);

      if (SUCCEEDED(app->lpVtbl->QueryInterface(app,
                  &uwp_iid_ICoreApplication2, (void**)&app2)))
      {
         app2->lpVtbl->add_EnteredBackground(app2,
               (uwp_H_EnteredBackground*)uwp_handler(
                  UWP_HANDLER_ENTERED_BACKGROUND,
                  &uwp_iid_H_EnteredBackground,
                  uwp_on_entered_background), &token);
         app2->lpVtbl->Release(app2);
      }

      app->lpVtbl->Release(app);
   }

   return S_OK;
}

/* Called when the CoreWindow object is created (or re-created). */
static HRESULT STDMETHODCALLTYPE uwp_view_set_window(
      uwp_IFrameworkView *self, uwp_ICoreWindow *window)
{
   EventRegistrationToken token;
   uwp_handler_t *handler;
   uwp_ICoreAcceleratorKeys *accelerator_keys         = NULL;
   uwp_IDisplayInformationStatics *display_statics    = NULL;
   uwp_ISystemNavigationManagerStatics *nav_statics   = NULL;
   uwp_ISystemNavigationManager *nav                  = NULL;

   UWP_RELEASE(uwp_app.dispatcher);
   UWP_RELEASE(uwp_app.window);
   UWP_RELEASE(uwp_app.display_info);
   uwp_app.dispatcher   = NULL;
   uwp_app.display_info = NULL;
   uwp_app.window       = window;
   uwp_app.window_thread = GetCurrentThreadId();
   window->lpVtbl->AddRef(window);
   window->lpVtbl->get_Dispatcher(window, &uwp_app.dispatcher);

   window->lpVtbl->add_SizeChanged(window, (uwp_H_SizeChanged*)uwp_handler(
            UWP_HANDLER_SIZE_CHANGED, &uwp_iid_H_SizeChanged,
            uwp_on_resized), &token);
   window->lpVtbl->add_VisibilityChanged(window,
         (uwp_H_VisibilityChanged*)uwp_handler(
            UWP_HANDLER_VISIBILITY_CHANGED, &uwp_iid_H_VisibilityChanged,
            uwp_on_visibility_changed), &token);
   window->lpVtbl->add_Activated(window,
         (uwp_H_WindowActivated*)uwp_handler(
            UWP_HANDLER_WINDOW_ACTIVATED, &uwp_iid_H_WindowActivated,
            uwp_on_window_activated), &token);
   window->lpVtbl->add_Closed(window, (uwp_H_WindowClosed*)uwp_handler(
            UWP_HANDLER_WINDOW_CLOSED, &uwp_iid_H_WindowClosed,
            uwp_on_window_closed), &token);

   handler = uwp_handler(UWP_HANDLER_POINTER, &uwp_iid_H_Pointer,
         uwp_on_pointer);
   window->lpVtbl->add_PointerPressed(window,
         (uwp_H_Pointer*)handler, &token);
   window->lpVtbl->add_PointerReleased(window,
         (uwp_H_Pointer*)handler, &token);
   window->lpVtbl->add_PointerMoved(window,
         (uwp_H_Pointer*)handler, &token);
   window->lpVtbl->add_PointerWheelChanged(window,
         (uwp_H_Pointer*)handler, &token);

   if (     uwp_app.dispatcher
         && SUCCEEDED(uwp_app.dispatcher->lpVtbl->QueryInterface(
               uwp_app.dispatcher, &uwp_iid_ICoreAcceleratorKeys,
               (void**)&accelerator_keys)))
   {
      accelerator_keys->lpVtbl->add_AcceleratorKeyActivated(accelerator_keys,
            (uwp_H_AcceleratorKey*)uwp_handler(
               UWP_HANDLER_ACCELERATOR_KEY, &uwp_iid_H_AcceleratorKey,
               uwp_on_accelerator_key), &token);
      accelerator_keys->lpVtbl->Release(accelerator_keys);
   }

   if ((display_statics = (uwp_IDisplayInformationStatics*)UWP_FACTORY(
               L"Windows.Graphics.Display.DisplayInformation",
               &uwp_iid_IDisplayInformationStatics)))
   {
      display_statics->lpVtbl->GetForCurrentView(display_statics,
            &uwp_app.display_info);
      display_statics->lpVtbl->Release(display_statics);
   }

   if (uwp_app.display_info)
   {
      handler = uwp_handler(UWP_HANDLER_DISPLAY_CHANGED,
            &uwp_iid_H_DisplayInfo, uwp_on_display_changed);
      uwp_app.display_info->lpVtbl->add_DpiChanged(uwp_app.display_info,
            (uwp_H_DisplayInfo*)handler, &token);
      uwp_app.display_info->lpVtbl->add_OrientationChanged(
            uwp_app.display_info, (uwp_H_DisplayInfo*)handler, &token);
   }

   if ((nav_statics = (uwp_ISystemNavigationManagerStatics*)UWP_FACTORY(
               L"Windows.UI.Core.SystemNavigationManager",
               &uwp_iid_ISystemNavigationManagerStatics)))
   {
      nav_statics->lpVtbl->GetForCurrentView(nav_statics, &nav);
      nav_statics->lpVtbl->Release(nav_statics);
   }

   if (nav)
   {
      nav->lpVtbl->add_BackRequested(nav, (uwp_H_BackRequested*)uwp_handler(
               UWP_HANDLER_BACK_REQUESTED, &uwp_iid_H_BackRequested,
               uwp_on_back_requested), &token);
      nav->lpVtbl->Release(nav);
   }

   return S_OK;
}

/* Initializes scene resources, or loads a previously saved app state. */
static HRESULT STDMETHODCALLTYPE uwp_view_load(
      uwp_IFrameworkView *self, HSTRING entry_point)
{
   EventRegistrationToken token;
   uwp_IPackageCatalogStatics *statics =
      (uwp_IPackageCatalogStatics*)UWP_FACTORY(
            L"Windows.ApplicationModel.PackageCatalog",
            &uwp_iid_IPackageCatalogStatics);

   /* The catalog is kept: its events stop with it */
   if (statics && !uwp_app.package_catalog)
      statics->lpVtbl->OpenForCurrentPackage(statics,
            &uwp_app.package_catalog);
   UWP_RELEASE(statics);

   if (uwp_app.package_catalog)
      uwp_app.package_catalog->lpVtbl->add_PackageInstalling(
            uwp_app.package_catalog,
            (uwp_H_PackageInstalling*)uwp_handler(
               UWP_HANDLER_PACKAGE_INSTALLING, &uwp_iid_H_PackageInstalling,
               uwp_on_package_installing), &token);

   return S_OK;
}

/* This method is called after the window becomes active. */
static HRESULT STDMETHODCALLTYPE uwp_view_run(uwp_IFrameworkView *self)
{
   uwp_ICoreDispatcher *dispatcher = uwp_app.dispatcher;
   bool first                      = true;

   if (!uwp_app.initialized || !dispatcher)
   {
      RARCH_WARN("[UWP] Initialization failed, so not running.\n");
      return S_OK;
   }

   for (;;)
   {
      int ret;
      dispatcher->lpVtbl->ProcessEvents(dispatcher,
            CoreProcessEventsOption_ProcessAllIfPresent);

      ret = runloop_iterate();

      task_queue_check();

      if (first)
      {
         /* HACK: I have no idea why is this necessary but
          * it is required to get proper scaling on Xbox *
          * Perhaps PreferredLaunchViewSize is broken and
          * we need to wait until the app starts to call TryResizeView */
         uwp_app.window_resized = true;
         first                  = false;
      }

      if (ret == -1)
         break;
   }

   return S_OK;
}

/* Required for IFrameworkView.
 * Terminate events do not cause Uninitialize to be called.
 * It will be called if your IFrameworkView
 * class is torn down while the app is in the foreground. */
static HRESULT STDMETHODCALLTYPE uwp_view_uninitialize(
      uwp_IFrameworkView *self)
{
   main_exit(NULL);

   /* If this instance of RetroArch was started from another app/frontend
    * and the frontend passed "launchOnExit" parameter:
    * 1. launch the app specified in "launchOnExit", most likely the
    *    same app that started RetroArch
    * 2. RetroArch goes to background and the wait below doesn't
    *    return, because the target app is immediately started.
    * 3. Explicitly exit in uwp_on_entered_background if
    *    launch_on_exit_shutdown is set. Otherwise, RetroArch doesn't
    *    properly shutdown.
    */
   if (WindowsGetStringLen(uwp_app.launch_on_exit))
   {
      __FIAsyncOperation_1_boolean *op = NULL;
      boolean launched                 = FALSE;

      /* Launch the target app */
      uwp_app.launch_on_exit_shutdown = true;
      if (uwp_launch_uri(uwp_app.launch_on_exit, &op))
         uwp_async_wait(op, &uwp_iid_C_Boolean, &launched);
   }

   return S_OK;
}

/* IFrameworkViewSource */

static HRESULT STDMETHODCALLTYPE uwp_source_query_interface(
      uwp_IFrameworkViewSource *self, REFIID riid, void **out)
{
   if (!out)
      return E_POINTER;
   if (     IsEqualGUID(riid, &uwp_iid_IFrameworkViewSource)
         || IsEqualGUID(riid, &uwp_iid_IInspectable)
         || IsEqualGUID(riid, &uwp_iid_IUnknown)
         || IsEqualGUID(riid, &uwp_iid_IAgileObject))
   {
      *out = self;
      return S_OK;
   }
   *out = NULL;
   return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE uwp_source_add_ref(
      uwp_IFrameworkViewSource *self)
{
   return 2;
}

static ULONG STDMETHODCALLTYPE uwp_source_release(
      uwp_IFrameworkViewSource *self)
{
   return 1;
}

static HRESULT STDMETHODCALLTYPE uwp_source_get_iids(
      uwp_IFrameworkViewSource *self, ULONG *count, IID **iids)
{
   if (!count || !iids)
      return E_POINTER;
   *count = 0;
   if (!(*iids = (IID*)CoTaskMemAlloc(sizeof(IID))))
      return E_OUTOFMEMORY;
   **iids = uwp_iid_IFrameworkViewSource;
   *count = 1;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE uwp_source_get_runtime_class_name(
      uwp_IFrameworkViewSource *self, HSTRING *name)
{
   if (!name)
      return E_POINTER;
   return WindowsCreateString(
         L"Windows.ApplicationModel.Core.IFrameworkViewSource",
         UWP_STRLEN(L"Windows.ApplicationModel.Core.IFrameworkViewSource"),
         name);
}

static HRESULT STDMETHODCALLTYPE uwp_source_get_trust_level(
      uwp_IFrameworkViewSource *self, TrustLevel *level)
{
   if (!level)
      return E_POINTER;
   *level = BaseTrust;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE uwp_source_create_view(
      uwp_IFrameworkViewSource *self, uwp_IFrameworkView **view)
{
   if (!view)
      return E_POINTER;
   *view = &uwp_view;
   return S_OK;
}

/* The main function is only used to initialize our IFrameworkView. */
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev_instance,
      PWSTR cmd_line, int cmd_show)
{
   HSTRING_HEADER suffix_hdr;
   WIN32_FILE_ATTRIBUTE_DATA attrib;
   HSTRING suffix                           = NULL;
   HSTRING local_folder                     = NULL;
   HSTRING install_dir                      = NULL;
   HSTRING vfs_dir                          = NULL;
   HSTRING device_family                    = NULL;
   uwp_IApplicationDataStatics *data_statics = NULL;
   uwp_IApplicationData *data               = NULL;
   uwp_IPackageStatics *package_statics     = NULL;
   uwp_IPackage *package                    = NULL;
   uwp_IStorageFolder *folder               = NULL;
   uwp_IAnalyticsInfoStatics *analytics     = NULL;
   uwp_IAnalyticsVersionInfo *version_info  = NULL;
   uwp_ICoreApplication *app                = NULL;

   if (FAILED(RoInitialize(RO_INIT_MULTITHREADED)))
      return 1;

   uwp_app.window_visible = true;
   uwp_app.window_focused = true;

   if ((data_statics = (uwp_IApplicationDataStatics*)UWP_FACTORY(
               L"Windows.Storage.ApplicationData",
               &uwp_iid_IApplicationDataStatics)))
   {
      data_statics->lpVtbl->get_Current(data_statics, &data);
      data_statics->lpVtbl->Release(data_statics);
   }
   if (data)
   {
      data->lpVtbl->get_LocalFolder(data, &folder);
      data->lpVtbl->Release(data);
   }
   local_folder = uwp_folder_path(folder);
   UWP_RELEASE(folder);
   folder       = NULL;

   if ((package_statics = (uwp_IPackageStatics*)UWP_FACTORY(
               L"Windows.ApplicationModel.Package",
               &uwp_iid_IPackageStatics)))
   {
      package_statics->lpVtbl->get_Current(package_statics, &package);
      package_statics->lpVtbl->Release(package_statics);
   }
   if (package)
   {
      package->lpVtbl->get_InstalledLocation(package, &folder);
      package->lpVtbl->Release(package);
   }
   install_dir = uwp_folder_path(folder);
   UWP_RELEASE(folder);

   uwp_hstring_to_utf8(install_dir, uwp_dir_install,
         sizeof(uwp_dir_install) - 1);
   strlcat(uwp_dir_install, "\\", sizeof(uwp_dir_install));
   uwp_hstring_to_utf8(local_folder, uwp_dir_data,
         sizeof(uwp_dir_data) - 1);
   strlcat(uwp_dir_data, "\\", sizeof(uwp_dir_data));

   /* Delete VFS cache dir, we do this because this allows a far more
    * concise implementation than manually implementing a function to do this
    * This may be a little slower but shouldn't really matter as the cache dir
    * should never have more than a few items */
   if (     SUCCEEDED(WindowsCreateStringReference(L"\\VFSCACHE",
               UWP_STRLEN(L"\\VFSCACHE"), &suffix_hdr, &suffix))
         && SUCCEEDED(WindowsConcatString(local_folder, suffix, &vfs_dir))
         && GetFileAttributesExW(WindowsGetStringRawBuffer(vfs_dir, NULL),
               GetFileExInfoStandard, &attrib)
         && (attrib.dwFileAttributes != INVALID_FILE_ATTRIBUTES)
         && (attrib.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
   {
      uwp_IStorageFolderStatics *folder_statics =
         (uwp_IStorageFolderStatics*)UWP_FACTORY(
               L"Windows.Storage.StorageFolder",
               &uwp_iid_IStorageFolderStatics);
      __FIAsyncOperation_1_Windows__CStorage__CStorageFolder *op = NULL;
      uwp_IStorageFolder *vfs_folder                             = NULL;
      uwp_IStorageItem *vfs_item                                 = NULL;
      uwp_IAsyncAction *action                                   = NULL;

      if (folder_statics)
      {
         folder_statics->lpVtbl->GetFolderFromPathAsync(folder_statics,
               vfs_dir, &op);
         folder_statics->lpVtbl->Release(folder_statics);
      }

      /* Errors are ignored when deleting the VFS cache */
      if (     uwp_async_wait(op, &uwp_iid_C_StorageFolder, &vfs_folder)
            && vfs_folder)
      {
         if (SUCCEEDED(vfs_folder->lpVtbl->QueryInterface(vfs_folder,
                     &uwp_iid_IStorageItem, (void**)&vfs_item)))
         {
            if (SUCCEEDED(vfs_item->lpVtbl->DeleteAsyncOverloadDefaultOptions(
                        vfs_item, &action)))
               uwp_async_wait(action,
                     &uwp_iid_IAsyncActionCompletedHandler, NULL);
            vfs_item->lpVtbl->Release(vfs_item);
         }
         vfs_folder->lpVtbl->Release(vfs_folder);
      }
   }

   WindowsDeleteString(vfs_dir);
   WindowsDeleteString(local_folder);
   WindowsDeleteString(install_dir);

   if ((analytics = (uwp_IAnalyticsInfoStatics*)UWP_FACTORY(
               L"Windows.System.Profile.AnalyticsInfo",
               &uwp_iid_IAnalyticsInfoStatics)))
   {
      analytics->lpVtbl->get_VersionInfo(analytics, &version_info);
      analytics->lpVtbl->Release(analytics);
   }
   if (version_info)
   {
      version_info->lpVtbl->get_DeviceFamily(version_info, &device_family);
      version_info->lpVtbl->Release(version_info);
   }
   uwp_hstring_to_utf8(device_family, uwp_device_family,
         sizeof(uwp_device_family));
   WindowsDeleteString(device_family);
   uwp_app.is_xbox = string_is_equal(uwp_device_family, "Windows.Xbox");

   RARCH_LOG("[UWP] Data dir: %s\n", uwp_dir_data);
   RARCH_LOG("[UWP] Install dir: %s\n", uwp_dir_install);

   if (!(app = (uwp_ICoreApplication*)UWP_FACTORY(
               L"Windows.ApplicationModel.Core.CoreApplication",
               &uwp_iid_ICoreApplication)))
      return 1;

   app->lpVtbl->Run(app, &uwp_view_source);
   app->lpVtbl->Release(app);
   return 0;
}

/* Implement UWP equivalents of various win32_* functions */

bool is_running_on_xbox(void)
{
   return uwp_app.is_xbox;
}

bool win32_has_focus(void *data)
{
   return uwp_app.window_focused;
}

/* DwmGetCompositionTimingInfo is not available to app containers,
 * so the presenter paces on its own clock. */
retro_time_t win32_dwm_last_vblank_time(void)
{
   return 0;
}

/* The size arrives as one word in VIDEO_SCALE_PACK's layout, as the
 * prototype in win32_common.h says and every caller passes. */
bool win32_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   __x_ABI_CWindows_CFoundation_CSize size;
   size.Width  = (float)VIDEO_SCALE_W(dims);
   size.Height = (float)VIDEO_SCALE_H(dims);

   if (uwp_app.initialized)
   {
      uwp_IApplicationViewStatics2 *statics =
         (uwp_IApplicationViewStatics2*)UWP_FACTORY(
               L"Windows.UI.ViewManagement.ApplicationView",
               &uwp_iid_IApplicationViewStatics2);
      uwp_IApplicationView *view   = NULL;
      uwp_IApplicationView3 *view3 = NULL;

      if (statics)
      {
         statics->lpVtbl->GetForCurrentView(statics, &view);
         statics->lpVtbl->Release(statics);
      }
      if (view)
      {
         view->lpVtbl->QueryInterface(view,
               &uwp_iid_IApplicationView3, (void**)&view3);
         view->lpVtbl->Release(view);
      }
      if (view3)
      {
         boolean is_fullscreen = FALSE;
         boolean success       = FALSE;
         view3->lpVtbl->get_IsFullScreenMode(view3, &is_fullscreen);
         if (fullscreen != (is_fullscreen ? true : false))
         {
            if (fullscreen)
               view3->lpVtbl->TryEnterFullScreenMode(view3, &success);
            else
               view3->lpVtbl->ExitFullScreenMode(view3);
         }
         view3->lpVtbl->TryResizeView(view3, size, &success);
         view3->lpVtbl->Release(view3);
      }
   }
   else
   {
      /* In case the window is not activated yet,
       * TryResizeView will fail and we have to set the
       * initial parameters instead
       * Note that these are preserved after restarting the app
       * and used for the UWP splash screen size (!), so they
       * should be set only during init and not changed afterwards */
      uwp_IApplicationViewStatics3 *statics =
         (uwp_IApplicationViewStatics3*)UWP_FACTORY(
               L"Windows.UI.ViewManagement.ApplicationView",
               &uwp_iid_IApplicationViewStatics3);
      if (statics)
      {
         statics->lpVtbl->put_PreferredLaunchViewSize(statics, size);
         statics->lpVtbl->put_PreferredLaunchWindowingMode(statics,
               fullscreen
               ? ApplicationViewWindowingMode_FullScreen
               : ApplicationViewWindowingMode_PreferredLaunchViewSize);
         statics->lpVtbl->Release(statics);
      }
   }

   /* Setting the window size may sometimes fail "because UWP"
    * (i.e. we are on device with no windows, or Windows sandbox decides
    * the window can't be that small) so in case resizing fails we just
    * send a resized event back to RetroArch with old size (and report
    * success because otherwise it bails out hard about failing to set
    * video mode) */
   uwp_app.window_resized = true;
   return true;
}

void win32_show_cursor(void *data, bool state)
{
   uwp_ICoreWindow *window = UWP_THREAD_WINDOW();
   uwp_ICoreCursor *cursor = NULL;

   if (!window)
      return;

   if (state)
   {
      uwp_ICoreCursorFactory *factory = (uwp_ICoreCursorFactory*)UWP_FACTORY(
            L"Windows.UI.Core.CoreCursor", &uwp_iid_ICoreCursorFactory);
      if (factory)
      {
         factory->lpVtbl->CreateCursor(factory, CoreCursorType_Arrow, 0,
               &cursor);
         factory->lpVtbl->Release(factory);
      }
   }

   window->lpVtbl->put_PointerCursor(window, cursor);
   UWP_RELEASE(cursor);
}

bool win32_get_client_rect(RECT *rect)
{
   __x_ABI_CWindows_CFoundation_CRect bounds;
   uwp_IApplicationViewStatics2 *statics =
      (uwp_IApplicationViewStatics2*)UWP_FACTORY(
            L"Windows.UI.ViewManagement.ApplicationView",
            &uwp_iid_IApplicationViewStatics2);
   uwp_IApplicationView *view   = NULL;
   uwp_IApplicationView2 *view2 = NULL;

   bounds.X      = 0.0f;
   bounds.Y      = 0.0f;
   bounds.Width  = 0.0f;
   bounds.Height = 0.0f;

   if (statics)
   {
      statics->lpVtbl->GetForCurrentView(statics, &view);
      statics->lpVtbl->Release(statics);
   }
   if (view)
   {
      view->lpVtbl->QueryInterface(view,
            &uwp_iid_IApplicationView2, (void**)&view2);
      view->lpVtbl->Release(view);
   }
   if (view2)
   {
      view2->lpVtbl->get_VisibleBounds(view2, &bounds);
      view2->lpVtbl->Release(view2);
   }

   rect->top    = (LONG)bounds.Y;
   rect->left   = (LONG)bounds.X;
   rect->bottom = (LONG)(bounds.Y + bounds.Height);
   rect->right  = (LONG)(bounds.X + bounds.Width);

   return true;
}

/* The UWP side of win32_window_client_dims(): the desktop one in
 * win32_common.c is compiled out under __WINRT__. The swap chain
 * is made on the CoreWindow, and TryResizeView() settles the view
 * later, reporting it with the resize event win32_set_video_mode()
 * raises; the size asked for stands until then, as before. */
unsigned win32_window_client_dims(unsigned dims)
{
   return dims;
}

/* The UWP side of win32_check_window(): the desktop one in
 * win32_common.c is compiled out under __WINRT__. Its size goes
 * back as one word in VIDEO_SCALE_PACK's layout, the same as the
 * prototype in win32_common.h and every caller. */
void win32_check_window(void *data,
      bool *quit, bool *resize, unsigned *dims)
{
   *quit = uwp_app.window_closed;

   if (is_running_on_xbox())
   {
      /* The mode asked for where there is one, the display's own
       * size for either side that is left open */
      settings_t *settings = config_get_ptr();
      unsigned width       = settings->uints.video_fullscreen_x;
      unsigned height      = settings->uints.video_fullscreen_y;
      if (!width || !height)
      {
         unsigned display  = uwp_get_dims();
         if (!width)
            width          = VIDEO_SCALE_W(display);
         if (!height)
            height         = VIDEO_SCALE_H(display);
      }
      *dims                = VIDEO_SCALE_PACK(width, height);
      return;
   }

   /* Without its window the view has no size to report yet */
   if (!uwp_app.window)
      return;

   *resize                = uwp_app.window_resized;
   uwp_app.window_resized = false;

   if (*resize)
   {
      __x_ABI_CWindows_CFoundation_CRect bounds;
      FLOAT dpi = 96.0f;
      unsigned width;
      unsigned height;

      bounds.Width  = 0.0f;
      bounds.Height = 0.0f;

      if (uwp_app.display_info)
         uwp_app.display_info->lpVtbl->get_LogicalDpi(
               uwp_app.display_info, &dpi);
      uwp_app.window->lpVtbl->get_Bounds(uwp_app.window, &bounds);

      width  = (unsigned)UWP_DIPS_TO_PIXELS(bounds.Width, dpi);
      height = (unsigned)UWP_DIPS_TO_PIXELS(bounds.Height, dpi);
      *dims  = VIDEO_SCALE_PACK(width, height);
   }
}

void *uwp_get_corewindow(void)
{
   /* Not counted: the window outlives every caller */
   return UWP_THREAD_WINDOW();
}

/* The size of the display in pixels, as VIDEO_SCALE_PACK has it: read
 * once and kept. 0 until it can be read. */
unsigned uwp_get_dims(void)
{
   if (!uwp_app.display_dims)
      uwp_display_query(&uwp_app.display_dims, NULL, NULL);
   return uwp_app.display_dims;
}

/* Display server */

static void *uwp_display_server_init(void)
{
   return NULL;
}

static void uwp_display_server_destroy(void *data)
{
}

static float uwp_display_server_get_refresh_rate(void *data)
{
   float ret = 0.0f;
   uwp_display_query(NULL, &ret, NULL);
   return ret;
}

static void uwp_display_server_get_video_output_size(void *data,
      unsigned *dims, char *s, size_t len)
{
   if (dims)
      *dims = uwp_get_dims();
}

static bool uwp_display_server_get_metrics(void *data,
      enum display_metric_types type, float *value)
{
   unsigned dims;
   float dpi;

   if (!value)
      return false;

   *value = 0.0f;

   if (type == DISPLAY_METRIC_NONE)
      return false;

   dims = uwp_get_dims();

   switch (type)
   {
      case DISPLAY_METRIC_PIXEL_WIDTH:
         *value = (float)VIDEO_SCALE_W(dims);
         return true;
      case DISPLAY_METRIC_PIXEL_HEIGHT:
         *value = (float)VIDEO_SCALE_H(dims);
         return true;
      default:
         break;
   }

   /* Read once for a display; a change of display asks again */
   dpi = uwp_app.display_dpi;
   if (dpi <= 0.0f && uwp_display_query(NULL, NULL, &dpi))
      uwp_app.display_dpi = dpi;

   switch (type)
   {
      case DISPLAY_METRIC_MM_WIDTH:
         if (dpi > 0.0f)
            *value = (float)(254 * VIDEO_SCALE_W(dims)) / (dpi * 10.0f);
         return true;
      case DISPLAY_METRIC_MM_HEIGHT:
         if (dpi > 0.0f)
            *value = (float)(254 * VIDEO_SCALE_H(dims)) / (dpi * 10.0f);
         return true;
      case DISPLAY_METRIC_DPI:
         *value = dpi;
         return dpi > 0.0f;
      default:
         break;
   }

   return false;
}

void uwp_visit_core_packages(void (*visit)(const char*, void*), void *ctx)
{
   uwp_IPackageStatics *statics = (uwp_IPackageStatics*)UWP_FACTORY(
         L"Windows.ApplicationModel.Package", &uwp_iid_IPackageStatics);
   uwp_IPackage *current        = NULL;
   uwp_V_Package *dependencies  = NULL;
   unsigned size                = 0;
   unsigned i;

   if (statics)
   {
      statics->lpVtbl->get_Current(statics, &current);
      statics->lpVtbl->Release(statics);
   }
   if (current)
   {
      current->lpVtbl->get_Dependencies(current, &dependencies);
      current->lpVtbl->Release(current);
   }
   if (!dependencies)
      return;

   dependencies->lpVtbl->get_Size(dependencies, &size);

   for (i = 0; i < size; i++)
   {
      uwp_IPackage *package     = NULL;
      uwp_IPackage4 *package4   = NULL;
      uwp_IStorageFolder *folder = NULL;
      boolean optional          = FALSE;

      if (FAILED(dependencies->lpVtbl->GetAt(dependencies, i, &package))
            || !package)
         continue;

      if (SUCCEEDED(package->lpVtbl->QueryInterface(package,
                  &uwp_iid_IPackage4, (void**)&package4)))
      {
         package4->lpVtbl->get_IsOptional(package4, &optional);
         package4->lpVtbl->Release(package4);
      }

      if (     optional
            && SUCCEEDED(package->lpVtbl->get_InstalledLocation(
                  package, &folder)))
      {
         /* A UTF-16 path needs at most three UTF-8 bytes per code unit */
         char local[3 * (MAX_PATH - 1) + sizeof("\\cores")];
         HSTRING location = uwp_folder_path(folder);
         char *path       = local;
         folder->lpVtbl->Release(folder);
         if (WindowsGetStringLen(location) >= MAX_PATH)
            path = uwp_hstring_to_utf8_alloc(location,
                  STRLEN_CONST("\\cores"));
         else if (!uwp_hstring_to_utf8(location, local,
                  sizeof(local) - STRLEN_CONST("\\cores")))
            path = NULL;
         WindowsDeleteString(location);
         if (path)
         {
            strcat(path, "\\cores");
            visit(path, ctx);
            if (path != local)
               free(path);
         }
      }

      package->lpVtbl->Release(package);
   }

   dependencies->lpVtbl->Release(dependencies);
}

/* Input driver */

static void *uwp_input_init(const char *joypad_driver)
{
   input_keymaps_init_keyboard_lut(rarch_key_map_uwp);
   return (void*)-1;
}

static void uwp_input_free(void *data)
{
}

static uint64_t uwp_input_get_capabilities(void *data)
{
   return
           (1 << RETRO_DEVICE_JOYPAD)
         | (1 << RETRO_DEVICE_MOUSE)
         | (1 << RETRO_DEVICE_KEYBOARD)
         | (1 << RETRO_DEVICE_POINTER)
         | (1 << RETRO_DEVICE_ANALOG);
}

static void uwp_input_poll(void *data)
{
   uwp_current_input                = uwp_next_input;
   uwp_next_input.mouse_rel_x       = 0;
   uwp_next_input.mouse_rel_y       = 0;
   uwp_next_input.mouse_wheel_up   %= WHEEL_DELTA;
   uwp_next_input.mouse_wheel_left %= WHEEL_DELTA;
}

/* Which of @keys are down: bit n of @down for keys[n]. */
static void uwp_input_keys_down(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count,
      uint32_t *down)
{
   /* A core may ask from a thread of its own, which has no CoreWindow:
    * nothing is down there */
   uwp_ICoreWindow *window = UWP_THREAD_WINDOW();
   unsigned i;

   if (!window)
      return;

   for (i = 0; i < count; i++)
   {
      unsigned sym = rarch_keysym_lut[(enum retro_key)keys[i]];
      if (sym != (unsigned)VirtualKey_None && UWP_KEY_DOWN(window, sym))
         down[i >> 5] |= (1u << (i & 31));
   }
}

/* What the port's mouse is holding, for the controls bound to its
 * buttons. This driver does not hand its mice to the frontend. */
static unsigned uwp_input_bind_mouse_buttons(void *data, unsigned port)
{
   const struct uwp_input_state *input = &uwp_current_input;
   unsigned held                       = 0;
   if (input->mouse_left)
      held |= INPUT_POINTER_LEFT;
   if (input->mouse_right)
      held |= INPUT_POINTER_RIGHT;
   if (input->mouse_middle)
      held |= INPUT_POINTER_MIDDLE;
   if (input->mouse_button4)
      held |= INPUT_POINTER_BUTTON_4;
   if (input->mouse_button5)
      held |= INPUT_POINTER_BUTTON_5;
   if (input->mouse_wheel_up > WHEEL_DELTA)
      held |= INPUT_POINTER_WHEEL_UP;
   if (input->mouse_wheel_up < -WHEEL_DELTA)
      held |= INPUT_POINTER_WHEEL_DOWN;
   if (input->mouse_wheel_left > WHEEL_DELTA)
      held |= INPUT_POINTER_HWHEEL_UP;
   if (input->mouse_wheel_left < -WHEEL_DELTA)
      held |= INPUT_POINTER_HWHEEL_DOWN;
   return held;
}

static int16_t uwp_input_state(void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned index, unsigned id)
{
   const struct uwp_input_state *input = &uwp_current_input;
   bool screen                         = false;

   switch (device)
   {
      /* The RetroPad's buttons, the hotkeys and a stick's axes, where
       * they are bound to keys or mouse buttons, are the frontend's to
       * answer: it asks uwp_input_keys_down() for the keys once a poll. */
      case RETRO_DEVICE_KEYBOARD:
         if (id && id < RETROK_LAST)
         {
            uwp_ICoreWindow *window = UWP_THREAD_WINDOW();
            unsigned sym            = rarch_keysym_lut[(enum retro_key)id];
            return   window
                  && sym != (unsigned)VirtualKey_None
                  && UWP_KEY_DOWN(window, sym);
         }
         break;
      case RARCH_DEVICE_MOUSE_SCREEN:
         screen = true;
         /* fall-through */
      case RETRO_DEVICE_MOUSE:
         switch (id)
         {
            case RETRO_DEVICE_ID_MOUSE_X:
               return screen ? input->mouse_screen_x : input->mouse_rel_x;
            case RETRO_DEVICE_ID_MOUSE_Y:
               return screen ? input->mouse_screen_y : input->mouse_rel_y;
            case RETRO_DEVICE_ID_MOUSE_LEFT:
               return input->mouse_left;
            case RETRO_DEVICE_ID_MOUSE_RIGHT:
               return input->mouse_right;
            case RETRO_DEVICE_ID_MOUSE_WHEELUP:
               return input->mouse_wheel_up > WHEEL_DELTA;
            case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
               return input->mouse_wheel_up < -WHEEL_DELTA;
            case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP:
               return input->mouse_wheel_left > WHEEL_DELTA;
            case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN:
               return input->mouse_wheel_left < -WHEEL_DELTA;
            case RETRO_DEVICE_ID_MOUSE_MIDDLE:
               return input->mouse_middle;
            case RETRO_DEVICE_ID_MOUSE_BUTTON_4:
               return input->mouse_button4;
            case RETRO_DEVICE_ID_MOUSE_BUTTON_5:
               return input->mouse_button5;
            default:
               break;
         }
         break;
      case RARCH_DEVICE_POINTER_SCREEN:
         screen = true;
         /* fall-through */
      case RETRO_DEVICE_POINTER:
         switch (id)
         {
            case RETRO_DEVICE_ID_POINTER_COUNT:
               return input->touch_count;
            case RETRO_DEVICE_ID_POINTER_X:
            case RETRO_DEVICE_ID_POINTER_Y:
            case RETRO_DEVICE_ID_POINTER_PRESSED:
               if (index < UWP_MAX_TOUCH)
               {
                  const struct uwp_input_pointer *touch =
                     &input->touch[index];
                  uint32_t pos = screen ? touch->full_pos : touch->pos;
                  if (id == RETRO_DEVICE_ID_POINTER_X)
                     return VIDEO_POS_X(pos);
                  if (id == RETRO_DEVICE_ID_POINTER_Y)
                     return VIDEO_POS_Y(pos);
                  return touch->in_contact;
               }
               break;
            default:
               break;
         }
         break;
   }

   return 0;
}

void uwp_open_broadfilesystemaccess_settings(void)
{
   HSTRING_HEADER hdr;
   HSTRING uri                       = NULL;
   __FIAsyncOperation_1_boolean *op = NULL;

   if (     SUCCEEDED(WindowsCreateStringReference(
               L"ms-settings:privacy-broadfilesystemaccess",
               UWP_STRLEN(L"ms-settings:privacy-broadfilesystemaccess"),
               &hdr, &uri))
         && uwp_launch_uri(uri, &op))
   {
      UWP_RELEASE(op);
   }
}

static enum retro_language frontend_uwp_get_language(void)
{
   char lang_iso[16];
   uwp_IGlobalizationPreferencesStatics *statics =
      (uwp_IGlobalizationPreferencesStatics*)UWP_FACTORY(
            L"Windows.System.UserProfile.GlobalizationPreferences",
            &uwp_iid_IGlobalizationPreferencesStatics);
   uwp_V_String *languages = NULL;
   HSTRING lang            = NULL;
   const WCHAR *part;
   size_t used             = 0;
   unsigned i;

   if (statics)
   {
      statics->lpVtbl->get_Languages(statics, &languages);
      statics->lpVtbl->Release(statics);
   }
   if (languages)
   {
      languages->lpVtbl->GetAt(languages, 0, &lang);
      languages->lpVtbl->Release(languages);
   }

   part = WindowsGetStringRawBuffer(lang, NULL);

   for (i = 0; i < 3; i++)
   {
      const WCHAR *end;
      const WCHAR *next;
      while (*part == L'-')
         part++;
      if (!*part)
         break;
      end = part;
      while (*end && *end != L'-')
         end++;
      next = end;
      while (*next == L'-')
         next++;
      if (i != 1 || !*next)
      {
         if (i && used < sizeof(lang_iso) - 1)
            lang_iso[used++] = '_';
         while (part < end && used < sizeof(lang_iso) - 1)
         {
            if (*part > 127)
            {
               WindowsDeleteString(lang);
               return retroarch_get_language_from_iso("");
            }
            lang_iso[used++] = (char)*part++;
         }
      }
      part = next;
   }

   lang_iso[used] = '\0';
   WindowsDeleteString(lang);
   return retroarch_get_language_from_iso(lang_iso);
}

/* The devices an AQS filter selects, optionally of one kind. */
static uwp_V_DeviceInformation *uwp_find_devices(
      const WCHAR *filter, UINT32 filter_len, bool devices_only)
{
   HSTRING_HEADER hdr;
   HSTRING str                         = NULL;
   uwp_V_DeviceInformation *collection = NULL;
   __FIAsyncOperation_1_Windows__CDevices__CEnumeration__CDeviceInformationCollection
      *op                              = NULL;

   if (FAILED(WindowsCreateStringReference(filter, filter_len, &hdr, &str)))
      return NULL;

   if (devices_only)
   {
      uwp_IDeviceInformationStatics2 *statics =
         (uwp_IDeviceInformationStatics2*)UWP_FACTORY(
               L"Windows.Devices.Enumeration.DeviceInformation",
               &uwp_iid_IDeviceInformationStatics2);
      if (statics)
      {
         statics->lpVtbl->FindAllAsyncWithKindAqsFilterAndAdditionalProperties(
               statics, str, NULL, DeviceInformationKind_Device, &op);
         statics->lpVtbl->Release(statics);
      }
   }
   else
   {
      uwp_IDeviceInformationStatics *statics =
         (uwp_IDeviceInformationStatics*)UWP_FACTORY(
               L"Windows.Devices.Enumeration.DeviceInformation",
               &uwp_iid_IDeviceInformationStatics);
      if (statics)
      {
         statics->lpVtbl->FindAllAsyncAqsFilter(statics, str, &op);
         statics->lpVtbl->Release(statics);
      }
   }

   if (!uwp_async_wait(op, &uwp_iid_C_DeviceCollection, &collection))
      return NULL;
   return collection;
}

static const char *frontend_uwp_get_cpu_model_name(void)
{
   static const WCHAR id_prefix[]      =
      L"System.Devices.DeviceInstanceID:=\"";
   uwp_V_DeviceInformation *collection = NULL;
   uwp_IDeviceInformation *device      = NULL;
   HSTRING cpu_id                      = NULL;
   HSTRING cpu_name                    = NULL;
   unsigned size                       = 0;

   if (is_running_on_xbox())
   {
      /* Use Gaming Device Information API for specific Xbox model */
      GAMING_DEVICE_MODEL_INFORMATION device_info;

      device_info.vendorId = GAMING_DEVICE_VENDOR_ID_NONE;
      device_info.deviceId = GAMING_DEVICE_DEVICE_ID_NONE;

      if (SUCCEEDED(GetGamingDeviceModelInformation(&device_info)))
      {
         switch (device_info.deviceId)
         {
            case GAMING_DEVICE_DEVICE_ID_XBOX_ONE:
               return "Xbox One CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_ONE_S:
               return "Xbox One S CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_ONE_X:
               return "Xbox One X CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_ONE_X_DEVKIT:
               return "Xbox One X DevKit CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_S:
               return "Xbox Series S CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_X:
               return "Xbox Series X CPU";
            case GAMING_DEVICE_DEVICE_ID_XBOX_SERIES_X_DEVKIT:
               return "Xbox Series X DevKit CPU";
            default:
               return "Xbox CPU (Unknown Model)";
         }
      }
      return "Xbox CPU";
   }

   /* The CPU does not change: enumerated once */
   if (uwp_cpu_model_name[0])
      return uwp_cpu_model_name;

   /* Enumerate all CPU DeviceInterfaces, and get DeviceInstanceID of the
    * first one.
    * GUID_DEVICE_PROCESSOR: {97FADB10-4E33-40AE-359C-8BEF029DBDD0} */
   if ((collection = uwp_find_devices(
         L"System.Devices.InterfaceClassGuid:=\"{97FADB10-4E33-40AE-359C-8BEF029DBDD0}\"",
         UWP_STRLEN(L"System.Devices.InterfaceClassGuid:=\"{97FADB10-4E33-40AE-359C-8BEF029DBDD0}\""),
         false)))
   {
      collection->lpVtbl->get_Size(collection, &size);
      if (size > 0)
         collection->lpVtbl->GetAt(collection, 0, &device);
      collection->lpVtbl->Release(collection);
   }

   if (device)
   {
      HSTRING_HEADER key_hdr;
      HSTRING key                 = NULL;
      uwp_M_StringInspectable *props = NULL;
      IInspectable *value         = NULL;
      uwp_IPropertyValue *boxed   = NULL;

      device->lpVtbl->get_Properties(device, &props);
      device->lpVtbl->Release(device);
      device = NULL;

      if (props)
      {
         if (SUCCEEDED(WindowsCreateStringReference(
                     L"System.Devices.DeviceInstanceID",
                     UWP_STRLEN(L"System.Devices.DeviceInstanceID"),
                     &key_hdr, &key)))
            props->lpVtbl->Lookup(props, key, &value);
         props->lpVtbl->Release(props);
      }

      if (value)
      {
         if (SUCCEEDED(value->lpVtbl->QueryInterface(value,
                     &uwp_iid_IPropertyValue, (void**)&boxed)))
         {
            boxed->lpVtbl->GetString(boxed, &cpu_id);
            boxed->lpVtbl->Release(boxed);
         }
         value->lpVtbl->Release(value);
      }
   }

   if (WindowsGetStringLen(cpu_id))
   {
      /* Get the Device with the same ID as the DeviceInterface
       * Then get the name (description) of that Device
       * We have to do this because the DeviceInterface we get doesn't
       * have a proper description. */
      WCHAR filter[320];
      UINT32 id_len   = 0;
      const WCHAR *id = WindowsGetStringRawBuffer(cpu_id, &id_len);
      UINT32 pre_len  = UWP_STRLEN(id_prefix);

      /* A device instance ID is 200 characters at most */
      if (pre_len + id_len + 2 <= sizeof(filter) / sizeof(filter[0]))
      {
         memcpy(filter, id_prefix, pre_len * sizeof(WCHAR));
         memcpy(filter + pre_len, id, id_len * sizeof(WCHAR));
         filter[pre_len + id_len]     = L'"';
         filter[pre_len + id_len + 1] = L'\0';

         size = 0;
         if ((collection = uwp_find_devices(filter,
                     pre_len + id_len + 1, true)))
         {
            collection->lpVtbl->get_Size(collection, &size);
            if (size > 0)
               collection->lpVtbl->GetAt(collection, 0, &device);
            collection->lpVtbl->Release(collection);
         }
      }
   }
   WindowsDeleteString(cpu_id);

   if (device)
   {
      device->lpVtbl->get_Name(device, &cpu_name);
      device->lpVtbl->Release(device);
   }

   uwp_hstring_to_utf8(cpu_name, uwp_cpu_model_name,
         sizeof(uwp_cpu_model_name));
   WindowsDeleteString(cpu_name);

   if (uwp_cpu_model_name[0])
      return uwp_cpu_model_name;
   return "Unknown";
}

/* Frontend driver */

static size_t frontend_uwp_get_os(char *s, size_t len, int *major, int *minor)
{
   size_t _len;
   SYSTEM_INFO si;
   OSVERSIONINFOEXA vi;
   char build_str[11];
   const char *name = NULL;
   const char *arch = NULL;

   memset(&vi, 0, sizeof(vi));
   vi.dwOSVersionInfoSize = sizeof(vi);

   GetSystemInfo(&si);
   GetVersionExA((OSVERSIONINFOA*)&vi);

   switch (si.wProcessorArchitecture)
   {
      case PROCESSOR_ARCHITECTURE_AMD64:
         arch = "x64";
         break;
      case PROCESSOR_ARCHITECTURE_ARM64:
         arch = "ARM64";
         break;
      default:
         break;
   }

   if (major)
      *major = (int)vi.dwMajorVersion;

   if (minor)
      *minor = (int)vi.dwMinorVersion;

   if (vi.dwMajorVersion == 10)
   {
      if (vi.wProductType != VER_NT_WORKSTATION)
      {
         if (vi.dwBuildNumber >= 26100)
            name = "Windows Server 2025";
         else if (vi.dwBuildNumber >= 20348)
            name = "Windows Server 2022";
         else if (vi.dwBuildNumber >= 17763)
            name = "Windows Server 2019";
         else if (vi.dwBuildNumber >= 14393)
            name = "Windows Server 2016";
      }
      else if (vi.dwBuildNumber >= 22000)
         name = "Windows 11";
      else if (vi.dwBuildNumber >= 10240)
         name = "Windows 10";
   }

   /* A version with no name of its own goes by its numbers */
   if (name)
      _len = strlcpy(s, name, len);
   else
      _len = snprintf(s, len, "Windows %lu.%lu",
            (unsigned long)vi.dwMajorVersion,
            (unsigned long)vi.dwMinorVersion);

   if (arch)
   {
      _len += strlcpy_lit(s + _len, " ",  len - _len);
      _len += strlcpy(s + _len, arch, len - _len);
   }

   snprintf(build_str, sizeof(build_str), "%lu",
         (unsigned long)vi.dwBuildNumber);
   _len += strlcpy_lit(s + _len, " Build ", len - _len);
   _len += strlcpy(s + _len, build_str, len - _len);

   if (*vi.szCSDVersion)
   {
      _len += strlcpy_lit(s + _len, " ", len - _len);
      _len += strlcpy(s + _len, vi.szCSDVersion, len - _len);
   }

   if (*uwp_device_family)
   {
      _len += strlcpy_lit(s + _len, " ", len - _len);
      _len += strlcpy(s + _len, uwp_device_family, len - _len);
   }

   return _len;
}

static void frontend_uwp_init(void *data) { }

static enum frontend_powerstate frontend_uwp_get_powerstate(
      int *seconds, int *percent)
{
   SYSTEM_POWER_STATUS status;
   enum frontend_powerstate
      ret         = FRONTEND_POWERSTATE_NONE;

   if (GetSystemPowerStatus(&status))
   {
      if (status.BatteryFlag == 0xFF)
         ret      = FRONTEND_POWERSTATE_NONE;
      else if (status.BatteryFlag & (1 << 7))
         ret      = FRONTEND_POWERSTATE_NO_SOURCE;
      else if (status.BatteryFlag & (1 << 3))
         ret      = FRONTEND_POWERSTATE_CHARGING;
      else if (status.ACLineStatus == 1)
         ret      = FRONTEND_POWERSTATE_CHARGED;
      else
         ret      = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

      *percent    = (int)status.BatteryLifePercent;
      *seconds    = (int)status.BatteryLifeTime;

      if (*percent == 255)
         *percent = 0;
   }

   return ret;
}

static enum frontend_architecture frontend_uwp_get_arch(void)
{
   SYSTEM_INFO si = {{0}};

   GetSystemInfo(&si);

   switch (si.wProcessorArchitecture)
   {
      case PROCESSOR_ARCHITECTURE_AMD64:
         return FRONTEND_ARCH_X86_64;
      case PROCESSOR_ARCHITECTURE_ARM64:
         return FRONTEND_ARCH_ARMV8;
      default:
         break;
   }

   return FRONTEND_ARCH_NONE;
}

static int frontend_uwp_parse_drive_list(void *data, bool load_content)
{
#ifdef HAVE_MENU
   int i;
   menu_rows_t            *list = (menu_rows_t*)data;
   enum msg_hash_enums enum_idx = load_content ?
         MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR :
         MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;
   bool have_any_drives         = false;
   DWORD drives                 = GetLogicalDrives();

   for (i = 0; i < 26; i++)
   {
      if (drives & (1 << i))
      {
         char driveName[4];
         driveName[0] = (char)('A' + i);
         driveName[1] = ':';
         driveName[2] = '\\';
         driveName[3] = '\0';
         menu_entries_append(list,
            driveName,
            msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
         have_any_drives = true;
      }
   }

   menu_entries_append(list,
      uwp_dir_data,
      msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
      enum_idx,
      FILE_TYPE_DIRECTORY, 0, 0, NULL);

   if (!have_any_drives)
   {
      menu_entries_append(list,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILE_BROWSER_OPEN_PICKER),
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_BROWSER_OPEN_PICKER),
         MENU_ENUM_LABEL_FILE_BROWSER_OPEN_PICKER,
         MENU_SETTING_ACTION, 0, 0, NULL);

      if (string_is_equal(uwp_device_family, "Windows.Desktop"))
      {
         menu_entries_append(list,
            msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_FILE_BROWSER_OPEN_UWP_PERMISSIONS),
            msg_hash_to_str(
               MENU_ENUM_LABEL_FILE_BROWSER_OPEN_UWP_PERMISSIONS),
            MENU_ENUM_LABEL_FILE_BROWSER_OPEN_UWP_PERMISSIONS,
            MENU_SETTING_ACTION, 0, 0, NULL);
      }
   }
#endif

   return 0;
}

static void frontend_uwp_env_get(int *argc, char *argv[],
      void *args, void *params_data)
{
   /* On UWP, we have to use the writable directory
    * instead of the install directory. */
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_ASSETS],
      "~\\assets\\", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
      "~\\filters\\audio\\", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
      "~\\filters\\video\\", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CHEATS],
      "~\\cheats\\", sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_DATABASE],
      "~\\database\\rdb\\", sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_PLAYLIST],
      "~\\playlists\\", sizeof(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG],
      "~\\config\\record\\", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],
      "~\\recordings\\", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
      "~\\config\\", sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_REMAP],
      "~\\config\\remaps\\", sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS],
      "~\\assets\\wallpapers\\", sizeof(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS],
      "~\\thumbnails\\", sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_OVERLAY],
      "~\\overlays\\", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY],
      "~\\overlays\\keyboards\\", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));
   /* This one is an exception: cores have to be loaded from
    * the install directory,
    * since this is the only place UWP apps can take .dlls from */
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE],
      ":\\cores\\", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
      "~\\info\\", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
      "~\\autoconfig\\", sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SHADER],
      "~\\shaders\\", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS],
      "~\\downloads\\", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT],
      "~\\screenshots\\", sizeof(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SRAM],
      "~\\saves\\", sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SAVESTATE],
      "~\\states\\", sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
      "~\\system\\", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_LOGS],
      "~\\logs\\", sizeof(g_defaults.dirs[DEFAULT_DIR_LOGS]));

#ifdef HAVE_MENU
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES) || defined(HAVE_OPENGL_CORE)
   if (string_is_equal(uwp_device_family, "Windows.Mobile"))
      strlcpy_lit(g_defaults.settings_menu, "glui", sizeof(g_defaults.settings_menu));
#endif
#endif

#ifndef IS_SALAMANDER
   {
      char custom_ini_path[PATH_MAX_LENGTH];
      fill_pathname_expand_special(custom_ini_path,
            "~\\custom.ini", sizeof(custom_ini_path));
      dir_check_defaults(custom_ini_path);
   }
#endif
}

static enum rarch_display_type frontend_uwp_get_display_type(void)
{
   return RARCH_DISPLAY_WIN32;
}

#ifdef HAVE_DYNAMIC
static const char *frontend_uwp_core_name(bool salamander)
{
   return salamander ? NULL : "dll";
}
#endif

/* Clipboard */

/* What is on the clipboard, if it holds the format the named
 * StandardDataFormats property stands for. The caller releases it. */
static uwp_IDataPackageView *uwp_clipboard_content(
      HRESULT (STDMETHODCALLTYPE *get_format)(
         uwp_IStandardDataFormatsStatics*, HSTRING*),
      uwp_IStandardDataFormatsStatics *formats)
{
   uwp_IClipboardStatics *clipboard = (uwp_IClipboardStatics*)UWP_FACTORY(
         L"Windows.ApplicationModel.DataTransfer.Clipboard",
         &uwp_iid_IClipboardStatics);
   uwp_IDataPackageView *view       = NULL;
   HSTRING format                   = NULL;
   boolean contains                 = FALSE;

   if (clipboard)
   {
      clipboard->lpVtbl->GetContent(clipboard, &view);
      clipboard->lpVtbl->Release(clipboard);
   }

   if (view)
   {
      if (SUCCEEDED(get_format(formats, &format)))
         view->lpVtbl->Contains(view, format, &contains);
      WindowsDeleteString(format);
      if (!contains)
      {
         view->lpVtbl->Release(view);
         view = NULL;
      }
   }

   return view;
}

char *frontend_clipboard_get_text(void)
{
   uwp_IStandardDataFormatsStatics *formats =
      (uwp_IStandardDataFormatsStatics*)UWP_FACTORY(
            L"Windows.ApplicationModel.DataTransfer.StandardDataFormats",
            &uwp_iid_IStandardDataFormatsStatics);
   uwp_IDataPackageView *view    = NULL;
   __FIAsyncOperation_1_HSTRING *op = NULL;
   HSTRING text                  = NULL;
   char *ret                     = NULL;

   if (!formats)
      return NULL;

   view = uwp_clipboard_content(formats->lpVtbl->get_Text, formats);
   formats->lpVtbl->Release(formats);
   if (!view)
      return NULL;

   view->lpVtbl->GetTextAsync(view, &op);
   view->lpVtbl->Release(view);

   if (uwp_async_wait(op, &uwp_iid_C_String, &text))
   {
      /* The clipboard holding an empty string is still text */
      if (!(ret = uwp_hstring_to_utf8_alloc(text, 0)))
         ret = (char*)calloc(1, 1);
      WindowsDeleteString(text);
   }

   return ret;
}

bool frontend_clipboard_set_text(const char *text)
{
   HSTRING_HEADER hdr;
   HSTRING cls                      = NULL;
   HSTRING str                      = NULL;
   IInspectable *instance           = NULL;
   uwp_IDataPackage *package        = NULL;
   uwp_IClipboardStatics *clipboard = NULL;
   bool ret                         = false;

   if (!text)
      return false;

   /* An empty string is text too, and a NULL HSTRING is one. Anything
    * else is converted into the buffer of the string itself. */
   if (*text)
   {
      HSTRING_BUFFER buffer = NULL;
      WCHAR *wide           = NULL;
      int text_len          = (int)strlen(text);
      int wide_len          = MultiByteToWideChar(CP_UTF8, 0,
            text, text_len, NULL, 0);

      if (     wide_len <= 0
            || FAILED(WindowsPreallocateStringBuffer((UINT32)wide_len,
                  &wide, &buffer)))
         return false;

      MultiByteToWideChar(CP_UTF8, 0, text, text_len, wide, wide_len);

      if (FAILED(WindowsPromoteStringBuffer(buffer, &str)))
      {
         WindowsDeleteStringBuffer(buffer);
         return false;
      }
   }

   if (     SUCCEEDED(WindowsCreateStringReference(
               L"Windows.ApplicationModel.DataTransfer.DataPackage",
               UWP_STRLEN(L"Windows.ApplicationModel.DataTransfer.DataPackage"),
               &hdr, &cls))
         && SUCCEEDED(RoActivateInstance(cls, &instance)))
   {
      if (SUCCEEDED(instance->lpVtbl->QueryInterface(instance,
                  &uwp_iid_IDataPackage, (void**)&package)))
      {
         if (     SUCCEEDED(package->lpVtbl->SetText(package, str))
               && (clipboard = (uwp_IClipboardStatics*)UWP_FACTORY(
                     L"Windows.ApplicationModel.DataTransfer.Clipboard",
                     &uwp_iid_IClipboardStatics)))
         {
            ret = SUCCEEDED(clipboard->lpVtbl->SetContent(clipboard, package));
            clipboard->lpVtbl->Release(clipboard);
         }
         package->lpVtbl->Release(package);
      }
      instance->lpVtbl->Release(instance);
   }

   WindowsDeleteString(str);
   return ret;
}

char *frontend_clipboard_get_file(void)
{
   uwp_IStandardDataFormatsStatics *formats =
      (uwp_IStandardDataFormatsStatics*)UWP_FACTORY(
            L"Windows.ApplicationModel.DataTransfer.StandardDataFormats",
            &uwp_iid_IStandardDataFormatsStatics);
   uwp_IDataPackageView *view = NULL;
   __FIAsyncOperation_1___FIVectorView_1_Windows__CStorage__CIStorageItem
      *op                     = NULL;
   uwp_V_StorageItem *items   = NULL;
   uwp_IStorageItem *item     = NULL;
   HSTRING path               = NULL;
   unsigned size              = 0;
   char *ret                  = NULL;

   if (!formats)
      return NULL;

   view = uwp_clipboard_content(formats->lpVtbl->get_StorageItems, formats);
   formats->lpVtbl->Release(formats);
   if (!view)
      return NULL;

   view->lpVtbl->GetStorageItemsAsync(view, &op);
   view->lpVtbl->Release(view);

   if (!uwp_async_wait(op, &uwp_iid_C_StorageItems, &items) || !items)
      return NULL;

   items->lpVtbl->get_Size(items, &size);
   if (size == 1)
      items->lpVtbl->GetAt(items, 0, &item);
   items->lpVtbl->Release(items);

   if (item)
   {
      item->lpVtbl->get_Path(item, &path);
      item->lpVtbl->Release(item);
      ret = uwp_hstring_to_utf8_alloc(path, 0);
      WindowsDeleteString(path);
   }

   return ret;
}

bool frontend_clipboard_get_image(struct clipboard_image *image)
{
   uwp_IStandardDataFormatsStatics *formats =
      (uwp_IStandardDataFormatsStatics*)UWP_FACTORY(
            L"Windows.ApplicationModel.DataTransfer.StandardDataFormats",
            &uwp_iid_IStandardDataFormatsStatics);
   uwp_IDataPackageView *view                = NULL;
   uwp_IRandomAccessStreamReference *ref     = NULL;
   uwp_IRandomAccessStreamWithContentType *typed_stream = NULL;
   __FIAsyncOperation_1_Windows__CStorage__CStreams__CRandomAccessStreamReference
      *ref_op                                = NULL;
   __FIAsyncOperation_1_Windows__CStorage__CStreams__CIRandomAccessStreamWithContentType
      *stream_op                             = NULL;
   IStream *stream                           = NULL;
   IWICImagingFactory *factory               = NULL;
   IWICBitmapDecoder *decoder                = NULL;
   IWICBitmapFrameDecode *frame              = NULL;
   IWICFormatConverter *converter            = NULL;
   uint32_t *pixels                          = NULL;
   UINT w                                    = 0;
   UINT h                                    = 0;
   bool ret                                  = false;

   if (!formats)
      return false;

   view = uwp_clipboard_content(formats->lpVtbl->get_Bitmap, formats);
   formats->lpVtbl->Release(formats);
   if (!view)
      return false;

   view->lpVtbl->GetBitmapAsync(view, &ref_op);
   view->lpVtbl->Release(view);

   if (!uwp_async_wait(ref_op, &uwp_iid_C_StreamReference, &ref) || !ref)
      return false;

   ref->lpVtbl->OpenReadAsync(ref, &stream_op);
   ref->lpVtbl->Release(ref);

   if (     !uwp_async_wait(stream_op, &uwp_iid_C_StreamWithContentType,
               &typed_stream)
         || !typed_stream)
      return false;

   CreateStreamOverRandomAccessStream((IUnknown*)typed_stream,
         &uwp_iid_IStream, (void**)&stream);
   typed_stream->lpVtbl->Release(typed_stream);
   if (!stream)
      return false;

   /* The imaging component decodes on this thread, and writes the
    * pixels straight into the memory the caller is given */
   if (SUCCEEDED(CoCreateInstance(&uwp_clsid_WICImagingFactory, NULL,
               CLSCTX_INPROC_SERVER, &uwp_iid_IWICImagingFactory,
               (void**)&factory)))
   {
      if (SUCCEEDED(factory->lpVtbl->CreateDecoderFromStream(factory,
                  stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder)))
      {
         decoder->lpVtbl->GetFrame(decoder, 0, &frame);
         decoder->lpVtbl->Release(decoder);
      }

      if (frame)
      {
         if (     SUCCEEDED(frame->lpVtbl->GetSize(frame, &w, &h))
               && w && h && w <= CLIPBOARD_MAX_PIXELS / h
               && SUCCEEDED(factory->lpVtbl->CreateFormatConverter(
                     factory, &converter)))
         {
            if (     SUCCEEDED(converter->lpVtbl->Initialize(converter,
                        (IWICBitmapSource*)frame, &uwp_wic_format_bgra,
                        WICBitmapDitherTypeNone, NULL, 0.0,
                        WICBitmapPaletteTypeCustom))
                  && (pixels = (uint32_t*)malloc((size_t)w * h * 4)))
            {
               if (SUCCEEDED(converter->lpVtbl->CopyPixels(converter, NULL,
                           w * 4, w * h * 4, (BYTE*)pixels)))
               {
                  image->pixels = pixels;
                  image->width  = w;
                  image->height = h;
                  ret           = true;
               }
               else
                  free(pixels);
            }
            converter->lpVtbl->Release(converter);
         }
         frame->lpVtbl->Release(frame);
      }

      factory->lpVtbl->Release(factory);
   }

   stream->lpVtbl->Release(stream);
   return ret;
}
