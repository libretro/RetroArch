CC = gcc
ROOT = ../../..
CPPFLAGS += -I$(ROOT)/libretro-common/include
# -std=c89 is deliberate: the pipeline headers have to stay C89-clean.
# _POSIX_C_SOURCE is what lets retro_timers.h still see struct timespec
# and nanosleep under it, for the yield in the spin waits.
CFLAGS += -O2 -std=c89 -Wall -Wextra -D_POSIX_C_SOURCE=199309L
WRAP_LDFLAGS = -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
LDLIBS += -lm
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
endif
CPU_SOURCES = $(ROOT)/libretro-common/features/features_cpu.c $(ROOT)/libretro-common/time/rtime.c $(ROOT)/libretro-common/compat/compat_strl.c
SOURCES = stretch_test.c $(ROOT)/audio/audio_stretch.c
# The stretch stage is static in audio/audio_driver.c, which these two
# tests include; the rest of RetroArch it reaches is stubbed as
# pipeline_clocked does.
DRIVER_SOURCES = \
	$(ROOT)/audio/audio_upmix.c \
	$(ROOT)/audio/audio_stretch.c \
	$(ROOT)/audio/audio_speed_lpf.c \
	$(ROOT)/samples/audio/pipeline_clocked/stubs_retroarch.c \
	$(ROOT)/libretro-common/lists/string_list.c \
	$(ROOT)/libretro-common/lists/dir_list.c \
	$(ROOT)/libretro-common/file/file_path.c \
	$(ROOT)/libretro-common/file/retro_dirent.c \
	$(ROOT)/libretro-common/streams/file_stream.c \
	$(ROOT)/libretro-common/vfs/vfs_implementation.c \
	$(ROOT)/libretro-common/rthreads/rthreads.c \
	$(ROOT)/libretro-common/rthreads/retro_eventcount.c \
	$(ROOT)/libretro-common/queues/retro_spsc.c \
	$(ROOT)/samples/audio/mixer_fold_stub.c \
	$(ROOT)/libretro-common/audio/audio_mix.c \
	$(ROOT)/libretro-common/audio/conversion/float_to_s16.c \
	$(ROOT)/libretro-common/audio/conversion/s16_to_float.c \
	$(ROOT)/libretro-common/audio/resampler/audio_resampler.c \
	$(ROOT)/libretro-common/audio/resampler/audio_resampler_int16.c \
	$(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c \
	$(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler_int16.c \
	$(ROOT)/libretro-common/features/features_cpu.c \
	$(ROOT)/libretro-common/memmap/memalign.c \
	$(ROOT)/libretro-common/string/stdstring.c \
	$(ROOT)/libretro-common/string/rstrtod.c \
	$(ROOT)/libretro-common/time/rtime.c \
	$(ROOT)/libretro-common/file/file_path_io.c \
	$(ROOT)/libretro-common/file/config_file.c \
	$(ROOT)/libretro-common/file/config_file_userdata.c \
	$(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c \
	$(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler.c \
	$(ROOT)/libretro-common/compat/compat_strl.c \
	$(ROOT)/libretro-common/compat/compat_strldup.c \
	$(ROOT)/libretro-common/compat/fopen_utf8.c \
	$(ROOT)/libretro-common/encodings/encoding_utf.c
DRIVER_CFLAGS = -I$(ROOT) -I$(ROOT)/deps -I$(ROOT)/deps/stb -DRARCH_INTERNAL \
	-Wno-unused-parameter -Wno-missing-field-initializers \
	-DHAVE_THREADS -DHAVE_AUDIOMIXER -DHAVE_MENU -DHAVE_CONFIGFILE -D_GNU_SOURCE

all: stretch_filter_test stretch_test stretch_src_test stretch_search_test stretch_canonical_test stretch_epoch_test stretch_pipeline_test resampler_reset_test
stretch_test: $(SOURCES) $(ROOT)/audio/audio_stretch.h $(ROOT)/libretro-common/include/audio/wsola_search.h $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) $(CPU_SOURCES) $(LDFLAGS) $(WRAP_LDFLAGS) $(LDLIBS) -o $@
stretch_src_test: stretch_src_test.c $(SOURCES) $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) stretch_src_test.c $(ROOT)/audio/audio_stretch.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c $(CPU_SOURCES) $(LDFLAGS) $(WRAP_LDFLAGS) $(LDLIBS) -o $@
stretch_search_test: stretch_search_test.c $(ROOT)/audio/audio_stretch.c $(ROOT)/audio/audio_stretch.h $(ROOT)/libretro-common/include/audio/wsola_search.h $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) stretch_search_test.c $(CPU_SOURCES) $(LDFLAGS) $(LDLIBS) -o $@
stretch_canonical_test: stretch_canonical_test.c $(SOURCES) $(ROOT)/audio/audio_stretch.h $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) stretch_canonical_test.c $(ROOT)/audio/audio_stretch.c $(CPU_SOURCES) $(LDFLAGS) $(WRAP_LDFLAGS) $(LDLIBS) -o $@
stretch_epoch_test: stretch_epoch_test.c stretch_src_test.c $(SOURCES) $(ROOT)/audio/audio_stretch.h $(ROOT)/audio/audio_pipeline_layout.h $(ROOT)/libretro-common/queues/retro_spsc.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) stretch_epoch_test.c $(ROOT)/audio/audio_stretch.c $(ROOT)/libretro-common/queues/retro_spsc.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c $(CPU_SOURCES) $(LDFLAGS) $(WRAP_LDFLAGS) $(LDLIBS) -o $@
stretch_pipeline_test: stretch_pipeline_test.c stretch_epoch_test.c stretch_src_test.c $(ROOT)/audio/audio_driver.c $(ROOT)/audio/audio_driver.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DRIVER_CFLAGS) stretch_pipeline_test.c $(DRIVER_SOURCES) $(LDFLAGS) -lpthread $(WRAP_LDFLAGS) $(LDLIBS) -o $@
resampler_reset_test: resampler_reset_test.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler_int16.c $(ROOT)/audio/drivers_resampler/cc_resampler.c $(ROOT)/audio/drivers_resampler/cc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -DHAVE_CC_RESAMPLER resampler_reset_test.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/sinc_resampler_int16.c $(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler.c $(ROOT)/libretro-common/audio/resampler/drivers/nearest_resampler_int16.c $(ROOT)/audio/drivers_resampler/cc_resampler.c $(ROOT)/audio/drivers_resampler/cc_resampler_int16.c $(ROOT)/libretro-common/memmap/memalign.c $(LDFLAGS) $(WRAP_LDFLAGS) $(LDLIBS) -o $@
stretch_bench: stretch_bench.c $(ROOT)/audio/audio_stretch.c $(ROOT)/audio/audio_stretch.h $(ROOT)/libretro-common/include/audio/wsola_search.h $(CPU_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) stretch_bench.c $(ROOT)/audio/audio_stretch.c $(CPU_SOURCES) $(LDFLAGS) $(LDLIBS) -o $@
bench: stretch_bench
	./stretch_bench
TESTS = stretch_filter_test stretch_test stretch_src_test stretch_search_test stretch_canonical_test stretch_epoch_test stretch_pipeline_test resampler_reset_test
# Override with an empty TIMEOUT on hosts that lack coreutils timeout.
TIMEOUT ?= timeout 600

check: $(TESTS:%=run-%)

run-%: %
	@echo "=== $* ==="
	$(TIMEOUT) ./$*
stretch_filter_test: stretch_filter_test.c $(ROOT)/audio/audio_driver.c $(ROOT)/audio/audio_driver.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(DRIVER_CFLAGS) stretch_filter_test.c $(DRIVER_SOURCES) $(LDFLAGS) -lpthread $(WRAP_LDFLAGS) $(LDLIBS) -o $@
clean:
	rm -f stretch_filter_test stretch_filter_test.exe stretch_test stretch_test.exe stretch_src_test stretch_src_test.exe stretch_search_test stretch_search_test.exe stretch_bench stretch_bench.exe stretch_canonical_test stretch_canonical_test.exe stretch_epoch_test stretch_epoch_test.exe stretch_pipeline_test stretch_pipeline_test.exe resampler_reset_test resampler_reset_test.exe
.PHONY: all check clean bench
