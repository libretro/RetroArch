include ../../sample_objdir.mk

TARGET := rvorbis_codebook_test

LIBRETRO_COMM_DIR := ../../..

# the test includes rvorbis.c itself, for its static codebook bound
SOURCES := \
	rvorbis_codebook_test.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

CFLAGS += -Wall -pedantic -std=gnu99 -g1 -DHAVE_RVORBIS \
	-I$(LIBRETRO_COMM_DIR)/include
LDFLAGS += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

PREVIEW_TARGET := rwebm_preview_test$(EXE)
PREVIEW_SOURCES := rwebm_preview_test.c $(filter-out rvorbis_codebook_test.c,$(SOURCES)) \
	$(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
	$(LIBRETRO_COMM_DIR)/formats/vorbis/rvorbis.c \
	$(LIBRETRO_COMM_DIR)/formats/opus/ropus.c
ifeq ($(OS),Windows_NT)
PREVIEW_LIBS := -lwinmm
endif
$(PREVIEW_TARGET): $(PREVIEW_SOURCES) $(LIBRETRO_COMM_DIR)/formats/webm/rwebm_audio.c
	$(CC) $(CFLAGS) -DHAVE_ROPUS $(PREVIEW_SOURCES) -o $@ $(LDFLAGS) $(PREVIEW_LIBS)
check-preview: $(PREVIEW_TARGET)
	RUNNER="$(RUNNER)" python3 check_preview.py ./$(PREVIEW_TARGET)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

clean:
	rm -f rwebm_preview_test rwebm_preview_test.exe
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(OBJS)

.PHONY: all check check-preview clean
