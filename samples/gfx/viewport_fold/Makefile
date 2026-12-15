# Half-folded displays: the area a picture keeps to.

CORE_DIR          := ../../..
LIBRETRO_COMM_DIR := $(CORE_DIR)/libretro-common

TARGET    := viewport_fold_test
SOURCES_C := viewport_fold_test.c
OBJS      := $(SOURCES_C:.c=.o)

INCDIRS   := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)
CFLAGS   += -Wall $(INCDIRS)

ifneq ($(SANITIZER),)
CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1
LDFLAGS += -fsanitize=$(SANITIZER)
else
CFLAGS  += -g1 -O1
endif

all: $(TARGET)

fold_driver.h: $(CORE_DIR)/gfx/video_driver.c extract_fold.awk
	awk -f extract_fold.awk $(CORE_DIR)/gfx/video_driver.c > $@.tmp && mv $@.tmp $@

viewport_fold_test.o: fold_driver.h

$(TARGET): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -std=c89 -pedantic -Werror=declaration-after-statement -Wno-long-long -c -o $@ $<

check: all
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) fold_driver.h fold_driver.h.tmp

.PHONY: all check clean
