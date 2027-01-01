NODE ?= node

# os/emscripten/library_platform_emscripten.js under Node; there is
# nothing to build.
all:

# Through the shell: emsdk puts a directory called node on the PATH,
# which make run on its own takes for the program.
check:
	set -e; $(NODE) wake_lock_js_test.js

clean:

.PHONY: all check clean
