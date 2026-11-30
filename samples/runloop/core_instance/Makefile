include ../../sample_objdir.mk

compiler     := gcc
TARGET          := core_instance_test
TARGET_NOSHADOW := core_instance_test_noshadow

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

# One object tree a variant: the same sources with run-ahead's shadow,
# threads and DEBUG (shadow), and with none of them (noshadow).
variant_objs = $(addprefix $(SAMPLE_OBJDIR)/$(1)/,$(subst ../,__/,$(SOURCES_C:.c=.o)))
OBJS          := $(call variant_objs,shadow)
OBJS_NOSHADOW := $(addprefix $(SAMPLE_OBJDIR)/noshadow/,$(subst ../,__/,$(patsubst %.c,%.o,$(filter-out %/rthreads.c,$(SOURCES_C)))))

NOSHADOW_CFLAGS := $(filter-out -DHAVE_THREADS -DHAVE_RUNAHEAD -DDEBUG,$(CFLAGS))

all: $(TARGET) $(TARGET_NOSHADOW)

$(SAMPLE_OBJDIR)/shadow/%.o: $$(subst __/,../,$$*).c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/noshadow/%.o: $$(subst __/,../,$$*).c
	@mkdir -p $(@D)
	$(CC) $(NOSHADOW_CFLAGS) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

$(TARGET_NOSHADOW): $(OBJS_NOSHADOW)
	$(CC) -o$@ $(OBJS_NOSHADOW) $(LDFLAGS)

check: all
	./$(TARGET)
	./$(TARGET_NOSHADOW)

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(TARGET) $(TARGET).exe $(TARGET_NOSHADOW) $(TARGET_NOSHADOW).exe

.PHONY: clean all check
