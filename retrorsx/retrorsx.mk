# RetroRSX's own files. Makefile.psl1ght includes this and adds RETRORSX_OBJ
# to OBJ: each is an object of its own, outside griffin.o and its full TOC.
RETRORSX_OBJ := retrorsx/playlists.o retrorsx/import_saves.o

ifneq (,$(findstring -DHAVE_CRT_TOOLSET,$(CFLAGS)))
RETRORSX_OBJ += retrorsx/crt_toolset.o
endif

# Shaders, assembled with cgcomp -f -a from the .fpa beside each .fpo
SHADER_OBJS += retrorsx/shaders/crt_tv.fpo.o
