include ../../sample_objdir.mk

compiler     := gcc
TARGET       := alsa_chmap_test

CORE_DIR = ../../..
LIBRETRO_COMM_DIR = $(CORE_DIR)/libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)

CC      := $(compiler)
flags   += -std=gnu99

# The shipping driver and its shared PCM setup against the null PCM;
# the channel map, the channel counts the card takes and writei are
# scripted via --wrap, all else reaches the real library.
SOURCES_C := \
	alsa_chmap_test.c \
	../../../audio/audio_upmix.c \
	stubs_retroarch.c \
	$(CORE_DIR)/audio/drivers/alsa.c \
	$(CORE_DIR)/audio/common/alsa.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/queues/fifo_queue.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c

CFLAGS += -Wall $(INCDIRS)
CFLAGS += -DHAVE_ALSA -DHAVE_THREADS -DHAVE_MICROPHONE -D_GNU_SOURCE
LDFLAGS += -lasound -lm -lpthread
LDFLAGS += -Wl,--wrap=snd_pcm_get_chmap \
           -Wl,--wrap=snd_pcm_hw_params_set_channels \
           -Wl,--wrap=snd_pcm_writei \
           -Wl,--wrap=snd_pcm_mmap_writei -Wl,--wrap=snd_pcm_avail_update -Wl,--wrap=snd_pcm_avail \
           -Wl,--wrap=snd_pcm_mmap_begin -Wl,--wrap=snd_pcm_mmap_commit -Wl,--wrap=snd_pcm_status \
           -Wl,--wrap=snd_pcm_type -Wl,--wrap=snd_pcm_start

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
