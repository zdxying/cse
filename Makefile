CXX      := g++
OPT      ?= -O0
CXXFLAGS := -std=c++17 -Wall -Wextra -g $(OPT) -Isrc -MMD -MP
LDFLAGS  ?=
SRCDIR   := src
PLUGDIR  := plugins
BUILDDIR := build
BINDIR   := bin

# Core library: src/ only. The FreeLB plugin is archived separately, so the
# core artifact carries no plugin object.
CORE_SOURCES := $(shell find $(SRCDIR) -name '*.cpp')
# FreeLB plugin: everything under plugins/ except the two program entry points.
PLUGIN_SOURCES := $(filter-out $(PLUGDIR)/freelb/cse_main.cpp $(PLUGDIR)/freelb/ur_emit_main.cpp, $(shell find $(PLUGDIR) -name '*.cpp'))

# Map source paths to object paths: src/foo/bar.o -> build/foo/bar.o, plugins/freelb/baz.o -> build/plugins/freelb/baz.o
CORE_OBJECTS := $(patsubst %.cpp,$(BUILDDIR)/%.o,$(CORE_SOURCES))
PLUGIN_OBJECTS := $(patsubst %.cpp,$(BUILDDIR)/%.o,$(PLUGIN_SOURCES))
PIC_CORE_OBJECTS := $(patsubst %.cpp,$(BUILDDIR)/%.pic.o,$(CORE_SOURCES))

# Headers installed under include/cse/; the tree keeps `src/`'s layout so the
# headers' relative includes keep resolving.
HEADERS := $(shell find $(SRCDIR) -name '*.h')

# Auto-generated header dependencies (so header edits trigger rebuilds)
DEPS := $(CORE_OBJECTS:.o=.d) $(PLUGIN_OBJECTS:.o=.d) $(PIC_CORE_OBJECTS:.o=.d) \
        $(BUILDDIR)/$(PLUGDIR)/freelb/cse_main.d \
        $(BUILDDIR)/$(PLUGDIR)/freelb/ur_emit_main.d

# Targets
STATIC_LIB  := $(BINDIR)/libcse.a
DYNAMIC_LIB := $(BINDIR)/libcse.so
PLUGIN_LIB  := $(BINDIR)/libcse_freelb.a
TARGET      := $(BINDIR)/cse
CSEGEN      := $(BINDIR)/csegen

all: $(STATIC_LIB) $(DYNAMIC_LIB) $(PLUGIN_LIB) $(TARGET) $(CSEGEN)

# Core static library: src/ objects only.
$(STATIC_LIB): $(CORE_OBJECTS)
	@mkdir -p $(BINDIR)
	ar rcs $@ $^

# Core shared library: src/ objects only.
$(DYNAMIC_LIB): $(PIC_CORE_OBJECTS)
	@mkdir -p $(BINDIR)
	$(CXX) $(LDFLAGS) -shared -o $@ $^

# FreeLB plugin library: plugin objects only, no core duplicates.
$(PLUGIN_LIB): $(PLUGIN_OBJECTS)
	@mkdir -p $(BINDIR)
	ar rcs $@ $^

# Executable (statically linked core + plugin)
$(TARGET): $(BUILDDIR)/$(PLUGDIR)/freelb/cse_main.o $(PLUGIN_LIB) $(STATIC_LIB)
	@mkdir -p $(BINDIR)
	$(CXX) $(LDFLAGS) $(BUILDDIR)/$(PLUGDIR)/freelb/cse_main.o $(PLUGIN_LIB) $(STATIC_LIB) -o $@

# FreeLB .ur.h generator (statically linked core + plugin)
$(CSEGEN): $(BUILDDIR)/$(PLUGDIR)/freelb/ur_emit_main.o $(PLUGIN_LIB) $(STATIC_LIB)
	@mkdir -p $(BINDIR)
	$(CXX) $(LDFLAGS) $(BUILDDIR)/$(PLUGDIR)/freelb/ur_emit_main.o $(PLUGIN_LIB) $(STATIC_LIB) -o $@

