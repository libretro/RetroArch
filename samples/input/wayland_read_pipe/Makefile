# The Wayland data-offer pipe reader, taken out of
# input/common/wayland_common.c. Wayland is POSIX-only, and so is this.

CORE_DIR          := ../../..
LIBRETRO_COMM_DIR := $(CORE_DIR)/libretro-common

TARGET    := wayland_read_pipe_test
SOURCES_C := wayland_read_pipe_test.c
OBJS      := $(SOURCES_C:.c=.o)

CFLAGS += -Wall -Wno-unused-function -std=gnu89 -Wdeclaration-after-statement \
          -I$(LIBRETRO_COMM_DIR)/include
LDFLAGS += -lpthread

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

read_pipe_driver.h: $(CORE_DIR)/input/common/wayland_common.c extract_read_pipe.awk
	awk -f extract_read_pipe.awk $(CORE_DIR)/input/common/wayland_common.c > $@.tmp && mv $@.tmp $@

wayland_read_pipe_test.o: read_pipe_driver.h

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) read_pipe_driver.h read_pipe_driver.h.tmp

.PHONY: all check clean
