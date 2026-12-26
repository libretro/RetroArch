CC ?= cc
RA := ../../..
LC := $(RA)/libretro-common
CFLAGS += -std=gnu89 -O1 -g1 -Wall -Wextra -Werror=declaration-after-statement -D_FILE_OFFSET_BITS=64 -I$(LC)/include -I$(RA)
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
SOURCES := wav_record_test.c \
	$(LC)/formats/wav/rwav.c \
	$(LC)/streams/file_stream.c \
	$(LC)/vfs/vfs_implementation.c \
	$(LC)/file/file_path.c \
	$(LC)/file/file_path_io.c \
	$(LC)/string/stdstring.c \
	$(LC)/string/rstrtod.c \
	$(LC)/compat/compat_strl.c \
	$(LC)/compat/compat_posix_string.c \
	$(LC)/compat/compat_strldup.c \
	$(LC)/compat/fopen_utf8.c \
	$(LC)/encodings/encoding_utf.c \
	$(LC)/time/rtime.c \
	$(LC)/memmap/memalign.c
all: wav_record_test$(EXE)
wav_record_test$(EXE): $(SOURCES) $(RA)/record/drivers/record_wav.c
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS) $(LIBS)
check: all
	$(RUNNER) ./wav_record_test$(EXE)
clean:
	rm -f wav_record_test wav_record_test.exe
.PHONY: all check clean
