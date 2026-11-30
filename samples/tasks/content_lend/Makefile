include ../../sample_objdir.mk

TARGET := content_lend_test

# The loaded content's buffer between its CRC and the achievements hasher,
# in a build without run-ahead. The test includes task_content.c and
# cheevos.c, and -fwhole-program drops what it does not call: mingw's ld
# wants every name those two use, --gc-sections or not.
ROOT   := ../../..
LRC    := $(ROOT)/libretro-common

SOURCES := content_lend_test.c \
           $(LRC)/compat/compat_strl.c \
           $(LRC)/compat/compat_strcasestr.c \
           $(LRC)/compat/compat_posix_string.c \
           $(LRC)/compat/fopen_utf8.c \
           $(LRC)/encodings/encoding_crc32.c \
           $(LRC)/encodings/encoding_utf.c \
           $(LRC)/features/features_cpu.c \
           $(LRC)/file/file_path.c \
           $(LRC)/file/file_path_io.c \
           $(LRC)/formats/data_transfer.c \
           $(LRC)/lists/string_list.c \
           $(LRC)/memmap/memalign.c \
           $(LRC)/memmap/memmap.c \
           $(LRC)/queues/task_queue.c \
           $(LRC)/streams/file_stream.c \
           $(LRC)/string/rstrtod.c \
           $(LRC)/string/stdstring.c \
           $(LRC)/time/rtime.c \
           $(LRC)/vfs/vfs_implementation.c

CFLAGS += -Wall -std=gnu89 -g1 -O1 -ffunction-sections -fdata-sections \
          -I$(LRC)/include -I$(ROOT) -I$(ROOT)/deps \
          -I$(ROOT)/deps/rcheevos/include \
          -DRARCH_INTERNAL -DHAVE_CHEEVOS -DRC_CLIENT_SUPPORTS_HASH
LDFLAGS += -Wl,--gc-sections

# THREADS=0: the hasher's state without atomics, as a build without
# threads has it
THREADS ?= 1
ifeq ($(THREADS),1)
   CFLAGS  += -DHAVE_THREADS
   SOURCES += $(LRC)/rthreads/rthreads.c $(LRC)/rthreads/retro_eventcount.c
endif

EXE :=
ifneq ($(findstring mingw,$(CC)),)
   EXE  := .exe
else
   LIBS += -lpthread
endif

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

all: $(TARGET)$(EXE)

content_lend_test.o: $(ROOT)/tasks/task_content.c $(ROOT)/cheevos/cheevos.c \
                     $(ROOT)/cheevos/cheevos.h $(ROOT)/cheevos/cheevos_locals.h \
                     $(ROOT)/content.h
# What the test leaves uncalled in the two
content_lend_test.o: CFLAGS += -fwhole-program -Wno-unused-function \
                     -Wno-unused-variable

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET)$(EXE): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LIBS)

check: all
	$(RUNNER) ./$(TARGET)$(EXE)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(OBJS)

.PHONY: all check clean
