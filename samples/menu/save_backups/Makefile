# See build.sh: this harness links the shipping RetroArch objects with
# only main() replaced, so it needs the project's own build rather than
# a source list of its own. MAKE_ARGS names the tree build to link.
TARGET := save_backups_menu_test

all:
	@MAKE_ARGS="$(MAKE_ARGS)" ./build.sh

check: all
	@test -n "$(RUN_DIR)" || { echo "usage: make check RUN_DIR=<empty dir>" >&2; exit 2; }
	@./$(TARGET) $(RUN_DIR) > check.log 2>&1; rc=$$?; \
	 grep -vE '^\[(INFO|DEBUG|WARN|ERROR)\]' check.log; rm -f check.log; \
	 exit $$rc

clean:
	rm -f $(TARGET) $(TARGET).exe save_e2e_core.so \
	      retroarch_nomain.o harness_main.o \
	      retroarch_nomain.d harness_main.d

.PHONY: all check clean
