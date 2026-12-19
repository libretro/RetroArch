include ../../sample_objdir.mk

TARGET := config_file_test$(EXE)

LIBRETRO_COMM_DIR := ../../..

SOURCES := \
	config_file_test.c \
	$(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c \
	$(LIBRETRO_COMM_DIR)/file/config_file.c \
	$(LIBRETRO_COMM_DIR)/file/config_file_userdata.c \
	$(LIBRETRO_COMM_DIR)/file/config_file_io.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream.c \
	$(LIBRETRO_COMM_DIR)/string/rstrtod.c \
	$(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

# CONFIG_FILE_TEST_HOOKS exposes config_file_force_linked_sort, which
# lets the suite reach config_file.c's zero-allocation sort fallback
# without having to make malloc() fail.  Test builds only.
CFLAGS += -Wall -pedantic -std=gnu99 -g1 -DCONFIG_FILE_TEST_HOOKS -I$(LIBRETRO_COMM_DIR)/include
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
FRAME_CHECK_FLAGS := -Werror=frame-larger-than=
else
FRAME_CHECK_FLAGS := -Werror=frame-larger-than=2048
endif
config_file_test.o $(call sample_objs,$(LIBRETRO_COMM_DIR)/file/config_file.o): CFLAGS += -Wframe-larger-than=2048 $(FRAME_CHECK_FLAGS)

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

check: all
	$(RUNNER) ./$(TARGET)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS)

.PHONY: clean check
