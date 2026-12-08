"""Win32 handles and receipts for the linked save-sharing case."""

import ctypes
import json
import mmap
import os
import struct
import uuid
from contextlib import contextmanager, ExitStack
from ctypes import wintypes as win


def native_windows():
    return os.name == 'nt' and not hasattr(ctypes.WinDLL('ntdll'), 'wine_get_version')


class NativeSharing:
    FILE_SHARE_DELETE = 4
    IMAGE_SIZE = 64
    # Match the x86_64 MinGW observer's DWORD fields and natural alignment.
    HEADER = struct.Struct('<IIiI')
    RECEIPT = struct.Struct('<IIIiII65s3x')
    PHASES = {'ready': 'r', 'denied': 'd', 'published': 'p', 'settled': 's'}
    FAILED_ACTIONS = {1: 'OpenEventW', 2: 'SetEvent(ready)', 3: 'read staged image',
                      4: 'SetEvent(denied)', 5: 'SetEvent(published)', 6: 'SetEvent(settled)'}

    def __init__(self, run_dir, primary, expected):
        self.run_dir = run_dir
        self.primary = primary
        self.expected = expected
        self.source = primary.with_name(primary.name + '.auto.tmp')
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        self.create_file = kernel.CreateFileW
        self.create_file.argtypes = (win.LPCWSTR, win.DWORD, win.DWORD, win.LPVOID,
                                     win.DWORD, win.DWORD, win.HANDLE)
        self.create_file.restype = win.HANDLE
        self.read_file = kernel.ReadFile
        self.read_file.argtypes = (win.HANDLE, win.LPVOID, win.DWORD,
                                   ctypes.POINTER(win.DWORD), win.LPVOID)
        self.read_file.restype = win.BOOL
        self.close = kernel.CloseHandle
        self.close.argtypes = (win.HANDLE,)
        self.close.restype = win.BOOL
        self.create_event = kernel.CreateEventW
        self.create_event.argtypes = (win.LPVOID, win.BOOL, win.BOOL, win.LPCWSTR)
        self.create_event.restype = win.HANDLE
        self.wait = kernel.WaitForSingleObject
        self.wait.argtypes = (win.HANDLE, win.DWORD)
        self.wait.restype = win.DWORD

    def close_handle(self, handle):
        if not self.close(handle):
            raise ctypes.WinError(ctypes.get_last_error())

    @contextmanager
    def open_primary(self, *, share_delete):
        sharing = 3 | (self.FILE_SHARE_DELETE if share_delete else 0)
        # GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING.
        handle = self.create_file(str(self.primary), 0x80000000, sharing, None, 3, 0, None)
        if handle == ctypes.c_void_p(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            yield handle
        finally:
            self.close_handle(handle)

    def read_primary(self, handle, length):
        data = ctypes.create_string_buffer(length + 1)
        count = win.DWORD()
        if not self.read_file(handle, data, len(data), ctypes.byref(count), None):
            raise ctypes.WinError(ctypes.get_last_error())
        return data.raw[:count.value]

    @contextmanager
    def arm(self):
        name = uuid.uuid4().hex
        size = self.HEADER.size + 2 * self.RECEIPT.size
        with ExitStack() as handles:
            self.mapping = handles.enter_context(mmap.mmap(-1, size, tagname=name))
            self.events = {}
            for phase, suffix in self.PHASES.items():
                ctypes.set_last_error(0)
                event = self.create_event(None, True, False, name + suffix)
                if not event:
                    raise ctypes.WinError(ctypes.get_last_error())
                handles.callback(self.close_handle, event)
                if ctypes.get_last_error() == 183:  # ERROR_ALREADY_EXISTS
                    raise ValueError('sharing observer event already exists')
                self.events[phase] = event
            yield dict(SAVE_MATRIX_SHARING_WITNESS=name,
                       SAVE_MATRIX_SHARING_SOURCE=self.source,
                       SAVE_MATRIX_SHARING_PRIMARY=self.primary)

    def check_failure(self):
        # Aligned x86_64 load pairs with InterlockedExchange in the observer.
        # The writer publishes the action only after storing the Win32 error.
        action = ctypes.c_int32.from_buffer(self.mapping, 8).value
        if action > 0:
            _, _, _, error = self.HEADER.unpack_from(self.mapping)
            operation = self.FAILED_ACTIONS.get(action, str(action))
            record = dict(operation=operation, error=error)
            (self.run_dir / 'observer-error.json').write_text(
                json.dumps(record, indent=2) + '\n', encoding='utf-8')
            raise ValueError(f'sharing observer {operation} failed: Win32 error {error}')

    def signaled(self, phase):
        self.check_failure()
        status = self.wait(self.events[phase], 0)
        if status == 0:  # WAIT_OBJECT_0
            return True
        if status == 258:  # WAIT_TIMEOUT
            return False
        raise ctypes.WinError(ctypes.get_last_error())

    def receipt(self, phase, pid):
        process, main_thread, _, _ = self.HEADER.unpack_from(self.mapping)
        if process != pid or not main_thread:
            raise ValueError('sharing observer did not register the launched process')
        if phase == 'ready':
            return
        offset = self.HEADER.size + (self.RECEIPT.size if phase == 'published' else 0)
        _, thread, flags, result, error, size, staged = self.RECEIPT.unpack_from(
            self.mapping, offset)
        staged = staged[:size]
        record = dict(phase=phase, process=process, main_thread=main_thread, thread=thread,
                      source=str(self.source), primary=str(self.primary),
                      flags=flags, result=result, error=error, staged_size=size,
                      staged_hex=staged.hex())
        (self.run_dir / f'{phase}.json').write_text(json.dumps(record, indent=2) + '\n',
                                                   encoding='utf-8')
        if not thread or thread == main_thread or flags != 9 or bool(result) != (phase == 'published'):
            raise ValueError(f'invalid sharing observer receipt: {record}')
        if size != len(self.expected) or staged != self.expected:
            raise ValueError(f'{phase} MoveFileExW receipt staged the wrong generation-2 image: '
                             f'expected {self.expected.hex()}, got {size} bytes {staged.hex()}')
        return record
