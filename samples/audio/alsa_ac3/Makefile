include ../../sample_objdir.mk

compiler     := gcc
TARGET       := alsa_ac3_test

CORE_DIR = ../../..
LIBRETRO_COMM_DIR = $(CORE_DIR)/libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)

CC      := $(compiler)
flags   += -std=gnu99

SOURCES_C := alsa_ac3_test.c ../alsa_chmap/stubs_retroarch.c \
   $(CORE_DIR)/audio/drivers/alsa.c \
	$(CORE_DIR)/audio/common/alsa.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/queues/fifo_queue.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c $(CORE_DIR)/audio/audio_upmix.c \
   $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_decode.c \
   $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_frame.c \
   $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_encode.c \
   $(LIBRETRO_COMM_DIR)/formats/iec61937/iec61937.c

CFLAGS += -Wall $(INCDIRS) -DHAVE_ALSA -DHAVE_RAC3 -D_GNU_SOURCE
LDFLAGS += -lasound -lm -Wl,--wrap=snd_pcm_wait -Wl,--wrap=snd_pcm_avail_update -Wl,--wrap=snd_pcm_open -Wl,--wrap=snd_pcm_writei

LDFLAGS += -Wl,--wrap=snd_device_name_hint -Wl,--wrap=snd_device_name_get_hint -Wl,--wrap=snd_device_name_free_hint

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES_C:.c=.o))

all: $(TARGET)

%.o: %.c
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS)
	rm -f $(TARGET)

.PHONY: clean all check
