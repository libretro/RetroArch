/* Read-only MTP via the installed My Computer namespace provider.
 * Use the XP IShellFolder interfaces, never Vista's IShellItem APIs. */
#define COBJMACROS
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <compat/win32_guid.h>
#include <vfs/vfs_mtp.h>
#ifdef VFS_HAVE_MTP
#include <windows.h>
#include <shlobj.h>
#include <libretro.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const IID mtp_folder_id = {0x000214e6,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const IID mtp_stream_id = {0x0000000c,0,0,{0xc0,0,0,0,0,0,0,0x46}};

struct mtp_entry
{
   struct mtp_entry *next;
   bool folder;
   char name[1];
};

struct vfs_mtp_dir
{
   struct mtp_entry *first, *current;
   bool error;
};

/* Do not require WPD, Vista shell exports or a version helper DLL.
 * XP's MTP shell extension is optional. Probe it by enumeration. */
bool vfs_mtp_available(void)
{
   DWORD version = GetVersion();
   unsigned major = LOBYTE(LOWORD(version));
   return !(version & 0x80000000UL) &&
         (major > 5 || (major == 5 && HIBYTE(LOWORD(version)) >= 1));
}

bool vfs_mtp_shell_path(char *out, size_t capacity, const char *path)
{
   const char *part;
   size_t n;
   if (!vfs_mtp_available())
      return false;
   if (!strncmp(path, "This PC\\", 8))
      part = path + 8;
   else if (!strncmp(path, "My Computer\\", 12))
      part = path + 12;
   else if (!strncmp(path, "mtp://", 6))
      part = path + 6;
   else
      return false;
   if (strlen(part) + 7 > capacity)
      return false;
   memcpy(out, "mtp://", 6);
   for (n = 0; part[n]; n++)
      out[n + 6] = part[n] == '\\' ? '/' : part[n];
   out[n + 6] = 0;
   return true;
}

/* Resolve optional Shell entry points only on demand. A binary built
 * with a recent SDK can still start on a system without them. */
static IShellFolder *mtp_computer(LPITEMIDLIST *computer)
{
   typedef HRESULT (WINAPI *get_desktop_t)(IShellFolder**);
   typedef HRESULT (WINAPI *get_location_t)(HWND, int, LPITEMIDLIST*);
   IShellFolder *desktop, *folder = NULL;
   LPITEMIDLIST pidl = NULL;
   HMODULE shell = LoadLibraryA("shell32.dll");
   if (shell)
   {
      get_desktop_t desktop_fn = (get_desktop_t)GetProcAddress(shell, "SHGetDesktopFolder");
      get_location_t location_fn = (get_location_t)GetProcAddress(shell, "SHGetSpecialFolderLocation");
      if (desktop_fn && location_fn && SUCCEEDED(desktop_fn(&desktop)))
      {
         if (SUCCEEDED(location_fn(NULL, CSIDL_DRIVES, &pidl)))
         {
            IShellFolder_BindToObject(desktop, pidl, NULL, RETRO_GUID_REF(mtp_folder_id), (void**)&folder);
            if (computer)
               *computer = pidl;
            else
               CoTaskMemFree(pidl);
         }
         IShellFolder_Release(desktop);
      }
      FreeLibrary(shell);
   }
   return folder;
}

static struct mtp_entry *mtp_describe(IShellFolder *parent, LPCITEMIDLIST id, bool root)
{
   STRRET text;
   struct mtp_entry *entry = NULL;
   SFGAOF flags = SFGAO_FILESYSTEM | SFGAO_FOLDER;
   if (FAILED(IShellFolder_GetAttributesOf(parent, 1, &id, &flags))
         || (root && ((flags & SFGAO_FILESYSTEM) || !(flags & SFGAO_FOLDER)))
         || FAILED(IShellFolder_GetDisplayNameOf(parent, id, SHGDN_NORMAL, &text)))
      return NULL;
   if (text.uType == STRRET_WSTR || text.uType == STRRET_CSTR)
   {
      WCHAR wide[MAX_PATH];
      const WCHAR *name;
      int n;
      if (text.uType == STRRET_WSTR)
         name = text.pOleStr;
      else
      {
         if (!MultiByteToWideChar(CP_ACP, 0, text.cStr, -1, wide, MAX_PATH))
            return NULL;
         name = wide;
      }
      n = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL);
      if (n > 1 && (entry = (struct mtp_entry*)calloc(1, sizeof(*entry) + n)))
      {
         entry->folder = (flags & SFGAO_FOLDER) != 0;
         if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, entry->name, n, NULL, NULL)
               || strpbrk(entry->name, "/\\:") || !strcmp(entry->name, ".")
               || !strcmp(entry->name, ".."))
         {
            free(entry);
            entry = NULL;
         }
      }
      if (text.uType == STRRET_WSTR)
         CoTaskMemFree(text.pOleStr);
   }
   return entry;
}

