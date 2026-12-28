# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build first.
#
# SAN= selects which tree build to link:
#   SAN=none (default)     -> plain release build; the heap lane needs
#                             this, an allocator sanitizer replaces
#                             malloc and would be counted
#   SAN=address            -> make SANITIZER=address,undefined DEBUG=1
#   SAN=thread             -> make SANITIZER=thread DEBUG=1
TARGET := frontend_overhead_test
SAN    ?= none

ifeq ($(SAN),address)
MAKE_ARGS := SANITIZER=address,undefined DEBUG=1
else ifeq ($(SAN),thread)
MAKE_ARGS := SANITIZER=thread DEBUG=1
else
MAKE_ARGS :=
endif

all:
	@MAKE_ARGS="$(MAKE_ARGS)" ./build.sh

# The default run loads the core with late polling and runs every lane.
# The two after it load it with normal and with early polling and run
# the poll-site lane alone: which state callback the core is given used
# to be decided at load. Then the core-instance lane alone, and the
# session lanes alone: run on --session a.bin b.bin a.bin, fail on
# a.bin b.bin fail.bin, early on a.bin b.bin closed while loading, gpu
# on a.bin b.bin from a core that draws with the GPU only, guard on
# a.bin b.bin a.bin, b.bin's max past a.bin's, with a link packet sent
# from another thread, nosave on a.bin b.bin with --sram-mode
# load-nosave, shutdown on a.bin b.bin a.bin with console 2's SHUTDOWN,
# savedir on a.bin b.bin where console 2's save folder cannot be made,
# saveclash on a.bin "a (P3).bin" a.bin, where console 3's suffixed save
# name is console 2's. npwait, npwait_guard: netpacket waits on
# cothreads; npwait_ahead and npwait_ahead_close: the same run ahead, to
# the first packet and to a close.
# The session runs' lanes check for leaks after a close, not at exit.
# Then the link runs, the link test core for each case of
# lane_link_cases (both, probe, unlisted, stagger and order: the harness
# core), normal without a session, reply with ports that only answer,
# thread with each core's emulation on a thread of its own; ASan's fake
# stacks do not follow libco's switches.
# Then the one case twice more, each writing the hashes of the frames
# after its state's save, and the two files compared: a link run is the
# same every time (a build without link runs writes neither file and
# compares nothing).
check: all
	@for load in "" normal early; do \
	   HARNESS_LOAD_POLL=$$load; \
	   if [ -n "$$load" ]; then export HARNESS_LOAD_POLL; else unset HARNESS_LOAD_POLL; fi; \
	   ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || exit $$rc; \
	done
	@HARNESS_INSTANCE=1 \
	   ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || exit $$rc
	@for session in run fail early gpu guard nosave shutdown savedir saveclash; do \
	   HARNESS_SESSION=$$session \
	   ASAN_OPTIONS=detect_leaks=1:leak_check_at_exit=0:abort_on_error=1 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || exit $$rc; \
	done
	@for session in npwait npwait_guard npwait_ahead npwait_ahead_close; do \
	   HARNESS_SESSION=$$session \
	   ASAN_OPTIONS=detect_leaks=1:leak_check_at_exit=0:abort_on_error=1:detect_stack_use_after_return=0 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || exit $$rc; \
	done
	@for link in normal one three marks pairs split unattached late both probe unlisted stagger order release thread reply; do \
	   HARNESS_SESSION=link HARNESS_LINK=$$link \
	   ASAN_OPTIONS=detect_leaks=1:leak_check_at_exit=0:abort_on_error=1:detect_stack_use_after_return=0 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || exit $$rc; \
	done
	@rm -f link-hashes.1 link-hashes.2
	@for hashes in link-hashes.1 link-hashes.2; do \
	   HARNESS_SESSION=link HARNESS_LINK=one HARNESS_LINK_HASHES=$$hashes \
	   ASAN_OPTIONS=detect_leaks=1:leak_check_at_exit=0:abort_on_error=1:detect_stack_use_after_return=0 \
	   UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	   TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	   ./$(TARGET) > check.log 2>&1; rc=$$?; \
	   grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	   [ $$rc -eq 0 ] || { rm -f link-hashes.1 link-hashes.2; exit $$rc; }; \
	done
	@if [ -e link-hashes.1 ] || [ -e link-hashes.2 ]; then \
	   cmp link-hashes.1 link-hashes.2; rc=$$?; \
	   rm -f link-hashes.1 link-hashes.2; exit $$rc; \
	fi

clean:
	rm -f $(TARGET) check.log harness_core.so link_test_core.so retroarch_nomain.o \
	      retroarch_nomain.d harness_main.o harness_main.d runloop_saf.o runloop_saf.d \
	      link-hashes.1 link-hashes.2 session_saf_fragment.c

.PHONY: all check clean
