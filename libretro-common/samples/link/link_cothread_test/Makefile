# link_cothread_create's guarded stacks: a stack deeper than libco's old
# default runs, and a write below the stack, or a recursion past its end,
# faults in a child process rather than writing over the heap. Built as
# gnu99 for fork and waitpid; libco.c with its own sample's flags and
# memmap.c with the flags its other samples build it with.

CORE_DIR  := ../../..
EXE       ?= $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),.exe,)
TARGET    = link_cothread_test$(EXE)

SOURCES   := link_cothread_test.c $(CORE_DIR)/link/link_sched.c \
             $(CORE_DIR)/link/link_bus.c
CFLAGS    += -std=gnu99 -Wall -Wextra -Werror -g1 -O1 -I$(CORE_DIR)/include
LIBCO_CFLAGS := -std=c89 -Wall -Wextra -Werror -D_GNU_SOURCE -DHAVE_POSIX_MEMALIGN=1 -g1 -O2 -I$(CORE_DIR)/include
LIBCO     := libco.o
MEMMAP_CFLAGS := -std=gnu99 -Wall -g1 -O2 -I$(CORE_DIR)/include
MEMMAP    := memmap.o

ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)
$(LIBCO): $(CORE_DIR)/libco/libco.c
	$(CC) -c -o $@ $< $(LIBCO_CFLAGS)
$(MEMMAP): $(CORE_DIR)/memmap/memmap.c
	$(CC) -c -o $@ $< $(MEMMAP_CFLAGS)
$(TARGET): $(SOURCES) $(LIBCO) $(MEMMAP)
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LIBCO) $(MEMMAP) $(LDFLAGS)
check: $(TARGET)
	$(RUNNER) ./$(TARGET)
clean:
	rm -f $(TARGET) $(LIBCO) $(MEMMAP)
.PHONY: all check clean
