# Invoke from libretro-common/samples/formats/dvd:
# make -f Makefile -f ../../../../cores/libretro-media/dvd_navigation_test.mk dvdnavigation-test
# ./dvdnavigation_test /path/to/dvd-menu.iso /path/to/dvd/VIDEO_TS
.PHONY: dvdnavigation-test
DVD_NAV_SOURCES := ../../../formats/dvd/rdvd_vm.c ../../../formats/dvd/rdvd_nav.c ../../../formats/dvd/rdvd_overlay.c ../../../formats/dvd/rdvd_css.c ../../../formats/image/image_yuv_blit.c
ifneq ($(findstring mingw,$(shell $(CC) -dumpmachine)),)
DVD_NAV_LIBS := -lwinmm
endif
dvdnavigation-test:
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS ../../../../cores/libretro-media/dvd_navigation_test.c $(sort $(DECODER_SOURCES) $(DISC_SOURCES) $(VFS_REAL_SOURCES) $(DVD_NAV_SOURCES)) -o dvdnavigation_test$(EXE) $(LDFLAGS) $(VFS_REAL_LIBS) $(DVD_NAV_LIBS) -lm
