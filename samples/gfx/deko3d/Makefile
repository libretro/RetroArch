TARGET    := deko3d_test
TARGET_S2 := deko3d_s2_test

ROOT   := ../../..
LRC    := $(ROOT)/libretro-common

# The test includes gfx/drivers/deko3d.c as it ships, against the
# deko3d and libnx stand-in headers; the device is a model in the test.
# Built twice: for the Switch, and for the Switch 2's drako3d.
SOURCES := deko3d_test.c

CFLAGS  += -Wall -std=gnu99 -g1 -O1 \
           -I$(ROOT)/tools/platform_stubs/deko3d \
           -I$(ROOT)/tools/platform_stubs/libnx -I$(ROOT) \
           -I$(LRC)/include -I$(ROOT)/deps \
           -DHAVE_LIBNX -DSWITCH -D__SWITCH__ -DHAVE_DEKO3D \
           -DRARCH_INTERNAL -DHAVE_MENU -DHAVE_THREADS -DHAVE_SHADERPIPELINE
LDFLAGS += -lm

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET) $(TARGET_S2)

$(TARGET): $(SOURCES)
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS)

$(TARGET_S2): $(SOURCES)
	$(CC) $(CFLAGS) -D__SWITCH2__ -DHAVE_DRAKO3D_STATIC -o $@ $(SOURCES) \
		$(LDFLAGS) -Wl,--wrap=atexit

check: all
	./$(TARGET)
	./$(TARGET_S2)

clean:
	rm -f $(TARGET) $(TARGET).exe $(TARGET_S2) $(TARGET_S2).exe

.PHONY: all check clean
