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


/* Native files, browser image data and OSK text share the window target.
 * The menu thread hit-tests queued payloads. */
#include <compat/win32_guid.h>
#include <ole2.h>

#include <vfs/vfs_mtp.h>
#ifdef VFS_HAVE_MTP
static FORMATETC win32_shell_format = {
   0, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};
#endif

static HWND win32_text_drop_window;
static bool win32_text_drop_offered;

static FORMATETC win32_text_format = {
   CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};

static FORMATETC win32_file_format = {
   CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};
static FORMATETC win32_png_format = {
   0, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};
static FORMATETC win32_dib_format = {
   CF_DIB, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};
static FORMATETC win32_url_format = {
   0, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
};
static FORMATETC win32_contents_format = {
   0, NULL, DVASPECT_CONTENT, 0, TYMED_ISTREAM | TYMED_HGLOBAL
};

static FORMATETC *win32_drop_format(IDataObject *data)
{
   FORMATETC *formats[] = { &win32_png_format, &win32_file_format,
      &win32_contents_format, &win32_dib_format, &win32_url_format, &win32_text_format
#ifdef VFS_HAVE_MTP
      , &win32_shell_format
#endif
   };
   unsigned i;
#ifdef HAVE_RQR
   if (qr_drag_running)
      return NULL;
#endif
   if (!data)
      return NULL;
   if (menu_driver_accepts_drop_text())
      return data->lpVtbl->QueryGetData(data, &win32_text_format) == S_OK
         ? &win32_text_format : NULL;
   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
      if (formats[i]->cfFormat && data->lpVtbl->QueryGetData(data, formats[i]) == S_OK)
         return formats[i];
   return NULL;
}

/* Wrap a true-colour packed DIB for the existing BMP decoder. */
static bool win32_copy_dib(char *dst, const void *src, size_t size)
{
   BITMAPFILEHEADER file = {0};
   BITMAPINFOHEADER info;
   size_t offset;
   if (size < sizeof(info))
      return false;
   memcpy(&info, src, sizeof(info));
   if (info.biSize < sizeof(info) || info.biSize > size || info.biPlanes != 1
         || (info.biBitCount != 24 && info.biBitCount != 32)
         || (info.biCompression != BI_RGB && info.biCompression != BI_BITFIELDS))
      return false;
   offset = info.biSize;
   if (info.biCompression == BI_BITFIELDS && offset == sizeof(info))
      offset += 3 * sizeof(DWORD);
   if (offset >= size || info.biClrUsed > (size - offset) / sizeof(RGBQUAD))
      return false;
   offset += info.biClrUsed * sizeof(RGBQUAD);
   file.bfType    = 0x4d42;
   file.bfSize    = (DWORD)(sizeof(file) + size);
   file.bfOffBits = (DWORD)(sizeof(file) + offset);
   memcpy(dst, &file, sizeof(file));
   memcpy(dst + sizeof(file), src, size);
   return true;
}

static bool win32_drop_image(STGMEDIUM *medium, POINT point, bool dib)
{
   struct menu_file_drop *drop;
   STATSTG stat;
   size_t size;
   char *dst;
   size_t prefix = dib ? sizeof(BITMAPFILEHEADER) : 0;
   bool copied = false;
   if (medium->tymed == TYMED_HGLOBAL && medium->hGlobal)
      size = GlobalSize(medium->hGlobal);
   else if (!dib && medium->tymed == TYMED_ISTREAM && medium->pstm
         && SUCCEEDED(medium->pstm->lpVtbl->Stat(medium->pstm, &stat, STATFLAG_NONAME))
         && !stat.cbSize.HighPart)
      size = stat.cbSize.LowPart;
   else
      return false;
   if (!size || size > 64 * 1024 * 1024)
      return false;
   drop = menu_driver_drop_image_new(size + prefix, point.x, point.y, &dst);
   if (!drop)
      return false;
   if (medium->tymed == TYMED_ISTREAM)
   {
      ULONG read = 0;
      LARGE_INTEGER start;
      start.QuadPart = 0;
      if (SUCCEEDED(medium->pstm->lpVtbl->Seek(medium->pstm, start,
                  STREAM_SEEK_SET, NULL)))
         copied = SUCCEEDED(medium->pstm->lpVtbl->Read(medium->pstm, dst,
                  (ULONG)size, &read)) && read == size;
   }
   else
   {
      const void *src = GlobalLock(medium->hGlobal);
      if (src)
      {
         if (dib)
            copied = win32_copy_dib(dst, src, size);
         else
         {
            memcpy(dst, src, size);
            copied = true;
         }
         GlobalUnlock(medium->hGlobal);
      }
   }
   if (!copied)
   {
      free(drop);
      return false;
   }
   if (!dib && size >= 18 && !memcmp(dst, "[InternetShortcut]", 18))
   {
      char *line = strstr(dst, "\nURL=");
      bool queued = line && menu_driver_drop_text(line + 5,
            strcspn(line + 5, "\r\n"), point.x, point.y);
      free(drop);
      return queued;
   }
   return menu_driver_drop_files(drop);
}

