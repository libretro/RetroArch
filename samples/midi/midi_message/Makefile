CC = gcc
ROOT = ../../..
CPPFLAGS += -I$(ROOT) -I$(ROOT)/libretro-common/include
CFLAGS += -O2 -g1 -std=gnu89 -Wall -Wextra
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-sanitize-recover=all \
	-fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGET = midi_message_test

all: $(TARGET)
$(TARGET): $(TARGET).c $(ROOT)/midi/midi_message.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(TARGET).c $(LDFLAGS) -o $@
check: $(TARGET)
	./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe
.PHONY: all check clean
