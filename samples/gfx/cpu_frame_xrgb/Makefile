TARGET := cpu_frame_xrgb_test

RA     := ../../..
CFLAGS += -std=gnu89 -Wall -O2 -I$(RA)/libretro-common/include
SRCS   := cpu_frame_xrgb_test.c \
	$(RA)/libretro-common/gfx/scaler/pixconv.c

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

$(TARGET): $(SRCS) $(RA)/gfx/common/cpu_frame_xrgb.h
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

check: $(TARGET)
	$(RUNNER) ./$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all check clean
