CC ?= cc
CFLAGS ?= -O2
CFLAGS += -std=c89 -pedantic -Wall -Wextra -Werror -Wframe-larger-than=4096
ROOT := ../../..

.PHONY: all test clean
all: visualizer_shader_test visualizer_test visualizer_scalar_test visualizer_thread_test visualizer_lifetime_test visualizer_gpu_test visualizer_gpu_nothreads_test
visualizer_shader_test: shader_test.c $(ROOT)/gfx/common/music_visualizer_glsl.h $(ROOT)/gfx/common/music_visualizer_shader.h $(ROOT)/gfx/drivers/music_visualizer_shader.h $(ROOT)/gfx/drivers/d3d_sm4_shaders/music_mesh_sm4.hlsl.h
	$(CC) $(CFLAGS) -I$(ROOT)/libretro-common/include $< -o $@
visualizer_test: visualizer_test.c $(ROOT)/gfx/gfx_music_visualizer.c $(ROOT)/gfx/gfx_music_visualizer.h $(ROOT)/libretro-common/audio/dsp_filters/fft/fft.c $(ROOT)/libretro-common/queues/retro_spsc.c
	$(CC) $(CFLAGS) -I$(ROOT)/libretro-common/include $< -lm -o $@
visualizer_scalar_test: visualizer_test.c $(ROOT)/gfx/gfx_music_visualizer.c $(ROOT)/gfx/gfx_music_visualizer.h $(ROOT)/libretro-common/audio/dsp_filters/fft/fft.c $(ROOT)/libretro-common/queues/retro_spsc.c
	$(CC) $(CFLAGS) -DMUSIC_SPAN_SCALAR -I$(ROOT)/libretro-common/include $< -lm -o $@
visualizer_thread_test: thread_test.c $(ROOT)/gfx/gfx_music_visualizer.c $(ROOT)/gfx/gfx_music_visualizer.h $(ROOT)/libretro-common/audio/dsp_filters/fft/fft.c $(ROOT)/libretro-common/queues/retro_spsc.c
	$(CC) $(CFLAGS) -I$(ROOT)/libretro-common/include $(filter %.c,$^) -lm -pthread -o $@
visualizer_lifetime_test: lifetime_test.c $(ROOT)/gfx/gfx_music_player.c $(ROOT)/gfx/gfx_music_player.h $(ROOT)/gfx/gfx_music_visualizer.c $(ROOT)/gfx/gfx_music_visualizer.h $(ROOT)/libretro-common/audio/dsp_filters/fft/fft.c $(ROOT)/libretro-common/queues/retro_spsc.c
	$(CC) $(CFLAGS) -DHAVE_MENU -DHAVE_AUDIOMIXER -ffunction-sections -I$(ROOT)/libretro-common/include $(filter %.c,$^) -Wl,--gc-sections -Wl,--wrap=gfx_music_visualizer_free -lm -pthread -o $@
visualizer_gpu_test: gpu_test.c $(ROOT)/gfx/gfx_music_gpu.c $(ROOT)/gfx/gfx_music_gpu.h
	$(CC) $(CFLAGS) -DHAVE_THREADS -I$(ROOT)/libretro-common/include $< -o $@
visualizer_gpu_nothreads_test: gpu_test.c $(ROOT)/gfx/gfx_music_gpu.c $(ROOT)/gfx/gfx_music_gpu.h
	$(CC) $(CFLAGS) -I$(ROOT)/libretro-common/include $< -o $@
visualizer_test visualizer_scalar_test visualizer_thread_test visualizer_lifetime_test visualizer_gpu_test visualizer_gpu_nothreads_test: $(ROOT)/gfx/gfx_mesh_types.h
visualizer_lifetime_test: $(ROOT)/configuration.h $(ROOT)/gfx/gfx_music_gpu.h
visualizer_gpu_test visualizer_gpu_nothreads_test: $(ROOT)/gfx/gfx_display.h $(ROOT)/gfx/video_driver.h $(ROOT)/gfx/video_thread_wrapper.h
test: all
	./visualizer_shader_test
	./visualizer_test
	./visualizer_scalar_test
	./visualizer_thread_test
	./visualizer_lifetime_test
	./visualizer_gpu_test
	./visualizer_gpu_nothreads_test
clean:
	rm -f visualizer_shader_test visualizer_shader_test.exe
	rm -f visualizer_test visualizer_test.exe visualizer_scalar_test visualizer_scalar_test.exe
	rm -f visualizer_thread_test visualizer_thread_test.exe
	rm -f visualizer_lifetime_test visualizer_lifetime_test.exe
	rm -f visualizer_gpu_test visualizer_gpu_test.exe visualizer_gpu_nothreads_test visualizer_gpu_nothreads_test.exe
