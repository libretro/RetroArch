include ../../sample_objdir.mk
TARGET := rdts_decode_test
MATROSKA_TARGET := rdts_matroska_test$(EXE)
LIBRETRO_COMM_DIR := ../../..
COMMON_SOURCES := \
	$(LIBRETRO_COMM_DIR)/audio/audio_mix.c \
	$(LIBRETRO_COMM_DIR)/audio/audio_mixer.c \
	$(LIBRETRO_COMM_DIR)/audio/conversion/float_to_s16.c \
	$(LIBRETRO_COMM_DIR)/audio/conversion/s16_to_float.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/audio_resampler_int16.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/drivers/nearest_resampler.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/drivers/nearest_resampler_int16.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler.c \
	$(LIBRETRO_COMM_DIR)/audio/resampler/drivers/sinc_resampler_int16.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/file/config_file.c \
	$(LIBRETRO_COMM_DIR)/file/config_file_io.c \
	$(LIBRETRO_COMM_DIR)/file/config_file_userdata.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c \
	$(LIBRETRO_COMM_DIR)/formats/audio_transfer.c \
	$(LIBRETRO_COMM_DIR)/formats/dts/rdts.c \
	$(LIBRETRO_COMM_DIR)/formats/dts/rdts_decode.c \
	$(LIBRETRO_COMM_DIR)/formats/webm/rwebm.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/memmap/memalign.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream.c \
	$(LIBRETRO_COMM_DIR)/string/rstrtod.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c \
	$(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c

OBJS := rdts_decode_test.o $(call sample_objs,$(COMMON_SOURCES:.c=.o))
CFLAGS += -O2 -g1 -std=gnu89 -Wall -Wextra -Wno-unused-parameter \
 -Werror=declaration-after-statement -ffunction-sections -fdata-sections \
 -DHAVE_RDTS_DECODER -DHAVE_RWEBM -D_GNU_SOURCE -I$(LIBRETRO_COMM_DIR)/include
LDFLAGS += -lm
ifeq ($(OS),Windows_NT)
LDFLAGS += -lwinmm
endif
ifeq ($(shell uname -s),Darwin)
LDFLAGS += -Wl,-dead_strip -framework CoreFoundation
else
LDFLAGS += -Wl,--gc-sections
endif
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS += -Werror=frame-larger-than=2048
endif
all: $(TARGET)
ifeq ($(shell uname -s),Linux)
rdts_decode_test.o: CFLAGS += -DRDTS_TEST_LEND
$(TARGET): LDFLAGS += -Wl,--wrap=rdts_decode_frame_s16 -Wl,--wrap=rdts_decode_preroll
endif
$(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/dts/rdts_decode.o) $(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/audio_transfer.o): $(LIBRETRO_COMM_DIR)/formats/audio_pcm.h $(LIBRETRO_COMM_DIR)/formats/dts/rdts_output.h
$(MATROSKA_TARGET): rdts_matroska_test.o $(filter-out rdts_decode_test.o,$(OBJS))
	$(CC) -o $@ $^ $(LDFLAGS)
check-matroska: $(MATROSKA_TARGET)
	RUNNER="$(RUNNER)" python3 check_matroska.py ./$(MATROSKA_TARGET)
$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)
%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@
$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/dts/rdts_decode.o): \
 $(wildcard $(LIBRETRO_COMM_DIR)/formats/dts/libdca/*.h) $(LIBRETRO_COMM_DIR)/include/formats/rdts.h
rdts_decode_test.o: $(LIBRETRO_COMM_DIR)/formats/dts/rdts_output.h $(LIBRETRO_COMM_DIR)/include/formats/rdts.h $(LIBRETRO_COMM_DIR)/include/formats/audio.h $(LIBRETRO_COMM_DIR)/include/audio/audio_mixer.h
$(call sample_objs,$(LIBRETRO_COMM_DIR)/formats/audio_transfer.o): $(LIBRETRO_COMM_DIR)/include/formats/audio.h $(LIBRETRO_COMM_DIR)/include/formats/rdts.h
$(call sample_objs,$(LIBRETRO_COMM_DIR)/audio/audio_mixer.o): $(LIBRETRO_COMM_DIR)/include/audio/audio_mixer.h $(LIBRETRO_COMM_DIR)/include/formats/audio.h
check: all
	python3 check.py ./$(TARGET)
clean:
	rm -f rdts_matroska_test rdts_matroska_test.exe rdts_matroska_test.o
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe rdts_decode_test.o
.PHONY: all check check-matroska clean
