CC ?= cc
ROOT := ../../..
LRC := $(ROOT)/libretro-common
TARGET := autosave_snapshot_test
SOURCES := autosave_snapshot_test.c $(ROOT)/save_items.c \
           $(ROOT)/libretro-common/rthreads/rthreads.c \
           $(ROOT)/libretro-common/rthreads/retro_eventcount.c \
           $(ROOT)/libretro-common/encodings/encoding_crc32.c \
           $(ROOT)/libretro-common/features/features_cpu.c \
           $(ROOT)/libretro-common/time/rtime.c \
           $(ROOT)/libretro-common/string/stdstring.c \
           $(ROOT)/libretro-common/lists/string_list.c \
           $(ROOT)/libretro-common/compat/compat_strl.c

# autosave_io_test: real files through file_stream, rzip and a test VFS.
IO_TARGET := autosave_io_test
IO_NOTHREADS_TARGET := autosave_io_test_nothreads
IO_SOURCES := autosave_io_test.c $(ROOT)/save_backups.c $(ROOT)/save_items.c \
              $(LRC)/compat/compat_strl.c \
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

# autosave_default_test: config.def.h's default with and without threads.
DEFAULT_TARGET := autosave_default_test
DEFAULT_NOTHREADS_TARGET := autosave_default_test_nothreads

BASE_CFLAGS := $(CFLAGS) -std=gnu89 -Wall -g -O1 \
          -ffunction-sections -fdata-sections \
          -I$(ROOT) -I$(ROOT)/libretro-common/include
CFLAGS := $(BASE_CFLAGS) -Wextra -DHAVE_THREADS
# RARCH_INTERNAL, as the frontend builds it, for path_resolve_realpath()
IO_CFLAGS := $(BASE_CFLAGS) -Wextra -Wno-unused-parameter -DHAVE_COMPRESSION \
             -DRARCH_INTERNAL
LDFLAGS += -Wl,--gc-sections
LDLIBS += -lpthread

# PE linkers retain unrelated external save.c functions without LTO.
ifneq ($(filter MSYS% MINGW% CYGWIN%,$(shell uname -s)),)
CFLAGS += -flto
IO_CFLAGS += -flto
endif
ifneq ($(findstring mingw,$(CC)),)
CFLAGS += -flto
IO_CFLAGS += -flto
endif

ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
IO_CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: $(TARGET) $(IO_TARGET) $(IO_NOTHREADS_TARGET) \
     $(DEFAULT_TARGET) $(DEFAULT_NOTHREADS_TARGET)

$(TARGET): $(SOURCES) $(ROOT)/save.c $(ROOT)/save_items.h $(ROOT)/autosave.h
	$(CC) $(CFLAGS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o $@

$(IO_TARGET): $(IO_SOURCES) $(IO_THREAD_SOURCES) $(ROOT)/save.c $(ROOT)/save_items.h $(ROOT)/autosave.h
	$(CC) $(IO_CFLAGS) -DHAVE_THREADS $(IO_SOURCES) $(IO_THREAD_SOURCES) $(LDFLAGS) $(LDLIBS) -o $@

$(IO_NOTHREADS_TARGET): $(IO_SOURCES) $(ROOT)/save.c $(ROOT)/save_items.h $(ROOT)/autosave.h
	$(CC) $(IO_CFLAGS) $(IO_SOURCES) $(LDFLAGS) -o $@

$(DEFAULT_TARGET): autosave_default_test.c $(ROOT)/config.def.h
	$(CC) $(BASE_CFLAGS) -DHAVE_THREADS autosave_default_test.c -o $@

$(DEFAULT_NOTHREADS_TARGET): autosave_default_test.c $(ROOT)/config.def.h
	$(CC) $(BASE_CFLAGS) autosave_default_test.c -o $@

check: $(TARGET) check-io
	./$(TARGET)

# Without autosave_snapshot_test, which samples-tasks runs
check-io: $(IO_TARGET) $(IO_NOTHREADS_TARGET) \
          $(DEFAULT_TARGET) $(DEFAULT_NOTHREADS_TARGET)
	./$(IO_TARGET)
	./$(IO_NOTHREADS_TARGET)
	./$(DEFAULT_TARGET)
	./$(DEFAULT_NOTHREADS_TARGET)

clean:
	rm -f $(TARGET) $(TARGET).exe $(IO_TARGET) $(IO_TARGET).exe \
	      $(IO_NOTHREADS_TARGET) $(IO_NOTHREADS_TARGET).exe \
	      $(DEFAULT_TARGET) $(DEFAULT_TARGET).exe \
	      $(DEFAULT_NOTHREADS_TARGET) $(DEFAULT_NOTHREADS_TARGET).exe
	rm -f game.srm game.srm.tmp game.srm.auto.tmp
	rm -rf backups blk cfg nr

.PHONY: all check check-io clean
