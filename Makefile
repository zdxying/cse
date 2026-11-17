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
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer
sanitize:
	$(MAKE) clean
	$(MAKE) OPT="-O1 $(SAN)" LDFLAGS="$(SAN)" all
	EXTRA_CXXFLAGS="$(SAN)" tests/run_tests.sh

PREFIX  ?= /usr/local
DESTDIR ?=
# The public SDK is the core library plus include/cse. The FreeLB plugin
# library stays a build artifact for the shipped binaries; its headers are
# source-level and are not installed.
install: all
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/lib" \
	  "$(DESTDIR)$(PREFIX)/include/cse"
	install -m 0755 $(TARGET) $(CSEGEN) "$(DESTDIR)$(PREFIX)/bin/"
	install -m 0644 $(STATIC_LIB) "$(DESTDIR)$(PREFIX)/lib/"
	install -m 0755 $(DYNAMIC_LIB) "$(DESTDIR)$(PREFIX)/lib/"
	for h in $(HEADERS); do \
	  rel=$${h#$(SRCDIR)/}; \
	  install -D -m 0644 "$$h" "$(DESTDIR)$(PREFIX)/include/cse/$$rel"; \
	done

clean:
	rm -rf $(BUILDDIR) $(BINDIR)

# Include header dependencies last so the default goal stays `all`.
-include $(DEPS)

.PHONY: all test release install clean
