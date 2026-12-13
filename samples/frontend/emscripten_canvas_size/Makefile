include ../../sample_objdir.mk

EMCC ?= emcc
NODE ?= node

# Needs the SDK and Node; the CI Emscripten job runs it.
all:
check:

emscripten-check:
	@mkdir -p $(SAMPLE_OBJDIR)
	$(EMCC) -O1 -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sWASM_ASYNC_COMPILATION=0 \
		--js-library ../../../os/emscripten/library_platform_emscripten.js \
		--pre-js canvas_stub.js \
		canvas_size_test.c -o $(SAMPLE_OBJDIR)/canvas-size.js
	$(NODE) $(SAMPLE_OBJDIR)/canvas-size.js

clean:
	rm -rf $(SAMPLE_OBJDIR)

.PHONY: all check clean emscripten-check
