include ../../sample_objdir.mk

.DEFAULT_GOAL := all
TARGET := rdvd_packet_test$(EXE)
TARGET_TEST := rdvd_highlight_test$(EXE)
TARGET_TEST2 := rdvd_spu_test$(EXE)
TARGET_TEST3 := rdvd_ifo_test$(EXE)
TARGET_TEST4 := rdvd_source_test$(EXE)
TARGET_TEST5 := rdvd_vfs_test$(EXE)
TARGET_TEST6 := rdvd_vfs_real_test$(EXE)
TARGET_TEST7 := rdvd_ac3_test$(EXE)
TARGET_TEST8 := rdvd_lpcm_test$(EXE)
TARGET_TEST9 := rdvd_h262_test$(EXE)
TARGET_TEST10 := rdvd_decoder_test$(EXE)
TARGET_TEST11 := rdvd_disc_test$(EXE)
TARGET_SOURCE_KEY := rdvd_disc_key_test$(EXE)
MENU_TARGETS := rdvd_css_disc_test$(EXE) rdvd_vm_test$(EXE) rdvd_nav_test$(EXE) rdvd_overlay_test$(EXE)
include rdvd_css_test.mk
include rdvd_keycheck_test.mk
CC ?= cc
CFLAGS += -std=c89 -pedantic -Wall -Wextra -Werror -I../../../include
ifneq ($(SANITIZER),)
CFLAGS += -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZER)
endif
# formats/dvd/rdvd.c, a piece at a time: RDVD_ONLY and the pieces each
# test links
RDVD := ../../../formats/dvd/rdvd.c
SOURCES := rdvd_packet_test.c $(RDVD) ../../../formats/mpeg1/rmpeg1_ps.c
DEMUX_PACKET := -DRDVD_ONLY -DRDVD_WITH_DEMUX -DRDVD_WITH_PACKET

all: $(TARGET_SOURCE_KEY) $(KEYCHECK_TARGET) $(MENU_TARGETS) $(CSS_TARGET) $(TARGET) $(TARGET_TEST) $(TARGET_TEST2) $(TARGET_TEST3) $(TARGET_TEST4) $(TARGET_TEST5) $(TARGET_TEST6) $(TARGET_TEST7) $(TARGET_TEST8) $(TARGET_TEST9) $(TARGET_TEST10) $(TARGET_TEST11)

DECODER_SOURCES := ../../../formats/dvd/rdvd_decoder.c $(RDVD) ../../../formats/mpeg1/rmpeg1_ps.c ../../../formats/mpeg1/rmpeg1_video.c ../../../formats/ac3/rac3_frame.c ../../../formats/ac3/rac3_decode.c ../../../formats/ac3/rac3_encode.c ../../../formats/lpcm/rlpcm.c
DTS_SOURCES := ../../../formats/dts/rdts.c ../../../formats/dts/rdts_decode.c
rdvd_dts_test$(EXE): rdvd_dts_test.c $(DECODER_SOURCES) $(DTS_SOURCES) ../../../include/formats/rdvd_dts.h
	$(CC) $(CFLAGS) -DHAVE_RDTS_DECODER rdvd_dts_test.c $(DECODER_SOURCES) $(DTS_SOURCES) -o $@ $(LDFLAGS) -lm

rdvd_dts_nav_test$(EXE): rdvd_nav_test.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_vm.c $(RDVD)
	$(CC) $(CFLAGS) -DHAVE_RDTS_DECODER -DRDVD_ONLY -DRDVD_WITH_IFO -DRDVD_WITH_SOURCE rdvd_nav_test.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_vm.c $(RDVD) -o $@ $(LDFLAGS)

check-dts: rdvd_dts_test$(EXE) rdvd_dts_nav_test$(EXE) rdvd_dts_disc_test$(EXE)
	python3 check_dts.py ./rdvd_dts_test$(EXE)
	./rdvd_dts_nav_test$(EXE)
	@mkdir -p rdvd-dts-disc-fixture
	cd rdvd-dts-disc-fixture && ../rdvd_dts_disc_test$(EXE)
	@rmdir rdvd-dts-disc-fixture

