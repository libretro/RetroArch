/* Test-only x86_64 MinGW link observer; see native-sharing.mk. */
#include <windows.h>
#include <string.h>
#include <rthreads/retro_eventcount.h>

#define SAVE_SHARING_IMAGE_SIZE 64

enum save_sharing_action
{
   SAVE_SHARING_OPEN_EVENT = 1,
   SAVE_SHARING_SIGNAL_READY,
   SAVE_SHARING_READ_STAGE,
   SAVE_SHARING_SIGNAL_DENIED,
   SAVE_SHARING_SIGNAL_PUBLISHED,
   SAVE_SHARING_SIGNAL_SETTLED
};

struct save_sharing_receipt
{
   volatile LONG ready;
   DWORD thread;
   DWORD flags;
   BOOL result;
   DWORD error;
   DWORD staged_size;
   BYTE staged[SAVE_SHARING_IMAGE_SIZE + 1];
};

/* Layout shared with native_sharing.py. */
struct save_sharing_witness
{
   DWORD process;
   DWORD main_thread;
   volatile LONG failed_action;
   DWORD failed_error;
   struct save_sharing_receipt denied;
   struct save_sharing_receipt published;
};

static struct save_sharing_witness *save_sharing_witness;
static HANDLE save_sharing_denied;
static HANDLE save_sharing_published;
static HANDLE save_sharing_settled;
static volatile LONG save_sharing_publisher;
static WCHAR save_sharing_source[32768];
static WCHAR save_sharing_primary[32768];

extern BOOL (WINAPI *__real___imp_MoveFileExW)(LPCWSTR, LPCWSTR, DWORD);
extern bool __real_retro_eventcount_commit_wait_timeout(retro_eventcount_t *,
      int, int64_t);

static void save_sharing_fail(enum save_sharing_action action, DWORD error)
{
   if (InterlockedCompareExchange(&save_sharing_witness->failed_action, -1, 0) == 0)
   {
      save_sharing_witness->failed_error = error;
      InterlockedExchange(&save_sharing_witness->failed_action, action);
   }
}

static void save_sharing_signal(HANDLE event, enum save_sharing_action action)
{
   if (!SetEvent(event))
      save_sharing_fail(action, GetLastError());
}

static HANDLE save_sharing_open_event(WCHAR *name, WCHAR suffix)
{
   HANDLE event;
   name[32] = suffix;
   event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name);
   if (!event)
      save_sharing_fail(SAVE_SHARING_OPEN_EVENT, GetLastError());
   return event;
}

static void __attribute__((constructor)) save_sharing_init(void)
{
   WCHAR name[128];
   HANDLE ready;
   HANDLE mapping;
   DWORD length = GetEnvironmentVariableW(L"SAVE_MATRIX_SHARING_WITNESS",
         name, ARRAYSIZE(name));

   if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
      return;

   if (length != 32)
      ExitProcess(125);
   length = GetEnvironmentVariableW(L"SAVE_MATRIX_SHARING_SOURCE",
         save_sharing_source, ARRAYSIZE(save_sharing_source));
   if (!length || length >= ARRAYSIZE(save_sharing_source))
      ExitProcess(125);
   length = GetEnvironmentVariableW(L"SAVE_MATRIX_SHARING_PRIMARY",
         save_sharing_primary, ARRAYSIZE(save_sharing_primary));
   if (!length || length >= ARRAYSIZE(save_sharing_primary))
      ExitProcess(125);

   mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
   if (!mapping)
      ExitProcess(125);
   save_sharing_witness = (struct save_sharing_witness *)MapViewOfFile(
         mapping, FILE_MAP_WRITE, 0, 0, sizeof(*save_sharing_witness));
   CloseHandle(mapping);
   if (!save_sharing_witness)
      ExitProcess(125);
   name[33] = L'\0';
   save_sharing_denied    = save_sharing_open_event(name, L'd');
   save_sharing_published = save_sharing_open_event(name, L'p');
   save_sharing_settled   = save_sharing_open_event(name, L's');
   ready                  = save_sharing_open_event(name, L'r');

   save_sharing_witness->process     = GetCurrentProcessId();
   save_sharing_witness->main_thread = GetCurrentThreadId();
   if (ready)
   {
      save_sharing_signal(ready, SAVE_SHARING_SIGNAL_READY);
      CloseHandle(ready);
   }
}

