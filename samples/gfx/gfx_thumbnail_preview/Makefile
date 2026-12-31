# HAVE_MMAP means POSIX mmap: the VFS and memmap take the Win32
# mapping calls without it, the way the tree's own Windows build does.
include ../../sample_objdir.mk

ifeq ($(OS),Windows_NT)
MMAP_DEF :=
else
MMAP_DEF := -DHAVE_MMAP
endif

TARGET := gfx_thumbnail_preview_test
DECODE_TARGET          := preview_audio_decode_test
DECODE_TARGET_NORWEBM  := preview_audio_decode_test_norwebm
ANIM_WINDOW_TARGET     := preview_anim_window_test
CATCHUP_TARGET         := preview_catchup_test
BENCH_TARGET           := preview_decode_bench

# Links the REAL gfx/gfx_thumbnail.c and the REAL
# libretro-common/audio/audio_mixer.c.  Stubbing either is what let
# three separate faults through: the harness that stubbed the mixer
# was modelling the two functions the defects lived in.  Only the
# frontend edges below the mixer (video driver, animation driver,
# task queue, config) are stubbed, in stubs_retroarch.c.
REPO_ROOT         := ../../..
LIBRETRO_COMM_DIR := $(REPO_ROOT)/libretro-common

UUT_SRC := $(REPO_ROOT)/gfx/gfx_thumbnail.c
UUT_OBJ := gfx_thumbnail_uut.o
# The preview session gfx_thumbnail drives its feeder and audio through.
ANIM_PREVIEW_SRC := $(REPO_ROOT)/gfx/gfx_anim_preview.c
ANIM_PREVIEW_OBJ := gfx_anim_preview_uut.o
# The streaming surface the animation frames go through, real, with
# the playback that feeds it.
SURFACE_SRC := $(REPO_ROOT)/gfx/gfx_surface.c
SURFACE_OBJ := gfx_surface_uut.o

# Layout facts (settings_t offsets/size) for the stubs, compiled with
# UUT_CFLAGS so they match what the UUT's configuration.h produces.
LAYOUT_OBJ := settings_layout_uut.o