$(TARGET_TEST10): rdvd_decoder_test.c $(DECODER_SOURCES) ../../../include/formats/rdvd_decoder.h ../mpeg2/rmpeg2_fixtures.h
	$(CC) $(CFLAGS) rdvd_decoder_test.c $(DECODER_SOURCES) -o $@ $(LDFLAGS) -lm

$(TARGET): $(SOURCES) ../../../include/formats/rdvd_demux.h ../../../include/formats/rdvd_packet.h ../../../include/formats/rmpeg1_ps.h
	$(CC) $(CFLAGS) $(DEMUX_PACKET) $(SOURCES) -o $@ $(LDFLAGS)

$(TARGET_TEST): rdvd_highlight_test.c $(filter-out rdvd_packet_test.c,$(SOURCES)) ../../../include/formats/rdvd_packet.h ../../../include/formats/rmpeg1_ps.h
	$(CC) $(CFLAGS) $(DEMUX_PACKET) rdvd_highlight_test.c $(filter-out rdvd_packet_test.c,$(SOURCES)) -o $@ $(LDFLAGS)

$(TARGET_TEST2): rdvd_spu_test.c $(RDVD) ../../../include/formats/rdvd_spu.h ../../../formats/dvd/rdvd_spu_internal.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_SPU rdvd_spu_test.c $(RDVD) -o $@ $(LDFLAGS)

$(TARGET_TEST3): rdvd_ifo_test.c $(RDVD) ../../../include/formats/rdvd_ifo.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_IFO rdvd_ifo_test.c $(RDVD) -o $@ $(LDFLAGS)

SOURCE_IFO := -DRDVD_ONLY -DRDVD_WITH_SOURCE -DRDVD_WITH_IFO
$(TARGET_TEST4): rdvd_source_test.c $(RDVD) ../../../include/formats/rdvd_source.h ../../../include/formats/rdvd_ifo.h
	$(CC) $(CFLAGS) $(SOURCE_IFO) rdvd_source_test.c $(RDVD) -o $@ $(LDFLAGS)

DVD_STREAM_HEADERS := ../../../include/streams/rdvd_stream.h ../../../include/formats/rdvd_demux.h
DVD_STREAM_SOURCES := ../../../streams/rdvd_stream.c $(RDVD) ../../../formats/mpeg1/rmpeg1_ps.c

$(TARGET_TEST5): $(DVD_STREAM_HEADERS) $(DVD_STREAM_SOURCES) rdvd_vfs_test.c ../../../streams/rdvd_vfs.c ../../../queues/retro_spsc.c ../../../include/streams/rdvd_vfs.h
	$(CC) $(CFLAGS) -DHAVE_THREADS $(DEMUX_PACKET) -DRDVD_WITH_SOURCE -DRDVD_WITH_IFO $(DVD_STREAM_SOURCES) rdvd_vfs_test.c ../../../streams/rdvd_vfs.c ../../../queues/retro_spsc.c -o $@ $(LDFLAGS)

