# Invoke alongside the sample Makefile; setup verification has no audio dependencies.
.PHONY: css-disc-test
CSS_DISC_SOURCES := ../../../formats/dvd/rdvd_css.c ../../../streams/cdfs_file.c ../../../formats/cdfs/cdfs.c ../../../streams/interface_stream.c ../../../streams/memory_stream.c ../../../string/stdstring.c ../../../lists/string_list.c ../../../compat/compat_posix_string.c ../../../compat/compat_strcasestr.c ../../../encodings/encoding_crc32.c
CSS_DISC_SOURCES += ../../../formats/dvd/rdvd_keycheck.c ../../../formats/mpeg1/rmpeg1_ps.c ../../../formats/mpeg1/rmpeg1_video.c
CSS_DISC_IO := $(filter-out ../../../formats/lpcm/rlpcm.c ../../../formats/ac3/rac3_frame.c ../../../formats/ac3/rac3_decode.c,$(VFS_REAL_SOURCES))
CSS_DISC_CDROM := ../../../cdrom/cdrom.c ../../../vfs/vfs_implementation_cdrom.c ../../../lists/dir_list.c ../../../memmap/memalign.c ../../../compat/compat_fnmatch.c
ifneq ($(findstring mingw,$(shell $(CC) -dumpmachine)),)
CSS_DISC_LIBS := -lwinmm
endif
css-disc-test:
	$(CC) $(CFLAGS) -DHAVE_CDROM -DRDVD_ONLY -DRDVD_WITH_IFO -c ../../../streams/rdvd_css_disc.c -o rdvd_css_disc_unit.o
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS -DHAVE_CDROM -DRDVD_ONLY -DRDVD_WITH_IFO rdvd_css_disc_test.c $(sort $(CSS_DISC_SOURCES) $(CSS_DISC_IO) $(CSS_DISC_CDROM)) -o rdvd_css_disc_test$(EXE) $(LDFLAGS) $(VFS_REAL_LIBS) $(CSS_DISC_LIBS) -lm

.PHONY: css-win32-test
css-win32-test:
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS -DHAVE_CDROM rdvd_css_win32_test.c $(sort $(CSS_DISC_SOURCES) $(CSS_DISC_IO) $(filter-out ../../../cdrom/cdrom.c,$(CSS_DISC_CDROM))) -o rdvd_css_win32_test$(EXE) $(LDFLAGS) $(VFS_REAL_LIBS) $(CSS_DISC_LIBS) -lm

.PHONY: source-key-test
source-key-test:
	$(CC) $(filter-out -std=c89 -Werror,$(CFLAGS)) -std=gnu99 -DHAVE_THREADS -DRDVD_ONLY -DRDVD_WITH_IFO rdvd_disc_key_test.c $(sort $(filter-out ../../../streams/rdvd_disc.c,$(DISC_SOURCES)) $(VFS_REAL_SOURCES) $(CSS_DISC_SOURCES)) $(RDVD) -o rdvd_disc_key_test$(EXE) $(LDFLAGS) $(VFS_REAL_LIBS) -lm
