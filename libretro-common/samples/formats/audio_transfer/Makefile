include ../../sample_objdir.mk

TARGET := audio_transfer_window_test
EMPTY_TARGET := audio_transfer_empty_test
TARGET_TEST := audio_transfer_vorbis_seek_test

LIBRETRO_COMM_DIR := ../../..

# The window test's whole point is that pages outside the window are
# not merely absent but unreadable, so strictness is on by default
# here; the test says so itself if it is ever built without it.
DEFINES := -DDT_STRICT -DHAVE_RWEBM -DHAVE_RVORBIS -DHAVE_ROPUS -DHAVE_RAAC -DHAVE_RMP3

COMMON_SOURCES := \
	$(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c \
	$(LIBRETRO_COMM_DIR)/formats/audio_transfer.c \
	$(LIBRETRO_COMM_DIR)/formats/mp3/rmp3.c \
	$(LIBRETRO_COMM_DIR)/formats/data_transfer.c $(LIBRETRO_COMM_DIR)/streams/data_transfer_file.c \
	$(LIBRETRO_COMM_DIR)/formats/aac/raac.c \
	$(LIBRETRO_COMM_DIR)/formats/opus/ropus.c \
	$(LIBRETRO_COMM_DIR)/formats/vorbis/rvorbis.c \
	$(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
	$(LIBRETRO_COMM_DIR)/memmap/memmap.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream.c \
	$(LIBRETRO_COMM_DIR)/string/rstrtod.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c \
	$(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

COMMON_OBJS := $(call sample_objs,$(COMMON_SOURCES:.c=.o))
OBJS        := $(SAMPLE_OBJDIR)/audio_transfer_window_test.o $(COMMON_OBJS)
EMPTY_OBJ   := $(SAMPLE_OBJDIR)/audio_transfer_empty_test.o
SEEK_OBJ    := $(SAMPLE_OBJDIR)/audio_transfer_vorbis_seek_test.o

CFLAGS  += -Wall -pedantic -std=gnu99 -g1 -O0 -I$(LIBRETRO_COMM_DIR)/include \
	$(DEFINES) $(WINDOW_TEST_FLAGS)
LDFLAGS += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET) $(EMPTY_TARGET) $(TARGET_TEST)

$(EMPTY_OBJ) $(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/audio_transfer.o): $(LIBRETRO_COMM_DIR)/formats/audio_ogg.h

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

$(EMPTY_TARGET): $(EMPTY_OBJ) $(COMMON_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

$(TARGET_TEST): $(SEEK_OBJ) $(COMMON_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

check-empty: $(EMPTY_TARGET)
	./$(EMPTY_TARGET)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(EMPTY_TARGET) $(TARGET_TEST) $(EMPTY_OBJ) $(SEEK_OBJ) $(OBJS)

.PHONY: all clean check-empty