/* Explorer copies virtual folders as a Shell IDList Array, not HDROP.
 * Check both lists before handing a single component to the Shell. */
static size_t mtp_pidl_bytes(const BYTE *p, size_t left)
{
   size_t pos = 0;
   while (left >= 2)
   {
      USHORT n;
      memcpy(&n, p + pos, 2);
      if (!n)
         return pos + 2;
      if (n <= 2 || n > left)
         break;
      pos += n;
      left -= n;
   }
   return 0;
}

char *vfs_mtp_shell_folder(void *handle)
{
   HGLOBAL h = (HGLOBAL)handle;
   const BYTE *data;
   UINT offsets[3];
   size_t len, bytes[2], prefix, used = 6;
   unsigned i;
   const size_t capacity = 4096;
   char *path = NULL;
   bool found = false;
   LPITEMIDLIST computer = NULL;
   IShellFolder *folder = NULL;
   HRESULT init;
   if (!vfs_mtp_available() || !h || (len = GlobalSize(h)) < sizeof(offsets)
         || !(data = (const BYTE*)GlobalLock(h)))
      return NULL;
   init = CoInitialize(NULL);
   memcpy(offsets, data, sizeof(offsets));
   if ((FAILED(init) && init != RPC_E_CHANGED_MODE) || offsets[0] != 1
         || !(path = (char*)malloc(capacity)))
      goto done;
   strcpy(path, "mtp://");
   for (i = 0; i < 2; i++)
   {
      size_t start = offsets[i + 1];
      if (start < sizeof(offsets) || start >= len
            || !(bytes[i] = mtp_pidl_bytes(data + start, len - start)))
         goto done;
   }
   if (bytes[1] == 2 || !(folder = mtp_computer(&computer)))
      goto done;
   prefix = computer->mkid.cb;
   if (bytes[0] < prefix + 2 || memcmp(data + offsets[1], computer, prefix))
      goto done;
   for (i = 0; i < 2; i++)
   {
      size_t pos = i ? 0 : prefix;
      while (pos < bytes[i] - 2)
      {
         const BYTE *part = data + offsets[i + 1] + pos;
         USHORT n;
         LPITEMIDLIST id;
         struct mtp_entry *entry;
         IShellFolder *child = NULL;
         memcpy(&n, part, 2);
         if (!(id = (LPITEMIDLIST)calloc(1, n + 2)))
            goto done;
         memcpy(id, part, n);
         entry = mtp_describe(folder, id, used == 6);
         if (entry && entry->folder && used + strlen(entry->name) + 2 <= capacity
               && SUCCEEDED(IShellFolder_BindToObject(folder, id, NULL,
                     RETRO_GUID_REF(mtp_folder_id), (void**)&child)))
         {
            if (used > 6)
               path[used++] = '/';
            strcpy(path + used, entry->name);
            used += strlen(entry->name);
         }
         free(entry);
         free(id);
         if (!child)
            goto done;
         IShellFolder_Release(folder);
         folder = child;
         pos += n;
      }
   }
   found = true;
done:
   if (folder)
      IShellFolder_Release(folder);
   if (computer)
      CoTaskMemFree(computer);
   if (SUCCEEDED(init))
      CoUninitialize();
   GlobalUnlock(h);
   if (found)
      return path;
   free(path);
   return NULL;
}

/* Return the requested folder or file. Never parse native paths or launch
 * shell verbs. Resolve each component from its parent's enumerator. */
