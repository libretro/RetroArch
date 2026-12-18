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


/* The main window registers this target on its owning thread while the
 * search keyboard is open. The menu thread hit-tests the queued drop. */
#include <ole2.h>

static HWND win32_text_drop_window;
static bool win32_text_drop_offered;

static FORMATETC win32_text_format = {
   CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};

static HRESULT STDMETHODCALLTYPE win32_drop_query(IDropTarget *self,
      REFIID iid, void **out)
{
   static const IID unknown = {0, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   static const IID target = {0x122, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   if (!out)
      return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(iid, &unknown) && !IsEqualIID(iid, &target))
      return E_NOINTERFACE;
   *out = self;
   return S_OK;
}

/* Static target, with process lifetime. */
static ULONG STDMETHODCALLTYPE win32_drop_ref(IDropTarget *self) { return 2; }
static ULONG STDMETHODCALLTYPE win32_drop_unref(IDropTarget *self) { return 1; }

static HRESULT STDMETHODCALLTYPE win32_drop_enter(IDropTarget *self,
      IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
   win32_text_drop_offered = data && data->lpVtbl->QueryGetData(data,
         &win32_text_format) == S_OK;
   *effect &= win32_text_drop_offered ? DROPEFFECT_COPY : DROPEFFECT_NONE;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE win32_drop_over(IDropTarget *self,
      DWORD keys, POINTL pt, DWORD *effect)
{
   *effect &= win32_text_drop_offered ? DROPEFFECT_COPY : DROPEFFECT_NONE;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE win32_drop_leave(IDropTarget *self)
{
   win32_text_drop_offered = false;
   return S_OK;
}

static HRESULT STDMETHODCALLTYPE win32_drop_receive(IDropTarget *self,
      IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
   STGMEDIUM medium;
   POINT client = {pt.x, pt.y};
   DWORD allowed = *effect;
   *effect = DROPEFFECT_NONE;
   if (!(allowed & DROPEFFECT_COPY) || !data || !menu_driver_accepts_search_text()
         || !ScreenToClient(win32_text_drop_window, &client)
         || FAILED(data->lpVtbl->GetData(data, &win32_text_format, &medium)))
      return S_OK;
   if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
   {
      const WCHAR *text = (const WCHAR*)GlobalLock(medium.hGlobal);
      if (text)
      {
         size_t cap = GlobalSize(medium.hGlobal) / sizeof(*text);
         const WCHAR *end = wmemchr(text, 0, cap);
         if (end && end > text && end - text <= INT_MAX)
         {
            int units = (int)(end - text);
            int bytes = WideCharToMultiByte(CP_UTF8, 0, text, units,
                  NULL, 0, NULL, NULL);
            char *utf8 = bytes ? (char*)malloc(bytes) : NULL;
            if (utf8 && WideCharToMultiByte(CP_UTF8, 0, text, units,
                     utf8, bytes, NULL, NULL) == bytes
                  && menu_driver_drop_text(utf8, bytes, client.x, client.y))
               *effect = DROPEFFECT_COPY;
            free(utf8);
         }
         GlobalUnlock(medium.hGlobal);
      }
   }
   ReleaseStgMedium(&medium);
   return S_OK;
}

static IDropTargetVtbl win32_text_drop_vtable = {
   win32_drop_query, win32_drop_ref, win32_drop_unref, win32_drop_enter,
   win32_drop_over, win32_drop_leave, win32_drop_receive
};
static IDropTarget win32_text_drop_target = { &win32_text_drop_vtable };

static void win32_text_drop_sync(HWND hwnd, bool enable)
{
   if (enable && !win32_text_drop_window && SUCCEEDED(OleInitialize(NULL)))
   {
      if (SUCCEEDED(RegisterDragDrop(hwnd, &win32_text_drop_target)))
         win32_text_drop_window = hwnd;
      else
         OleUninitialize();
   }
   else if (!enable && win32_text_drop_window == hwnd)
   {
      win32_text_drop_window = NULL;
      RevokeDragDrop(hwnd);
      OleUninitialize();
   }
}
