# Dependencies of the sample translation units that include shipping save.c.
LRC := $(ROOT)/libretro-common
SAVE_IO_SOURCES := $(ROOT)/save_backups.c \
                   $(LRC)/compat/compat_strl.c \
                   $(LRC)/compat/compat_posix_string.c \
                   $(LRC)/compat/fopen_utf8.c \
                   $(LRC)/encodings/encoding_crc32.c \
                   $(LRC)/encodings/encoding_deflate.c \
                   $(LRC)/encodings/encoding_utf.c \
                   $(LRC)/features/features_cpu.c \
                   $(LRC)/file/file_path.c \
                   $(LRC)/file/file_path_io.c \
                   $(LRC)/file/retro_dirent.c \
                   $(LRC)/formats/json/rjson.c \
                   $(LRC)/lists/dir_list.c \
                   $(LRC)/lists/string_list.c \
                   $(LRC)/streams/file_stream.c \
                   $(LRC)/streams/interface_stream.c \
                   $(LRC)/streams/memory_stream.c \
                   $(LRC)/streams/rzip_stream.c \
                   $(LRC)/streams/trans_stream.c \
                   $(LRC)/streams/trans_stream_deflate.c \
                   $(LRC)/streams/trans_stream_pipe.c \
                   $(LRC)/string/stdstring.c \
                   $(LRC)/time/rtime.c \
                   $(LRC)/vfs/vfs_implementation.c
IO_THREAD_SOURCES := $(LRC)/rthreads/rthreads.c \
                     $(LRC)/rthreads/retro_eventcount.c
# RARCH_INTERNAL, as the frontend builds it, for path_resolve_realpath()
IO_CFLAGS := -ffunction-sections -fdata-sections -Wextra \
             -Wno-unused-parameter -DHAVE_COMPRESSION -DRARCH_INTERNAL
IO_LDFLAGS := -Wl,--gc-sections
# PE linkers retain unrelated external save.c functions without LTO.
ifneq ($(filter MSYS% MINGW% CYGWIN%,$(shell uname -s)),)
IO_CFLAGS += -flto
endif
ifneq ($(findstring mingw,$(CC)),)
IO_CFLAGS += -flto
endif
