include ../../sample_objdir.mk

TARGET := opensl_test

LIBRETRO_COMM_DIR := ../../../libretro-common
# The mock <SLES/*.h> is found here, ahead of any system one.
INCDIRS := -I. -I$(LIBRETRO_COMM_DIR)/include -I../../.. -I../../../deps

SOURCES_C := \
	opensl_test.c \
	opensl_mock.c \
	stubs_retroarch.c \
	../../../audio/drivers/opensl.c \
	../../../audio/audio_upmix.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c

# Shorter stall bounds than the driver ships: the mock's blocks are at
# most 24 ms, and the frozen-device cases wait them out.
CFLAGS  += -std=gnu99 -Wall $(INCDIRS) -DOPENSL_STALL_TIMEOUT_US=60000 -DOPENSL_LOST_STALLS=2 -DRARCH_INTERNAL -DHAVE_THREADS -DHAVE_OPENSL -DANDROID -D__ANDROID_API__=21 -DHAVE_CONFIGFILE -DHAVE_MENU -D_GNU_SOURCE
LDFLAGS += -lm -lpthread

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES_C:.c=.o))

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
