# Locked-pointer motion on a scaled Wayland output, taken out of
# input/common/wayland_common.c.

CORE_DIR := ../../..

TARGET    := wayland_locked_motion_test
SOURCES_C := wayland_locked_motion_test.c
OBJS      := $(SOURCES_C:.c=.o)

CFLAGS += -Wall -Wno-unused-function -std=c89 -pedantic -Wno-long-long

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

locked_motion_driver.h: $(CORE_DIR)/input/common/wayland_common.c extract_locked_motion.awk
	awk -f extract_locked_motion.awk $(CORE_DIR)/input/common/wayland_common.c > $@.tmp && mv $@.tmp $@

wayland_locked_motion_test.o: locked_motion_driver.h

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) $(TARGET).exe locked_motion_driver.h locked_motion_driver.h.tmp

.PHONY: all check clean
