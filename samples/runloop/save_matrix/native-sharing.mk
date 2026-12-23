# From an x86_64 MinGW-configured scratch tree:
# make -f Makefile -f samples/runloop/save_matrix/native-sharing.mk retroarch-save-sharing.exe
SAVE_SHARING_OBSERVER := $(OBJDIR)/save_sharing_observer.o

$(SAVE_SHARING_OBSERVER): samples/runloop/save_matrix/save_sharing_observer.c
	@mkdir -p $(dir $@)
	$(CC) -Ilibretro-common/include -std=c89 -pedantic -Wall -Wextra -Werror -O2 -c $< -o $@

retroarch-save-sharing.exe: $(RARCH_OBJ) $(SAVE_SHARING_OBSERVER)
	$(file >$@.objs,$^)
	$(LINK) -o $@ @$@.objs $(LIBS) $(LDFLAGS) $(LIBRARY_DIRS) \
		-Wl,--wrap=__imp_MoveFileExW,--wrap=retro_eventcount_commit_wait_timeout
