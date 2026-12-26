# gl_query_extension() whole-name matching; see gl_query_extension_test.c.
#   make check   build and run (SANITIZER=address,undefined instruments it)

include ../../sample_objdir.mk

REPO_ROOT := ../../..
LRC       := $(REPO_ROOT)/libretro-common

TARGET  := gl_query_extension_test
SOURCES := gl_query_extension_test.c $(LRC)/gfx/gl_capabilities.c
OBJS    := $(call sample_objs,$(SOURCES:.c=.o))

CFLAGS += -Wall -std=gnu99 -g1 -O0 -DHAVE_OPENGL -I$(LRC)/include

ifneq ($(findstring mingw,$(sample_machine)),)
   # The test's own GL functions, not opengl32's
   CFLAGS  += -D_GDI32_
endif

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)

%.o: $$(call sample_src,$$*).c
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

check: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(TARGET) $(OBJS) $(SAMPLE_OBJDIR)

.PHONY: all check clean