ifneq ($(findstring mingw,$(shell $(CC) -dumpmachine)),)
VFS_REAL_LIBS :=
else
VFS_REAL_LIBS := -lpthread $(LIBRT)
endif
VFS_REAL_SOURCES := ../../../vfs/vfs_prefetch.c ../../../formats/lpcm/rlpcm.c ../../../formats/ac3/rac3_frame.c ../../../formats/ac3/rac3_decode.c ../../../rthreads/tpool.c ../../../rthreads/retro_eventcount.c ../../../rthreads/rthreads.c ../../../features/features_cpu.c ../../../compat/fopen_utf8.c ../../../compat/compat_strl.c ../../../encodings/encoding_utf.c ../../../file/file_path.c ../../../file/file_path_io.c ../../../file/retro_dirent.c ../../../streams/file_stream.c ../../../string/rstrtod.c ../../../time/rtime.c ../../../vfs/vfs_implementation.c
DISC_SOURCES := ../../../formats/dvd/rdvd_keycheck.c ../../../formats/mpeg1/rmpeg1_video.c ../../../formats/dvd/rdvd_css.c ../../../streams/rdvd_disc.c ../../../streams/cdfs_file.c ../../../formats/cdfs/cdfs.c ../../../streams/interface_stream.c ../../../streams/memory_stream.c ../../../string/stdstring.c ../../../lists/string_list.c ../../../compat/compat_posix_string.c ../../../compat/compat_strcasestr.c ../../../encodings/encoding_crc32.c ../../../formats/mpeg1/rmpeg1_ps.c
rdvd_dts_disc_test$(EXE): rdvd_disc_test.c $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(RDVD) $(DTS_SOURCES)
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS -DHAVE_RDTS_DECODER rdvd_disc_test.c $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(RDVD) $(DTS_SOURCES) -o $@ $(LDFLAGS) $(VFS_REAL_LIBS) -lm
$(TARGET_TEST11): rdvd_disc_test.c $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(RDVD)
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS rdvd_disc_test.c $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(RDVD) -o $@ $(LDFLAGS) $(VFS_REAL_LIBS) -lm
$(TARGET_SOURCE_KEY): rdvd_disc_key_test.c rdvd_disc_test.c $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(RDVD)
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS rdvd_disc_key_test.c $(filter-out ../../../streams/rdvd_disc.c,$(DISC_SOURCES)) $(VFS_REAL_SOURCES) $(RDVD) -o $@ $(LDFLAGS) $(VFS_REAL_LIBS) -lm
$(TARGET_TEST6): $(DVD_STREAM_HEADERS) $(DVD_STREAM_SOURCES) rdvd_vfs_real_test.c ../../../streams/rdvd_vfs.c ../../../queues/retro_spsc.c $(VFS_REAL_SOURCES)
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS $(DVD_STREAM_SOURCES) rdvd_vfs_real_test.c ../../../streams/rdvd_vfs.c ../../../queues/retro_spsc.c $(VFS_REAL_SOURCES) -o $@ $(LDFLAGS) $(VFS_REAL_LIBS) -lm

AC3_SOURCES := $(RDVD) ../../../formats/ac3/rac3_frame.c
$(TARGET_TEST7): rdvd_ac3_test.c $(AC3_SOURCES) ../../../include/formats/rdvd_ac3.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_AC3 rdvd_ac3_test.c $(AC3_SOURCES) -o $@ $(LDFLAGS)

$(TARGET_TEST8): rdvd_lpcm_test.c $(RDVD) ../../../formats/lpcm/rlpcm.c ../../../include/formats/rlpcm.h ../../../include/formats/rdvd_lpcm.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_LPCM rdvd_lpcm_test.c $(RDVD) ../../../formats/lpcm/rlpcm.c -o $@ $(LDFLAGS)

$(TARGET_TEST9): rdvd_h262_test.c ../../../formats/mpeg1/rmpeg1_video.c ../../../include/formats/rmpeg1_video.h
	$(CC) $(CFLAGS) rdvd_h262_test.c ../../../formats/mpeg1/rmpeg1_video.c -o $@ $(LDFLAGS)

check: all
	./$(KEYCHECK_TARGET)
	./rdvd_css_disc_test$(EXE)
	./rdvd_vm_test$(EXE)
	./rdvd_nav_test$(EXE)
	./rdvd_overlay_test$(EXE)
	./$(CSS_TARGET)
	./$(TARGET_TEST10)
	@mkdir -p rdvd-disc-fixture
	cd rdvd-disc-fixture && ../$(TARGET_TEST11)
	@rmdir rdvd-disc-fixture
	@mkdir -p rdvd-key-fixture
	cd rdvd-key-fixture && ../$(TARGET_SOURCE_KEY) --fixtures
	@rmdir rdvd-key-fixture
	./$(TARGET)
	./$(TARGET_TEST)
	./$(TARGET_TEST2)
	./$(TARGET_TEST3)
	./$(TARGET_TEST4)
	./$(TARGET_TEST5)
	./$(TARGET_TEST6)
	./$(TARGET_TEST7)
	./$(TARGET_TEST8)
	./$(TARGET_TEST9)