# The player and CPU pieces of gfx_media.c
CFLAGS += -DGFX_MEDIA_ONLY -DGFX_MEDIA_WITH_PLAYER -DGFX_MEDIA_WITH_CPU
SOURCES := gfx_thumbnail_preview_test.c \
           $(REPO_ROOT)/gfx/gfx_thumbnail_results.c \
           $(REPO_ROOT)/gfx/gfx_thumbnail_match.c \
           $(REPO_ROOT)/gfx/gfx_media.c \
           stubs_retroarch.c music_player_stubs.c \
           $(REPO_ROOT)/libretro-common/audio/audio_mixer.c \
           $(LIBRETRO_COMM_DIR)/audio/audio_mix.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler.c \
 $(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler_int16.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler_int16.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/formats/audio_transfer.c \
           $(LIBRETRO_COMM_DIR)/formats/data_transfer.c $(LIBRETRO_COMM_DIR)/streams/data_transfer_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture.c $(LIBRETRO_COMM_DIR)/streams/image_texture_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_yuv_blit.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture_set.c \
           $(LIBRETRO_COMM_DIR)/formats/image_transfer.c \
           $(LIBRETRO_COMM_DIR)/formats/video_player.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_hdr_blit.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_blit_bands.c \
           $(LIBRETRO_COMM_DIR)/formats/aac/raac.c \
           $(LIBRETRO_COMM_DIR)/formats/opus/ropus.c \
           $(LIBRETRO_COMM_DIR)/formats/vorbis/rvorbis.c \
           $(LIBRETRO_COMM_DIR)/formats/flac/rflac.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
           $(LIBRETRO_COMM_DIR)/formats/h264/rh264.c \
           $(LIBRETRO_COMM_DIR)/formats/h265/rh265.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4_video.c \
           $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c \
           $(LIBRETRO_COMM_DIR)/formats/vp9/rvp9.c \
           $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c \
           $(LIBRETRO_COMM_DIR)/formats/gif/rgif.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_cms.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm_video.c \
           $(LIBRETRO_COMM_DIR)/lists/string_list.c \
           $(LIBRETRO_COMM_DIR)/lists/dir_list.c \
           $(LIBRETRO_COMM_DIR)/file/retro_dirent.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture_scale.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/pixconv.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler_filter.c \
           $(LIBRETRO_COMM_DIR)/gfx/scaler/scaler_int.c \
           $(LIBRETRO_COMM_DIR)/memmap/memmap.c \
           $(LIBRETRO_COMM_DIR)/memmap/memalign.c \
           $(LIBRETRO_COMM_DIR)/memory/mem_stats.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

CFLAGS  += -Wall -std=gnu99 -g1 -O1 \
           -DHAVE_RMP4 -DHAVE_RWEBM -DHAVE_RAAC -DHAVE_ROPUS -DHAVE_RVORBIS -DHAVE_RFLAC -DHAVE_RH264 -DHAVE_RWEBP -DHAVE_RGIF \
           -DHAVE_RVP9 -DHAVE_AUDIOMIXER \
           $(MMAP_DEF) -D_GNU_SOURCE -DMEMMAP_TEST_NO_RESERVE \
           -I. -I$(REPO_ROOT) -I$(LIBRETRO_COMM_DIR)/include

UUT_CFLAGS := $(CFLAGS) -O0 -fno-inline -DHAVE_MENU -DRARCH_INTERNAL \
              -I$(REPO_ROOT)/deps

LDFLAGS += -lpthread -lm

ifneq ($(SANITIZER),)
CFLAGS     += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
UUT_CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS    += -fsanitize=$(SANITIZER)
endif

CFLAGS     += $(EXTRA_CFLAGS)
UUT_CFLAGS += $(EXTRA_CFLAGS)

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

# The two sinks that make a frame smaller call the scaler through the
# test, and the player hands it the slots, so it sees whether the planes
# lie in one.
SCALE_TAP := -Dimage_yuv_420_scale_rgb32=preview_scale_rgb32 \
             -Dimage_yuv_420_scale_i420=preview_scale_i420
$(call sample_objs,$(REPO_ROOT)/gfx/gfx_media.o $(REPO_ROOT)/gfx/gfx_media.t.o): CFLAGS += $(SCALE_TAP)
$(SURFACE_OBJ) gfx_surface_uut.t.o: UUT_CFLAGS += $(SCALE_TAP)
$(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/video_player.o $(LIBRETRO_COMM_DIR)/formats/video_player.t.o): \
   CFLAGS += -Dimage_transfer_anim_stream_set_output_stride=preview_set_output_stride

# The decode test drives the real mixer directly (no gfx UUT, no
# driver stubs), so it builds from its own leaner source list.  The
# -norwebm build is the same test compiled without HAVE_RWEBM: the
# lane that catches audio_transfer_set_avail compiling to a no-op on
# RWEBM-less builds (every bound silently dropped; rmp4's open then
# walked off the committed head).
DECODE_SOURCES := preview_audio_decode_test.c \
           $(REPO_ROOT)/libretro-common/audio/audio_mixer.c \
           $(LIBRETRO_COMM_DIR)/audio/audio_mix.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler_int16.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler.c \
           $(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler_int16.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/formats/audio_transfer.c \
           $(LIBRETRO_COMM_DIR)/formats/data_transfer.c $(LIBRETRO_COMM_DIR)/streams/data_transfer_file.c \
           $(LIBRETRO_COMM_DIR)/formats/aac/raac.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c \
           $(LIBRETRO_COMM_DIR)/lists/string_list.c \
           $(LIBRETRO_COMM_DIR)/memmap/memmap.c \
           $(LIBRETRO_COMM_DIR)/memmap/memalign.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

DECODE_SOURCES_WEBM := $(DECODE_SOURCES) \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c

DECODE_CFLAGS_COMMON := -Wall -std=gnu99 -g1 -O1 \
           -DHAVE_RMP4 -DHAVE_RAAC -DHAVE_AUDIOMIXER \
           $(MMAP_DEF) -D_GNU_SOURCE \
           -I$(LIBRETRO_COMM_DIR)/include $(EXTRA_CFLAGS)
ifneq ($(SANITIZER),)
DECODE_CFLAGS_COMMON += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
endif

# The frame-indexed animation types (animated WEBP, APNG) through the
# shared session, windowed: progressive open, byte cursor, a lowered
# bound, a frame larger than the lookahead.  Its own source list: it
# needs rpng (zlib) and rwebp, which the video harness above does not
# link, and none of the audio path.
ANIM_WINDOW_SOURCES := preview_anim_window_test.c \
           $(REPO_ROOT)/gfx/gfx_anim_preview.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_deflate.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
           $(LIBRETRO_COMM_DIR)/formats/data_transfer.c $(LIBRETRO_COMM_DIR)/streams/data_transfer_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image_texture.c $(LIBRETRO_COMM_DIR)/streams/image_texture_file.c \
           $(LIBRETRO_COMM_DIR)/formats/image_transfer.c \
           $(LIBRETRO_COMM_DIR)/formats/png/rpng.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_cms.c \
           $(LIBRETRO_COMM_DIR)/formats/png/rpng_apng.c \
           $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c \
           $(LIBRETRO_COMM_DIR)/formats/webp/rwebp.c \
           $(LIBRETRO_COMM_DIR)/formats/gif/rgif.c \
           $(LIBRETRO_COMM_DIR)/formats/h264/rh264.c \
           $(LIBRETRO_COMM_DIR)/formats/h265/rh265.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4_video.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm_video.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_hdr_blit.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_blit_bands.c \
           $(LIBRETRO_COMM_DIR)/memmap/memmap.c \
           $(LIBRETRO_COMM_DIR)/memory/mem_stats.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/streams/interface_stream.c \
           $(LIBRETRO_COMM_DIR)/streams/memory_stream.c \
           $(LIBRETRO_COMM_DIR)/streams/rzip_stream.c \
           $(LIBRETRO_COMM_DIR)/streams/trans_stream.c \
           $(LIBRETRO_COMM_DIR)/streams/trans_stream_pipe.c \
           $(LIBRETRO_COMM_DIR)/streams/trans_stream_zlib.c \
           $(LIBRETRO_COMM_DIR)/streams/trans_stream_deflate.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

ANIM_WINDOW_CFLAGS := -Wall -std=gnu99 -g1 -O1 \
           -DHAVE_RGIF -DHAVE_RPNG -DHAVE_RWEBP -DHAVE_RMP4 -DHAVE_RH264 -DHAVE_RWEBM -DRARCH_INTERNAL \
           $(MMAP_DEF) -D_GNU_SOURCE \
           -I$(REPO_ROOT) -I$(LIBRETRO_COMM_DIR)/include $(EXTRA_CFLAGS)
ifneq ($(SANITIZER),)
ANIM_WINDOW_CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
endif

BLIT_BANDS_TARGET  := preview_blit_bands_test

# The windowed-open oracle measures residency through madvise and
# /proc/self/statm: it is a Linux oracle and is built on Linux. The
# rest of the sample - the decoders, the bench, the catch-up and
# blit-band oracles - builds anywhere with a C compiler.
ifeq ($(OS),Windows_NT)
PLATFORM_TARGETS :=
else
PLATFORM_TARGETS := $(ANIM_WINDOW_TARGET)
endif


# Defined ahead of all: a prerequisite list expands when make reads it,
# and a variable set below it is empty there.
THREADED_TARGET := gfx_thumbnail_preview_test_threaded
AUDIO_ORACLE_TARGET := preview_audio_oracle_test
AUDIO_FEED_TARGET := preview_audio_feed_test
AUDIO_TIMELINE_TARGET := preview_audio_timeline_test
AUDIO_FEED_THREADED_TARGET := preview_audio_feed_test_threaded
CATCHUP_THREADED_TARGET := $(CATCHUP_TARGET)_threaded
THREADED_DEFS   := -DHAVE_THREADS -DPREVIEW_THREADED
THREADED_EXTRA  := $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
                   $(LIBRETRO_COMM_DIR)/rthreads/tpool.c \
                   $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c
THREADED_OBJS   := $(call sample_objs,$(SOURCES:.c=.t.o) $(THREADED_EXTRA:.c=.t.o))

AV1_HW_TARGET := preview_av1_hw_test

all: $(AV1_HW_TARGET) $(TARGET) $(DECODE_TARGET) $(DECODE_TARGET_NORWEBM) $(PLATFORM_TARGETS) $(BLIT_BANDS_TARGET) $(CATCHUP_TARGET) $(CATCHUP_THREADED_TARGET) $(AUDIO_ORACLE_TARGET) $(AUDIO_FEED_TARGET) $(THREADED_TARGET)
all: $(AUDIO_FEED_THREADED_TARGET) $(AUDIO_TIMELINE_TARGET)

AV1_HW_SOURCES := preview_av1_hw_test.c $(filter-out preview_anim_window_test.c,$(ANIM_WINDOW_SOURCES)) \
      $(LIBRETRO_COMM_DIR)/formats/av1/rav1_hw.c \
      $(LIBRETRO_COMM_DIR)/formats/video_player.c $(THREADED_EXTRA)
$(AV1_HW_TARGET): $(AV1_HW_SOURCES) $(LIBRETRO_COMM_DIR)/samples/formats/av1/rav1_mp4_fixture.h $(LIBRETRO_COMM_DIR)/samples/formats/av1/rav1_webm_fixture.h
	$(CC) -o $@ $(AV1_HW_SOURCES) $(ANIM_WINDOW_CFLAGS) -DHAVE_RAV1 -DHAVE_THREADS $(LDFLAGS) -lz

$(ANIM_WINDOW_TARGET): $(ANIM_WINDOW_SOURCES)
	$(CC) -o $@ $(ANIM_WINDOW_SOURCES) $(ANIM_WINDOW_CFLAGS) $(LDFLAGS) -lz

# Same tree the windowed oracle links, with its own main.
CATCHUP_SOURCES := preview_catchup_test.c $(filter-out preview_anim_window_test.c,$(ANIM_WINDOW_SOURCES))
$(CATCHUP_TARGET): $(CATCHUP_SOURCES)
	$(CC) -o $@ $(CATCHUP_SOURCES) $(ANIM_WINDOW_CFLAGS) $(LDFLAGS) -lz

# The same oracle with four pictures decoding concurrently on a pool:
# catching up drops pictures at submit, and what remains must still
# be the full decode to the byte. (CATCHUP_THREADED_TARGET is set with
# the other names ahead of all:.)
$(CATCHUP_THREADED_TARGET): $(CATCHUP_SOURCES) $(THREADED_EXTRA)
	$(CC) -o $@ $(CATCHUP_SOURCES) $(THREADED_EXTRA) $(ANIM_WINDOW_CFLAGS) $(THREADED_DEFS) $(LDFLAGS) -lz -lpthread


$(DECODE_TARGET): $(DECODE_SOURCES_WEBM) preview_audio_decode_test.c
	$(CC) -o $@ $(DECODE_SOURCES_WEBM) \
	      $(DECODE_CFLAGS_COMMON) -DHAVE_RWEBM $(LDFLAGS)

$(DECODE_TARGET_NORWEBM): $(DECODE_SOURCES) preview_audio_decode_test.c
	$(CC) -o $@ $(DECODE_SOURCES) $(DECODE_CFLAGS_COMMON) $(LDFLAGS)

# The preview's audio chain against ffmpeg's decode of the same track,
# at the track's rate and through the mixer's resampler.
AUDIO_ORACLE_SOURCES := preview_audio_oracle_test.c $(filter-out preview_audio_decode_test.c,$(DECODE_SOURCES_WEBM)) \
                        $(LIBRETRO_COMM_DIR)/file/file_path_io.c
$(AUDIO_ORACLE_TARGET): $(AUDIO_ORACLE_SOURCES)
	$(CC) -o $@ $(AUDIO_ORACLE_SOURCES) $(DECODE_CFLAGS_COMMON) -DHAVE_RWEBM $(LDFLAGS) -lm

AUDIO_FEED_SOURCES := preview_audio_feed_test.c $(ANIM_PREVIEW_SRC) \
                     $(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
                     $(LIBRETRO_COMM_DIR)/formats/opus/ropus.c \
                     $(LIBRETRO_COMM_DIR)/formats/vorbis/rvorbis.c \
                     $(LIBRETRO_COMM_DIR)/formats/flac/rflac.c \
                     $(filter-out preview_audio_oracle_test.c,$(AUDIO_ORACLE_SOURCES)) \
                     $(LIBRETRO_COMM_DIR)/compat/compat_strldup.c

AUDIO_TIMELINE_SOURCES := preview_audio_timeline_test.c \
                     $(filter-out preview_audio_feed_test.c $(ANIM_PREVIEW_SRC),$(AUDIO_FEED_SOURCES))
$(AUDIO_TIMELINE_TARGET): $(AUDIO_TIMELINE_SOURCES)
	$(CC) -o $@ $^ $(DECODE_CFLAGS_COMMON) -DHAVE_RWEBM -DHAVE_ROPUS -DHAVE_RVORBIS -DHAVE_RFLAC \
	      -I$(REPO_ROOT) -I$(REPO_ROOT)/deps $(LDFLAGS)

# Independent container movie positions, silence and complete loop period.
audio-timeline-check: $(AUDIO_TIMELINE_TARGET)
	mkdir -p fixtures
	ffmpeg -v error -y -f lavfi -i anullsrc=r=48000:cl=stereo -t 1 -c:a aac fixtures/long-seek-seed.m4a
	ffmpeg -v error -y -stream_loop -1 -i fixtures/long-seek-seed.m4a -t 7200 -c copy fixtures/long-seek.m4a
	./$(AUDIO_TIMELINE_TARGET) --long-seek fixtures/long-seek.m4a
	python3 ../../cores/webm_player/audio_timeline_fixtures.py fixtures/audio-movie-timeline
	@set -e; for fixture in timeline-control.mp4 timeline-0.mp4 timeline-1.mp4 \
	   timeline-0.webm timeline-1.webm timeline-gap-libopus.webm \
	   timeline-gap-libvorbis.webm timeline-overlap.webm \
	   timeline-late-libopus.webm timeline-late-libvorbis.webm timeline-delayed-vorbis.webm \
	   timeline-aac-0.mkv timeline-aac-1.mkv timeline-flac-1.mkv timeline-flac-gap.mkv \
	   timeline-flac-overlap.mkv timeline-flac-negative.mkv timeline-flac-late.mkv; do \
	   file=fixtures/audio-movie-timeline/$$fixture; \
	   echo "$$fixture"; \
	   ./$(AUDIO_TIMELINE_TARGET) "$$file" "$$(cat "$$file.onset")" \
	      "$$file.activity" "$$(cat "$$file.period")"; \
	done
	python3 audio_movie_edge_fixtures.py fixtures/audio-movie-timeline
	@set -e; base=fixtures/audio-movie-timeline; for codec in opus vorbis aac flac; do \
	   case "$$codec" in opus) source=timeline-0.webm;; \
	      vorbis) source=timeline-delayed-vorbis.webm;; aac) source=timeline-aac-1.mkv;; \
	      flac) source=timeline-flac-1.mkv;; esac; \
	   period=$$(cat "$$base/$$source.period"); \
	   for flags in 1-0 0-1 1-1; do \
	      unknown=$${flags%-*}; empty=$${flags#*-}; \
	      file=$$base/edges/$$codec-unknown$$unknown-empty$$empty.mkv; \
	      declared=0; expected=$$(cat "$${file%.mkv}.frames"); \
	      if test "$$unknown" = 0; then declared=$$period; expected=$$period; fi; \
	      ./$(AUDIO_TIMELINE_TARGET) --edge "$$file" "$$declared" "$$empty" "$$expected"; \
	   done; \
	done
ifeq ($(COUNT_IO),1)
FEED_IO_FLAGS := -DPREVIEW_COUNT_READS
FEED_IO_LIBS := -Wl,--wrap=filestream_read -Wl,--wrap=filestream_read_at \
                -Wl,--wrap=cpu_features_bound_left
endif

$(AUDIO_FEED_TARGET): $(AUDIO_FEED_SOURCES) $(LIBRETRO_COMM_DIR)/formats/mp3/rmp3.c $(LIBRETRO_COMM_DIR)/formats/lpcm/rlpcm.c
	$(CC) -o $@ $(filter %.c,$^) $(DECODE_CFLAGS_COMMON) -DHAVE_RMP3 -DHAVE_RLPCM -DHAVE_RWEBM -DHAVE_ROPUS -DHAVE_RVORBIS -DHAVE_RFLAC \
	      -I$(REPO_ROOT) -I$(REPO_ROOT)/deps $(FEED_IO_FLAGS) $(LDFLAGS) $(FEED_IO_LIBS)

$(AUDIO_FEED_THREADED_TARGET): $(AUDIO_FEED_SOURCES) $(THREADED_EXTRA)
	$(CC) -o $@ $(filter %.c,$^) $(DECODE_CFLAGS_COMMON) -DHAVE_RWEBM -DHAVE_ROPUS -DHAVE_RVORBIS -DHAVE_RFLAC -DHAVE_THREADS \
	      -I$(REPO_ROOT) -I$(REPO_ROOT)/deps $(FEED_IO_FLAGS) $(LDFLAGS) $(FEED_IO_LIBS) -lpthread

# The banded colour conversion against the single-threaded one, frame
# for frame, through the real rmp4_video stream on a real tpool.
BLIT_BANDS_SOURCES := preview_blit_bands_test.c \
           $(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
           $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
           $(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
           $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
           $(LIBRETRO_COMM_DIR)/file/file_path.c \
           $(LIBRETRO_COMM_DIR)/file/file_path_io.c \
           $(LIBRETRO_COMM_DIR)/formats/h264/rh264.c \
           $(LIBRETRO_COMM_DIR)/formats/h265/rh265.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_blit_bands.c \
           $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
           $(LIBRETRO_COMM_DIR)/formats/image/image_hdr_blit.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4.c \
           $(LIBRETRO_COMM_DIR)/formats/mp4/rmp4_video.c \
           $(LIBRETRO_COMM_DIR)/formats/vp8/rvp8.c \
           $(LIBRETRO_COMM_DIR)/formats/vp9/rvp9.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
           $(LIBRETRO_COMM_DIR)/formats/webm/rwebm_video.c \
           $(LIBRETRO_COMM_DIR)/lists/string_list.c \
           $(LIBRETRO_COMM_DIR)/memmap/memmap.c \
           $(LIBRETRO_COMM_DIR)/memmap/memalign.c \
           $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
           $(LIBRETRO_COMM_DIR)/rthreads/tpool.c \
           $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
           $(LIBRETRO_COMM_DIR)/string/rstrtod.c \
           $(LIBRETRO_COMM_DIR)/string/stdstring.c \
           $(LIBRETRO_COMM_DIR)/time/rtime.c \
           $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

# Not a test: frames per second per codec and thread count. Built by
# `make bench`, never by check, and meaningless under a sanitizer.
BENCH_SOURCES := preview_decode_bench.c $(filter-out preview_blit_bands_test.c,$(BLIT_BANDS_SOURCES)) \
                 $(LIBRETRO_COMM_DIR)/formats/image_transfer.c \
                 $(LIBRETRO_COMM_DIR)/formats/png/rpng.c \
                 $(LIBRETRO_COMM_DIR)/formats/image/image_cms.c \
                 $(LIBRETRO_COMM_DIR)/formats/png/rpng_apng.c \
                 $(LIBRETRO_COMM_DIR)/encodings/encoding_deflate.c \
                 $(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
                 $(LIBRETRO_COMM_DIR)/streams/trans_stream.c \
                 $(LIBRETRO_COMM_DIR)/streams/trans_stream_deflate.c \
                 $(LIBRETRO_COMM_DIR)/streams/trans_stream_pipe.c
$(BENCH_TARGET): $(BENCH_SOURCES)
	$(CC) -o $@ $(BENCH_SOURCES) \
	      -Wall -std=gnu99 -O2 -DHAVE_RMP4 -DHAVE_RWEBM -DHAVE_RH264 -DHAVE_RH265 -DHAVE_RVP9 -DHAVE_RPNG -DHAVE_THREADS \
	      $(MMAP_DEF) -D_GNU_SOURCE -I$(LIBRETRO_COMM_DIR)/include \
	      $(EXTRA_CFLAGS) $(LDFLAGS) -lpthread

bench: $(BENCH_TARGET) fixtures
	./$(BENCH_TARGET) fixtures/long_video.mp4 fixtures/hevc_wpp.mp4 fixtures/vp9_tiles.webm fixtures/bframes_h264.mp4
	./$(BENCH_TARGET) --catchup fixtures/bframes_h264.mp4 fixtures/bframes_hevc.mp4

$(BLIT_BANDS_TARGET): $(BLIT_BANDS_SOURCES)
	$(CC) -o $@ $(BLIT_BANDS_SOURCES) \
	      -Wall -std=gnu99 -g1 -O1 -DHAVE_RMP4 -DHAVE_RWEBM -DHAVE_RH264 -DHAVE_RH265 -DHAVE_RVP9 -DHAVE_THREADS \
	      $(MMAP_DEF) -D_GNU_SOURCE -I$(LIBRETRO_COMM_DIR)/include \
	      $(EXTRA_CFLAGS) $(LDFLAGS) -lpthread

$(UUT_OBJ): $(UUT_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(ANIM_PREVIEW_OBJ): $(ANIM_PREVIEW_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(SURFACE_OBJ): $(SURFACE_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

$(LAYOUT_OBJ): settings_layout_uut.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS) $(UUT_OBJ) $(LAYOUT_OBJ) $(ANIM_PREVIEW_OBJ) $(SURFACE_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

# The same test with HAVE_THREADS: the thumbnail decodes on its worker
# thread and, for THREADS above one, on the pool - the app's own path,
# which the single-threaded build above cannot show. rthreads, the
# pool and the eventcount are the real ones; the stubs' thread shims
# are compiled out under PREVIEW_THREADED. Objects carry .t.o so the
# two builds never share one.

%.t.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS) $(THREADED_DEFS)

$(SAMPLE_OBJDIR)/%.t.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS) $(THREADED_DEFS)

gfx_thumbnail_uut.t.o: $(UUT_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS) $(THREADED_DEFS)
gfx_anim_preview_uut.t.o: $(ANIM_PREVIEW_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS) $(THREADED_DEFS)
gfx_surface_uut.t.o: $(SURFACE_SRC)
	$(CC) -c -o $@ $< $(UUT_CFLAGS) $(THREADED_DEFS)
settings_layout_uut.t.o: settings_layout_uut.c
	$(CC) -c -o $@ $< $(UUT_CFLAGS) $(THREADED_DEFS)

$(THREADED_TARGET): $(THREADED_OBJS) gfx_thumbnail_uut.t.o settings_layout_uut.t.o \
                    gfx_anim_preview_uut.t.o gfx_surface_uut.t.o
	$(CC) -o $@ $^ $(LDFLAGS)

# The fixtures are container layouts, not clips: see mkfixtures.py.
# Sparse, so the 7.28 GB ones cost ~40 MB of disk.
fixtures:
	python3 mkfixtures.py fixtures

check: $(AV1_HW_TARGET) $(TARGET) $(THREADED_TARGET) $(DECODE_TARGET) $(DECODE_TARGET_NORWEBM) $(PLATFORM_TARGETS) $(BLIT_BANDS_TARGET) $(CATCHUP_TARGET) $(CATCHUP_THREADED_TARGET) $(AUDIO_ORACLE_TARGET) $(AUDIO_FEED_TARGET) fixtures
check: $(AUDIO_FEED_THREADED_TARGET)
	./$(AV1_HW_TARGET)
	./$(TARGET) fixtures/*.mp4 fixtures/vp9_tiles.webm fixtures/anim_lossless.webp
ifneq ($(OS),Windows_NT)
	./$(ANIM_WINDOW_TARGET) fixtures
endif
	./$(CATCHUP_TARGET) fixtures/bframes_h264.mp4 fixtures/bframes_hevc.mp4
	./$(CATCHUP_THREADED_TARGET) fixtures/bframes_h264.mp4 fixtures/bframes_hevc.mp4
	./$(AUDIO_ORACLE_TARGET) fixtures/trailing_small.mp4 fixtures/trailing_large.mp4
	./$(AUDIO_FEED_TARGET) fixtures/audio_large_packet.m4a
	./$(AUDIO_FEED_TARGET) --prepared-only fixtures/audio_seek_gap.m4a
	ffmpeg -v error -y -f lavfi -i sine=frequency=440:sample_rate=44100:duration=16 -ac 2 -c:a mp2 -b:a 96k -f mp4 fixtures/audio_seek_mp2.m4a
	ffmpeg -v error -y -f lavfi -i sine=sample_rate=44100:duration=1 -ac 2 -c:a pcm_s24le fixtures/audio_in24.mov
	./$(AUDIO_FEED_TARGET) --pcm-seek fixtures/audio_in24.mov
	./$(AUDIO_FEED_TARGET) --mpeg-seek fixtures/audio_seek_mp2.m4a
	./$(AUDIO_FEED_TARGET) --prepared-webm fixtures/audio_seek_opus_window.webm fixtures/audio_seek_vorbis_window.webm fixtures/audio_seek_flac_window.webm
	./$(AUDIO_FEED_TARGET) --continuous-webm fixtures/audio_group_flac.webm
	FRAMES=180 PACE_HZ=60 PACE_MAX_STALL_MS=500 NOAUDIO=1 ./$(TARGET) fixtures/bframes_h264.mp4 fixtures/bframes_hevc.mp4
	THREADS=4 FRAMES=180 PACE_HZ=60 PACE_MAX_STALL_MS=500 NOAUDIO=1 ./$(THREADED_TARGET) fixtures/bframes_h264.mp4 fixtures/bframes_hevc.mp4
	./$(BLIT_BANDS_TARGET) fixtures/long_video.mp4
	./$(BLIT_BANDS_TARGET) fixtures/vp9_tiles.webm
	./$(BLIT_BANDS_TARGET) fixtures/hevc_wpp.mp4 fixtures/bframes_hevc.mp4 fixtures/hevc_nowpp.mp4 fixtures/mbaff_h264.mp4
	RH265_PUBLISH_DELAY=200 ./$(BLIT_BANDS_TARGET) fixtures/hevc_wpp.mp4 fixtures/bframes_hevc.mp4 fixtures/hevc_nowpp.mp4
	./$(DECODE_TARGET) fixtures/trailing_large.mp4 1024   island
	./$(DECODE_TARGET) fixtures/trailing_large.mp4 262144 island
	./$(DECODE_TARGET_NORWEBM) fixtures/trailing_large.mp4 1024 island
	./$(DECODE_TARGET_NORWEBM) fixtures/trailing_large.mp4 262144 island

# Deliberately keeps fixtures/: the sanitizer passes each rebuild with
# a different SANITIZER=, and a clean that took the fixtures with it
# left the following run globbing nothing.  Use distclean to drop them.
clean:
	rm -f preview_m4a_load.h preview_audio_feed_test_ac3 preview_audio_feed_test_ac3.exe
	rm -f preview_audio_feed_test_flac preview_audio_feed_test_flac.exe
	rm -f preview_audio_tracks_test preview_audio_tracks_test.exe
	rm -f $(AUDIO_TIMELINE_TARGET) $(AUDIO_TIMELINE_TARGET).exe
	rm -f $(AUDIO_FEED_THREADED_TARGET) $(AUDIO_FEED_THREADED_TARGET).exe
	rm -f $(AV1_HW_TARGET) $(AV1_HW_TARGET).exe av1-preview-fixture.mp4 av1-preview-fixture.webm
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(THREADED_TARGET) $(THREADED_TARGET).exe $(THREADED_OBJS) \
	      gfx_thumbnail_uut.t.o settings_layout_uut.t.o gfx_anim_preview_uut.t.o gfx_surface_uut.t.o \
	      $(DECODE_TARGET) $(DECODE_TARGET_NORWEBM) \
	      $(ANIM_WINDOW_TARGET) $(BLIT_BANDS_TARGET) $(CATCHUP_TARGET) $(CATCHUP_THREADED_TARGET) $(AUDIO_ORACLE_TARGET) $(AUDIO_FEED_TARGET) $(AUDIO_FEED_TARGET).exe $(BENCH_TARGET) \
	      $(TARGET).exe $(CATCHUP_TARGET).exe $(BENCH_TARGET).exe $(BLIT_BANDS_TARGET).exe \
	      $(OBJS) $(UUT_OBJ) $(LAYOUT_OBJ) $(ANIM_PREVIEW_OBJ) $(SURFACE_OBJ)

distclean: clean
	rm -rf fixtures

.PHONY: bench all check audio-timeline-check fixtures clean distclean

# Checked-in two-tone, two-audio-track movies: no runtime encoder needed.
audio-track-check: $(AUDIO_FEED_TARGET)
	./$(AUDIO_FEED_TARGET) --selected-track mp4 $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/aac-mp4.bin
	./$(AUDIO_FEED_TARGET) --selected-track webm $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/aac-webm.bin
	./$(AUDIO_FEED_TARGET) --selected-track webm $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/opus.bin
	./$(AUDIO_FEED_TARGET) --selected-track webm $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/vorbis.bin
	./$(AUDIO_FEED_TARGET) --selected-track webm $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/flac.bin
.PHONY: audio-track-check

check: audio-track-check

AUDIO_TRACKS_METADATA_SOURCES := preview_audio_tracks_test.c $(filter-out preview_anim_window_test.c,$(ANIM_WINDOW_SOURCES))
preview_audio_tracks_test: $(AUDIO_TRACKS_METADATA_SOURCES)
	$(CC) -o $@ $(AUDIO_TRACKS_METADATA_SOURCES) $(ANIM_WINDOW_CFLAGS) $(LDFLAGS) -lz
audio-track-metadata-check: preview_audio_tracks_test
	./preview_audio_tracks_test
check: audio-track-metadata-check
.PHONY: audio-track-metadata-check

audio-selection-check: $(TARGET)
	mkdir -p fixtures
	cp $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/aac-mp4.bin fixtures/audio-track-select.mp4
	AUDIO_SELECT=1 ./$(TARGET) fixtures/audio-track-select.mp4
	cp $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/flac.bin fixtures/audio-track-select.webm
	AUDIO_SELECT=1 ./$(TARGET) fixtures/audio-track-select.webm
check: audio-selection-check
.PHONY: audio-selection-check

FLAC_FEED_SOURCES := $(filter-out $(LIBRETRO_COMM_DIR)/formats/aac/raac.c \
   $(LIBRETRO_COMM_DIR)/formats/opus/ropus.c \
   $(LIBRETRO_COMM_DIR)/formats/vorbis/rvorbis.c,$(AUDIO_FEED_SOURCES))
preview_audio_feed_test_flac: $(FLAC_FEED_SOURCES)
	$(CC) -o $@ $(filter %.c,$^) $(DECODE_CFLAGS_COMMON) -UHAVE_RAAC -DHAVE_RWEBM -DHAVE_RFLAC \
	      -I$(REPO_ROOT) -I$(REPO_ROOT)/deps $(LDFLAGS)
audio-flac-only-check: preview_audio_feed_test_flac
	./preview_audio_feed_test_flac --selected-track webm $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_tracks/fixtures/flac.bin
check: audio-flac-only-check
.PHONY: audio-flac-only-check

AC3_FEED_SOURCES := $(AUDIO_FEED_SOURCES) $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_frame.c $(LIBRETRO_COMM_DIR)/formats/ac3/rac3_decode.c
preview_audio_feed_test_ac3: $(AC3_FEED_SOURCES)
	$(CC) -o $@ $(AC3_FEED_SOURCES) $(DECODE_CFLAGS_COMMON) -DHAVE_RAC3 -DHAVE_RWEBM -DHAVE_ROPUS -DHAVE_RVORBIS -DHAVE_RFLAC -I$(REPO_ROOT) -I$(REPO_ROOT)/deps $(FEED_IO_FLAGS) $(LDFLAGS) $(FEED_IO_LIBS)
audio-ac3-check: preview_audio_feed_test_ac3
	$(MAKE) -C $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_ac3 mp4_test
	python3 $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_ac3/mp4_test.py --test $(LIBRETRO_COMM_DIR)/samples/formats/audio_transfer_ac3/mp4_test --preview-test ./preview_audio_feed_test_ac3
check: audio-ac3-check
.PHONY: audio-ac3-check

preview_m4a_load.h: $(REPO_ROOT)/audio/audio_driver.c extract_m4a_load.py
	python3 extract_m4a_load.py
$(AUDIO_FEED_TARGET) $(AUDIO_FEED_THREADED_TARGET) preview_audio_feed_test_flac preview_audio_feed_test_ac3: preview_m4a_load.h
