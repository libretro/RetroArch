ROOT := ../../..
TARGET := session_hw_core.so
CFLAGS += -O1 -g -std=gnu89 -Wall -fPIC -DHAVE_VULKAN \
          -I$(ROOT)/libretro-common/include -I$(ROOT)/gfx/include

# With Metal as well, which is Objective-C
ifneq ($(findstring Darwin,$(shell uname -s)),)
   CFLAGS  := $(filter-out -std=gnu89,$(CFLAGS)) -x objective-c -DHAVE_METAL
   LDFLAGS += -x none -framework Foundation -framework Metal
endif

all: $(TARGET)

$(TARGET): session_hw_core.c
	$(CC) $(CFLAGS) -shared $< -o $@ $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
