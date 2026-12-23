ROOT := ../../..
TARGET := session_hw_core.so
CFLAGS += -O1 -g -std=gnu89 -Wall -fPIC -DHAVE_VULKAN \
          -I$(ROOT)/libretro-common/include -I$(ROOT)/gfx/include

all: $(TARGET)

$(TARGET): session_hw_core.c
	$(CC) $(CFLAGS) -shared $< -o $@ $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
