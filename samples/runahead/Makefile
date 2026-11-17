include ../sample_objdir.mk

compiler     := gcc
TARGET       := runahead_copy_test

CORE_DIR = ../..
LIBRETRO_COMM_DIR = $(CORE_DIR)/libretro-common
INCDIRS := -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR) -I$(CORE_DIR)/deps

CC      := $(compiler)
flags   += -std=gnu99

# The core-copy fragment of runahead.c is bounded by its BEGIN/END
# markers and depends only on libretro-common plus libc; it is
# extracted verbatim at build time so the harness runs the shipping
# code. The task queue is the real one, built without threads so a
# pushed task runs inside task_queue_check() on this thread. The
# shared per-frame I/O window the copy charges its steps against is
# the real one as well - task_nbio_slice.c is a TU of its own so a
# harness can link the window rather than reimplement it.
SOURCES_C := \
	runahead_copy_test.c \
	$(CORE_DIR)/tasks/task_nbio_slice.c \
	$(CORE_DIR)/core_instance.c \
	$(LIBRETRO_COMM_DIR)/queues/task_queue.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strldup.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

# A helper the fragment calls that the harness has not kept up with
# must fail here, at the call, rather than as an undefined symbol
# with no name attached to it at link time.
CFLAGS += -Wall -Werror=implicit-function-declaration $(INCDIRS) -DRARCH_INTERNAL -D_GNU_SOURCE
# The copy harnesses build as run-ahead with a core library does: a
# result per slot, the session consoles' among them
COPY_DEFINES := -DHAVE_RUNAHEAD -DHAVE_DYNAMIC
LDFLAGS += -lm -lpthread

ifneq ($(SAN),)
   SANITIZER := $(SAN)
endif
ifneq ($(SANITIZER),)
   CFLAGS  := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer -g1 $(CFLAGS)
   LDFLAGS := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

OBJS := $(call sample_objs,$(SOURCES_C:.c=.o))

# The same harness built with the load check on
CHECK_TARGET := runahead_copy_check_test
CHECK_OBJS   := runahead_copy_check_test.o $(filter-out runahead_copy_test.o,$(OBJS))
# And with Android 6+'s second instance from the core's own file
INSTANCE_TARGET := runahead_copy_instance_test
INSTANCE_OBJS   := runahead_copy_instance_test.o $(filter-out runahead_copy_test.o,$(OBJS))
# Two cores the GNU-unique check reads, one with such a symbol; never
# loaded
ELF_CORES := unique_core.so plain_core.so

all: $(TARGET) $(CHECK_TARGET) $(INSTANCE_TARGET) runahead_tmpdir_test runahead_tmpdir_switch2_test runahead_secondary_env_test $(ELF_CORES)

# GNU ld and lld both keep the binding
unique_core.so: elf_core.c
	$(CC) -shared -fPIC -DHARNESS_UNIQUE -o $@ $<
plain_core.so: elf_core.c
	$(CC) -shared -fPIC -o $@ $<

runahead_copy_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN runahead core-copy fragment =====/,/===== END runahead core-copy fragment =====/p' $< > $@

preempt_mask_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN preempt analog-mask bit =====/,/===== END preempt analog-mask bit =====/p' $< > $@

dense_cache_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN runahead dense input cache =====/,/===== END runahead dense input cache =====/p' $< > $@

input_list_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN runahead input list =====/,/===== END runahead input list =====/p' $< > $@

# runahead_tmp_dir_private(), against real directories
runahead_tmpdir_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN runahead tmp dir check =====/,/===== END runahead tmp dir check =====/p' $< > $@
runahead_tmpdir_test: runahead_tmpdir_test.c runahead_tmpdir_fragment.c
	$(CC) $(CFLAGS) $(flags) -o $@ runahead_tmpdir_test.c $(LDFLAGS)
runahead_tmpdir_switch2_test: runahead_tmpdir_test.c runahead_tmpdir_fragment.c
	$(CC) $(CFLAGS) $(flags) -D__SWITCH2__ -o $@ runahead_tmpdir_test.c $(LDFLAGS)

# The second instance's environment hook, against the real save_items.c
runahead_secondary_env_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN runahead secondary environment hook =====/,/===== END runahead secondary environment hook =====/p' $< > $@
SAVE_ITEMS_SOURCES := \
	$(CORE_DIR)/save_items.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/lists/string_list.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c
runahead_secondary_env_test: runahead_secondary_env_test.c runahead_secondary_env_fragment.c $(SAVE_ITEMS_SOURCES) $(CORE_DIR)/save_items.h
	$(CC) $(INCDIRS) $(CFLAGS) $(flags) -o $@ runahead_secondary_env_test.c $(SAVE_ITEMS_SOURCES) $(LDFLAGS)

preempt_slab_fragment.c: $(CORE_DIR)/runahead.c
	sed -n '/===== BEGIN preempt slab =====/,/===== END preempt slab =====/p' $< > $@

runahead_copy_test.o: runahead_copy_fragment.c preempt_mask_fragment.c dense_cache_fragment.c preempt_slab_fragment.c input_list_fragment.c
runahead_copy_check_test.o: runahead_copy_test.c runahead_copy_fragment.c preempt_mask_fragment.c dense_cache_fragment.c preempt_slab_fragment.c input_list_fragment.c
runahead_copy_instance_test.o: runahead_copy_test.c runahead_copy_fragment.c preempt_mask_fragment.c dense_cache_fragment.c preempt_slab_fragment.c input_list_fragment.c

%.o: %.c
	$(CC) $(INCDIRS) $(CFLAGS) $(COPY_DEFINES) $(flags) -c -o$@ $<

$(SAMPLE_OBJDIR)/%.o: $$(call sample_src,$$*).c
	@mkdir -p $(@D)
	$(CC) $(INCDIRS) $(CFLAGS) $(COPY_DEFINES) $(flags) -c -o$@ $<

$(TARGET): $(OBJS)
	$(CC) -o$@ $(OBJS) $(LDFLAGS)

$(CHECK_TARGET): $(CHECK_OBJS)
	$(CC) -o$@ $(CHECK_OBJS) $(LDFLAGS)

$(INSTANCE_TARGET): $(INSTANCE_OBJS)
	$(CC) -o$@ $(INSTANCE_OBJS) $(LDFLAGS)

check: $(TARGET) $(CHECK_TARGET) $(INSTANCE_TARGET) runahead_tmpdir_test runahead_tmpdir_switch2_test runahead_secondary_env_test $(ELF_CORES)
	./$(TARGET)
	./$(CHECK_TARGET)
	./$(INSTANCE_TARGET)
	./runahead_tmpdir_test
	./runahead_tmpdir_switch2_test
	./runahead_secondary_env_test

clean:
	rm -rf $(SAMPLE_OBJDIR)
	rm -f $(OBJS) runahead_copy_check_test.o runahead_copy_instance_test.o runahead_copy_fragment.c preempt_mask_fragment.c dense_cache_fragment.c preempt_slab_fragment.c input_list_fragment.c runahead_tmpdir_fragment.c runahead_secondary_env_fragment.c
	rm -f $(TARGET) $(CHECK_TARGET) $(INSTANCE_TARGET) runahead_tmpdir_test runahead_tmpdir_switch2_test runahead_secondary_env_test $(ELF_CORES)

.PHONY: clean all check