# Normal objects (for static lib and main.o)
$(BUILDDIR)/$(SRCDIR)/%.o: $(SRCDIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILDDIR)/$(PLUGDIR)/%.o: $(PLUGDIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# PIC objects (for dynamic lib)
$(BUILDDIR)/$(SRCDIR)/%.pic.o: $(SRCDIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -fPIC -c $< -o $@

test: all
	@tests/run_tests.sh

# Optimized rebuild. Kept separate so the default build stays debug-friendly.
release:
	$(MAKE) clean
	$(MAKE) OPT=-O2 all

# Sanitized build + full test run (ASan/UBSan). The sanitizer flags go into OPT
# (compile), LDFLAGS (link) and EXTRA_CXXFLAGS (the verifiers run_tests.sh
# compiles). Uses its own clean build; never mixes with the normal objects.
#
# -fno-sanitize-recover=undefined makes UBSan abort on the first finding instead
# of printing a warning and continuing, so `make sanitize` actually fails; the
# runtime options repeat that for binaries built without the compile flag.
SAN := -fsanitize=address,undefined -fno-sanitize-recover=undefined \
       -fno-omit-frame-pointer
sanitize:
	$(MAKE) clean
	$(MAKE) OPT="-O1 $(SAN)" LDFLAGS="$(SAN)" all
	UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1" \
	ASAN_OPTIONS="detect_leaks=1" \
	EXTRA_CXXFLAGS="$(SAN)" tests/run_tests.sh

PREFIX  ?= /usr/local
DESTDIR ?=
CSE_VERSION ?= 0.1.0
# The public SDK is the core library plus include/cse and the cse-config /
# pkg-config metadata. The FreeLB plugin library stays a build artifact for the
# shipped binaries; its headers are source-level and are not installed.
install: all
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/lib" \
	  "$(DESTDIR)$(PREFIX)/include/cse" "$(DESTDIR)$(PREFIX)/lib/pkgconfig"
	install -m 0755 $(TARGET) $(CSEGEN) "$(DESTDIR)$(PREFIX)/bin/"
	install -m 0644 $(STATIC_LIB) "$(DESTDIR)$(PREFIX)/lib/"
	install -m 0755 $(DYNAMIC_LIB) "$(DESTDIR)$(PREFIX)/lib/"
	for h in $(HEADERS); do \
	  rel=$${h#$(SRCDIR)/}; \
	  install -D -m 0644 "$$h" "$(DESTDIR)$(PREFIX)/include/cse/$$rel"; \
	done
	@printf '%s\n' \
	  '#!/bin/sh' \
	  '# Compile and link flags for the installed CSE core SDK.' \
	  'prefix=$$(CDPATH= cd -- "$$(dirname -- "$$0")/.." && pwd)' \
	  'if [ "$$#" -eq 0 ]; then' \
	  '  echo "usage: cse-config [--cflags|--libs|--version|--prefix]" >&2' \
	  '  exit 1' \
	  'fi' \
	  'want_cflags=0; want_libs=0' \
	  'for arg in "$$@"; do' \
	  '  case "$$arg" in' \
	  '    --cflags) want_cflags=1 ;;' \
	  '    --libs) want_libs=1 ;;' \
	  '    --version) echo "$(CSE_VERSION)"; exit 0 ;;' \
	  '    --prefix) echo "$$prefix"; exit 0 ;;' \
	  '    --exists) ;;' \
	  '    -h|--help) echo "usage: cse-config [--cflags|--libs|--version|--prefix]" >&2; exit 0 ;;' \
	  '    *) echo "cse-config: unknown option: $$arg" >&2; exit 1 ;;' \
	  '  esac' \
	  'done' \
	  'if [ "$$want_cflags" -eq 1 ]; then echo "-I$$prefix/include/cse"; fi' \
	  'if [ "$$want_libs" -eq 1 ]; then echo "-L$$prefix/lib -lcse"; fi' \
	  'exit 0' \
	  > "$(DESTDIR)$(PREFIX)/bin/cse-config"
	@chmod 0755 "$(DESTDIR)$(PREFIX)/bin/cse-config"
	@printf '%s\n' \
	  'prefix=$(PREFIX)' \
	  'exec_prefix=$${prefix}' \
	  'libdir=$${exec_prefix}/lib' \
	  'includedir=$${prefix}/include/cse' \
	  '' \
	  'Name: cse' \
	  'Description: Standalone C++ common-subexpression-elimination optimizer' \
	  'Version: $(CSE_VERSION)' \
	  'Cflags: -I$${includedir}' \
	  'Libs: -L$${libdir} -lcse' \
	  > "$(DESTDIR)$(PREFIX)/lib/pkgconfig/cse.pc"

clean:
	rm -rf $(BUILDDIR) $(BINDIR)

# Include header dependencies last so the default goal stays `all`.
-include $(DEPS)

.PHONY: all test release install clean
