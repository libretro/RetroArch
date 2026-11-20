# rthreads/retro_seqlatch.h: a record one thread publishes while others
# read it, neither ever waiting on the other.

include ../../sample_objdir.mk

TARGET    := retro_seqlatch_test
CORE_DIR  := ../../..

# The eventcount is what a stopped-writer case waits on for its reader.
SOURCES := \
	retro_seqlatch_test.c \
	$(CORE_DIR)/rthreads/retro_eventcount.c \
	$(CORE_DIR)/rthreads/rthreads.c \
	$(CORE_DIR)/compat/compat_strl.c \
	$(CORE_DIR)/features/features_cpu.c \
	$(CORE_DIR)/time/rtime.c
CFLAGS  += -Wall -std=gnu99 -g1 -O1 -DHAVE_THREADS -I$(CORE_DIR)/include
LDFLAGS += -lpthread $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),,-lrt)
OBJS    := $(call sample_objs,$(SOURCES:.c=.o))
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)
%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)
$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)
$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)
check: $(TARGET)
	./$(TARGET)
clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(OBJS)
.PHONY: all check clean
