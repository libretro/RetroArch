include ../../sample_objdir.mk

TARGET := matrix_4x4_test

LIBRETRO_COMM_DIR := ../../..

SOURCES := matrix_4x4_test.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

# An undeclared function returns an int, which no math function does
CFLAGS += -Wall -Werror=implicit-function-declaration -pedantic -std=c89 -D_GNU_SOURCE -g1 -O2 -I$(LIBRETRO_COMM_DIR)/include

ifneq ($(findstring mingw,$(sample_machine)),)
   EXE := .exe
endif

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

LDLIBS += -lm

all: $(TARGET)$(EXE)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET)$(EXE): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(OBJS)

.PHONY: all clean