static BOOL save_sharing_same_path(LPCWSTR expected, LPCWSTR actual)
{
   while (*expected && *actual)
   {
      WCHAR left  = *expected++;
      WCHAR right = *actual++;
      if (left == L'/')
         left = L'\\';
      if (right == L'/')
         right = L'\\';
      if (left != right)
         return FALSE;
   }
   return *expected == *actual;
}

static DWORD save_sharing_read_stage(LPCWSTR source, BYTE *data, DWORD *size)
{
   DWORD error = ERROR_SUCCESS;
   HANDLE file = CreateFileW(source, GENERIC_READ,
         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

   if (file == INVALID_HANDLE_VALUE)
      return GetLastError();
   if (!ReadFile(file, data, SAVE_SHARING_IMAGE_SIZE + 1, size, NULL))
      error = GetLastError();
   if (!CloseHandle(file) && !error)
      error = GetLastError();
   return error;
}

static BOOL WINAPI save_sharing_move(LPCWSTR source, LPCWSTR primary, DWORD flags)
{
   BYTE staged[SAVE_SHARING_IMAGE_SIZE + 1];
   DWORD staged_size = 0;
   DWORD staged_error = ERROR_SUCCESS;
   DWORD thread = 0;
   DWORD error;
   BOOL result;
   DWORD incoming = GetLastError();

   /* This worker owns the staged file until the real replacement. */
   if (save_sharing_witness && source && primary
         && flags == (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
         && save_sharing_same_path(save_sharing_source, source)
         && save_sharing_same_path(save_sharing_primary, primary))
   {
      thread = GetCurrentThreadId();
      if (thread == save_sharing_witness->main_thread)
         thread = 0;
      else
         staged_error = save_sharing_read_stage(source, staged, &staged_size);
   }

   SetLastError(incoming);
   result = __real___imp_MoveFileExW(source, primary, flags);
   error  = GetLastError();
   if (staged_error)
      save_sharing_fail(SAVE_SHARING_READ_STAGE, staged_error);
   else if (thread)
   {
      struct save_sharing_receipt *receipt = result
         ? &save_sharing_witness->published : &save_sharing_witness->denied;

      if (InterlockedCompareExchange(&receipt->ready, -1, 0) == 0)
      {
         receipt->thread      = thread;
         receipt->flags       = flags;
         receipt->result      = result;
         receipt->error       = error;
         receipt->staged_size = staged_size;
         memcpy(receipt->staged, staged, staged_size);
         if (result)
         {
            InterlockedExchange(&save_sharing_publisher, (LONG)thread);
            save_sharing_signal(save_sharing_published, SAVE_SHARING_SIGNAL_PUBLISHED);
         }
         else
            save_sharing_signal(save_sharing_denied, SAVE_SHARING_SIGNAL_DENIED);
      }
   }

   SetLastError(error);
   return result;
}

bool __wrap_retro_eventcount_commit_wait_timeout(retro_eventcount_t *ec,
      int key, int64_t timeout_us)
{
   /* The publisher has finished autosave_put(), including any record I/O. */
   if (save_sharing_witness)
   {
      DWORD incoming = GetLastError();
      LONG thread = (LONG)GetCurrentThreadId();
      if (InterlockedCompareExchange(&save_sharing_publisher, 0, thread) == thread)
         save_sharing_signal(save_sharing_settled, SAVE_SHARING_SIGNAL_SETTLED);
      SetLastError(incoming);
   }
   return __real_retro_eventcount_commit_wait_timeout(ec, key, timeout_us);
}

BOOL (WINAPI *__wrap___imp_MoveFileExW)(LPCWSTR, LPCWSTR, DWORD) = save_sharing_move;