static int mtp_resolve(const char *path, IShellFolder **folder, IStream **stream)
{
   IShellFolder *parent = vfs_mtp_available() ? mtp_computer(NULL) : NULL;
   const char *part = path + 6;
   bool root = true;
   while (parent && *part)
   {
      IEnumIDList *items = NULL;
      LPITEMIDLIST id;
      IShellFolder *child = NULL;
      size_t n = strcspn(part, "/\\");
      const char *next = part + n;
      if (*next)
         next++;
      if (n && SUCCEEDED(IShellFolder_EnumObjects(parent, NULL,
               SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN, &items)) && items)
      {
         while (IEnumIDList_Next(items, 1, &id, NULL) == S_OK)
         {
            struct mtp_entry *entry = mtp_describe(parent, id, root);
            bool match = entry && strlen(entry->name) == n && !memcmp(entry->name, part, n);
            if (match && entry->folder)
               IShellFolder_BindToObject(parent, id, NULL, RETRO_GUID_REF(mtp_folder_id), (void**)&child);
            else if (match && !*next && stream)
               IShellFolder_BindToStorage(parent, id, NULL, RETRO_GUID_REF(mtp_stream_id), (void**)stream);
            free(entry);
            CoTaskMemFree(id);
            if (match)
               break;
         }
         IEnumIDList_Release(items);
      }
      IShellFolder_Release(parent);
      parent = child;
      part = next;
      root = false;
   }
   if (parent)
   {
      if (folder)
         *folder = parent;
      else
         IShellFolder_Release(parent);
      return RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_READONLY | RETRO_VFS_STAT_IS_DIRECTORY;
   }
   return stream && *stream ? RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_READONLY : 0;
}

bool vfs_mtp_next(struct vfs_mtp_dir *dir)
{
   if (dir->current)
      free(dir->current);
   dir->current = dir->first;
   if (dir->first)
      dir->first = dir->first->next;
   return dir->current != NULL;
}

bool vfs_mtp_dir_error(struct vfs_mtp_dir *dir)
{
   return dir->error;
}

const char *vfs_mtp_name(struct vfs_mtp_dir *dir)
{
   return dir->current ? dir->current->name : NULL;
}

bool vfs_mtp_is_dir(struct vfs_mtp_dir *dir)
{
   return dir->current && dir->current->folder;
}

void vfs_mtp_closedir(struct vfs_mtp_dir *dir)
{
   free(dir->current);
   while (dir->first)
   {
      struct mtp_entry *item = dir->first;
      dir->first = item->next;
      free(item);
   }
   free(dir);
}

struct vfs_mtp_dir *vfs_mtp_opendir(const char *path, bool hidden)
{
   IShellFolder *folder = NULL;
   struct vfs_mtp_dir *dir = NULL;
   HRESULT init = CoInitialize(NULL);
   /* Snapshot names so no apartment-bound interfaces leave this call. */
   if ((SUCCEEDED(init) || init == RPC_E_CHANGED_MODE) && mtp_resolve(path, &folder, NULL))
   {
      IEnumIDList *items = NULL;
      if (SUCCEEDED(IShellFolder_EnumObjects(folder, NULL, SHCONTF_FOLDERS |
               SHCONTF_NONFOLDERS | (hidden ? SHCONTF_INCLUDEHIDDEN : 0), &items)))
         dir = (struct vfs_mtp_dir*)calloc(1, sizeof(*dir));
      if (items)
      {
         LPITEMIDLIST id;
         HRESULT next = S_FALSE;
         while (dir && (next = IEnumIDList_Next(items, 1, &id, NULL)) == S_OK)
         {
            struct mtp_entry *item = mtp_describe(folder, id, !path[6]);
            if (item)
            {
               item->next = dir->first;
               dir->first = item;
            }
            CoTaskMemFree(id);
         }
         /* S_FALSE is the end; anything else cut the listing short. */
         if (dir && next != S_FALSE)
            dir->error = true;
         IEnumIDList_Release(items);
      }
      IShellFolder_Release(folder);
   }
   if (SUCCEEDED(init))
      CoUninitialize();
   return dir;
}

static int64_t mtp_size(IStream *stream)
{
   STATSTG stat;
   if (FAILED(IStream_Stat(stream, &stat, STATFLAG_NONAME)))
      return -1;
   return (int64_t)stat.cbSize.QuadPart;
}

int vfs_mtp_stat(const char *path, int64_t *size)
{
   IStream *stream = NULL;
   HRESULT init = CoInitialize(NULL);
   int flags = (SUCCEEDED(init) || init == RPC_E_CHANGED_MODE)
         ? mtp_resolve(path, NULL, &stream) : 0;
   if (size)
      *size = stream ? mtp_size(stream) : 0;
   if (stream)
      IStream_Release(stream);
   if (SUCCEEDED(init))
      CoUninitialize();
   return flags;
}

/* The task queue may open on the UI thread, copy on a worker and close
 * on either. Keep the stream in one COM apartment for its lifetime. */
struct vfs_mtp_file
{
   HANDLE thread, request, ready;
   const char *path;
   void *data;
   ULONG bytes;
   int origin;
   int64_t offset, result, pos, size;
   bool error;
};

