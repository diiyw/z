CC ?= cc
CFLAGS ?= -O2 -g
WARN = -std=c11 -Wall -Wextra -Wpedantic
COMMON = src/target.c src/support.c src/lexer.c src/parser.c src/types.c \
          src/codegen/ir.c src/codegen/module.c src/codegen/expr.c \
          src/codegen/calls.c src/codegen/stmt.c
SOURCES = src/main.c src/host.c $(COMMON)
HEADERS = src/z.h src/lexer.h src/target.h src/codegen/gen.h
LSP_SOURCES = src/lsp/server.c src/lsp/json.c src/lsp/document.c src/lsp/index.c \
              src/lsp/features.c $(COMMON)
LSP_HEADERS = src/lsp/lsp.h src/lsp/json.h src/lsp/index.h
PYTHON ?= python3
EMBED = build/embedded.c
MACHINE := $(shell $(CC) -dumpmachine)
ifneq (,$(or $(findstring mingw,$(MACHINE)),$(findstring windows,$(MACHINE))))
Z ?= z.exe
LSP ?= z-lsp.exe
WINFLAGS = -municode
else
Z ?= z
LSP ?= z-lsp
endif

.PHONY: all lsp test test-lsp test-objects test-cross sanitize clean
all: $(Z) $(LSP)
lsp: $(LSP)

$(Z): $(SOURCES) $(HEADERS) src/host.h $(EMBED)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(SOURCES) $(EMBED) $(WINFLAGS) $(LDFLAGS) -o $@

$(LSP): $(LSP_SOURCES) $(HEADERS) $(LSP_HEADERS) $(EMBED)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LSP_SOURCES) $(EMBED) $(LDFLAGS) -o $@

# Keep the compiler relocatable without requiring a separate resource folder.
$(EMBED): src/codegen/prelude.ll runtime/z.c Makefile
	@mkdir -p build
	@{ echo 'const char z_prelude[] = {'; \
	   od -An -v -td1 src/codegen/prelude.ll | awk '{for(i=1;i<=NF;i++) printf "%d,", $$i; print ""}'; \
	   echo '0};'; echo 'const char z_runtime[] = {'; \
	   od -An -v -td1 runtime/z.c | awk '{for(i=1;i<=NF;i++) printf "%d,", $$i; print ""}'; \
	   echo '0};'; } > $@.tmp
	@mv $@.tmp $@

test: $(Z) test-lsp
	sh tests/test.sh ./$(Z)
	sh tests/targets.sh ./$(Z) ir

test-lsp: $(LSP)
	$(PYTHON) tests/lsp.py "$(abspath $(LSP))"

test-objects: $(Z)
	sh tests/targets.sh ./$(Z) object

test-cross: $(Z)
	sh tests/targets.sh ./$(Z) link

sanitize: $(SOURCES) $(LSP_SOURCES) $(HEADERS) $(LSP_HEADERS) src/host.h $(EMBED)
	clang $(WARN) -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined \
	    $(SOURCES) $(EMBED) -o build/z-sanitize
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 sh tests/test.sh ./build/z-sanitize
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 sh tests/targets.sh ./build/z-sanitize ir
	clang $(WARN) -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined \
	    $(LSP_SOURCES) $(EMBED) -o build/z-lsp-sanitize
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $(PYTHON) tests/lsp.py ./build/z-lsp-sanitize

clean:
	@for f in $(Z) $(LSP) $(EMBED) build/z-sanitize build/z-lsp-sanitize; do if test -f "$$f"; then unlink "$$f"; fi; done
