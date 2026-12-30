CC = gcc
ROOT = ../../..
CPPFLAGS += -I$(ROOT) -I$(ROOT)/midi -I$(ROOT)/libretro-common/include
LDLIBS += $(shell pkg-config --libs alsa)
CFLAGS += -O2 -g1 -std=gnu89 -Wall -Wno-unused-value -Wno-unused-variable
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-sanitize-recover=all \
	-fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGET = alsa_driver_test

all: $(TARGET)
$(TARGET): $(TARGET).c $(ROOT)/midi/drivers/alsa_midi.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TARGET).c $(LDFLAGS) $(LDLIBS) -o $@
check: $(TARGET)
	./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe
.PHONY: all check clean
