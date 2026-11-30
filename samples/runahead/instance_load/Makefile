# core_load_file_instance on glibc, against two builds of a stand-in core
ROOT     := ../../..
CC       ?= gcc
TARGET   := instance_load_test
CFLAGS   += -O2 -g1 -std=gnu89 -Wall -Werror=declaration-after-statement \
            -Werror=implicit-function-declaration \
            -I$(ROOT) -I$(ROOT)/deps -I$(ROOT)/libretro-common/include \
            -DHAVE_CORE_LOAD_CHECK -DHAVE_DYNAMIC
LIBS     := -ldl -lpthread

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
   LDFLAGS += -fsanitize=$(SANITIZER)
endif

all: $(TARGET) instance_core_a.so instance_core_b.so

$(TARGET): instance_load_test.c $(ROOT)/core_load_file.c $(ROOT)/core_load_file.h
	$(CC) $(CFLAGS) -o $@ instance_load_test.c $(ROOT)/core_load_file.c \
		$(ROOT)/libretro-common/dynamic/dylib.c $(LDFLAGS) $(LIBS)

# the core is not sanitized: a core built without the runtime, as a real one is
instance_core_a.so: instance_core.c
	$(CC) -O2 -shared -fPIC -DINSTANCE_CORE_ID=1 -o $@ $< -lpthread

instance_core_b.so: instance_core.c
	$(CC) -O2 -shared -fPIC -DINSTANCE_CORE_ID=2 -o $@ $< -lpthread

# the replacement build is renamed over the first by the test
check: clean all
	./$(TARGET)

clean:
	rm -f $(TARGET) instance_core_a.so instance_core_b.so

.PHONY: all check clean
