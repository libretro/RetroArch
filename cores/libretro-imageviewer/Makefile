CC      ?= gcc
CFLAGS  ?= -g
LDFLAGS ?=

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

SOURCES := \
	image_core.c \
	../../libretro-common/formats/jpeg/rjpeg.c \
	../../libretro-common/formats/image/image_cms.c \
	../../libretro-common/formats/jbig2/rjbig2.c \
	../../libretro-common/formats/jpeg2000/rjp2.c \
	../../libretro-common/utils/md5.c \
	../../libretro-common/formats/pdf/rpdf.c \
	../../libretro-common/gfx/font/rtt.c \
	../../libretro-common/encodings/encoding_deflate.c \
	../../libretro-common/encodings/encoding_crc32.c \
	../../libretro-common/features/features_cpu.c \
	../../libretro-common/compat/compat_strcasestr.c \
	../../libretro-common/compat/compat_strl.c \
	../../libretro-common/compat/fopen_utf8.c \
	../../libretro-common/encodings/encoding_utf.c \
	../../libretro-common/file/file_path.c \
	../../libretro-common/file/file_path_io.c \
	../../libretro-common/file/retro_dirent.c \
	../../libretro-common/lists/dir_list.c \
	../../libretro-common/lists/string_list.c \
	../../libretro-common/streams/file_stream.c \
	../../libretro-common/string/rstrtod.c \
	../../libretro-common/time/rtime.c \
	../../libretro-common/vfs/vfs_implementation.c

INCLUDES := \
	-I../../libretro-common/include/ \
	-I../../deps/stb/

HAVE_RPDF ?= 1
DEFINES := -DHAVE_STB_IMAGE -DHAVE_RPDF=$(HAVE_RPDF)
ifeq ($(HAVE_RPDF), 0)
   SOURCES := $(filter-out %/rjbig2.c %/rjp2.c %/rpdf.c,$(SOURCES))
endif

TARGET := image_core.so

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) $(SOURCES) \
		-shared -fPIC -Wl,--no-undefined -lm \
		$(LDFLAGS) -o $(TARGET)

check-pdf: $(TARGET)
	@set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; \
		$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) pdf_state_test.c $(SOURCES) $(LDFLAGS) -lm \
			-Wl,-rpath,"$(CURDIR)" -o "$$dir/pdf_state_test"; \
		$(CC) $(CFLAGS) $(INCLUDES) ../../libretro-common/test/formats/test_pdf_scan.c \
			../../libretro-common/formats/jbig2/rjbig2.c ../../libretro-common/formats/jpeg2000/rjp2.c \
			$(LDFLAGS) -lm -o "$$dir/pdf_scan_test"; \
		"$$dir/pdf_scan_test"; \
		PATH="$(CURDIR):$$PATH" "$$dir/pdf_state_test" "$$dir/state.pdf"

check-stb: $(TARGET)
	@set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; \
		$(CC) $(CFLAGS) $(INCLUDES) stb_symbol_test.c $(LDFLAGS) \
			-rdynamic -ldl -o "$$dir/stb_symbol_test"; \
		"$$dir/stb_symbol_test" "$(CURDIR)/$(TARGET)" "$$dir/image.png"

clean:
	rm -f $(TARGET)

.PHONY: all clean check-pdf check-stb
