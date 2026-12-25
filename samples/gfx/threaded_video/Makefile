# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build rather than
# a source list of its own.
#
# SAN= selects which tree build to link, as the suite passes it:
#   SAN=address (default)  -> make SANITIZER=address,undefined DEBUG=1
#   SAN=thread             -> make SANITIZER=thread DEBUG=1
#   SAN=none               -> plain release build
# The matching tree build must exist first; build.sh says so if not.
TARGET := threaded_video_test
SAN    ?= address
CYCLES ?= 10

ifeq ($(SAN),address)
MAKE_ARGS := SANITIZER=address,undefined DEBUG=1
else ifeq ($(SAN),thread)
MAKE_ARGS := SANITIZER=thread DEBUG=1
else
MAKE_ARGS :=
endif
# VK_DEBUG=1 links a tree built with VULKAN_DEBUG=1 (validation layer
# on), which check-vulkan wants.
ifeq ($(VK_DEBUG),1)
MAKE_ARGS += VULKAN_DEBUG=1
endif
# GFX_INSTRUMENT=1 here builds the harness against a tree built the
# same way: the surface and overlay lanes then print and check what
# the image paths cost. The tree must carry the flag too - the
# harness compiles with the tree's own compile line, but links the
# tree's objects - so it is passed in rather than forced:
#    make GFX_INSTRUMENT=1 && make -C samples/gfx/threaded_video \
#         GFX_INSTRUMENT=1 check
ifeq ($(GFX_INSTRUMENT),1)
MAKE_ARGS += GFX_INSTRUMENT=1
endif

all:
	@MAKE_ARGS="$(MAKE_ARGS)" ./build.sh

check: all
	@ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	 TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
	 ./$(TARGET) $(CYCLES) > check.log 2>&1; rc=$$?; \
	 grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	 exit $$rc

# The same lanes on the Vulkan driver: a real context on whatever ICD
# VK_DRIVER_FILES names (lavapipe in CI), with the tree built
# VULKAN_DEBUG=1 so the validation layer is loaded and reports through
# the frontend log. Any validation error fails the run, and so does a
# harness failure. Needs an X display; with none the target skips
# (exit 77) rather than failing, as the vulkan_validation sample does
# - except on Windows (OS=Windows_NT, set by the system), where there
# is no X and the desktop is always there.
# Under a sanitizer (SAN=thread or SAN=address, matching the tree's
# build) the uninstrumented layer and ICD are suppressed through
# tsan-vulkan.supp; frontend reports still fail.
# EXPECT_LOG names a string the log must contain, FORBID_LOG one it
# must not, or the run fails.
check-vulkan: all
	@if [ -z "$$DISPLAY" ] && [ "$${OS:-}" != Windows_NT ]; then echo "check-vulkan: no DISPLAY, skipping"; exit 77; fi; \
	 HARNESS_VIDEO_DRIVER=vulkan HARNESS_VERBOSE=1 HARNESS_MENU_UPSCALE=2 \
	 ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	 TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:suppressions=tsan-vulkan.supp \
	 ./$(TARGET) $(CYCLES) > check.log 2>&1; rc=$$?; \
	 grep -E '\[pass\]|\[baseline\]|\[info\]|\[skip\]|FAIL|all lanes|Validation Error' check.log | grep -v 'XFree86-VidMode'; \
	 if [ $$rc -ne 0 ]; then grep -vE '^\[(INFO|DEBUG|WARN)\]|XFree86-VidMode' check.log; fi; \
	 errs=$$(grep -c 'Validation Error' check.log); \
	 seen=1; if [ -n "$(EXPECT_LOG)" ]; then grep -F "$(EXPECT_LOG)" check.log || seen=0; fi; \
	 forbid=0; if [ -n "$(FORBID_LOG)" ]; then grep -F "$(FORBID_LOG)" check.log && forbid=1; fi; \
	 rm -f check.log; \
	 if [ "$$errs" != "0" ]; then echo "check-vulkan: $$errs validation error(s)"; exit 1; fi; \
	 if [ "$$seen" = 0 ]; then echo "check-vulkan: the log never said \"$(EXPECT_LOG)\""; exit 1; fi; \
	 if [ "$$forbid" = 1 ]; then echo "check-vulkan: the log said \"$(FORBID_LOG)\""; exit 1; fi; \
	 exit $$rc

