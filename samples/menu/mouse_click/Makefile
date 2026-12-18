# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build rather
# than a source list of its own.
TARGET := menu_mouse_click_test

all:
	@./build.sh

# Run against each shared Tiles driver with and without display metrics.
check-tiles: all
	@set -e; for driver in glui ozone xmb pix16; do \
	   echo "Testing Tiles with $$driver"; \
	   ./$(TARGET) $$driver; \
	   ./$(TARGET) $$driver --no-dpi; \
	done

clean:
	rm -f $(TARGET) retroarch_nomain.o retroarch_nomain.d \
	      harness_main.o harness_main.d

.PHONY: all check-tiles clean
