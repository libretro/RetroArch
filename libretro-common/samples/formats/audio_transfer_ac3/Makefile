include ../../sample_objdir.mk

compiler     := gcc
TARGET       := audio_transfer_ac3_test

LIBRETRO_COMM_DIR = ../../..
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include

CC      := $(compiler)
flags   += -std=gnu99

SOURCES_C := \
	audio_transfer_ac3_test.c \
	$(LIBRETRO_COMM_DIR)/formats/audio_transfer.c \
	$(LIBRETRO_COMM_DIR)/formats/ac3/rac3_frame.c \
	$(LIBRETRO_COMM_DIR)/formats/ac3/rac3_decode.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c

CFLAGS += -Wall -pedantic $(INCDIRS) -D_GNU_SOURCE -DHAVE_RAC3 -O2
LDFLAGS += -lm

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES_C:.c=.o))

all: $(TARGET)

ifeq ($(shell uname -s),Linux)
audio_transfer_ac3_test.o: CFLAGS += -DRAC3_TEST_ALLOCS
$(TARGET): LDFLAGS += -Wl,--wrap=malloc
endif

audio_transfer_ac3_test.o: ../ac3/ecpl_fixture.h
$(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/ac3/rac3_decode.o) $(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/audio_transfer.o) mp4_test$(EXE): $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_output.h

%.o: %.c
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

# The reference decode is ffmpeg's; without it the check is skipped.
check: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS)
	rm -f mp4_test mp4_test.exe
	rm -f $(TARGET)

.PHONY: clean all check

MP4_SOURCES := mp4_test.c $(filter-out audio_transfer_ac3_test.c,$(SOURCES_C)) $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c
mp4_test$(EXE): $(MP4_SOURCES)
	$(CC) $(CFLAGS) $(flags) -DHAVE_RMP4 $(MP4_SOURCES) -o $@ $(LDFLAGS)
check: mp4-check
mp4-check: mp4_test$(EXE)
	python3 mp4_test.py --test ./mp4_test$(EXE) --runner "$(RUNNER)"
.PHONY: mp4-check
