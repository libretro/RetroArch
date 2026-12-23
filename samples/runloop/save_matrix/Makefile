CC ?= cc
ROOT := ../../..
COMMON := $(ROOT)/libretro-common
HAVE_THREADS ?= 1
EXE ?=
PYTHON ?= python3
include ../save_items/save_io_sources.mk

CORE := save_matrix_libretro.so
CORE_CFLAGS := -fPIC
CORE_LDFLAGS := -Wl,--no-undefined
ifeq ($(DLL),1)
CORE := save_matrix_libretro.dll
CORE_CFLAGS :=
CORE_LDFLAGS := -static-libgcc
endif

CORE_OBJDIR := obj/$(CORE)-threads$(HAVE_THREADS)
CORE_OBJECTS := $(CORE_OBJDIR)/save_matrix_core.o
CPPFLAGS += -I$(COMMON)/include
CFLAGS += -std=gnu89 -Wall -O1 -g
ifeq ($(HAVE_THREADS),1)
CPPFLAGS += -DHAVE_THREADS
CORE_OBJECTS += $(CORE_OBJDIR)/rthreads.o $(CORE_OBJDIR)/retro_eventcount.o
ifneq ($(DLL),1)
CORE_CFLAGS += -pthread
CORE_LDFLAGS += -pthread
endif
endif

MATRIX := save_matrix_test$(EXE)
MATRIX_NT := save_matrix_test_nothreads$(EXE)
MATRIX_SOURCES := save_matrix_test.c $(SAVE_IO_SOURCES)
MATRIX_DEPS := save_matrix_disk.h save_matrix_core.c \
               ../save_items/save_io_stubs.h ../save_items/save_io_sources.mk \
               $(ROOT)/save.c $(ROOT)/save_items.c $(ROOT)/save_items.h \
               $(ROOT)/autosave.h
MATRIX_CPPFLAGS = $(filter-out -DHAVE_THREADS,$(CPPFLAGS)) -I$(ROOT)
ifneq ($(SANITIZER),)
MATRIX_SANITIZER := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
endif

all: core $(MATRIX) $(MATRIX_NT)

core: $(CORE)

# Both thread configurations publish the same platform library name.
$(CORE): FORCE $(CORE_OBJECTS)
	$(CC) -shared $(LDFLAGS) $(CORE_LDFLAGS) $(CORE_OBJECTS) $(LDLIBS) -o $@

$(CORE_OBJDIR)/save_matrix_core.o: save_matrix_core.c | $(CORE_OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CORE_CFLAGS) -MMD -MP -c $< -o $@

$(CORE_OBJDIR)/%.o: $(COMMON)/rthreads/%.c | $(CORE_OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CORE_CFLAGS) -fvisibility=hidden -MMD -MP -c $< -o $@

$(CORE_OBJDIR):
	mkdir -p $@

$(MATRIX): $(MATRIX_SOURCES) $(MATRIX_DEPS) $(IO_THREAD_SOURCES)
	$(CC) $(MATRIX_CPPFLAGS) $(CFLAGS) $(IO_CFLAGS) $(MATRIX_SANITIZER) \
	      -DHAVE_THREADS $(MATRIX_SOURCES) $(IO_THREAD_SOURCES) \
	      $(LDFLAGS) $(IO_LDFLAGS) -lpthread -o $@

$(MATRIX_NT): $(MATRIX_SOURCES) $(MATRIX_DEPS)
	$(CC) $(MATRIX_CPPFLAGS) $(CFLAGS) $(IO_CFLAGS) $(MATRIX_SANITIZER) \
	      $(MATRIX_SOURCES) $(LDFLAGS) $(IO_LDFLAGS) -o $@

check-scenarios:
	$(PYTHON) -B gen.py --check

check: check-scenarios $(MATRIX) $(MATRIX_NT)
	./$(MATRIX)
	./$(MATRIX_NT)

check-soak: check-scenarios $(MATRIX) $(MATRIX_NT)
	./$(MATRIX) --area S --soak
	./$(MATRIX_NT) --area S --soak

clean:
	rm -rf obj save_matrix_libretro.so save_matrix_libretro.dll
	rm -f save_matrix_test save_matrix_test.exe \
	      save_matrix_test_nothreads save_matrix_test_nothreads.exe

FORCE:

-include $(CORE_OBJECTS:.o=.d)

.PHONY: all core check check-scenarios check-soak clean FORCE