# check-vulkan with a layer between the driver and the ICD that
# reports the memory of a discrete card with resizable BAR: a large
# device-local host-visible type (fake_rebar_layer.c). With either core
# format every lane must still pass, CPU-written buffers must land in
# that type, and so must frame textures where the format can be sampled
# linear (XRGB8888 on lavapipe; RGB565 takes the staging copy), and no
# frame lent to the core may be uncached. Then again with every
# allocation in that type refused (FAKE_REBAR_REFUSE=1): nothing lands
# there and every lane still passes on the fallback.
ifeq ($(OS),Windows_NT)
FR_LIB := fake_rebar_layer.dll
else
FR_LIB := libfake_rebar_layer.so
endif

$(FR_LIB): fake_rebar_layer.c
	$(CC) -O2 -shared -fPIC -o $@ fake_rebar_layer.c

fake_rebar_layer.json: Makefile
	@printf '{\n "file_format_version": "1.1.2",\n "layer": {\n  "name": "VK_LAYER_RA_fake_rebar",\n  "type": "GLOBAL",\n  "library_path": "./%s",\n  "api_version": "1.3.0",\n  "implementation_version": "1",\n  "description": "Reports a resizable-BAR memory layout"\n }\n}\n' $(FR_LIB) > $@

check-vulkan-rebar: all $(FR_LIB) fake_rebar_layer.json
	@for run in 565 xrgb 565-refuse xrgb-refuse; do \
	    case $$run in *xrgb*) xrgb=1;; *) xrgb=;; esac; \
	    case $$run in *refuse) refuse=1;; *) refuse=;; esac; \
	    echo "--- fake resizable BAR, $$run"; \
	    VK_ADD_LAYER_PATH=. VK_INSTANCE_LAYERS=VK_LAYER_RA_fake_rebar \
	    FAKE_REBAR_REFUSE=$$refuse HARNESS_CORE_XRGB8888=$$xrgb \
	    $(MAKE) -s --no-print-directory check-vulkan > rebar.log 2>&1; rc=$$?; \
	    grep -E 'all lanes|lent-window|FAIL|Validation|check-vulkan' rebar.log; \
	    if [ $$rc -ne 0 ]; then cat rebar.log; rm -f rebar.log; exit $$rc; fi; \
	    sums=$$(awk '/fake-rebar:/ { n++; bar += $$13; refused += $$17; images += $$NF } \
	                 END { print n + 0, bar + 0, refused + 0, images + 0 }' rebar.log); \
	    lent=$$(grep 'lent-window lane:.*uncached' rebar.log); \
	    rm -f rebar.log; \
	    set -- $$sums; devices=$$1; bar=$$2; refused=$$3; images=$$4; \
	    echo "check-vulkan-rebar: $$devices devices, $$bar allocations in BAR memory ($$images images), $$refused refused"; \
	    if [ "$$devices" = 0 ]; then echo "check-vulkan-rebar: the layer did not load"; exit 1; fi; \
	    if [ -n "$$refuse" ]; then \
	       if [ "$$bar" != 0 ] || [ "$$refused" = 0 ]; then echo "check-vulkan-rebar: refused run put $$bar allocations in BAR memory, $$refused refused"; exit 1; fi; \
	    else \
	       if [ "$$bar" = 0 ]; then echo "check-vulkan-rebar: nothing in BAR memory"; exit 1; fi; \
	       if [ -n "$$xrgb" ] && [ "$$images" = 0 ]; then echo "check-vulkan-rebar: no frame texture in BAR memory"; exit 1; fi; \
	       if [ -z "$$lent" ]; then echo "check-vulkan-rebar: the lent-window lane lent nothing"; exit 1; fi; \
	       if ! echo "$$lent" | grep -q ': 0 of'; then echo "check-vulkan-rebar: $$lent"; exit 1; fi; \
	    fi; \
	 done; echo "check-vulkan-rebar: passed"

# check-vulkan through the same layer with the first map of a 64 KiB
# buffer on each device refused (FAKE_REBAR_FAIL_MAP_SIZE): the size of
# a buffer-chain block, so a chain is handed a buffer it cannot write.
# Every lane must still pass, and at least one map must have been
# refused.
check-vulkan-mapfail: all $(FR_LIB) fake_rebar_layer.json
	@VK_ADD_LAYER_PATH=. VK_INSTANCE_LAYERS=VK_LAYER_RA_fake_rebar \
	 FAKE_REBAR_FAIL_MAP_SIZE=65536 \
	 $(MAKE) -s --no-print-directory check-vulkan > mapfail.log 2>&1; rc=$$?; \
	 grep -E 'all lanes|FAIL|Validation|check-vulkan|fake-rebar-map' mapfail.log; \
	 if [ $$rc -ne 0 ]; then cat mapfail.log; rm -f mapfail.log; exit $$rc; fi; \
	 refused=$$(awk '/fake-rebar-map:/ { n += $$NF } END { print n + 0 }' mapfail.log); \
	 rm -f mapfail.log; \
	 if [ "$$refused" = 0 ]; then echo "check-vulkan-mapfail: no map was refused"; exit 1; fi; \
	 echo "check-vulkan-mapfail: $$refused buffer maps refused, every lane passed"

