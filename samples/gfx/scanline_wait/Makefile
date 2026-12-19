# Scanline Sync: the wait for the beam after a frame, and what ends it.

CORE_DIR          := ../../..
LIBRETRO_COMM_DIR := $(CORE_DIR)/libretro-common

EXE       :=
TARGET    := scanline_wait_test$(EXE)
SOURCES_C := scanline_wait_test.c
OBJS      := $(SOURCES_C:.c=.o)

INCDIRS   := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)
CFLAGS   += -Wall $(INCDIRS)

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

# The wait and its state's indices, taken from the driver.
scanline_wait_driver.h: $(CORE_DIR)/gfx/video_driver.h $(CORE_DIR)/gfx/video_driver.c $(CORE_DIR)/runloop.c extract_scanline.awk
	awk -f extract_scanline.awk $(CORE_DIR)/gfx/video_driver.h $(CORE_DIR)/gfx/video_driver.c $(CORE_DIR)/runloop.c > $@.tmp && mv $@.tmp $@

scanline_wait_test.o: scanline_wait_driver.h

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -std=gnu89 -pedantic -D_GNU_SOURCE -Wdeclaration-after-statement -Wno-long-long -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) scanline_wait_driver.h scanline_wait_driver.h.tmp

.PHONY: all check clean
