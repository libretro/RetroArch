include ../../sample_objdir.mk

TARGET := gfx_thumbnail_anim_test

# Path back to the repo root from this sample dir.  Links the real
# gfx/gfx_thumbnail.c; the frontend surface it reaches for (video
# driver, config, menu, playlist) is stubbed in stubs_retroarch.c,
# where the texture-load stub doubles as the oracle.
REPO_ROOT         := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common

# The unit under test is compiled separately: it needs the frontend
# defines it ships under, and its gfx_thumbnail_anim_open is static,
# so -O0 -fno-inline keeps the symbol and objcopy globalizes it.  That
# lets the test drive the animation open directly - upstream of the
# task queue, downstream of the request plumbing.
UUT_SRC := $(REPO_ROOT)/gfx/gfx_thumbnail.c
ANIM_PREVIEW_SRC := $(REPO_ROOT)/gfx/gfx_anim_preview.c
UUT_OBJ := gfx_thumbnail_uut.o
# The streaming surface the animation frames go through, real, with
# the playback that feeds it: its video-thread edge (the post) is
# stubbed and parked like the loads.
SURFACE_SRC := $(REPO_ROOT)/gfx/gfx_surface.c
SURFACE_OBJ := gfx_surface_uut.o
MEDIA_OBJ := gfx_media_uut.o
# Direct-video outcomes of the surface, slot by slot; it includes
# gfx_surface.h, so it takes the unit's flags.
OUTCOME_OBJ := surface_outcome_test.o
LOOKUP_OBJ := thumbnail_lookup_test.o
TURN_OBJ := thumbnail_turn_test.o

SOURCES := gfx_thumbnail_anim_test.c \
           stubs_retroarch.c \
           $(REPO_ROOT)/gfx/gfx_thumbnail_results.c \
           $(REPO_ROOT)/gfx/gfx_thumbnail_match.c \
           $(REPO_ROOT)/gfx/gfx_instrument.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/file/retro_dirent.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
           $(LIBRETRO_COMM_DIR)/formats/data_transfer.c $(LIBRETRO_COMM_DIR)/streams/data_transfer_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture.c $(LIBRETRO_COMM_DIR)/streams/image_texture_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_yuv_blit.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler_filter.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler_int.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/pixconv.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture_scale.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture_set.c \
           $(LIBRETRO_COMM_DIR)/formats/image_transfer.c \
           $(LIBRETRO_COMM_DIR)/formats/video_player.c \
           $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c \
           $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_cms.c \
           $(LIBRETRO_COMM_DIR)/lists/dir_list.c \
           $(REPO_ROOT)/menu/menu_rows.c \
           $(LIBRETRO_COMM_DIR)/lists/string_list.c \
           $(LIBRETRO_COMM_DIR)/memmap/memmap.c \
           $(LIBRETRO_COMM_DIR)/memory/mem_stats.c \
           $(LIBRETRO_COMM_DIR)/queues/task_queue.c \
           $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
           $(LIBRETRO_COMM_DIR)/rthreads/tpool.c \
           $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

# The counters are what lane 4 reads; a tree built without
# HAVE_GFX_INSTRUMENT has none of them, which is the point of the
# define, so the sample names it for itself.
CFLAGS  += -Wall -std=gnu99 -g1 -O1 \
           -DHAVE_RWEBP -DHAVE_RPDF=1 -DHAVE_THREADS -D_GNU_SOURCE \
           -DHAVE_GFX_INSTRUMENT \
           -I$(REPO_ROOT) \
           -I$(LIBRETRO_COMM_DIR)/include

ifeq ($(findstring mingw,$(sample_machine)),)
   CFLAGS  += -DHAVE_MMAP
   LDFLAGS += -lpthread
endif

UUT_CFLAGS := $(CFLAGS) -O0 -fno-inline -DHAVE_MENU -DRARCH_INTERNAL \
              -I$(REPO_ROOT)/deps -I$(REPO_ROOT)/deps/stb

LDFLAGS += -lm

# Extra flags for the caller; CFLAGS= on the command line would replace
# everything set above instead of adding to it.
CFLAGS     += $(EXTRA_CFLAGS)
UUT_CFLAGS += $(EXTRA_CFLAGS)

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

ifneq ($(SANITIZER),)
   CFLAGS     := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   UUT_CFLAGS := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(UUT_CFLAGS)
   LDFLAGS    := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

# Enable the frontend PDF extension lookup for the poster fixture.
TEXTURE_OBJ := $(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/image_texture.o)
$(TEXTURE_OBJ): CFLAGS += -DHAVE_MENU
$(TEXTURE_OBJ): Makefile

$(UUT_OBJ): $(UUT_SRC) Makefile
	$(CC) -Dpath_is_valid=gt_lookup_path_is_valid -c -o $@.tmp.o $< $(UUT_CFLAGS)
	objcopy --globalize-symbol=gfx_thumbnail_anim_open --globalize-symbol=gfx_thumbnail_init_fade $@.tmp.o $@
	rm -f $@.tmp.o

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

# The preview session gfx_thumbnail now drives its window feeder and
# audio through; built with the UUT's flags (same stubs surface).
ANIM_PREVIEW_OBJ := gfx_anim_preview_uut.o
$(ANIM_PREVIEW_OBJ): $(ANIM_PREVIEW_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(SURFACE_OBJ): $(SURFACE_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

# The player and CPU pieces of gfx_media.c
$(MEDIA_OBJ): $(REPO_ROOT)/gfx/gfx_media.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS) -DGFX_MEDIA_ONLY -DGFX_MEDIA_WITH_PLAYER -DGFX_MEDIA_WITH_CPU

$(OUTCOME_OBJ): surface_outcome_test.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(LOOKUP_OBJ): thumbnail_lookup_test.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(TURN_OBJ): thumbnail_turn_test.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(TARGET): $(OBJS) $(UUT_OBJ) $(ANIM_PREVIEW_OBJ) $(SURFACE_OBJ) \
      $(MEDIA_OBJ) $(OUTCOME_OBJ) $(LOOKUP_OBJ) $(TURN_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

# ASan and TSan are mutually exclusive, hence separate passes.
sweep:
	$(MAKE) clean && $(MAKE) && ./$(TARGET)
	$(MAKE) clean && $(MAKE) SANITIZER=address,undefined && \
	   ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1 \
	   UBSAN_OPTIONS=print_stacktrace=1 ./$(TARGET)
	$(MAKE) clean && $(MAKE) SANITIZER=thread && \
	   TSAN_OPTIONS=halt_on_error=0 ./$(TARGET)
	@echo "sweep clean"

clean:
	rm -rf $(SAMPLE_OBJDIR) lookup-fixture
	rm -f $(TARGET) $(OBJS) $(UUT_OBJ) $(ANIM_PREVIEW_OBJ) $(SURFACE_OBJ) \
	   $(MEDIA_OBJ) $(OUTCOME_OBJ) $(LOOKUP_OBJ) $(TURN_OBJ)

.PHONY: all sweep clean
