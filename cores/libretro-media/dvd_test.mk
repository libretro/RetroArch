# Invoke from libretro-common/samples/formats/dvd with:
# make -f Makefile -f ../../../../cores/libretro-media/dvd_test.mk dvdworker-test
.PHONY: dvdworker-test
DVD_PLAYER_SOURCES := ../../../formats/dvd/rdvd_vm.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_overlay.c
ifeq ($(DVD_TEST_DTS),1)
DVD_PLAYER_SOURCES += $(DTS_SOURCES)
DVD_TEST_FLAGS += -DHAVE_RDTS_DECODER
endif
ifeq ($(DVD_TEST_CDROM),1)
DVD_TEST_FLAGS += -DHAVE_CDROM
DVD_TEST_SOURCES := ../../../cdrom/cdrom.c ../../../vfs/vfs_implementation_cdrom.c ../../../lists/dir_list.c ../../../memmap/memalign.c ../../../compat/compat_fnmatch.c
endif
ifneq ($(findstring mingw,$(shell $(CC) -dumpmachine)),)
DVD_TEST_LIBS := -lwinmm
endif
dvdworker-test:
	$(CC) $(CFLAGS) $(DVD_TEST_FLAGS) -DHAVE_THREADS -c ../../../media/dvd_media.c -o dvd_media_test_unit.o
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) $(DVD_TEST_FLAGS) -std=gnu99 -DHAVE_THREADS dvd_media_test.c $(sort $(DECODER_SOURCES) $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(DVD_TEST_SOURCES) $(DVD_PLAYER_SOURCES)) ../../../formats/image/image_yuv_blit.c -o dvdworker_test$(EXE) $(LDFLAGS) $(VFS_REAL_LIBS) $(DVD_TEST_LIBS) -lm
