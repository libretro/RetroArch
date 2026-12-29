CC = gcc
ROOT = ../../..
FILTERS = $(ROOT)/libretro-common/audio/dsp_filters
CPPFLAGS += -I$(ROOT)/libretro-common/include -I$(FILTERS) -DHAVE_FILTERS_BUILTIN
CFLAGS += -O2 -g1 -std=gnu89 -Wall -Wextra
LDLIBS += -lm
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-sanitize-recover=all \
	-fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
TARGET = dsp_filter_blocks_test
SOURCES = dsp_filter_blocks_test.c

all: $(TARGET)
$(TARGET): $(SOURCES) $(FILTERS)/eq.c $(FILTERS)/fft/fft.c $(FILTERS)/wsolapitchtempo.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) $(LDFLAGS) $(LDLIBS) -o $@
check: $(TARGET)
	./$(TARGET)
clean:
	rm -f $(TARGET) $(TARGET).exe
.PHONY: all check clean