static DWORD WINAPI mtp_worker(void *arg)
{
   struct vfs_mtp_file *file = (struct vfs_mtp_file*)arg;
   IStream *stream = NULL;
   HRESULT init = CoInitialize(NULL);
   if (FAILED(init))
      return 1;
   mtp_resolve(file->path, NULL, &stream);
   file->result = file->size = stream ? mtp_size(stream) : -1;
   while (stream)
   {
      SetEvent(file->ready);
      if (WaitForSingleObject(file->request, INFINITE) != WAIT_OBJECT_0)
         break;
      if (file->data)
      {
         ULONG got = 0;
         HRESULT hr = IStream_Read(stream, file->data, file->bytes, &got);
         file->result = FAILED(hr) ? -1 : (int64_t)got;
      }
      else if (file->origin >= 0)
      {
         /* Some device streams report success for Seek but do not
          * reposition. Reopen for backwards seeks and drain forwards. */
         int64_t pos = file->pos;
         const ULONG scratch_size = 32768;
         BYTE *scratch = NULL;
         if (file->offset < pos)
         {
            IStream_Release(stream);
            stream = NULL;
            mtp_resolve(file->path, NULL, &stream);
            if (!stream)
               break;
            pos = 0;
         }
         if (pos < file->offset)
            scratch = (BYTE*)malloc(scratch_size);
         while (scratch && pos < file->offset)
         {
            ULONG got = 0;
            ULONG want = file->offset - pos > (int64_t)scratch_size
                  ? scratch_size : (ULONG)(file->offset - pos);
            if (FAILED(IStream_Read(stream, scratch, want, &got)) || !got)
               break;
            pos += got;
         }
         free(scratch);
         file->result = pos == file->offset ? pos : -1;
      }
      else
         break;
   }
   if (stream)
      IStream_Release(stream);
   if (SUCCEEDED(init))
      CoUninitialize();
   return 0;
}

static int64_t mtp_wait(struct vfs_mtp_file *file)
{
   HANDLE handles[2];
   handles[0] = file->ready;
   handles[1] = file->thread;
   if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 || file->result < 0)
   {
      file->error = true;
      return -1;
   }
   return file->result;
}

void vfs_mtp_close(struct vfs_mtp_file *file)
{
   if (file->thread)
   {
      file->data = NULL;
      file->origin = -1;
      SetEvent(file->request);
      WaitForSingleObject(file->thread, INFINITE);
      CloseHandle(file->thread);
   }
   if (file->ready)
      CloseHandle(file->ready);
   if (file->request)
      CloseHandle(file->request);
   free(file);
}

struct vfs_mtp_file *vfs_mtp_open(const char *path, int64_t *size)
{
   struct vfs_mtp_file *file = (struct vfs_mtp_file*)calloc(1, sizeof(*file));
   if (!file)
      return NULL;
   file->path = path; /* Owned by the VFS file handle until close. */
   file->request = CreateEvent(NULL, FALSE, FALSE, NULL);
   file->ready = CreateEvent(NULL, FALSE, FALSE, NULL);
   if (file->request && file->ready)
      file->thread = CreateThread(NULL, 0, mtp_worker, file, 0, NULL);
   if (!file->thread || (*size = mtp_wait(file)) < 0)
   {
      vfs_mtp_close(file);
      return NULL;
   }
   return file;
}

int64_t vfs_mtp_read(struct vfs_mtp_file *file, void *data, uint64_t len)
{
   int64_t got;
   if (!len)
      return 0;
   if (file->error || !data)
      return -1;
   file->data = data;
   file->bytes = len > ULONG_MAX ? ULONG_MAX : (ULONG)len;
   SetEvent(file->request);
   got = mtp_wait(file);
   if (got > 0)
      file->pos += got;
   return got;
}

int64_t vfs_mtp_seek(struct vfs_mtp_file *file, int64_t offset, int origin)
{
   int64_t base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? file->pos : file->size;
   if (file->error || (origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END)
         || offset < -base || offset > file->size - base)
      return -1;
   offset += base;
   file->data = NULL;
   file->origin = origin;
   file->offset = offset;
   SetEvent(file->request);
   if (mtp_wait(file) < 0)
      return -1;
   file->pos = file->result;
   return file->pos;
}

int64_t vfs_mtp_tell(struct vfs_mtp_file *file)
{
   return file->pos;
}

int vfs_mtp_error(struct vfs_mtp_file *file)
{
   return file->error;
}
#endif
