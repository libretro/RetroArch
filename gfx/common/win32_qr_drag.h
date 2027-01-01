/* Included beside the window's OLE drop target, on its apartment. */
#ifndef WIN32_QR_DRAG_H
#define WIN32_QR_DRAG_H

#include <compat/win32_guid.h>
#include <ole2.h>
#include <encodings/utf.h>
#include "../../menu/menu_qr.h"
#include "win32_dib.h"

/* Do not import a Vista entry point on older Windows installations. */
typedef HRESULT (WINAPI *qr_create_object_t)(const void*, UINT,
      const void*, IDataObject*, REFIID, void**);

static HRESULT STDMETHODCALLTYPE qr_source_query(IDropSource *self,
      REFIID iid, void **out)
{
   static const IID unknown = {0, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   static const IID source = {0x121, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   if (!out)
      return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(iid, RETRO_GUID_REF(unknown)) && !IsEqualIID(iid, RETRO_GUID_REF(source)))
      return E_NOINTERFACE;
   *out = self;
   self->lpVtbl->AddRef(self);
   return S_OK;
}

/* The source is stateless and has process lifetime. */
static ULONG STDMETHODCALLTYPE qr_source_ref(IDropSource *self)
{
   (void)self;
   return 2;
}

static ULONG STDMETHODCALLTYPE qr_source_unref(IDropSource *self)
{
   (void)self;
   return 1;
}

static HRESULT STDMETHODCALLTYPE qr_source_continue(IDropSource *self,
      BOOL escape, DWORD keys)
{
   (void)self;
   if (escape || (keys & (MK_RBUTTON | MK_MBUTTON)))
      return DRAGDROP_S_CANCEL;
   return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
}

static HRESULT STDMETHODCALLTYPE qr_source_feedback(IDropSource *self, DWORD effect)
{
   (void)self;
   (void)effect;
   return DRAGDROP_S_USEDEFAULTCURSORS;
}

static IDropSourceVtbl qr_source_vtable = {
   qr_source_query, qr_source_ref, qr_source_unref,
   qr_source_continue, qr_source_feedback
};
static IDropSource qr_drag_source = { &qr_source_vtable };
static bool qr_drag_running;

/* Only the chosen representation crosses the OLE boundary. No reference
 * to a menu buffer survives this callback. */
static void *win32_qr_pack(const menu_qr_export_t *view)
{
   if (view->text)
   {
      HGLOBAL block = GlobalAlloc(GHND, (view->length+1)*sizeof(uint16_t));
      uint16_t *wide = block ? (uint16_t*)GlobalLock(block) : NULL;
      if (wide)
      {
         size_t count = utf8_conv_utf16(wide, view->length+1,
               view->text, view->length+1);
         bool ok = count && !wide[count-1];
         GlobalUnlock(block);
         if (ok)
            return block;
      }
      if (block)
         GlobalFree(block);
      return NULL;
   }
   else
   {
      struct texture_image image = {0};
      image.width = image.height = view->side;
      return win32_make_dib(&image, view->paint);
   }
}

static IDataObject *win32_drag_object(unsigned ticket, bool text,
      const menu_qr_transfer_t *core)
{
   static const IID data_iid = {0x10e, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
   HMODULE shell = GetModuleHandleA("shell32.dll");
   qr_create_object_t create = shell ? (qr_create_object_t)
         GetProcAddress(shell, "SHCreateDataObject") : NULL;
   FORMATETC fmt = {CF_DIB, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
   STGMEDIUM medium = {0};
   IDataObject *data = NULL;
   if (!create || FAILED(create(NULL, 0, NULL, NULL, RETRO_GUID_REF(data_iid), (void**)&data)))
      return NULL;
   if (text)
      fmt.cfFormat = CF_UNICODETEXT;
   medium.tymed = TYMED_HGLOBAL;
   if (!core)
      medium.hGlobal = (HGLOBAL)menu_qr_drag_export(ticket, text, win32_qr_pack);
   else if (text)
   {
      menu_qr_export_t view = {0};
      view.text = (const char*)core->bytes;
      view.length = core->length;
      medium.hGlobal = (HGLOBAL)win32_qr_pack(&view);
   }
   else if ((fmt.cfFormat = RegisterClipboardFormatA("PNG")) != 0)
   {
      HGLOBAL block = GlobalAlloc(GHND, core->length);
      void *dst = block ? GlobalLock(block) : NULL;
      if (dst)
      {
         memcpy(dst, core->bytes, core->length);
         GlobalUnlock(block);
         medium.hGlobal = block;
      }
      else if (block)
         GlobalFree(block);
   }
   if (medium.hGlobal)
   {
      if (SUCCEEDED(data->lpVtbl->SetData(data, &fmt, &medium, TRUE)))
         return data;
      ReleaseStgMedium(&medium);
   }
   data->lpVtbl->Release(data);
   return NULL;
}

static IDataObject *win32_qr_object(unsigned ticket, bool text)
{
   return win32_drag_object(ticket, text, NULL);
}

static bool win32_qr_drag(HWND hwnd, WPARAM keys, LPARAM coords)
{
   RECT client;
   POINT pt;
   unsigned ticket;
   bool core = !menu_qr_active();
   if (qr_drag_running || (core && !(keys & MK_CONTROL)) || !GetClientRect(hwnd, &client))
      return false;
   pt.x = (short)LOWORD(coords);
   pt.y = (short)HIWORD(coords);
   ticket = core ? menu_core_drag_ticket() :
         menu_qr_drag_hit(pt.x, pt.y, client.right, client.bottom);
   if (!ticket || !ClientToScreen(hwnd, &pt))
      return false;

   /* DragDetect waits for the system drag threshold or button release.
    * Both it and DoDragDrop may pump messages. Never hold qr_busy here. */
   qr_drag_running = true;
   if (DragDetect(hwnd, pt) && IsWindow(hwnd))
   {
      bool text = (keys & MK_SHIFT) != 0;
      const menu_qr_transfer_t *view = core ? menu_core_drag_acquire(ticket, &text) : NULL;
      IDataObject *data = core ? (view ? win32_drag_object(ticket, text, view) : NULL)
            : win32_qr_object(ticket, text);
      if (view)
         menu_core_drag_release(view);
      if (data)
      {
         DWORD effect = DROPEFFECT_NONE;
         DoDragDrop(data, &qr_drag_source, DROPEFFECT_COPY, &effect);
         data->lpVtbl->Release(data);
      }
   }
   qr_drag_running = false;
   return true;
}
#endif