clean:
	rm -f rdvd_dts_test rdvd_dts_test.exe
	rm -f rdvd_dts_nav_test rdvd_dts_nav_test.exe rdvd_dts_disc_test rdvd_dts_disc_test.exe
	rm -f $(KEYCHECK_TARGET) $(MENU_TARGETS) $(CSS_TARGET) rdvd_css_disc_setup_test rdvd_css_disc_setup_test.exe
	rm -f rdvd_disc_test rdvd_disc_test.exe
	rm -f rdvd_disc_key_test rdvd_disc_key_test.exe
	rm -f rdvd_decoder_test rdvd_decoder_test.exe
	rm -f rdvd_packet_test rdvd_packet_test.exe
	rm -f rdvd_highlight_test rdvd_highlight_test.exe
	rm -f rdvd_spu_test rdvd_spu_test.exe
	rm -f rdvd_ifo_test rdvd_ifo_test.exe

	rm -f rdvd_source_test rdvd_source_test.exe

	rm -f rdvd_vfs_test rdvd_vfs_test.exe

	rm -f rdvd_vfs_real_test rdvd_vfs_real_test.exe

	rm -f rdvd_ac3_test rdvd_ac3_test.exe

	rm -f rdvd_lpcm_test rdvd_lpcm_test.exe

	rm -f rdvd_h262_test rdvd_h262_test.exe

.PHONY: all check check-dts clean

rdvd_vm_test$(EXE): rdvd_vm_test.c ../../../formats/dvd/rdvd_vm.c ../../../include/formats/rdvd_vm.h
	$(CC) $(CFLAGS) rdvd_vm_test.c ../../../formats/dvd/rdvd_vm.c -o $@ $(LDFLAGS)

rdvd_nav_test$(EXE): rdvd_nav_test.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_vm.c $(RDVD) ../../../include/formats/rdvd_nav.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_IFO -DRDVD_WITH_SOURCE rdvd_nav_test.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_vm.c $(RDVD) -o $@ $(LDFLAGS)

rdvd_overlay_test$(EXE): rdvd_overlay_test.c ../../../formats/dvd/rdvd_overlay.c $(RDVD) ../../../include/formats/rdvd_overlay.h ../../../formats/dvd/rdvd_spu_internal.h
	$(CC) $(CFLAGS) -DRDVD_ONLY -DRDVD_WITH_PACKET -DRDVD_WITH_SPU rdvd_overlay_test.c ../../../formats/dvd/rdvd_overlay.c $(RDVD) -o $@ $(LDFLAGS)

rdvd_css_disc_test$(EXE): rdvd_css_disc_test.c ../../../streams/rdvd_css_disc.c ../../../formats/dvd/rdvd_css.c ../../../include/streams/rdvd_css_disc.h
	$(CC) $(CFLAGS) rdvd_css_disc_test.c ../../../formats/dvd/rdvd_css.c -o $@ $(LDFLAGS)

CSS_DISC_SETUP_SOURCES := $(filter-out ../../../streams/rdvd_disc.c,$(DISC_SOURCES)) $(VFS_REAL_SOURCES) ../../../cdrom/cdrom.c ../../../vfs/vfs_implementation_cdrom.c ../../../lists/dir_list.c ../../../memmap/memalign.c ../../../compat/compat_fnmatch.c
rdvd_css_disc_setup_test$(EXE): rdvd_css_disc_test.c ../../../streams/rdvd_css_disc.c $(CSS_DISC_SETUP_SOURCES)
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS -DHAVE_CDROM rdvd_css_disc_test.c $(sort $(CSS_DISC_SETUP_SOURCES)) -o $@ $(LDFLAGS) $(VFS_REAL_LIBS) $(if $(findstring mingw,$(shell $(CC) -dumpmachine)),-lwinmm) -lm