# check-vulkan through the same layer reporting a unified-memory device
# whose cached host-visible memory is not coherent
# (FAKE_REBAR_NONCOHERENT=1), with every linear image bound 4 KiB into
# its memory (FAKE_REBAR_IMAGE_PAD) and every allocation a whole number
# of pages: the driver's flushes and invalidates of its staging,
# streamed, font and readback memory run, and the validation layer
# fails a range outside the mapping or a whole-size range that cannot
# end where it does. With either core
# format every lane must pass and CPU-written textures must land in
# the non-coherent type; with XRGB8888 frame textures must be linear
# images there, bound past offset 0.
check-vulkan-noncoherent: all $(FR_LIB) fake_rebar_layer.json
	@for run in 565 xrgb; do \
	    case $$run in xrgb) xrgb=1;; *) xrgb=;; esac; \
	    echo "--- fake non-coherent memory, $$run"; \
	    VK_ADD_LAYER_PATH=. VK_INSTANCE_LAYERS=VK_LAYER_RA_fake_rebar \
	    FAKE_REBAR_NONCOHERENT=1 FAKE_REBAR_IMAGE_PAD=4096 \
	    HARNESS_CORE_XRGB8888=$$xrgb \
	    $(MAKE) -s --no-print-directory check-vulkan > noncoherent.log 2>&1; rc=$$?; \
	    grep -E 'all lanes|FAIL|Validation|check-vulkan' noncoherent.log; \
	    if [ $$rc -ne 0 ]; then cat noncoherent.log; rm -f noncoherent.log; exit $$rc; fi; \
	    sums=$$(awk '/fake-rebar:/ { n++; nc += $$13; images += $$NF } \
	                 /fake-rebar-pad:/ { pad += $$NF } \
	                 END { print n + 0, nc + 0, images + 0, pad + 0 }' noncoherent.log); \
	    rm -f noncoherent.log; \
	    set -- $$sums; devices=$$1; nc=$$2; images=$$3; pad=$$4; \
	    echo "check-vulkan-noncoherent: $$devices devices, $$nc allocations in non-coherent memory ($$images images), $$pad linear images bound past offset 0"; \
	    if [ "$$devices" = 0 ]; then echo "check-vulkan-noncoherent: the layer did not load"; exit 1; fi; \
	    if [ "$$nc" = 0 ]; then echo "check-vulkan-noncoherent: nothing in non-coherent memory"; exit 1; fi; \
	    if [ -n "$$xrgb" ] && { [ "$$images" = 0 ] || [ "$$pad" = 0 ]; }; then echo "check-vulkan-noncoherent: no padded frame texture in non-coherent memory"; exit 1; fi; \
	 done; echo "check-vulkan-noncoherent: passed"

# The same lanes on any real driver named in DRIVER (gl, glcore, ...),
# through whatever context the display offers - in CI, llvmpipe under
# Xvfb with LIBGL_ALWAYS_SOFTWARE=1. No validation layer here: a
# harness failure, a sanitizer report or a crash is what fails it.
# GDB=1 runs the harness under gdb, so a crash on a platform with no
# core dumps to read afterwards (the Windows runner) still leaves its
# stacks in the log. The exit status is the harness's own.
# The faulting instruction and the symbol it belongs to, before the
# backtraces: a stack says which function stopped, not which access
# did, and a release build on a runner is the only place some of these
# crashes happen.
DEBUGGER := gdb -q -batch -return-child-result -ex run -ex 'printf "--- fault site ---\n"' -ex 'x/i $$pc' -ex 'info symbol $$pc' -ex 'info registers rax rbx rcx rdx rsi rdi' -ex 'x/4i $$pc-12' -ex 'thread apply all bt 25' --args
RUNNER := $(if $(filter 1,$(GDB)),$(DEBUGGER),)
# GDB=on-failure preserves the native result and replays only for stacks.

