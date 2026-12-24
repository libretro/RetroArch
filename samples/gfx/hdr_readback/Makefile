ROOT := ../../..
TARGET := hdr_readback_test
CFLAGS += -std=gnu89 -pedantic -O2 -Wall -Wextra -I$(ROOT)/libretro-common/include
SRCS := hdr_readback_test.c $(ROOT)/gfx/common/hdr_readback.c

all: $(TARGET)

$(TARGET): $(SRCS) $(ROOT)/gfx/common/hdr_readback.h
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS) -lm

check: all
	./$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all check clean
