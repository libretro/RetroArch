# The mesh facility in gfx/gfx_display.c against a recording display
# driver. gfx_display.c is linked whole and only the mesh calls are
# made, so the frontend the rest of it names is left unresolved (GNU ld,
# non-PIE).
RA     := ../../..
SAN    ?= address,undefined
CFLAGS := -std=gnu99 -g1 -O1 -fsanitize=$(SAN) -DRARCH_INTERNAL -DHAVE_MENU \
          -DHAVE_SHADERPIPELINE \
          -I$(RA) -I$(RA)/libretro-common/include -I$(RA)/deps
SRC    := gfx_display_mesh_test.c $(RA)/gfx/gfx_display.c \
          $(RA)/libretro-common/compat/compat_strl.c \
          $(RA)/libretro-common/memmap/memalign.c

all: gfx_display_mesh_test stream_driver_test stream_driver_nohdr_test

gfx_display_mesh_test: $(SRC) ../matrix_reference.h $(RA)/gfx/common/video_mvp.h \
                      $(RA)/gfx/gfx_display.h $(RA)/gfx/gfx_mesh_types.h $(RA)/gfx/common/menu_ribbon.h \
                      $(RA)/gfx/common/menu_bloom.h
	$(CC) $(CFLAGS) -no-pie -o $@ $(SRC) -no-pie \
	   -Wl,--unresolved-symbols=ignore-all -lm

mesh_stream_sim.h: stream_extract.py $(RA)/gfx/drivers/gl2.c $(RA)/gfx/drivers/gl3.c $(RA)/gfx/drivers/d3d12.c
	python3 stream_extract.py

stream_driver_test: stream_driver_test.c mesh_stream_sim.h $(RA)/gfx/gfx_mesh_types.h
	$(CC) $(CFLAGS) -Wall -Wextra -Werror -pedantic -std=c89 -Wframe-larger-than=4096 -o $@ $<

stream_driver_nohdr_test: stream_driver_test.c mesh_stream_sim.h $(RA)/gfx/gfx_mesh_types.h
	$(CC) $(CFLAGS) -Wall -Wextra -Werror -pedantic -std=c89 -Wframe-larger-than=4096 -DNO_MOCK_HDR -o $@ $<

check: all
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./gfx_display_mesh_test
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./stream_driver_test
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./stream_driver_nohdr_test

clean:
	rm -f gfx_display_mesh_test stream_driver_test stream_driver_nohdr_test mesh_stream_sim.h

.PHONY: all check clean
