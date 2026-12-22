TEST_FILE_LIST = test/lists/test_file_list
TEST_DIR_LIST_SORT = test/lists/test_dir_list_sort
TEST_RETRO_MSORT = test/lists/test_retro_msort
TEST_RETRO_MSORT_SRC = test/lists/test_retro_msort.c lists/retro_msort.c
TEST_STRING_SPLIT = test/lists/test_string_split
TEST_STRING_SPLIT_SRC = test/lists/test_string_split.c lists/string_list.c compat/compat_strl.c string/stdstring.c encodings/encoding_utf.c
TEST_DIR_LIST_SORT_SRC = test/lists/test_dir_list_sort.c lists/dir_list.c \
		     file/retro_dirent.c file/file_path.c \
		     file/file_path_io.c vfs/vfs_implementation.c \
		     compat/compat_strl.c compat/compat_strldup.c compat/fopen_utf8.c \
		     string/stdstring.c encodings/encoding_utf.c time/rtime.c
TEST_FILE_LIST_SRC = test/lists/test_file_list.c lists/file_list.c \
		     compat/compat_strcasestr.c
