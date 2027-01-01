ROOT   = ../../..
COMMON = $(ROOT)/libretro-common
CFLAGS ?= -O2 -g1
CPPFLAGS += -I$(COMMON)/include -D_GNU_SOURCE
SRC = nfs_test.c $(COMMON)/net/net_nfs3.c $(COMMON)/net/net_socket.c $(COMMON)/net/net_compat.c \
      $(COMMON)/features/features_cpu.c $(COMMON)/time/rtime.c $(COMMON)/compat/compat_strl.c \
      $(COMMON)/string/stdstring.c $(COMMON)/encodings/encoding_utf.c
ifneq (,$(findstring mingw,$(shell $(CC) -dumpmachine))$(findstring MINGW,$(MSYSTEM))$(findstring Windows,$(OS)))
   LDLIBS += -lws2_32 -liphlpapi
else
   # file mapping as the shipping build has it (Win32 maps without it)
   MMAP_FLAGS = -DHAVE_MMAP
endif
all: nfs_test nfs_sparse_test nfs_idle_test nfs_reply_bounds_test vfs_test vfs_threads_test nfs_error_test nfs_cfg_race_test nfs_moved_folder_test nfs_moved_folder_test_nothreads replace_test

nfs_test: $(SRC)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SRC) $(LDLIBS) -o $@
SPARSE_SRC = nfs_sparse_test.c $(filter-out nfs_test.c,$(SRC))
nfs_sparse_test: $(SPARSE_SRC)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SPARSE_SRC) $(LDLIBS) -o $@
# includes net_nfs3.c itself to reach its static reply decoders
BOUNDS_SRC = nfs_reply_bounds_test.c $(filter-out nfs_test.c $(COMMON)/net/net_nfs3.c,$(SRC))
nfs_reply_bounds_test: $(BOUNDS_SRC) $(COMMON)/net/net_nfs3.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(BOUNDS_SRC) $(LDLIBS) -o $@
IDLE_SRC = nfs_idle_test.c $(filter-out nfs_test.c,$(SRC))
nfs_idle_test: $(IDLE_SRC)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(IDLE_SRC) $(LDLIBS) -o $@

VFS_SRC = vfs_test.c $(COMMON)/vfs/vfs_implementation_nfs.c $(COMMON)/vfs/vfs_implementation.c $(COMMON)/vfs/vfs_prefetch.c \
      $(COMMON)/streams/file_stream.c $(COMMON)/file/retro_dirent.c $(COMMON)/file/file_path.c \
      $(COMMON)/file/file_path_io.c $(COMMON)/string/rstrtod.c $(COMMON)/compat/fopen_utf8.c \
      $(filter-out nfs_test.c,$(SRC))
# GNU linkers can count requests without changing the client.
ifneq (,$(findstring Linux,$(shell uname -s))$(findstring mingw,$(shell $(CC) -dumpmachine))$(findstring MINGW,$(MSYSTEM)))
STAT_COUNT_FLAGS = -DNFS_TEST_STAT_COUNT -Wl,--wrap=rnfs_stat
endif
vfs_test: $(VFS_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -I$(ROOT) $(STAT_COUNT_FLAGS) $(CFLAGS) $(VFS_SRC) $(LDLIBS) -o $@
ERR_SRC = nfs_error_test.c $(filter-out vfs_test.c,$(VFS_SRC)) $(COMMON)/rthreads/rthreads.c $(COMMON)/rthreads/retro_eventcount.c
nfs_error_test: $(ERR_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -DHAVE_THREADS -I$(ROOT) $(CFLAGS) $(ERR_SRC) $(LDLIBS) -lpthread -o $@
# settings handed over while threads resolve; no server
RACE_SRC = nfs_cfg_race_test.c $(filter-out vfs_test.c,$(VFS_SRC)) $(COMMON)/rthreads/rthreads.c $(COMMON)/rthreads/retro_eventcount.c
nfs_cfg_race_test: $(RACE_SRC) $(COMMON)/vfs/vfs_cfg_snapshot.h
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -DHAVE_THREADS -I$(ROOT) $(CFLAGS) $(RACE_SRC) $(LDLIBS) -lpthread -o $@
# a folder moved while connections know it; the server is in the test
MOVED_SRC = nfs_moved_folder_test.c $(filter-out vfs_test.c,$(VFS_SRC)) $(COMMON)/rthreads/rthreads.c $(COMMON)/rthreads/retro_eventcount.c
nfs_moved_folder_test: $(MOVED_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -DHAVE_THREADS -I$(ROOT) $(CFLAGS) $(MOVED_SRC) $(LDLIBS) -lpthread -o $@
nfs_moved_folder_test_nothreads: $(MOVED_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -I$(ROOT) $(CFLAGS) $(MOVED_SRC) $(LDLIBS) -lpthread -o $@
THR_SRC = vfs_threads_test.c $(filter-out vfs_test.c,$(VFS_SRC)) $(COMMON)/rthreads/rthreads.c $(COMMON)/rthreads/retro_eventcount.c
vfs_threads_test: $(THR_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -DHAVE_THREADS $(MMAP_FLAGS) -I$(ROOT) $(CFLAGS) $(THR_SRC) $(LDLIBS) -lpthread -o $@
# a save replaced on the share, its connection cut at every request
REPLACE_SRC = ../smb_retro/replace_test.c $(filter-out vfs_test.c,$(VFS_SRC)) $(COMMON)/rthreads/rthreads.c $(COMMON)/rthreads/retro_eventcount.c
replace_test: $(REPLACE_SRC)
	$(CC) $(CPPFLAGS) -DHAVE_NFSCLIENT -DHAVE_THREADS -I$(ROOT) $(CFLAGS) $(REPLACE_SRC) $(LDLIBS) -lpthread -o $@
clean:
	rm -f nfs_test nfs_test.exe nfs_sparse_test nfs_sparse_test.exe nfs_idle_test nfs_idle_test.exe nfs_reply_bounds_test nfs_reply_bounds_test.exe vfs_test vfs_test.exe vfs_threads_test vfs_threads_test.exe nfs_error_test nfs_error_test.exe nfs_cfg_race_test nfs_cfg_race_test.exe nfs_moved_folder_test nfs_moved_folder_test.exe nfs_moved_folder_test_nothreads nfs_moved_folder_test_nothreads.exe replace_test replace_test.exe
.PHONY: all clean
