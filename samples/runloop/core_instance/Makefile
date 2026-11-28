include ../../sample_objdir.mk

compiler     := gcc
TARGET       := core_instance_test
TARGET_NOTLS := core_instance_test_notls

CORE_DIR = ../../..
LIBRETRO_COMM_DIR = $(CORE_DIR)/libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR) -I$(CORE_DIR)/deps

CC      := $(compiler)
flags   += -std=gnu89

SOURCES_C := \
	core_instance_test.c \
	$(CORE_DIR)/core_instance.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c

DEFINES := -DRARCH_INTERNAL -DHAVE_THREADS -DHAVE_RUNAHEAD -DHAVE_DYNAMIC -DDEBUG
CFLAGS += -Wall -Werror=declaration-after-statement \
	-Werror=implicit-function-declaration $(INCDIRS) $(DEFINES)
LDFLAGS += -lm -lpthread

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

# One object tree a variant: the same sources, built with and without
# thread storage.
variant_objs = $(addprefix $(SAMPLE_OBJDIR)/$(1)/,$(subst ../,__/,$(SOURCES_C:.c=.o)))
OBJS       := $(call variant_objs,tls)
OBJS_NOTLS := $(call variant_objs,notls)

all: $(TARGET) $(TARGET_NOTLS)

$(SAMPLE_OBJDIR)/tls/%.o: $$(subst __/,../,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DHAVE_THREAD_STORAGE $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/notls/%.o: $$(subst __/,../,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

$(TARGET_NOTLS): $(OBJS_NOTLS)
	$(CC) -o$@ $(OBJS_NOTLS) $(LDFLAGS)

check: all
	./$(TARGET)
	./$(TARGET_NOTLS)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(TARGET_NOTLS) $(TARGET_NOTLS).exe

.PHONY: clean all check
