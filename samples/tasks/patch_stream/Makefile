include ../../sample_objdir.mk

TARGET := patch_stream_test

SOURCES := patch_stream_test.c ../../../tasks/patch_stream.c \
	../../../libretro-common/encodings/encoding_vcdiff.c \
	../../../libretro-common/encodings/encoding_crc32.c \
	../../../libretro-common/features/features_cpu.c \
	../../../libretro-common/time/rtime.c \
	../../../libretro-common/compat/compat_strl.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

CFLAGS += -Wall -Wno-unused-function -std=gnu99 -g1 -O1 -DHAVE_PATCH -DHAVE_XDELTA \
	-I../../.. -I../../../libretro-common/include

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

patch_stream_test.o: task_patch_unit.h ../../../tasks/task_patch.c

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS)

.PHONY: clean
