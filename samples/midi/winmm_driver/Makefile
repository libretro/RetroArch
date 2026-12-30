CC = gcc
ROOT = ../../..
CPPFLAGS += -Ifake -I$(ROOT)/midi -I$(ROOT) -I$(ROOT)/libretro-common/include
LDLIBS += -lpthread
CFLAGS += -DHAVE_THREADS -O2 -g1 -std=gnu89 -Wall
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-sanitize-recover=all \
	-fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGET = winmm_driver_test

all: $(TARGET)
$(TARGET): $(TARGET).c $(wildcard $(ROOT)/midi/drivers/*.[ch]) $(wildcard fake/*.h)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TARGET).c $(ROOT)/libretro-common/rthreads/rthreads.c $(LDFLAGS) $(LDLIBS) -o $@
check: $(TARGET)
	./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe
.PHONY: all check clean
