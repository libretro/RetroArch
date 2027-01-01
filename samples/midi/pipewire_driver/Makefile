CC = gcc
ROOT = ../../..
LIBRETRO_COMM_DIR = $(ROOT)/libretro-common
CPPFLAGS += -I$(ROOT) -I$(ROOT)/deps -I$(LIBRETRO_COMM_DIR)/include \
	-DHAVE_THREADS -DHAVE_PIPEWIRE -D_GNU_SOURCE \
	$(shell pkg-config --cflags libpipewire-0.3)
LDLIBS += -lpthread
CFLAGS += -O2 -g1 -std=gnu99 -Wall
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-sanitize-recover=all \
	-fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGET = pipewire_driver_test
SOURCES = $(TARGET).c $(LIBRETRO_COMM_DIR)/queues/retro_spsc.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c

all: $(TARGET)
# The driver is #included, and libpipewire's calls are stand-ins: only
# its headers are needed.
$(TARGET): $(SOURCES) $(ROOT)/midi/drivers/pipewire_midi.c $(ROOT)/configuration.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o $@
check: $(TARGET)
	./$(TARGET)
clean:
	rm -f $(TARGET)
.PHONY: all check clean
