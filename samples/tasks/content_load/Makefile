# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build rather than
# a source list of its own.
#
# SAN= selects which tree build to link, as the suite passes it:
#   SAN=address (default)  -> make SANITIZER=address,undefined DEBUG=1
#   SAN=thread             -> make SANITIZER=thread DEBUG=1
#   SAN=none               -> plain release build
# The matching tree build must exist first; build.sh says so if not.
TARGET := content_load_test
SAN    ?= address

ifeq ($(SAN),address)
MAKE_ARGS := SANITIZER=address,undefined DEBUG=1
else ifeq ($(SAN),thread)
MAKE_ARGS := SANITIZER=thread DEBUG=1
else
MAKE_ARGS :=
endif

all:
	@MAKE_ARGS="$(MAKE_ARGS)" ./build.sh

check: all
	@ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	 TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	 ./$(TARGET) > check.log 2>&1; rc=$$?; \
	 grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	 exit $$rc

check-no-menu:
	@MAKE_ARGS="$(MAKE_ARGS)" ./build.sh no-menu
	@sh ./check-no-menu.sh

clean:
	rm -f $(TARGET) no_menu_unload_test harness_core.so harness_core.dll harness_core_noinit.so harness_core_nohw.so harness_core_bx.so \
	      retroarch_nomain.o harness_main.o task_nbio_slice_clock.o \
	      retroarch_nomain.d harness_main.d task_nbio_slice_clock.d

.PHONY: all check check-no-menu clean
