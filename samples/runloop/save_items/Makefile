CC ?= cc
ROOT := ../../..
TARGET := save_items_test
EXE ?=
SOURCES := save_items_test.c $(ROOT)/save_items.c \
           $(ROOT)/libretro-common/file/file_path.c \
           $(ROOT)/libretro-common/lists/string_list.c \
           $(ROOT)/libretro-common/compat/compat_strl.c \
           $(ROOT)/libretro-common/compat/compat_posix_string.c \
           $(ROOT)/libretro-common/encodings/encoding_crc32.c \
           $(ROOT)/libretro-common/encodings/encoding_utf.c \
           $(ROOT)/libretro-common/features/features_cpu.c \
           $(ROOT)/libretro-common/time/rtime.c
# save_items_io_test: save.c's item reads and writes over real files;
# it includes save.c and save_items.c.
LRC := $(ROOT)/libretro-common
IO_TARGET := save_items_io_test
IO_NT_TARGET := save_items_io_test_nothreads
IO_SOURCES := save_items_io_test.c $(ROOT)/save_backups.c \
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
CFLAGS += -std=gnu89 -Wall -g -O1 \
          -I$(ROOT) -I$(ROOT)/libretro-common/include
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
# The header alone, held to the C89 the C89_BUILD lane uses.
C89_CFLAGS := -std=c89 -pedantic -Werror=pedantic -Wall -Wextra -Werror \
              -Wno-long-long -I$(ROOT)/libretro-common/include
# clang -std=c89 -pedantic flags the _Bool that stdbool.h gives libretro.h.
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
C89_CFLAGS += -Wno-c99-extensions
endif

ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: $(TARGET)$(EXE) $(IO_TARGET)$(EXE) $(IO_NT_TARGET)$(EXE)

save_items_header.o: save_items_header.c $(ROOT)/libretro-common/include/libretro.h
	$(CC) $(C89_CFLAGS) -c save_items_header.c -o $@

$(TARGET)$(EXE): $(SOURCES) save_items_header.o $(ROOT)/save_items.h \
                 $(ROOT)/libretro-common/include/libretro.h
	$(CC) $(CFLAGS) -DHAVE_COMPRESSION $(SOURCES) save_items_header.o \
	      $(LDFLAGS) -o $@

$(IO_TARGET)$(EXE): $(IO_SOURCES) $(IO_THREAD_SOURCES) $(ROOT)/save.c \
                    $(ROOT)/save_items.c $(ROOT)/save_items.h \
                    $(ROOT)/autosave.h
	$(CC) $(CFLAGS) $(IO_CFLAGS) -DHAVE_THREADS $(IO_SOURCES) \
	      $(IO_THREAD_SOURCES) $(LDFLAGS) $(IO_LDFLAGS) -lpthread -o $@

$(IO_NT_TARGET)$(EXE): $(IO_SOURCES) $(ROOT)/save.c $(ROOT)/save_items.c \
                       $(ROOT)/save_items.h $(ROOT)/autosave.h
	$(CC) $(CFLAGS) $(IO_CFLAGS) $(IO_SOURCES) $(LDFLAGS) $(IO_LDFLAGS) \
	      -o $@

check: all
	./$(TARGET)$(EXE)
	./$(IO_TARGET)$(EXE)
	./$(IO_NT_TARGET)$(EXE)

clean:
	rm -f $(TARGET) $(TARGET).exe $(TARGET).pdb save_items_header.o
	rm -f $(IO_TARGET) $(IO_TARGET).exe $(IO_NT_TARGET) $(IO_NT_TARGET).exe
	rm -rf s cfg

.PHONY: all check clean
