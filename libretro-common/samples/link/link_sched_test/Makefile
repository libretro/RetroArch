# link/link_sched.c over link/link_bus.c, with fake consoles on libco
# cothreads. Built as C89, pedantic, as libretro-common is; libco.c with the
# flags of its own sample (libco/context), which it needs, and memmap.c,
# the cothreads' guarded stacks, as its other samples build it. HAVE_THREADS=1,
# the default, adds the tests of link calls from another thread, on
# rthreads.c, built with flags of its own as libco.c is.

CORE_DIR  := ../../..
EXE       ?= $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),.exe,)
TARGET    = link_sched_test$(EXE)
HAVE_THREADS ?= 1

include ../../sample_objdir.mk

SOURCES      := link_sched_test.c $(CORE_DIR)/link/link_sched.c $(CORE_DIR)/link/link_bus.c
LIBCO        := $(call sample_objs,$(CORE_DIR)/libco/libco.o)
MEMMAP       := $(call sample_objs,$(CORE_DIR)/memmap/memmap.o)
MEMMAP_CFLAGS := -std=gnu99 -Wall -g1 -O2 -I$(CORE_DIR)/include
CFLAGS       += -std=c89 -pedantic -Wall -Wextra -Werror -Wdeclaration-after-statement -g1 -O2 -I$(CORE_DIR)/include
LIBCO_CFLAGS := -std=c89 -Wall -Wextra -Werror -D_GNU_SOURCE -DHAVE_POSIX_MEMALIGN=1 -g1 -O2 -I$(CORE_DIR)/include
RTHREADS     := $(call sample_objs,$(CORE_DIR)/rthreads/rthreads.o)
RTHREADS_CFLAGS := -std=gnu99 -Wall -DHAVE_THREADS -g1 -O2 -I$(CORE_DIR)/include
OBJS         := $(call sample_objs,$(SOURCES:.c=.o)) $(LIBCO) $(MEMMAP)
ifeq ($(HAVE_THREADS),1)
   CFLAGS  += -DHAVE_THREADS
   OBJS    += $(RTHREADS)
   ifeq ($(findstring mingw,$(shell $(CC) -dumpmachine)),)
      LDFLAGS += -lpthread
   endif
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -DLINK_SCHED_TEST_STACK=8388608 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

all: $(TARGET)
%.o: %.c
	$(CC) -c -o $@ $< $(CFLAGS)
$(LIBCO): $(CORE_DIR)/libco/libco.c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(LIBCO_CFLAGS)
$(MEMMAP): $(CORE_DIR)/memmap/memmap.c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(MEMMAP_CFLAGS)
$(RTHREADS): $(CORE_DIR)/rthreads/rthreads.c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(RTHREADS_CFLAGS)
$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) -c -o $@ $< $(CFLAGS)
$(TARGET): $(OBJS)
	$(CC) -o $@ $^ $(LDFLAGS)
check: $(TARGET)
	$(RUNNER) ./$(TARGET)
clean:
	rm -f $(TARGET) $(OBJS)
	obj='$(SAMPLE_OBJDIR)'; rm -rf "$${obj:?}"
.PHONY: all check clean
