# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build rather
# than a source list of its own.
TARGET := xmb_usability_test

all:
	@./build.sh

clean:
	rm -f $(TARGET) $(TARGET).exe $(TARGET).key $(TARGET).exe.key \
	      retroarch_nomain.o retroarch_nomain.d harness.o harness.d link.args

.PHONY: all clean
