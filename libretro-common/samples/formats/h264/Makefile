include ../../sample_objdir.mk

TARGET := rh264_lossless_test
# The same oracle built without threads: a decoder path that is right
# only with HAVE_THREADS - or wrong only without it - shows here.
TARGET_TEST := rh264_lossless_test_nothreads
# And built threaded on the volatile atomic backend, which has no
# pointer atomics: the decoder takes no pool there and decodes alone.
TARGET_VOLATILE := rh264_lossless_test_volatile
# The hardware path's sequencing, against a backend that checks it.
TARGET_HW := rh264_hw_test
# Savestates: a decoder saved mid-stream and loaded into a new one.
TARGET_TEST2 := rh264_state_test
# The vector kernels of deep video, against the plain C ones.
TARGET_KERNELS := rh264_kernels_test
# Interlaced video in macroblock pairs, against ffmpeg's output.
TARGET_MBAFF := rh264_mbaff_test
# And coded one field at a time, alone and mixed with frames.
TARGET_FIELD := rh264_field_test
# Several parameter sets, slices of several types, redundant ones.
TARGET_SETS := rh264_sets_test
# Many slices to a picture, and pictures of I slices alone.
TARGET_SLICES := rh264_slices_test

LIBRETRO_COMM_DIR := ../../..

SOURCES := \
	rh264_lossless_test.c \
	$(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c \
	$(LIBRETRO_COMM_DIR)/formats/h264/rh264.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
	$(LIBRETRO_COMM_DIR)/rthreads/tpool.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))
HW_SOURCES := rh264_hw_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
HW_OBJS    := $(call sample_objs,$(HW_SOURCES:.c=.o))
STATE_SOURCES := rh264_state_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
STATE_OBJS    := $(call sample_objs,$(STATE_SOURCES:.c=.o))
MBAFF_SOURCES := rh264_mbaff_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
MBAFF_OBJS    := $(call sample_objs,$(MBAFF_SOURCES:.c=.o))
FIELD_SOURCES := rh264_field_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
FIELD_OBJS    := $(call sample_objs,$(FIELD_SOURCES:.c=.o))
SETS_SOURCES := rh264_sets_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
SETS_OBJS    := $(call sample_objs,$(SETS_SOURCES:.c=.o))
SLICES_SOURCES := rh264_slices_test.c $(filter-out rh264_lossless_test.c,$(SOURCES))
SLICES_OBJS    := $(call sample_objs,$(SLICES_SOURCES:.c=.o))
NOTHREADS_SOURCES := $(filter-out %/rthreads.c %/retro_eventcount.c %/tpool.c,$(SOURCES))
NOTHREADS_OBJS    := $(call sample_objs,$(NOTHREADS_SOURCES:.c=.nt.o))
VOLATILE_OBJS     := $(call sample_objs,$(SOURCES:.c=.vo.o))

# HAVE_THREADS: the oracle decodes every case on a pool as well, and
# the threaded output has to be the single-thread output to the byte.
CFLAGS  += -Wall -std=gnu99 -g1 -O1 -DHAVE_RMP4 -DHAVE_RH264 -DHAVE_THREADS -D_GNU_SOURCE \
           -I$(LIBRETRO_COMM_DIR)/include

# The samples workflow passes SANITIZER=address,undefined to every
# sample dir; honour it (see formats/jpeg/Makefile).
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

LDLIBS += -lm -lpthread

all: $(TARGET) $(TARGET_TEST) $(TARGET_VOLATILE) $(TARGET_HW) $(TARGET_TEST2) $(TARGET_KERNELS) $(TARGET_MBAFF) $(TARGET_FIELD) $(TARGET_SETS) $(TARGET_SLICES)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_HW): $(HW_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_TEST2): $(STATE_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_MBAFF): $(MBAFF_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_FIELD): $(FIELD_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_SETS): $(SETS_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(TARGET_SLICES): $(SLICES_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(filter %_test.o,$(MBAFF_OBJS) $(FIELD_OBJS) $(SETS_OBJS) $(SLICES_OBJS)): rh264_stream_check.h

# The decoder is part of the test, for its kernels; what a build leaves
# of it is unused.
$(TARGET_KERNELS): rh264_kernels_test.c $(wildcard $(LIBRETRO_COMM_DIR)/formats/h264/*) \
	   $(LIBRETRO_COMM_DIR)/include/formats/rh264.h
	$(CC) -o $@ $< $(filter-out -DHAVE_THREADS,$(CFLAGS)) -O2 \
	   -Wno-unused-function $(LDFLAGS) $(filter-out -lpthread,$(LDLIBS))

%.nt.o: %.c
	$(CC) -c -o $@ $< $(filter-out -DHAVE_THREADS,$(CFLAGS))

$(SAMPLE_OBJDIR)/%.nt.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(filter-out -DHAVE_THREADS,$(CFLAGS))

$(TARGET_TEST): $(NOTHREADS_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(filter-out -lpthread,$(LDLIBS))

%.vo.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS) -DRETRO_ATOMIC_FORCE_VOLATILE \
	   -DRETRO_ATOMIC_SUPPRESS_WARNING

$(SAMPLE_OBJDIR)/%.vo.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS) -DRETRO_ATOMIC_FORCE_VOLATILE \
	   -DRETRO_ATOMIC_SUPPRESS_WARNING

$(TARGET_VOLATILE): $(VOLATILE_OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS) $(TARGET_TEST) $(NOTHREADS_OBJS) \
	   $(TARGET_VOLATILE) $(VOLATILE_OBJS) $(TARGET_HW) $(HW_OBJS) \
	   $(TARGET_TEST2) $(STATE_OBJS) $(TARGET_KERNELS) \
	   $(TARGET_MBAFF) $(MBAFF_OBJS) $(TARGET_FIELD) $(FIELD_OBJS) \
	   $(TARGET_SETS) $(SETS_OBJS) $(TARGET_SLICES) $(SLICES_OBJS)

.PHONY: clean