static HRESULT STDMETHODCALLTYPE win32_drop_query(IDropTarget *self,
      REFIID iid, void **out)
{
   static const IID unknown = {0, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   static const IID target = {0x122, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   if (!out)
      return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(iid, RETRO_GUID_REF(unknown)) && !IsEqualIID(iid, RETRO_GUID_REF(target)))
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
   win32_text_drop_offered = win32_drop_format(data) != NULL;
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

static bool win32_drop_text_medium(STGMEDIUM *medium, POINT client, bool movie_only)
{
   bool queued = false;
   if (medium->tymed == TYMED_HGLOBAL && medium->hGlobal)
   {
      const WCHAR *text = (const WCHAR*)GlobalLock(medium->hGlobal);
      if (text)
      {
         size_t cap = GlobalSize(medium->hGlobal) / sizeof(*text);
         const WCHAR *end = wmemchr(text, 0, cap);
         if (end && end > text && end - text <= INT_MAX)
         {
            int units = (int)(end - text);
            int bytes = WideCharToMultiByte(CP_UTF8, 0, text, units,
                  NULL, 0, NULL, NULL);
            char *utf8 = bytes ? (char*)malloc((size_t)bytes + 1) : NULL;
            if (utf8 && WideCharToMultiByte(CP_UTF8, 0, text, units,
                     utf8, bytes, NULL, NULL) == bytes)
            {
               utf8[bytes] = 0;
               if (!movie_only || menu_webm_uri(utf8))
                  queued = menu_driver_drop_text(utf8, bytes, client.x, client.y);
            }
            free(utf8);
         }
         GlobalUnlock(medium->hGlobal);
      }
   }
   return queued;
}

static HRESULT STDMETHODCALLTYPE win32_drop_receive(IDropTarget *self,
      IDataObject *data, DWORD keys, POINTL pt, DWORD *effect)
{
   STGMEDIUM medium;
   POINT client;
   FORMATETC *format = win32_drop_format(data);
   DWORD allowed = *effect;
   client.x = pt.x;
   client.y = pt.y;
   *effect = DROPEFFECT_NONE;
   if (!(allowed & DROPEFFECT_COPY) || !format
         || !ScreenToClient(win32_text_drop_window, &client))
      return S_OK;
#if defined(HAVE_NETWORKING) && defined(HAVE_RWEBM)
   /* Prefer a playable WebM link over its poster. Do this at drop
    * time only, since requesting data may render it on demand. */
   if (format == &win32_png_format || format == &win32_dib_format
         || format == &win32_contents_format)
   {
      FORMATETC *link = win32_url_format.cfFormat
            && data->lpVtbl->QueryGetData(data, &win32_url_format) == S_OK
            ? &win32_url_format : &win32_text_format;
      if (SUCCEEDED(data->lpVtbl->GetData(data, link, &medium)))
      {
         bool queued = win32_drop_text_medium(&medium, client, true);
         ReleaseStgMedium(&medium);
         if (queued)
         {
            *effect = DROPEFFECT_COPY;
            return S_OK;
         }
      }
   }
#endif
   if (FAILED(data->lpVtbl->GetData(data, format, &medium)))
      return S_OK;
#ifdef VFS_HAVE_MTP
   if (format == &win32_shell_format)
   {
      char *path = vfs_mtp_shell_folder(medium.hGlobal);
      if (path && menu_driver_drop_text(path, strlen(path), client.x, client.y))
         *effect = DROPEFFECT_COPY;
      free(path);
   }
   else
#endif
   if (format == &win32_file_format)
   {
      if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal
            && win32_drag_query_file(win32_text_drop_window,
               (WPARAM)medium.hGlobal, &client))
         *effect = DROPEFFECT_COPY;
   }
   else if (format != &win32_text_format && format != &win32_url_format)
   {
      if (win32_drop_image(&medium, client, format == &win32_dib_format))
         *effect = DROPEFFECT_COPY;
   }
   else if (win32_drop_text_medium(&medium, client, false))
      *effect = DROPEFFECT_COPY;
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
#ifdef VFS_HAVE_MTP
      if (vfs_mtp_available())
         win32_shell_format.cfFormat = RegisterClipboardFormatA("Shell IDList Array");
#endif
      win32_url_format.cfFormat = RegisterClipboardFormatA("UniformResourceLocatorW");
      win32_png_format.cfFormat = RegisterClipboardFormatA("PNG");
      win32_contents_format.cfFormat = RegisterClipboardFormatA("FileContents");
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
