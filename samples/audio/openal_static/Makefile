# The OpenAL driver on static buffers against the real OpenAL Soft and
# its wave backend; see openal_static_test.c. Needs libopenal-dev
# (OpenAL Soft 1.22 or newer, for AL_EXT_STATIC_BUFFER).

TARGET := openal_static_test

LIBRETRO_COMM_DIR := ../../../libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I../../.. -I../../../deps

CFLAGS  += -std=gnu99 -Wall -Wno-unused-function $(INCDIRS) -DRARCH_INTERNAL -DHAVE_AL -DHAVE_THREADS -DHAVE_CONFIGFILE -D_GNU_SOURCE
LDFLAGS += -lopenal -lm -lpthread -ldl

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 -DOPENAL_STATIC_NO_COUNT $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
else
   CFLAGS  += -O1 -g1
endif

SOURCES := openal_static_test.c \
	../latency_contract/stubs_retroarch.c \
	../../../audio/audio_upmix.c \
	$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

all: $(TARGET)

$(TARGET): $(SOURCES) ../../../audio/drivers/openal.c
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) openal_static.conf openal_static_out.wav

.PHONY: all check clean
