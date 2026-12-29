# ASIO, WaveOut and WDM-KS on a device that goes away and comes back:
# the drivers' own text on fake Windows calls and a clock of the test's.

include ../../sample_objdir.mk

ROOT   := ../../..
COMMON := $(ROOT)/libretro-common
TARGET := win_device_loss_test

SOURCES_C := win_device_loss_test.c \
	$(COMMON)/rthreads/rthreads.c \
	$(COMMON)/rthreads/retro_eventcount.c \
	$(COMMON)/queues/retro_spsc.c \
	$(COMMON)/features/features_cpu.c \
	$(COMMON)/time/rtime.c \
	$(COMMON)/compat/compat_strl.c \
	$(COMMON)/string/stdstring.c \
	$(COMMON)/encodings/encoding_utf.c

OBJS   := $(call sample_objs,$(SOURCES_C:.c=.o))
CFLAGS += -std=gnu99 -Wall -Wno-unused-function -D_GNU_SOURCE \
          -DRARCH_INTERNAL -DHAVE_THREADS -DHAVE_ASIO \
          -I. -Ifake -I$(ROOT) -I$(COMMON)/include -I$(ROOT)/deps
LDFLAGS += -lpthread -lm

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

# A long is 32 bits where these drivers run
asio_driver.inc: $(ROOT)/audio/drivers/asio.c Makefile
	sed -e 's|#include "\.\./\([a-z]\)|#include "audio/\1|' \
	    -e 's|#include "\.\./\.\./|#include "|' \
	    -e 's|#include "asio_|#include "audio/drivers/asio_|' \
	    -e 's/\bunsigned long\b/uint32_t/g' \
	    -e 's/\([^A-Za-z_0-9%]\|^\)long\([ ,)*]\)/\1int32_t\2/g' \
	    -e 's/%ld/%d/g' $< > $@

wdmks_driver.inc: $(ROOT)/audio/drivers/wdmks.c Makefile
	@for f in wdmks_error_gone wdmks_position_bytes wdmks_rt_event_wait; do \
	   sed -n "/^static [a-z]* $$f(/,/^}/p" $<; done > $@

win_device_loss_test.o: asio_driver.inc wdmks_driver.inc $(ROOT)/audio/drivers/waveout.c

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS) $(TARGET) asio_driver.inc wdmks_driver.inc

.PHONY: all check clean