check-driver: all
	@if [ -z "$$DISPLAY" ] && [ "$${OS:-}" != Windows_NT ] && [ "$$(uname -s)" != Darwin ]; then echo "check-driver: no DISPLAY, skipping"; exit 77; fi; \
	 if [ -z "$(DRIVER)" ]; then echo "check-driver: DRIVER=<video driver> required"; exit 2; fi; \
	 HARNESS_VIDEO_DRIVER=$(DRIVER) HARNESS_VERBOSE=1 \
	 ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	 TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:suppressions=tsan-gl.supp \
	 $(RUNNER) ./$(TARGET) $(CYCLES) > check.log 2>&1; rc=$$?; \
	 grep -E '\[pass\]|FAIL|all lanes' check.log | grep -v 'XFree86-VidMode'; \
	 if [ $$rc -ne 0 ]; then \
	    grep -vE '^\[(INFO|DEBUG|WARN)\]|XFree86-VidMode' check.log; \
	    echo "--- last 60 lines of the run log ---"; tail -60 check.log; \
	    if [ "$(GDB)" = on-failure ]; then \
	       HARNESS_VIDEO_DRIVER=$(DRIVER) HARNESS_VERBOSE=1 \
	       ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
	       UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	       TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:suppressions=tsan-gl.supp \
	       $(DEBUGGER) ./$(TARGET) $(CYCLES) > debugger.log 2>&1; \
	       cat debugger.log; \
	    fi; \
	 else \
	    rm -f check.log; \
	 fi; \
	 exit $$rc

# Focused presentation checks with the shipping Vulkan renderer and wrapper.
check-movie-gpu:
	HARNESS_MOVIE_GPU_ONLY=1 $(MAKE) check-vulkan

check-still:
	HARNESS_STILL_ONLY=1 $(MAKE) check-driver

# Screenshots of an HDR output on Vulkan, HDR10 and scRGB, on a surface
# that a layer has offer them (../vulkan_hdr_ui_pass): needs an X display
# of depth 30.
libfake_hdr_layer.so: ../vulkan_hdr_ui_pass/fake_hdr_layer.c
	$(CC) -O2 -shared -fPIC -o $@ $<

fake_hdr_layer.json: Makefile
	@printf '{\n "file_format_version": "1.1.2",\n "layer": {\n  "name": "VK_LAYER_RA_fake_hdr",\n  "type": "GLOBAL",\n  "library_path": "./libfake_hdr_layer.so",\n  "api_version": "1.3.0",\n  "implementation_version": "1",\n  "description": "Pairs 10-bit surface formats with HDR10"\n }\n}\n' > $@

check-vulkan-hdr: libfake_hdr_layer.so fake_hdr_layer.json
	@set -eu; for mode in 1:hdr10 2:scrgb; do \
	   HARNESS_SCREENSHOT_ONLY=1 HARNESS_HDR_MODE=$${mode%%:*} \
	   FAKE_HDR_SURFACES=$${mode#*:} VK_ADD_LAYER_PATH="$(CURDIR)" \
	   VK_INSTANCE_LAYERS=VK_LAYER_RA_fake_hdr $(MAKE) check-vulkan; \
	done

# Native D3D11/D3D12 with an active HDR display; HDR10 and scRGB.
check-hdr:
	@set -eu; for mode in 1 2; do \
	   HARNESS_HDR_MODE=$$mode $(MAKE) check-driver; \
	done

clean:
	rm -f $(TARGET) $(TARGET).objs check.log harness_core.so retroarch_nomain.o retroarch_nomain.d \
	      harness_main.o harness_main.d harness_cocoa.o harness_cocoa.d default.metallib \
	      rebar.log mapfail.log libfake_rebar_layer.so fake_rebar_layer.dll fake_rebar_layer.json \
	      libfake_hdr_layer.so fake_hdr_layer.json \
	      vulkan_readback_types.h vulkan_readback_types.h.tmp

.PHONY: all check check-vulkan check-vulkan-rebar check-vulkan-mapfail check-vulkan-noncoherent check-driver check-movie-gpu check-still check-vulkan-hdr check-hdr clean

# A multi-second movie fixture on a driver that can decode it.
check-preview:
	@test -n "$(PREVIEW_FILE)" || { echo "Set PREVIEW_FILE to a movie fixture"; exit 1; }
	@HARNESS_PREVIEW_FILE="$(PREVIEW_FILE)" $(MAKE) check-driver

.PHONY: check-preview

check-pitch:
	HARNESS_SURFACE_PITCH_ONLY=1 $(MAKE) check-driver

.PHONY: check-pitch
