# Fit Window to Display's sizing, taken out of gfx/video_driver.c.

CORE_DIR          := ../../..
LIBRETRO_COMM_DIR := $(CORE_DIR)/libretro-common

TARGET    := window_fit_test
SOURCES_C := window_fit_test.c
OBJS      := $(SOURCES_C:.c=.o)

CFLAGS += -Wall -Wno-unused-function -std=c89 -pedantic -Wno-long-long \
          -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

window_fit_driver.h: $(CORE_DIR)/gfx/video_driver.c extract_window_fit.awk
	awk -f extract_window_fit.awk $(CORE_DIR)/gfx/video_driver.c > $@.tmp && mv $@.tmp $@

window_fit_test.o: window_fit_driver.h

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) $(TARGET).exe window_fit_driver.h window_fit_driver.h.tmp

.PHONY: all check clean
