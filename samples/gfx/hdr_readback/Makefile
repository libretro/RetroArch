ROOT := ../../..
TARGET := hdr_readback_test
CFLAGS += -std=gnu89 -pedantic -O2 -Wall -Wextra -I$(ROOT)/libretro-common/include
SRCS := hdr_readback_test.c $(ROOT)/gfx/common/hdr_readback.c

all: $(TARGET)

$(TARGET): $(SRCS) $(ROOT)/gfx/common/hdr_readback.h
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS) -lm

check: all
	./$(TARGET)

check-gl: gl_hdr_readback_test.c $(ROOT)/gfx/common/gl_hdr_readback.h
	$(CC) $(CFLAGS) -std=c99 -o gl_hdr_readback_test gl_hdr_readback_test.c \
		$(ROOT)/gfx/common/hdr_readback.c $(LDFLAGS) -lEGL -lGL -lm
	./gl_hdr_readback_test

clean:
	rm -f $(TARGET) gl_hdr_readback_test

.PHONY: all check check-gl clean
