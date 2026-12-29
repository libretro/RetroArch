ROOT := ../../..
PYTHON ?= python3
THREADS ?= 1
TARGET := mmdevice_notification_test
CFLAGS += -std=gnu89 -O1 -g1 -Wall -Wextra -Wno-unused-parameter -I$(ROOT)/libretro-common/include
ifeq ($(THREADS),1)
CFLAGS += -DHAVE_THREADS
SOURCES_THREADS := $(ROOT)/libretro-common/rthreads/rthreads.c \
	$(ROOT)/libretro-common/time/rtime.c
LDFLAGS += -lpthread
endif
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
all: $(TARGET)
driver_start.inc: extract.py $(ROOT)/audio/common/mmdevice_common.c
	$(PYTHON) extract.py
$(TARGET): mmdevice_notification_test.c driver_start.inc
	$(CC) $(CFLAGS) -o $@ $< $(SOURCES_THREADS) $(LDFLAGS)
check: all
	./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe driver_start.inc
.PHONY: all check clean
