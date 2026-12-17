include ../../sample_objdir.mk

TARGET := ryaml_writer_test
TARGET_TEST := ryaml_writer_limits_test

LIBRETRO_COMM_DIR := ../../..

SOURCES := \
	ryaml_writer_test.c \
	$(LIBRETRO_COMM_DIR)/formats/yaml/ryaml.c \
	$(LIBRETRO_COMM_DIR)/formats/yaml/ryaml_writer.c

OBJS := $(call sample_objs,$(SOURCES:.c=.o))

CFLAGS += -Wall -pedantic -std=gnu99 -g1 -I$(LIBRETRO_COMM_DIR)/include

# The samples workflow passes SANITIZER=address,undefined to every
# sample dir.  Without this block the variable was accepted and
# ignored, so these targets built unsanitized while the workflow
# reported them as checked.
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif


all: $(TARGET) $(TARGET_TEST)

%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)

$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)

$(TARGET_TEST): ryaml_writer_limits_test.c $(LIBRETRO_COMM_DIR)/formats/yaml/ryaml_writer.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

check: all
	./$(TARGET)
	./$(TARGET_TEST)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET_TEST) $(OBJS)

.PHONY: all check clean
