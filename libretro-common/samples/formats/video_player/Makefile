include ../../sample_objdir.mk

TARGET := video_player_test

LIBRETRO_COMM_DIR := ../../..

# The player alone against a scripted stream (the test supplies the
# image_transfer stream calls). THREADS=0 builds the single-threaded
# shape, where every decode is the polling thread's.
SOURCES := \
	video_player_test.c \
	$(LIBRETRO_COMM_DIR)/formats/video_player.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

CFLAGS += -Wall -pedantic -std=gnu99 -g1 -O1 -I$(LIBRETRO_COMM_DIR)/include

ifeq ($(FAULT_ALLOC),1)
   CFLAGS += -DVP_TEST_CALLOC_FAULTS
   LDFLAGS += -Wl,--wrap=calloc
endif

ifneq ($(THREADS),0)
   ifeq ($(FAULT_ALLOC),1)
      LDFLAGS += -Wl,--wrap=sthread_create
   endif
   CFLAGS  += -DHAVE_THREADS
   SOURCES += $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
              $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
              $(LIBRETRO_COMM_DIR)/rthreads/tpool.c
   ifneq ($(OS),Windows_NT)
      LDFLAGS += -lpthread
   endif
endif

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS) webp_canvas_test webp_canvas_test.exe apng_canvas_test apng_canvas_test.exe webp_direct_test webp_direct_test.exe

.PHONY: all clean

WEBP_SOURCES := webp_canvas_test.c \
 $(LIBRETRO_COMM_DIR)/formats/video_player.c \
 $(LIBRETRO_COMM_DIR)/formats/image_transfer.c \
 $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c \
 $(LIBRETRO_COMM_DIR)/formats/image/image_cms.c \
 $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c \
 $(LIBRETRO_COMM_DIR)/formats/image/image_blit_bands.c \
 $(filter-out video_player_test.c $(LIBRETRO_COMM_DIR)/formats/video_player.c,$(SOURCES))

webp_canvas_test: $(WEBP_SOURCES) $(LIBRETRO_COMM_DIR)/include/formats/rwebp.h \
 $(LIBRETRO_COMM_DIR)/include/formats/video_player.h $(LIBRETRO_COMM_DIR)/include/formats/image.h
	$(CC) $(CFLAGS) -DHAVE_RWEBP $(filter-out $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c,$(WEBP_SOURCES)) -o $@ $(LDFLAGS) -lm

webp-check: webp_canvas_test
	./webp_canvas_test

.PHONY: webp-check

APNG_SOURCES := apng_canvas_test.c \
 $(filter-out webp_canvas_test.c $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c,$(WEBP_SOURCES)) \
 $(LIBRETRO_COMM_DIR)/formats/png/rpng.c \
 $(LIBRETRO_COMM_DIR)/formats/png/rpng_apng.c \
 $(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
 $(LIBRETRO_COMM_DIR)/encodings/encoding_deflate.c \
 $(LIBRETRO_COMM_DIR)/streams/trans_stream.c \
 $(LIBRETRO_COMM_DIR)/streams/trans_stream_deflate.c \
 $(LIBRETRO_COMM_DIR)/streams/trans_stream_pipe.c

apng_canvas_test: $(APNG_SOURCES) $(LIBRETRO_COMM_DIR)/include/formats/rpng.h
	$(CC) $(CFLAGS) -DHAVE_RPNG $(APNG_SOURCES) -o $@ $(LDFLAGS) -lm

apng-check: apng_canvas_test
	./apng_canvas_test

.PHONY: apng-check

WEBP_DIRECT_SOURCES := webp_direct_test.c $(filter-out webp_canvas_test.c,$(WEBP_SOURCES))

webp_direct_test: $(WEBP_DIRECT_SOURCES) $(LIBRETRO_COMM_DIR)/include/formats/rwebp.h \
 $(LIBRETRO_COMM_DIR)/include/formats/rvp8.h
	$(CC) $(CFLAGS) -DHAVE_RWEBP $(WEBP_DIRECT_SOURCES) -o $@ $(LDFLAGS) -lm

webp-direct-check: webp_direct_test
	./webp_direct_test

.PHONY: webp-direct-check
