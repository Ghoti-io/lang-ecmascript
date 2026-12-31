# The suite's Makefile skeleton, taken from lang-wasm's (which came from
# color's, and that from model's). SUITE, PROJECT, the dependency block and
# the object discovery are what changed. lang-wasm's spec corpus, JIT and
# debugger gates are not this library's yet; the benchmark harness is (bench/,
# `make bench`, and the check-bench gate in `make test`).

SUITE := ghoti.io
PROJECT := lang-ecmascript

BUILD ?= release
MAJOR_VERSION := 0
MINOR_VERSION := 0.0
VERSION_MINOR_ONLY := $(word 1,$(subst ., ,$(MINOR_VERSION)))
VERSION_PATCH_ONLY := $(or $(word 2,$(subst ., ,$(MINOR_VERSION))),0)
VERSION := $(MAJOR_VERSION).$(MINOR_VERSION)

# Names this build everywhere: the .pc file, the install directory, the soname
# and the symbol token. Defaults to the major version.
BRANCH ?= -$(MAJOR_VERSION)

ifeq ($(BRANCH),-$(MAJOR_VERSION))
VERSION_STRING := $(VERSION)
else
VERSION_STRING := $(VERSION)$(BRANCH)
endif

# override: BRANCH may have come from the command line, which otherwise beats
# a plain assignment and would give a debug build the release symbol token.
ifeq ($(BUILD),debug)
    override BRANCH := $(BRANCH)-debug
    override VERSION_STRING := $(VERSION_STRING)-debug
endif

ifeq ($(BUILD),debug)
OPT_CFLAGS := -O0
else
OPT_CFLAGS := -O2
endif

BASE_NAME := lib$(SUITE)-$(PROJECT)$(BRANCH).so
LIBVER_SYMBOL := $(shell echo "ghotiio_$(PROJECT)$(BRANCH)" | sed 's/[.-]/_/g')
BASE_NAME_PREFIX := lib$(SUITE)-$(PROJECT)$(BRANCH)
SO_NAME := $(BASE_NAME).$(MAJOR_VERSION)
STATIC_TARGET := $(BASE_NAME_PREFIX).a

PKG_CONFIG_PATH_ENV := $(PKG_CONFIG_PATH)

UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S), Linux)
	OS_NAME := Linux
	LIB_EXTENSION := so
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-soname,$(SO_NAME)
	TARGET := $(SO_NAME).$(MINOR_VERSION)
	EXE_EXTENSION :=
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := linux/$(BUILD)

else ifeq ($(UNAME_S), Darwin)
	OS_NAME := Mac
	LIB_EXTENSION := dylib
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG := -Wl,-install_name,$(BASE_NAME_PREFIX).dylib
	TARGET := $(BASE_NAME_PREFIX).dylib
	EXE_EXTENSION :=
	PC_INSTALL_PATH := /usr/local/share/pkgconfig
	INCLUDE_INSTALL_PATH := /usr/local/include
	LIB_INSTALL_PATH := /usr/local/lib
	PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
	override BUILD := mac/$(BUILD)

# The Windows branches in this file were adapted from lang-wasm's and have
# not been run on a Windows host, nor has GLECMA_API's dllexport/dllimport
# switching.
else ifeq ($(findstring MINGW32_NT,$(UNAME_S)),MINGW32_NT)
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	PC_INSTALL_PATH := /mingw32/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw32/include
	LIB_INSTALL_PATH := /mingw32/lib
	BIN_INSTALL_PATH := /mingw32/bin
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win32/$(BUILD)

else ifeq ($(findstring MINGW64_NT,$(UNAME_S)),MINGW64_NT)
	OS_NAME := Windows
	LIB_EXTENSION := dll
	OS_SPECIFIC_CXX_FLAGS := -shared
	OS_SPECIFIC_LIBRARY_NAME_FLAG = -Wl,--out-implib,$(APP_DIR)/$(BASE_NAME_PREFIX).dll.a
	TARGET := $(BASE_NAME_PREFIX).dll
	EXE_EXTENSION := .exe
	PC_INSTALL_PATH := /mingw64/lib/pkgconfig
	INCLUDE_INSTALL_PATH := /mingw64/include
	LIB_INSTALL_PATH := /mingw64/lib
	BIN_INSTALL_PATH := /mingw64/bin
	PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
	PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
	override BUILD := win64/$(BUILD)

else
    $(error Unsupported OS: $(UNAME_S))
endif

ifdef PREFIX
INCLUDE_INSTALL_PATH := $(PREFIX)/include
LIB_INSTALL_PATH := $(PREFIX)/lib
BIN_INSTALL_PATH := $(PREFIX)/bin
PC_INSTALL_PATH := $(PREFIX)/share/pkgconfig
ifeq ($(OS_NAME), Windows)
PC_INCLUDE_DIR = $(shell cygpath -m $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH))
PC_LIB_DIR = $(shell cygpath -m $(LIB_INSTALL_PATH)/$(SUITE))
else
PC_INCLUDE_DIR := $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
PC_LIB_DIR := $(LIB_INSTALL_PATH)/$(SUITE)
endif
LDCONF_INSTALL_PATH :=
endif

PKG_CONFIG_LOOKUP_PATH := $(if $(PKG_CONFIG_PATH_ENV),$(PKG_CONFIG_PATH_ENV):)$(PC_INSTALL_PATH)

# -ffp-contract=off everywhere: a Number is an IEEE double whose bits the
# interpreter and compiled code must agree on, and a fused multiply-add rounds
# once where the C the interpreter is written in rounds twice.
#
# On 32-bit x86 a double is computed in SSE, not in the x87 stack, whose 80-bit
# registers round a result twice. The compiler is asked what it builds for, not
# the machine it runs on: a cross compiler and `CC="gcc -m32"` on a 64-bit host
# need the flags too (tools/check-arch-flags.sh). $1 is a compiler and the
# caller's flags for it.
arch-fp-flags = $(if $(shell $1 -dM -E -x c /dev/null 2>/dev/null | grep -w __i386__),-msse2 -mfpmath=sse)
CXX := g++
CC := cc
ARCH_FP_CFLAGS := $(call arch-fp-flags,$(CC) $(EXTRA_CFLAGS))
ARCH_FP_CXXFLAGS := $(call arch-fp-flags,$(CXX) $(EXTRA_CXXFLAGS))
CXXFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wno-error=unused-function -Wfatal-errors -std=c++20 -O1 -g -ffp-contract=off $(ARCH_FP_CXXFLAGS) $(EXTRA_CXXFLAGS)
CFLAGS := -pedantic-errors -Wall -Wextra -Werror -Wfloat-conversion -fstrict-aliasing -Wstrict-aliasing=1 -Wno-error=unused-function -Wfatal-errors -std=c17 $(OPT_CFLAGS) -g -ffp-contract=off $(ARCH_FP_CFLAGS) $(EXTRA_CFLAGS)
ifeq ($(OS_NAME), Windows)
CFLAGS += -DGLECMA_STATIC
CXXFLAGS += -DGLECMA_STATIC
endif
LIB_CFLAGS := $(CFLAGS) -fvisibility=hidden -DGLECMA_BUILD $(EXTRA_CFLAGS)
LDFLAGS := -L /usr/lib -lstdc++ -lm $(EXTRA_LDFLAGS)
ifdef PREFIX
LDFLAGS += -Wl,-rpath,$(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Windows)
export PATH := $(BIN_INSTALL_PATH):$(PATH)
endif
endif

BUILD_DIR := ./build/$(BUILD)
OBJ_DIR := $(BUILD_DIR)/objects
FLAGS_STAMP := $(OBJ_DIR)/.flags
GEN_DIR := $(BUILD_DIR)/generated
APP_DIR := $(BUILD_DIR)/apps

ifeq ($(UNAME_S), Linux)
	LIB_CFLAGS += -fPIC
endif

INCLUDE := -I include/ -I $(GEN_DIR)/ -I src/

DEPLESS_GOALS := docs docs-pdf clean fuzz-clean cloc help
ifeq ($(filter-out $(DEPLESS_GOALS),$(or $(MAKECMDGOALS),all)),)
SKIP_DEP_CHECK := 1
endif

####################################################################
# Dependencies, through pkg-config only
####################################################################

# Dependencies stay on their current major while this library's branch may
# move on its own. The debug suffix carries over, and each can be overridden.
DEPENDENCY_RELEASE_BRANCH := $(patsubst %-debug,%,$(BRANCH))
DEPENDENCY_BUILD_SUFFIX := $(if $(filter %-debug,$(BRANCH)),-debug,)
CUTIL_BRANCH ?= $(if $(filter -dev,$(DEPENDENCY_RELEASE_BRANCH)),-dev,-0)$(DEPENDENCY_BUILD_SUFFIX)
RCORE_BRANCH ?= $(if $(filter -dev,$(DEPENDENCY_RELEASE_BRANCH)),-dev,-0)$(DEPENDENCY_BUILD_SUFFIX)
CUTIL_PC ?= ghoti.io-cutil$(CUTIL_BRANCH)
RCORE_PC ?= ghoti.io-runtime-core$(RCORE_BRANCH)
UNICODE_PC ?= ghoti.io-unicode$(CUTIL_BRANCH)
REGEX_PC ?= ghoti.io-regex$(CUTIL_BRANCH)
SECURITY_PC ?= ghoti.io-security$(CUTIL_BRANCH)
MATH_PC ?= ghoti.io-math$(CUTIL_BRANCH)
LOCALE_PC ?= ghoti.io-locale$(CUTIL_BRANCH)
CHRON_PC ?= ghoti.io-chron$(CUTIL_BRANCH)
RHEAP_PC ?= ghoti.io-runtime-heap$(RCORE_BRANCH)

CUTIL_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(CUTIL_PC) 2>/dev/null)
CUTIL_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(CUTIL_PC) 2>/dev/null)
CUTIL_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(CUTIL_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifeq ($(strip $(CUTIL_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error $(CUTIL_PC) was not found by pkg-config. Build and install the suite's libraries into a prefix (the suite repository's install.sh does this in dependency order), then pass the same PREFIX here, or point PKG_CONFIG_PATH at the directory holding its .pc file. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(CUTIL_CFLAGS)

RCORE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(RCORE_PC) 2>/dev/null)
RCORE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(RCORE_PC) 2>/dev/null)
RCORE_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(RCORE_PC) 2>/dev/null && echo yes)
RCORE_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(RCORE_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(RCORE_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(RCORE_PC) was not found by pkg-config. Install runtime-core into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(RCORE_CFLAGS)

# unicode: ID_Start, ID_Continue and the space separators of the lexical
# grammar, at the one Unicode version the engine is pinned to.
UNICODE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(UNICODE_PC) 2>/dev/null)
UNICODE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(UNICODE_PC) 2>/dev/null)
UNICODE_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(UNICODE_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifeq ($(strip $(UNICODE_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error $(UNICODE_PC) was not found by pkg-config. Install unicode into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(UNICODE_CFLAGS)

# regex: the ECMAScript pattern grammar, which validates the regular expression
# literals of a program (clause 13.2.7.1), at the same Unicode version.
REGEX_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(REGEX_PC) 2>/dev/null)
REGEX_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(REGEX_PC) 2>/dev/null)
REGEX_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(REGEX_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifeq ($(strip $(REGEX_CFLAGS)),)
ifndef SKIP_DEP_CHECK
$(error $(REGEX_PC) was not found by pkg-config. Install regex into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(REGEX_CFLAGS)

# security: SHA-256, the source identity a code unit and a bytecode cache name
# their source by. The engine implements no hash of its own.
SECURITY_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(SECURITY_PC) 2>/dev/null)
SECURITY_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(SECURITY_PC) 2>/dev/null)
SECURITY_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(SECURITY_PC) 2>/dev/null && echo yes)
SECURITY_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(SECURITY_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(SECURITY_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(SECURITY_PC) was not found by pkg-config. Install security into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(SECURITY_CFLAGS)

# math: the correctly rounded decimal, radix and shortest-digit conversions and the
# arbitrary-precision integers the compiler's literals and BigInt arithmetic are
# computed with. No guest-visible number comes from the C library (check-libm).
MATH_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(MATH_PC) 2>/dev/null)
MATH_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(MATH_PC) 2>/dev/null)
MATH_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(MATH_PC) 2>/dev/null && echo yes)
MATH_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(MATH_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(MATH_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(MATH_PC) was not found by pkg-config. Install math into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(MATH_CFLAGS)

# chron: the calendar, time zones, clock, Date string forms and pattern formatter that Date is built on. The engine
# computes no date of its own.
CHRON_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(CHRON_PC) 2>/dev/null)
CHRON_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(CHRON_PC) 2>/dev/null)
CHRON_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(CHRON_PC) 2>/dev/null && echo yes)
CHRON_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(CHRON_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(CHRON_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(CHRON_PC) was not found by pkg-config. Install chron into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(CHRON_CFLAGS)

# locale: the root locale's data (number and date patterns and names, collation, and the English names of time zones),
# none of which it formats. It needs chron.
LOCALE_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(LOCALE_PC) 2>/dev/null)
LOCALE_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(LOCALE_PC) 2>/dev/null)
LOCALE_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(LOCALE_PC) 2>/dev/null && echo yes)
LOCALE_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(LOCALE_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(LOCALE_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(LOCALE_PC) was not found by pkg-config. Install locale (and chron, which it needs) into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(LOCALE_CFLAGS)

# runtime-heap: the context's one collected heap, which the engine attaches to
# and never creates; every value of the object model lives in it.
RHEAP_CFLAGS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --cflags $(RHEAP_PC) 2>/dev/null)
RHEAP_LIBS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs $(RHEAP_PC) 2>/dev/null)
RHEAP_EXISTS := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --exists $(RHEAP_PC) 2>/dev/null && echo yes)
RHEAP_LIBDIR := $(shell PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs-only-L $(RHEAP_PC) 2>/dev/null | awk '{print $$1}' | sed 's/^-L//')
ifneq ($(RHEAP_EXISTS),yes)
ifndef SKIP_DEP_CHECK
$(error $(RHEAP_PC) was not found by pkg-config. Install runtime-heap into the same PREFIX and set PKG_CONFIG_PATH. There is deliberately no sibling-checkout fallback.)
endif
endif
INCLUDE += $(RHEAP_CFLAGS)

SOURCES := $(shell find src -type f -name '*.c')
CORE_OBJECTS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SOURCES))

# The built-in image: the internal dialect (src/builtins/routines.js) compiled by glecma-mkimage, which is linked
# from the library's objects without the image, into generated C that every build variant compiles in.
IMAGE_DIALECT := src/builtins/routines.js
IMAGE_MANIFEST := src/builtins/image.manifest
IMAGE_OPTIONS ?=
IMAGE_C := $(GEN_DIR)/builtins/image_data.c
MKIMAGE := $(APP_DIR)/glecma-mkimage$(EXE_EXTENSION)
# What a cross build runs the target's programs with, an emulator and its arguments (qemu-i386 -L <sysroot>, wine):
# the image tool is one of them. Empty for a native build.
RUN_TARGET ?=
LIBOBJECTS := $(CORE_OBJECTS) $(OBJ_DIR)/builtins/image_data.o

TESTFLAGS := `PKG_CONFIG_PATH=$(PKG_CONFIG_LOOKUP_PATH) pkg-config --libs --cflags gtest`

TEST_GATES ?= check-symbols check-elements check-buffers check-storage check-calls check-aliasing check-stamps check-fp-contract check-arch-flags check-labels check-edges check-libm check-number-locale check-bench check-perf check-limit-names check-initialized check-options check-error-codes check-brands check-heap-types check-rule-codes check-data-versions check-test262 check-test262-host check-test262-exec check-test262-builtins check-builtin-scripts check-builtins check-builtin-fast check-fastinterp check-builtin-pause check-ucd-strings check-differential check-reparse check-corpus check-node-selftest check-unsupported check-stubs check-test-gates check-implementation-defined check-adversarial-matrix check-clauses check-clause-inventory check-edition-properties check-ci check-intrinsics check-catalog check-kernels check-image check-selfhost check-delegates check-reentry check-refusals check-result-mixing check-gtest-full check-planted-patches check-tsan-agents fuzz-replay check-sanitizer-build
# What `make test-full` runs beyond `make test`: the collector's torture gates, whose arms are most of the time.
TORTURE_GATES := test-torture test-mark-torture test-weak-poison

# One test binary's run is bounded (tools/run-gtest-full.sh, GTEST_FULL_TIMEOUT,
# 1800 s unless set); Valgrind runs the slow tests too, at many times the speed.
VALGRIND_TIMEOUT ?= 14400
# The sanitizers run every place of the adversarial harness, and one test of it takes them past the plain limit.
SANITIZER_TIMEOUT ?= 43200
# A torture arm collects at every point. The long suites are cut into shards (TORTURE_SHARDS_<suite>) so that no arm comes
# near this limit; an arm that reaches it hangs, or its suite has grown and wants more shards.
TORTURE_TIMEOUT ?= 1800
# Suites with a single test, which no shard divides, that comes near it. The limit ends a hang; it does not choose what is tested.
TORTURE_TIMEOUT_testBuiltinpause := 7200
TORTURE_TIMEOUT_testRealm := 7200
# Its sort comparison counts, one test, take some 1,700 s.
TORTURE_TIMEOUT_testArraybuiltins := 7200
# Its RegExp programs run some thousands of matches each.
TORTURE_TIMEOUT_testBuiltinfast := 7200
# Its sweep that replaces the properties the built-ins read, one test, takes some 1,700 s.
TORTURE_TIMEOUT_testAdversarial := 7200
# Several long tests share a shard: up to some 1,700 s beside sweeps of refusals.
TORTURE_TIMEOUT_testRun := 7200
# Its refusal at every allocation is one test of well over a thousand seconds.
TORTURE_TIMEOUT_testBignum := 7200
# Its stringifying sizes are one test of some 700 s on an idle host and many times that on a loaded one.
TORTURE_SHARDS_testRarepaths := 4
TORTURE_TIMEOUT_testRarepaths := 14400
# Fair scheduling: without it a thread that spins on another's store keeps Valgrind's one running place for long stretches.
VALGRIND_FLAGS := --fair-sched=try --leak-check=full --show-leak-kinds=definite,indirect,possible --track-origins=yes --error-exitcode=1 --suppressions=tests/valgrind.supp

# -lm again, after the archive: LDFLAGS comes before it, and a linker that takes only what is wanted when it reads
# the option (GNU ld with --as-needed, a distribution's default) has dropped libm by then.
ECMALIBRARY := -Wl,--whole-archive $(APP_DIR)/$(STATIC_TARGET) -Wl,--no-whole-archive $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS) -lm

ifeq ($(OS_NAME), Windows)
TEST_LDFLAGS := -Wl,--wrap=__mingw_fprintf
else
TEST_LDFLAGS :=
endif

TEST_PAIRS := $(shell find tests -type f -name 'test_*.cpp' 2>/dev/null | sort | while read f; do \
	echo "$$f|$$(basename "$$f" .cpp | sed 's/test_/test/; s/^test\([a-z]\)/test\U\1/')"; done)
TEST_SOURCES := $(foreach pair,$(TEST_PAIRS),$(word 1,$(subst |, ,$(pair))))
TEST_NAMES := $(foreach pair,$(TEST_PAIRS),$(word 2,$(subst |, ,$(pair))))
TEST_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))

EXAMPLE_SOURCES := $(sort $(wildcard examples/*.c))
EXAMPLE_EXECUTABLES := $(patsubst examples/%.c,$(APP_DIR)/examples/%$(EXE_EXTENSION),$(EXAMPLE_SOURCES))

TEST_LD_PATH := $(APP_DIR):$(RHEAP_LIBDIR):$(RCORE_LIBDIR):$(UNICODE_LIBDIR):$(REGEX_LIBDIR):$(SECURITY_LIBDIR):$(LOCALE_LIBDIR):$(CHRON_LIBDIR):$(MATH_LIBDIR):$(CUTIL_LIBDIR):$(LIB_INSTALL_PATH)/$(SUITE)

all: $(APP_DIR)/$(TARGET) $(APP_DIR)/$(STATIC_TARGET) ## Build shared + static libraries

TEST_DEPFILES := $(foreach pair,$(TEST_PAIRS),$(OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
DEPFILES := $(LIBOBJECTS:.o=.d) $(TEST_DEPFILES)
-include $(DEPFILES)

LIBVER_GEN := $(GEN_DIR)/ghoti.io/$(PROJECT)/libver_gen.h

.PHONY: force-libver
force-libver:

# Regenerated on every build and rewritten only on a change, so a different
# MAJOR_VERSION or BRANCH takes effect without touching the Makefile.
$(LIBVER_GEN): force-libver
	@if [ -z "$(LIBVER_SYMBOL)" ]; then \
		printf "### LIBVER_SYMBOL is empty ###\n" >&2; \
		printf "Every exported symbol would lose its version namespace.\n" >&2; \
		exit 1; \
	fi
	@mkdir -p $(@D)
	@printf '%s\n' \
		'// Generated by the Makefile from BRANCH and the version numbers. Do not edit.' \
		'#ifndef GHOTI_IO_GLECMA_LIBVER_GEN_H' \
		'#define GHOTI_IO_GLECMA_LIBVER_GEN_H' \
		'' \
		'/** The symbol namespace for this build, from the Makefile'"'"'s BRANCH. */' \
		'#define GHOTIIO_LANG_ECMASCRIPT_NAME $(LIBVER_SYMBOL)' \
		'' \
		'/** Human-readable version of this build. */' \
		'#define GHOTIIO_LANG_ECMASCRIPT_VERSION "$(VERSION_STRING)"' \
		'' \
		'/** The branch token of this build, e.g. "-0" or "-0-debug". */' \
		'#define GHOTIIO_LANG_ECMASCRIPT_BRANCH "$(BRANCH)"' \
		'' \
		'/** The same version as three integers. */' \
		'#define GHOTIIO_LANG_ECMASCRIPT_VERSION_MAJOR $(MAJOR_VERSION)' \
		'#define GHOTIIO_LANG_ECMASCRIPT_VERSION_MINOR $(VERSION_MINOR_ONLY)' \
		'#define GHOTIIO_LANG_ECMASCRIPT_VERSION_PATCH $(VERSION_PATCH_ONLY)' \
		'' \
		'#endif // GHOTI_IO_GLECMA_LIBVER_GEN_H' | tools/write-if-changed.sh $@

$(OBJ_DIR)/%.o: src/%.c $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(MKIMAGE): tools/mkimage.c $(CORE_OBJECTS) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -o $@ tools/mkimage.c $(CORE_OBJECTS) $(LDFLAGS) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS)

# The same tool built a second way (no optimization, no inlining, another object order), which check-image holds to the
# same bytes: an image that depends on how the tool was built, on an uninitialized word or on an address, differs here.
MKIMAGE_O0 := $(BUILD_DIR)/glecma-mkimage-o0$(EXE_EXTENSION)
$(MKIMAGE_O0): tools/mkimage.c $(SOURCES) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(filter-out -O2 -O3,$(LIB_CFLAGS)) -O0 -fno-inline $(INCLUDE) -o $@ tools/mkimage.c $(sort $(SOURCES)) $(LDFLAGS) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS)

$(IMAGE_C): $(MKIMAGE) $(IMAGE_DIALECT) $(IMAGE_MANIFEST)
	@mkdir -p $(@D)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(RUN_TARGET) $(MKIMAGE) --dialect $(IMAGE_DIALECT) --manifest $(IMAGE_MANIFEST) --out $@.tmp $(addprefix --enable ,$(IMAGE_OPTIONS))
	@mv $@.tmp $@

$(OBJ_DIR)/builtins/image_data.o: $(IMAGE_C) $(FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(LIB_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(APP_DIR)/$(TARGET): $(LIBOBJECTS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -shared -o $@ $^ $(LDFLAGS) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG)
ifeq ($(OS_NAME), Linux)
	@ln -f -s $(TARGET) $(APP_DIR)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(APP_DIR)/$(BASE_NAME)
endif

$(APP_DIR)/$(STATIC_TARGET): $(LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

$(OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -DGLECMA_TEST_BUILD $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

# The archive is what a test links, so it is a normal prerequisite; the
# shared library is order-only, because nothing here links it.
define test-executable-rule
TEST_OBJ_$1 := $(OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(APP_DIR)/$2$(EXE_EXTENSION): $$(TEST_OBJ_$1) $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@mkdir -p $$(@D)
	$(CXX) $(CXXFLAGS) -o $$@ $$(TEST_OBJ_$1) $(LDFLAGS) $(TEST_LDFLAGS) $(ECMALIBRARY) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

# The timing suites (tests/timing/timing_*.cpp, named timingX): ratios of
# wall-clock times, which move with the load of the host, so they are built by
# `make test` and run only by `make test-timing`, meant for a quiet host.
TIMING_PAIRS := $(shell find tests/timing -type f -name 'timing_*.cpp' 2>/dev/null | sort | while read f; do \
	echo "$$f|$$(basename "$$f" .cpp | sed 's/timing_/timing/; s/^timing\([a-z]\)/timing\U\1/')"; done)
TIMING_NAMES := $(foreach pair,$(TIMING_PAIRS),$(word 2,$(subst |, ,$(pair))))
TIMING_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TIMING_NAMES)))
-include $(foreach pair,$(TIMING_PAIRS),$(OBJ_DIR)/timing/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)

$(OBJ_DIR)/timing/%.o: tests/timing/%.cpp $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -DGLECMA_TEST_BUILD $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define timing-executable-rule
$(APP_DIR)/$2$(EXE_EXTENSION): $(OBJ_DIR)/timing/$(basename $(notdir $1)).o $(APP_DIR)/$(STATIC_TARGET) | $(APP_DIR)/$(TARGET)
	@mkdir -p $$(@D)
	$(CXX) $(CXXFLAGS) -o $$@ $(OBJ_DIR)/timing/$(basename $(notdir $1)).o $(LDFLAGS) $(TEST_LDFLAGS) $(ECMALIBRARY) $(TESTFLAGS)
endef

$(foreach pair,$(TIMING_PAIRS),\
	$(eval $(call timing-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

$(APP_DIR)/examples/%$(EXE_EXTENSION): examples/%.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(ECMALIBRARY)

.PHONY: test-timing clean cloc docs docs-pdf coverage check-symbols check-elements check-buffers check-storage check-calls check-stamps check-aliasing check-labels check-edges
.PHONY: check-libm check-fp-contract check-arch-flags check-gtest-full check-install examples bench check-bench
.PHONY: check-edition-properties check-test262-host check-test262-exec check-test262-builtins check-test262-builtins-whole check-limit-names check-initialized check-options check-error-codes check-brands check-heap-types check-rule-codes check-data-versions check-differential check-reparse check-planted check-test262 check-clauses check-intrinsics gen-intrinsics fetch-test262 fetch-ecma262
.PHONY: check-exceptions check-tail-calls check-dynamic-code check-kernels check-image check-selfhost check-delegates check-reentry check-refusals check-lazy check-result-mixing
.PHONY: check-node-date check-node-builtins check-node-numbers check-node-strings check-node-arrays check-ucd-strings fetch-ucd check-number-locale check-coroutines check-builtin-scripts check-builtins check-builtin-fast check-fastinterp check-builtin-pause check-planted-patches check-tsan-agents check-unsupported fetch-corpus check-corpus check-node-selftest check-node-differential check-node-objects fetch-node-oracle check-node-behavior
.PHONY: all install test test-full test-units test-quiet test-build test-refusals-dense test-adversarial-dense test-asan test-tsan test-valgrind test-torture test-mark-torture test-weak-poison uninstall check-sanitizer-build
.PHONY: check-exceptions check-tail-calls check-dynamic-code check-kernels check-image check-selfhost check-delegates check-reentry check-lazy check-result-mixing
.PHONY: check-node-date check-node-builtins check-node-numbers check-node-strings check-node-regexp check-node-arrays check-node-buffers check-node-collections check-ucd-strings fetch-ucd check-number-locale check-coroutines check-builtin-scripts check-builtins check-builtin-fast check-fastinterp check-builtin-pause check-planted-patches check-tsan-agents check-unsupported fetch-corpus check-corpus check-node-selftest check-node-differential check-node-objects fetch-node-oracle check-node-behavior
.PHONY: all install test test-full test-units test-quiet test-build test-asan test-tsan test-valgrind test-torture test-mark-torture test-weak-poison uninstall check-sanitizer-build
.PHONY: fuzz fuzz-campaign fuzz-clean fuzz-replay fuzz-replay-asan help

# clang accepts -Wstrict-aliasing and implements nothing, so under clang the
# probe can never be reported and the gate would fail for a reason that says
# nothing about the code. It is skipped there, by name, and only there: the gcc
# build is the instrument, and gcc without the warning armed still fails below.
ifneq ($(findstring clang,$(shell $(CC) --version 2>/dev/null)),)
check-aliasing: ## Skipped under clang, which does not implement -Wstrict-aliasing
	@printf 'check-aliasing: skipped under clang, which does not implement -Wstrict-aliasing; the gcc build is the gate\n'
else
check-aliasing: ## Fail if -Wstrict-aliasing is not armed at level 1
	@mkdir -p $(BUILD_DIR)
	@printf 'int glecma_alias_probe(float * f);\nint glecma_alias_probe(float * f) { int * i = (int *)f; *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_probe.c
	@printf 'int glecma_alias_clean(int * i);\nint glecma_alias_clean(int * i) { *i = 7; return *i; }\n' > $(BUILD_DIR)/alias_clean.c
	@probe=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_probe.c -o $(BUILD_DIR)/alias_probe.o 2>&1); \
	ctl=$$($(CC) $(CFLAGS) -Wno-error -c $(BUILD_DIR)/alias_clean.c -o $(BUILD_DIR)/alias_clean.o 2>&1); ctlrc=$$?; \
	if [ $$ctlrc -ne 0 ]; then \
		printf 'check-aliasing: the control file did not compile, so this gate is measuring nothing:\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$ctl" | grep -q 'strict-aliasing'; then \
		printf 'check-aliasing: the control file drew a strict-aliasing diagnostic, so the probe proves nothing:\n%s\n' "$$ctl" >&2; \
		exit 1; \
	fi; \
	if printf '%s' "$$probe" | grep -q 'strict-aliasing'; then \
		printf 'check-aliasing: the planted violation is reported\n'; \
		exit 0; \
	fi; \
	qout=$$($(CC) -Q --help=warnings $(CFLAGS) 2>/dev/null); qrc=$$?; \
	level=$$(printf '%s' "$$qout" | awk '/-Wstrict-aliasing=</{print $$2}'); \
	if [ $$qrc -ne 0 ] || [ -z "$$level" ]; then \
		printf 'check-aliasing: no diagnostic, and %s reports no -Wstrict-aliasing level. That is a compiler which accepts the option and implements nothing.\n' "$(CC)" >&2; \
	elif [ "$$level" = 1 ]; then \
		printf 'check-aliasing: level 1 is set and the planted store still drew no diagnostic.\n' >&2; \
	else \
		printf 'check-aliasing: CFLAGS resolves to -Wstrict-aliasing=%s; only level 1 reports this probe.\n' "$$level" >&2; \
	fi; \
	exit 1
endif

check-stamps: ## Fail if a compile rule names no flags stamp, a stamp omits a variable, or two makes at once cannot write one
	@python3 tools/check-stamps.py
	@tools/write-if-changed.sh --selftest

check-fp-contract: ## Fail if any guest-float compile flags permit contraction
	@tools/check-fp-contract.sh

check-arch-flags: ## Fail unless every compile flag set takes the SSE flags of 32-bit x86 from its compiler's target
	@CC='$(CC)' CXX='$(CXX)' MAKE='$(MAKE)' tools/check-arch-flags.sh

check-symbols: $(APP_DIR)/$(TARGET) ## Fail if any exported symbol lacks the version namespace
	@tools/check-symbols.sh $(APP_DIR)/$(TARGET) $(LIBVER_SYMBOL) .
ifeq ($(OS_NAME), Windows)
	@tools/check-symbols-pe-controls.sh $(LIBVER_SYMBOL) .
endif

check-elements: ## Fail if anything outside the element layer reaches an object's element store
	@tools/check-elements.sh .

check-buffers: ## Fail if anything outside the element layer of buffers reaches a data block's bytes
	@tools/check-buffers.sh .

check-storage: ## Fail if anything outside the object module reaches an object's storage (shapes, tables, dictionaries)
	@tools/check-storage.sh .

check-calls: ## Fail if the object model calls a function value's code (a getter, a setter, an entry)
	@tools/check-calls.sh .

check-labels: ## Fail if a public header has no @stability free label
	@tools/check-labels.sh .

check-edges: $(APP_DIR)/$(TARGET) ## Fail on a dependency outside cutil and runtime-core
	@tools/check-edges.sh --includes .
	@tools/check-edges.sh --links $(APP_DIR)

# No conversion of a number may read the C library's locale. The gate makes a locale whose decimal separator is a comma, and
# first requires the test to fail when that locale is not to be had, so that a run without it cannot pass for one with it.
check-number-locale: $(APP_DIR)/testNumber$(EXE_EXTENSION) ## Fail unless the number tests give the same answers under a comma-decimal locale
ifeq ($(OS_NAME), Linux)
	@rm -rf $(BUILD_DIR)/locales; mkdir -p $(BUILD_DIR)/locales/none
	@localedef -i de_DE -f UTF-8 $(BUILD_DIR)/locales/de_DE.UTF-8
	@if LOCPATH=$(abspath $(BUILD_DIR)/locales/none) GLECMA_REQUIRE_COMMA_LOCALE=1 LD_LIBRARY_PATH="$(TEST_LD_PATH)" \
		$< --gtest_brief=1 --gtest_filter='*CommaDecimalLocale*' >$(BUILD_DIR)/locales/control.log 2>&1; then \
		printf 'check-number-locale: the test passed with no comma-decimal locale to be had\n' >&2; exit 1; fi
	@LOCPATH=$(abspath $(BUILD_DIR)/locales) GLECMA_REQUIRE_COMMA_LOCALE=1 LD_LIBRARY_PATH="$(TEST_LD_PATH)" \
		$< --gtest_brief=1 --gtest_filter='*CommaDecimalLocale*'
	@printf 'check-number-locale: the number tests pass under de_DE.UTF-8, and fail without it\n'
else
	@printf 'check-number-locale: skipped (Linux only)\n'
endif

check-libm: $(APP_DIR)/$(TARGET) ## Fail if the library's code reaches the C library for a transcendental function, strtod or a float printf conversion
	@tools/check-libm.sh --selftest
	@tools/check-libm.sh $(OBJ_DIR) .

check-catalog: ## Fail if a row of the instruction catalog leaves a column empty, or an opcode number is reused
	@python3 tools/check-catalog.py --selftest
	@python3 tools/check-catalog.py

check-initialized: ## Fail if a local property descriptor or outcome is declared without an initializer
	@tools/check-initialized.sh .

check-limit-names: ## Fail if the limit-name registry and GLECMA_Limits disagree, or a name was removed
	@tools/check-limit-names.sh .

check-error-codes: ## Fail if an engine-raised error has no row in the table of stable codes, or the table moved
	@python3 tools/check-error-codes.py .

check-options: ## Fail if an engine option lacks its registry row, its documented values or its test
	@python3 tools/check-options.py .

check-brands: ## Fail if the list of object brands and the sources disagree
	@python3 tools/check-brands.py .

check-heap-types: ## The type gate: every heap type has snapshot and restore hooks and a torture test
	@python3 tools/check-heap-types.py .

check-rule-codes: ## Fail if the rule-code registry and GLECMA_Rule disagree, or a code was removed, renamed or renumbered
	@python3 tools/check-rule-codes.py .

# test262, the conformance gate (see documentation/design.md, "test262"). The
# corpus is fetched by tools/test262/fetch.sh (`make fetch-test262`), never by
# a gate: a gate that fetched would pass wherever there is a network and fail
# elsewhere, so a missing corpus fails and says which script to run.
T262_COMMIT := $(shell cat tools/test262/TEST262_COMMIT 2>/dev/null)
T262_ROOT := third_party/test262/$(T262_COMMIT)
T262_FEATURES ?=
T262_PENDING ?= tests/data-test262-pending.tsv
T262_ARGS ?=
T262_DRIVER := $(APP_DIR)/t262/t262_driver$(EXE_EXTENSION)
-include $(APP_DIR)/t262/t262_driver.d

$(T262_DRIVER): tests/t262/t262_driver.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -MMD -MP -MF $(@D)/t262_driver.d -o $@ $< $(LDFLAGS) $(ECMALIBRARY)

T262_EXEC := $(APP_DIR)/t262/t262_exec$(EXE_EXTENSION)
T262_EXEC_PENDING ?= tests/data-test262-exec-pending.tsv
T262_EXEC_ARGS ?=
-include $(APP_DIR)/t262/t262_exec.d

$(T262_EXEC): tests/t262/t262_exec.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -MMD -MP -MF $(@D)/t262_exec.d -o $@ $< $(LDFLAGS) $(ECMALIBRARY)

fetch-test262: ## Fetch the pinned test262 corpus (needs the network)
	@tools/test262/fetch.sh

fetch-ecma262: ## Fetch the 16th and 17th edition sources the clause concordance is built from (needs the network)
	@tools/ecma262/fetch.sh

check-test262: $(T262_DRIVER) ## The test262 parse score: pin, classification, pending ledger
	@python3 tools/test-check-test262.py
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-test262.py check \
		--root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv \
		--tags tests/data-test262-tags.tsv --pending $(T262_PENDING) \
		--driver $(T262_DRIVER) --features "$(T262_FEATURES)" $(T262_ARGS)

check-test262-host: $(T262_EXEC) ## The test host reads a test's text and no further, and no ledger row blames a text its file lacks
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-test262.py host --root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv --tags tests/data-test262-tags.tsv \
		--exec-driver $(T262_EXEC) --ledgers $(T262_EXEC_PENDING),tests/data-test262-builtins-pending.tsv,tests/data-test262-builtins-exclusions.tsv

check-test262-exec: $(T262_EXEC) ## The test262 execution score of language/: both compile modes, the ledger, the torture sample
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-test262.py execute \
		--root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv \
		--tags tests/data-test262-tags.tsv --exec-pending $(T262_EXEC_PENDING) \
		--catalog documentation/builtins-catalog.tsv --stories tests/data-test262-builtins-stories.tsv \
		--exec-driver $(T262_EXEC) --torture-stride 40 $(T262_EXEC_ARGS)

T262_BUILTINS_ARGS ?=
T262_BUILTINS_COMMON = --root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv --tags tests/data-test262-tags.tsv \
		--catalog documentation/builtins-catalog.tsv --pending tests/data-test262-builtins-pending.tsv \
		--exclusions tests/data-test262-builtins-exclusions.tsv --differences tests/data-test262-builtins-extension-differences.tsv \
		--stories tests/data-test262-builtins-stories.tsv --driver $(T262_EXEC)

check-test262-builtins: $(T262_EXEC) ## The test262 execution score of the built-ins, per directory (the started groups; every extension off)
	@python3 tools/check-test262-builtins.py --selftest
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-test262-builtins.py run $(T262_BUILTINS_COMMON) --scope commit $(T262_BUILTINS_ARGS)

check-test262-builtins-whole: $(T262_EXEC) ## The whole built-ins score at a story's close: every directory, both compile modes, the default-on run, the torture sample
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-test262-builtins.py run $(T262_BUILTINS_COMMON) --scope whole --default-run --torture-stride 40 $(T262_BUILTINS_ARGS)

check-builtin-scripts: $(T262_EXEC) ## The minimal intrinsics' own scripts (tests/data/builtins) each pass in both modes
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-builtin-scripts.sh $(T262_EXEC) $(CURDIR)

check-builtins: $(APP_DIR)/testBuiltins$(EXE_EXTENSION) ## Fail if a property table is not what a fresh realm holds, states no effect_free, or disagrees with the catalog
	@python3 tools/check-builtins.py
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltins$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltins$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }

check-builtin-fast: $(APP_DIR)/testBuiltinfast$(EXE_EXTENSION) ## Fail if a built-in's fast path and its general path end differently, or a fast path took no call
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltinfast$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltinfast$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }

check-fastinterp: $(APP_DIR)/testFastinterp$(EXE_EXTENSION) $(APP_DIR)/testAtom$(EXE_EXTENSION) ## Fail if a program ends differently with the interpreter's fast paths on and off, or a dead atom's index entry is not reused
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testFastinterp$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testFastinterp$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testAtom$(EXE_EXTENSION) --gtest_filter='AtomWeak.*' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testAtom$(EXE_EXTENSION) --gtest_filter='AtomWeak.*' 2>&1 | tail -40; exit 1; }

check-builtin-pause: $(APP_DIR)/testBuiltinpause$(EXE_EXTENSION) ## Fail if a built-in's polls do not pause and resume to the same result
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltinpause$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testBuiltinpause$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }

# The Unicode version `unicode`, `regex` and this library's pin report is one
# string. Built from the static archive like every program that calls the library.
DATA_VERSIONS := $(APP_DIR)/check-data-versions$(EXE_EXTENSION)

$(DATA_VERSIONS): tools/check-data-versions.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ $< $(LDFLAGS) $(ECMALIBRARY)

check-data-versions: $(DATA_VERSIONS) ## Fail if unicode, regex and the engine report different Unicode versions
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(DATA_VERSIONS)

check-differential: $(T262_DRIVER) ## The tree builder and the checking builder agree on every test262 pair in scope
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-differential.py \
		--root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv \
		--tags tests/data-test262-tags.tsv --driver $(T262_DRIVER)

check-ci: ## Fail if the CI workflow does not parse or names a make target the Makefile lacks
	@python3 tools/check-ci-targets.py --selftest
	@python3 tools/check-ci-targets.py

check-clause-inventory: ## Fail if a clause of 6 to 17 or the annexes has no row in the inventory, or a row names a missing test
	@python3 tools/check-clause-inventory.py --selftest
	@python3 tools/check-clause-inventory.py

check-clauses: ## Fail if the clause concordance is stale, or a cited clause is not in it
	@python3 tools/test-check-clauses.py
	@python3 tools/check-clauses.py

check-edition-properties: ## Fail if a property of an intrinsic differs from the 17th edition's text: an extra, a missing, a mis-attributed one
	@python3 tools/check-edition-properties.py --selftest
	@python3 tools/check-edition-properties.py

check-intrinsics: ## Fail if the intrinsics list, the generated enum and the 17th edition's table disagree
	@python3 tools/check-intrinsics.py

check-image: $(MKIMAGE) $(MKIMAGE_O0) $(IMAGE_C) ## Fail if the image is not reproducible across runs and across two builds of the tool, or a conditional unit is in a build without its option
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" sh tools/check-image.sh $(MKIMAGE) "$$PWD" $(IMAGE_C) $(MKIMAGE_O0)

check-selfhost: ## Fail if the internal dialect is reachable from anywhere but the image tool
	@python3 tools/check-selfhost.py

check-delegates: ## Fail if a delegate has no routine in the image, or a routine is no delegate's
	@python3 tools/check-delegates.py

check-result-mixing: ## Fail unless a GLECMA_Result and a GRCORE_Result cannot be converted into each other without a diagnostic, in both compilers
	@tools/check-result-mixing.sh $(INCLUDE)

check-reentry: ## Fail if the dispatch loop is reached from anywhere but the run entry and the nested-activation entry
	@python3 tools/check-reentry.py

check-refusals: ## Fail if a kernel, instruction, internal operation or hook has no verdict for refused memory, or a refusal is read as an answer
	@python3 tools/check-refusals.py

check-lazy: $(APP_DIR)/testLazy$(EXE_EXTENSION) ## Fail if the eager and the lazy compile disagree, a cap is not a RangeError, or a compile is not polled
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testLazy$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testLazy$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }
	@printf 'check-lazy: the lazy compile agrees with the eager one\n'

EXCEPTION_TESTS = Run.Finally*:Run.An*:Run.TheThrowSite*:Run.TheCallDepth*:Run.TheStackBytes*:Run.TheErrorCode*:Run.Throw*:Run.Memory*:Run.Exceptions*:Run.AHost*

check-exceptions: $(APP_DIR)/testRun$(EXE_EXTENSION) ## Fail if finally, the uncaught result or the throw site misbehaves
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(EXCEPTION_TESTS)' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(EXCEPTION_TESTS)' 2>&1 | tail -40; exit 1; }
	@printf 'check-exceptions: finally, the uncaught result and the throw site behave\n'

TAIL_CALL_TESTS = Run.ATail*:Run.ACallOutside*:Run.EveryAllocationOfTailCalls*

check-tail-calls: $(APP_DIR)/testRun$(EXE_EXTENSION) ## Fail if a tail call keeps its caller's frame, or a call outside a tail position drops one
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(TAIL_CALL_TESTS)' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(TAIL_CALL_TESTS)' 2>&1 | tail -40; exit 1; }
	@printf 'check-tail-calls: tail calls take constant stack, and no other call does\n'

DYNAMIC_CODE_TESTS = Run.AFrontEndCap*:Run.RunTimeText*:Run.CompilingRunTime*:Run.EachEval*:Run.EveryAllocationOfRunTimeCompiles*

check-dynamic-code: $(APP_DIR)/testRun$(EXE_EXTENSION) ## Fail if text compiled at run time misses its caps, its charge or an evaluation of its own
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(DYNAMIC_CODE_TESTS)' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='$(DYNAMIC_CODE_TESTS)' 2>&1 | tail -40; exit 1; }
	@printf 'check-dynamic-code: run-time text is capped, charged and evaluated as its own\n'

check-coroutines: $(APP_DIR)/testRun$(EXE_EXTENSION) $(APP_DIR)/testImage$(EXE_EXTENSION) ## Fail if a suspended frame is lost, leaked, mis-traced or taken into a heap image
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='Coroutines.*' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testRun$(EXE_EXTENSION) --gtest_filter='Coroutines.*' 2>&1 | tail -40; exit 1; }
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testImage$(EXE_EXTENSION) --gtest_filter='HeapImage.AnUnfinished*' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testImage$(EXE_EXTENSION) --gtest_filter='HeapImage.AnUnfinished*' 2>&1 | tail -40; exit 1; }
	@printf 'check-coroutines: suspended frames are kept, traced, let go and refused an image\n'

check-adversarial: $(APP_DIR)/testAdversarial$(EXE_EXTENSION) ## Drive every built-in with the hostile operands, the refusals, a terminate and tampered intrinsics
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testAdversarial$(EXE_EXTENSION) >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testAdversarial$(EXE_EXTENSION) 2>&1 | tail -40; exit 1; }
	@printf 'check-adversarial: every built-in held\n'

check-kernels: $(APP_DIR)/testKernels$(EXE_EXTENSION) ## Fail if a kernel polls under no entry, an entry has no row, or a row fails its adversarial operand
	@python3 tools/check-kernels.py
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testKernels$(EXE_EXTENSION) --gtest_filter='Kernels.*' >/dev/null || { LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(APP_DIR)/testKernels$(EXE_EXTENSION) --gtest_filter='Kernels.*' 2>&1 | tail -40; exit 1; }
	@printf 'check-kernels: the rows of tests/data-kernels.tsv gave their verdicts\n'

gen-intrinsics: ## Write src/realm/intrinsics.def from tools/ecma262/intrinsics.tsv
	@python3 tools/gen-intrinsics.py

check-reparse: $(T262_DRIVER) ## Every function of every test262 pair in scope reads again from its range as the same tree
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-reparse.py \
		--root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv \
		--tags tests/data-test262-tags.tsv --driver $(T262_DRIVER)

# The real-world corpus (tools/corpus/CORPUS.tsv): fetched by hash, never
# committed, like test262; a gate never fetches, so a missing corpus fails and
# names the script.
fetch-corpus: ## Fetch the pinned real-world corpus (needs the network)
	@tools/corpus/fetch.sh

check-corpus: $(T262_DRIVER) ## Every corpus file parses as its goal from UTF-8 and UTF-16, both builders agree, every function reads again equal
	@python3 -I tools/corpus/corpus.py verify
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-corpus.py --driver $(T262_DRIVER)

# The Node accept/refuse differential: the pinned oracle (tools/node-oracle/PIN)
# runs in a container, so this is not in `make test`; its comparison logic is
# (check-node-selftest). Every disagreement is classified in
# tests/data-node-differences.tsv, and one the table does not name fails it.
NODE_ORACLE_ENGINE ?= $(shell command -v podman 2>/dev/null || command -v docker 2>/dev/null)
NODE_ORACLE_IMAGE := $(shell sed -n 's/^image=//p' tools/node-oracle/PIN 2>/dev/null)
NODE_GENERATED ?= 20000

fetch-node-oracle: ## Pull the pinned Node image (needs the network)
	@test -n "$(NODE_ORACLE_ENGINE)" || { echo 'fetch-node-oracle: no podman or docker' >&2; exit 1; }
	$(NODE_ORACLE_ENGINE) pull $(NODE_ORACLE_IMAGE)

check-node-selftest: ## The differential's comparison logic and tables, offline
	@python3 tools/check-node-differential.py --selftest
	@python3 tools/test-check-node-differential.py
	@python3 tools/check-node-objects.py --selftest
	@python3 tools/check-node-behavior.py --selftest
	@python3 tools/check-node-builtins.py --selftest
	@python3 tools/check-node-numbers.py --selftest
	@python3 tools/check-node-strings.py --selftest
	@python3 tools/check-node-regexp.py --selftest
	@python3 tools/check-node-arrays.py --selftest
	@python3 tools/check-node-buffers.py --selftest
	@python3 tools/check-node-collections.py --selftest

check-node-differential: $(T262_DRIVER) ## Compare accept/refuse with the pinned Node over test262, the corpus, the fuzz seeds and generated programs
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-differential.py \
		--driver $(T262_DRIVER) --engine "$(NODE_ORACLE_ENGINE)" --generated $(NODE_GENERATED) \
		--root $(T262_ROOT) --sums tools/test262/SHA256SUMS \
		--classification tests/data-test262-classification.tsv --tags tests/data-test262-tags.tsv

# The behavior differential: generated programs of the language this milestone runs, the trace each logs under the
# pinned Node and under this library, compared (tools/check-node-behavior.py). Needs a container engine, so it is not
# in `make test`; its generator and comparison are covered offline by check-node-selftest. Proper tail calls are the
# one class Node answers differently by rule (the edition has them and V8 does not); any other difference is
# classified in tests/data-node-behavior-differences.tsv or fails.
NODE_BEHAVIOR_PROGRAMS ?= 400

check-node-builtins: $(T262_EXEC) ## Compare the built-ins (completion, descriptors, key order, getter and job order) with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-builtins.py --driver $(T262_EXEC) --root $(T262_ROOT) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_BUILTINS_PROGRAMS)

NODE_BUILTINS_PROGRAMS ?= 800

check-node-date: $(T262_EXEC) ## Compare Date (fields, setters, strings, in twelve zones) with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-date.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_DATE_DRAWS)

NODE_DATE_DRAWS ?= 2000

check-node-numbers: $(T262_EXEC) ## Compare the text of numbers, BigInt arithmetic and Math with exact arithmetic and the pinned Node (toLocaleString in the root locale)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-numbers.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_NUMBERS_ROUNDS)

NODE_NUMBERS_ROUNDS ?= 3000

check-node-strings: $(T262_EXEC) ## Compare the methods of String, localeCompare in the root locale included, with the pinned Node over generated strings
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-strings.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_STRINGS_ROUNDS)

NODE_STRINGS_ROUNDS ?= 3000

check-node-regexp: $(T262_EXEC) ## Compare RegExp over random patterns, subjects and flags with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-regexp.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_REGEXP_CASES)

NODE_REGEXP_CASES ?= 20000

check-node-arrays: $(T262_EXEC) ## Compare the methods of Array over generated receivers, callbacks and species with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-arrays.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_ARRAYS_ROUNDS)

NODE_ARRAYS_ROUNDS ?= 100

check-node-buffers: $(T262_EXEC) ## Compare programs over typed arrays, DataView and a buffer that changes under them with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-buffers.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_BUFFERS_PROGRAMS)

NODE_BUFFERS_PROGRAMS ?= 20000

check-node-collections: $(T262_EXEC) ## Compare JSON, Map, Set, WeakMap and WeakSet over generated texts, values and programs with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-collections.py --driver $(T262_EXEC) \
		--engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_COLLECTIONS_ROUNDS)

NODE_COLLECTIONS_ROUNDS ?= 3000

# Unicode's own test files, fetched by hash and never committed: an absent one fails and names the script.
fetch-ucd: ## Fetch the pinned files of the Unicode Character Database (needs the network)
	@tools/ucd/fetch.sh

check-ucd-strings: $(T262_EXEC) ## normalize and the case methods against NormalizationTest, UnicodeData and SpecialCasing, over every code point
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-ucd-strings.py --driver $(T262_EXEC)

check-node-behavior: $(T262_EXEC) ## Compare the behavior of generated programs with the pinned Node
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-behavior.py \
		--driver $(T262_EXEC) --engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_BEHAVIOR_PROGRAMS)

# The object model's Node differential: generated programs of Reflect and
# Object calls, the trace the reference model says each prints, and the pinned
# Node's (tools/check-node-objects.py). Needs a container engine, so it is not
# in `make test`; its generator is (NodeObjectPrograms) and so is its offline
# selftest (check-node-selftest). Every disagreement is classified in
# tests/data-node-object-differences.tsv.
NODE_OBJECT_PROGRAMS ?= 300

check-node-objects: $(APP_DIR)/testNodeobjects$(EXE_EXTENSION) ## Compare the object model with the pinned Node over generated programs
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-node-objects.py \
		--generator $(APP_DIR)/testNodeobjects$(EXE_EXTENSION) --engine "$(NODE_ORACLE_ENGINE)" --count $(NODE_OBJECT_PROGRAMS)

check-unsupported: ## Fail if GLECMA_ERR_UNSUPPORTED is returned for anything but a feature the build lacks or a stream operation
	@tools/check-unsupported.sh .

check-stubs: ## Fail if a stub stands in for unbuilt work, or the reason `unsupported` is reachable but from import() and import.meta
	@python3 tools/check-stubs.py --selftest
	@python3 tools/check-stubs.py

check-implementation-defined: ## Fail if a clause that leaves a choice to the implementation has no row in design.md's table and no reason
	@python3 tools/check-implementation-defined.py --selftest
	@python3 tools/check-implementation-defined.py

check-adversarial-matrix: ## Fail if a class of attack has no verdict for a built-in group, or names a test that is not there
	@python3 tools/check-adversarial-matrix.py --selftest
	@python3 tools/check-adversarial-matrix.py . $(T262_ROOT)

check-test-gates: ## Fail if a gate that holds the engine's structure is no longer part of make test
	@python3 tools/check-test-gates.py

check-planted: ## Apply each planted defect to a scratch tree; its gate must fail (slow; run before closing a change that adds a check)
	@tools/check-planted.sh

check-planted-patches: ## Fail if a registered planted defect's patch no longer applies, or the registry and the patches disagree
	@tools/check-planted-patches.sh --selftest
	@tools/check-planted-patches.sh .

check-gtest-full: ## Prove full-suite selection, zero-test rejection, the per-binary time limit, and that a failing arm is reported and counted
	@tools/run-gtest-full.sh --selftest
	@tools/check-arms.sh --selftest $(BUILD_DIR)/arms

test: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TIMING_EXECUTABLES) $(TEST_GATES) test-units ## Build and run the tests and every gate but the torture gates; what every change passes (the timing suites are built, not run)

# Every unit suite is an arm (see "The torture gates"), so the suites run beside each other. The sub-make keeps going
# past a failing arm: every suite that fails prints its log, and the status is the failure's. Then the arms are
# counted: the tests they completed are the tests the binaries list.
test-units: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Run every unit suite, many at once; the log of each one that fails is printed whole
	+@$(MAKE) --no-print-directory -k $(TORTURE_PARALLEL) unit-arms ARM_RUN=$(ARM_RUN)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-arms.sh $(ARM_DIR) unit $(TEST_EXECUTABLES)

# The refusal sweeps of tests/unit/test_refusals.cpp through every place, where `make test` takes longer strides once a
# program repeats itself.
test-refusals-dense: $(APP_DIR)/testRefusals$(EXE_EXTENSION) ## Refuse the allocations, handles and scopes of whole programs one by one
	+@GLECMA_TEST_DENSE=1 $(MAKE) --no-print-directory -k $(TORTURE_PARALLEL) $(foreach i,$(call arm-shards,testRefusals),arm-unit-testRefusals-$(i)) ARM_RUN=$(ARM_RUN)-dense
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-arms.sh $(BUILD_DIR)/arms/$(ARM_RUN)-dense unit $<

# The sweeps of tests/unit/test_adversarial.cpp through every place, where `make test` takes a spread of them.
# tools/check-dense.py fails a run that took fewer places than there are.
test-adversarial-dense: $(APP_DIR)/testAdversarial$(EXE_EXTENSION) ## Run every operand, refused step and failed allocation of the adversarial harness
	+@GLECMA_TEST_DENSE=1 $(MAKE) --no-print-directory -k $(TORTURE_PARALLEL) $(foreach i,$(call arm-shards,testAdversarial),arm-unit-testAdversarial-$(i)) ARM_RUN=$(ARM_RUN)-dense
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-arms.sh $(BUILD_DIR)/arms/$(ARM_RUN)-dense unit $<
	@python3 tools/check-dense.py $(BUILD_DIR)/arms/$(ARM_RUN)-dense testAdversarial

test-full: test $(TORTURE_GATES) test-refusals-dense test-adversarial-dense ## Everything `make test` runs, and the torture gates (needs RELOCATE_PREFIX)

test-build: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) $(TIMING_EXECUTABLES) ## Build the library and every test binary, and run nothing

test-timing: $(APP_DIR)/$(TARGET) $(TIMING_EXECUTABLES) ## Run the wall-clock ratio suites (tests/timing/); meant for a quiet host, never part of make test
	@if [ -z "$(strip $(TIMING_EXECUTABLES))" ]; then printf 'test-timing: no suite under tests/timing, so this gate measures nothing\n' >&2; exit 1; fi
	@for test_exe in $(TIMING_EXECUTABLES); do \
		printf '\n### Timing %s ###\n\n' "$$(basename $$test_exe $(EXE_EXTENSION))"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/run-gtest-full.sh $$test_exe || exit 1; \
	done

test-quiet: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Run every unit suite, many at once, starting no other once one has failed
	+@$(MAKE) --no-print-directory $(TORTURE_PARALLEL) unit-arms ARM_RUN=$(ARM_RUN)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-arms.sh $(ARM_DIR) unit $(TEST_EXECUTABLES)

# The sanitizers and the weak-slot poison run every place of the adversarial harness; test-valgrind takes the spread of
# them that `make test` takes, and test-valgrind-dense every place under Valgrind, which is some two hundred hours of one
# processor, in VALGRIND_PARTS processes. test-valgrind, test-asan and test-tsan run their suites as arms, cut into the same shards as the torture
# gates' (TORTURE_SHARDS_<suite>) and side by side, because one after another they do not finish.
test-valgrind: $(APP_DIR)/$(TARGET) $(TEST_EXECUTABLES) ## Run the tests under Valgrind
ifeq ($(OS_NAME), Linux)
	+@$(MAKE) --no-print-directory $(SANITIZER_PARALLEL) valgrind-arms ARM_RUN=$(ARM_RUN)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" tools/check-arms.sh $(ARM_DIR) valgrind $(TEST_EXECUTABLES)
else
	@printf 'Valgrind is only available on Linux\n' >&2; exit 1
endif

####################################################################
# The torture gates: every suite that makes a heap, run again with
# the heap's instruments on, under a page provider of the system's granule,
# of 16 KiB and of 64 KiB. The engine collects under no switch
# of its own: the heap acts at the GC points it declares, and each arm's report
# lists them by kind and fails when a kind that exists was not acted on
# (tools/check-gc-points.py, tests/data-gc-point-kinds.tsv).
#
# test-torture: a collection, and a move of every unpinned object, at every
# GC point, with barrier verify aborting. Relocation exists only in a
# runtime-heap built with RELOCATE=yes, installed into a prefix of its own;
# RELOCATE_PREFIX names it, and the arm loads that heap ahead of the one it
# was linked with. Without it the gate fails, and never runs unmoved.
#
# test-mark-torture: a marking step at every GC point, the store barrier
# checked against a stop-the-world mark, with barrier verify off, so a
# store that is right only under stop-the-world is caught by the interleaving
# alone.
####################################################################

# A suite makes a heap exactly when it includes the fixture that stands for the
# host, itself or through another header of tests/ (tools/torture-suites.sh);
# the front end's suites make none, and the modes would act on nothing.
TORTURE_SUITES := $(shell tools/torture-suites.sh)
TORTURE_EXECUTABLES := $(addprefix $(APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TORTURE_SUITES)))
# 0 is the system's own granule.
TORTURE_GRANULES ?= 0 16384 65536
RELOCATE_PREFIX ?=
RELOCATE_LIBDIR = $(abspath $(RELOCATE_PREFIX))/lib/$(SUITE)
TORTURE_ENV_CLEAN := env -u GRHEAP_TORTURE -u GRHEAP_VERIFY -u GRHEAP_RELOCATE -u GRHEAP_MARK_TORTURE -u GRHEAP_WEAK_POISON -u GLECMA_TEST_PAGE_GRANULE -u GLECMA_TEST_GC_REPORT

# Each gate is a set of independent arms, one a suite (or a shard of a suite) and granule, so that `make -j` runs
# them beside each other; without a -j of the caller's, the gate runs TORTURE_JOBS of them at once. An arm writes its
# output to a log of its own and prints it whole when it fails. The logs and collection-point reports of one run of
# make are under a directory of that run (ARM_RUN), so no run reads another's.
#
# TORTURE_SHARDS_<suite> cuts a long suite into that many arms, each running its share of the tests; together they run
# every test once, and the collection points they report are checked together.
TORTURE_SHARDS_testRun := 24
TORTURE_SHARDS_testBuiltinpause := 96
TORTURE_SHARDS_testKernels := 8
TORTURE_SHARDS_testProxy := 8
# Its sweeps are a test each: in 32 shards no arm holds more than one of them beside a short test.
TORTURE_SHARDS_testAdversarial := 32
TORTURE_SHARDS_testIterator := 4
TORTURE_SHARDS_testPromise := 4
TORTURE_SHARDS_testNumber := 4
TORTURE_SHARDS_testRealm := 4
TORTURE_SHARDS_testArraybuiltins := 2
TORTURE_SHARDS_testViews := 2
TORTURE_SHARDS_testCells := 8
TORTURE_SHARDS_testRefusals := 16
TORTURE_SHARDS_testLazy := 8
TORTURE_SHARDS_testTypedarray := 8
TORTURE_SHARDS_testSharedbuffer := 4
TORTURE_SHARDS_testSharedviews := 8
TORTURE_SHARDS_testAtomics := 8
TORTURE_SHARDS_testWaitasync := 12
TORTURE_SHARDS_testJson := 4
TORTURE_SHARDS_testJsonreader := 12
TORTURE_SHARDS_testBuiltinfast := 16
TORTURE_SHARDS_testRegexp_objects := 32
# Its answers from Node make a machine each, some half a minute apiece when every allocation collects, and each point of
# its sweep of refusals runs a script of hundreds of matches.
TORTURE_TIMEOUT_testRegexp_objects := 7200
# Arms at once when the caller gave no -j: one a processor, and no more than one a gigabyte of available memory.
TORTURE_JOBS ?= $(shell awk -v n="$$(nproc 2>/dev/null || echo 1)" '/^MemAvailable:/ { g = int($$2 / 1048576); if (g < n) n = g } END { print (n < 1) ? 1 : n }' /proc/meminfo 2>/dev/null || echo 1)
TORTURE_PARALLEL = $(if $(filter -j% --jobserver%,$(MAKEFLAGS)),,-j$(TORTURE_JOBS))
ARM_RUN := $(shell date +%Y%m%d-%H%M%S 2>/dev/null)
ARM_DIR = $(BUILD_DIR)/arms/$(ARM_RUN)
TORTURE_PAGE := $(shell getconf PAGESIZE 2>/dev/null)

# The arm numbers of one suite: 0, or one a shard.
arm-shards = $(if $(TORTURE_SHARDS_$(1)),$(shell seq 0 $$(($(TORTURE_SHARDS_$(1)) - 1))),0)
arm-shard-word = $(if $(TORTURE_SHARDS_$(1)),$(2)/$(TORTURE_SHARDS_$(1)),-)
granule-env = $(if $(filter 0,$(1)),,GLECMA_TEST_PAGE_GRANULE=$(1))
granule-size = $(if $(filter 0,$(1)),$(TORTURE_PAGE),$(1))

ARM_ENV_torture = GRHEAP_TORTURE=1 GRHEAP_VERIFY=1 GRHEAP_RELOCATE=1
ARM_ENV_mark = GRHEAP_MARK_TORTURE=1
ARM_LIBPATH_torture = $(RELOCATE_LIBDIR):$(TEST_LD_PATH)
ARM_LIBPATH_mark = $(TEST_LD_PATH)

# $(1) mode (torture or mark), $(2) granule, $(3) suite, $(4) shard number.
define GRANULE_ARM
.PHONY: arm-$(1)-$(2)-$(3)-$(4)
arm-$(1)-$(2)-$(3)-$(4): $(APP_DIR)/$(3)$(EXE_EXTENSION)
	@$$(TORTURE_ENV_CLEAN) $$(call granule-env,$(2)) $$(ARM_ENV_$(1)) GTEST_FULL_TIMEOUT=$$$${GTEST_FULL_TIMEOUT:-$$(or $$(TORTURE_TIMEOUT_$(3)),$$(TORTURE_TIMEOUT))} GLECMA_TEST_GC_REPORT=$$(ARM_DIR)/$(1)-$(2)-$(3)-$(4).report \
		LD_LIBRARY_PATH="$$(ARM_LIBPATH_$(1))" tools/run-arm.sh $$(ARM_DIR)/$(1)-$(2)-$(3)-$(4).log $(call arm-shard-word,$(3),$(4)) $$<

endef

# $(1) mode, $(2) granule: every arm, then the check of the collection points they reported together.
define GRANULE_CHECK
.PHONY: granule-$(1)-$(2)
granule-$(1)-$(2): $(foreach t,$(TORTURE_SUITES),$(foreach i,$(call arm-shards,$(t)),arm-$(1)-$(2)-$(t)-$(i)))
	@cat $(foreach t,$(TORTURE_SUITES),$(foreach i,$(call arm-shards,$(t)),$$(ARM_DIR)/$(1)-$(2)-$(t)-$(i).report)) 2>/dev/null >$$(ARM_DIR)/$(1)-$(2).report; \
	python3 tools/check-gc-points.py --mode $(1) --granule $(call granule-size,$(2)) --report $$(ARM_DIR)/$(1)-$(2).report --kinds tests/data-gc-point-kinds.tsv

endef

# $(1) suite, $(2) shard number.
define WEAK_ARM
.PHONY: arm-weak-$(1)-$(2)
arm-weak-$(1)-$(2): $(APP_DIR)/$(1)$(EXE_EXTENSION)
	@$$(TORTURE_ENV_CLEAN) GRHEAP_WEAK_POISON=1 GRHEAP_VERIFY=2 $$(if $$(filter testAdversarial,$(1)),GLECMA_TEST_DENSE=1) LD_LIBRARY_PATH="$$(TEST_LD_PATH)" \
		tools/run-arm.sh $$(ARM_DIR)/weak-$(1)-$(2).log $(call arm-shard-word,$(1),$(2)) $$<

endef

# $(1) suite, $(2) shard number: the suite as `make test` runs it, with none of the heap's instruments.
define UNIT_ARM
.PHONY: arm-unit-$(1)-$(2)
arm-unit-$(1)-$(2): $(APP_DIR)/$(1)$(EXE_EXTENSION)
	@LD_LIBRARY_PATH="$$(TEST_LD_PATH)" tools/run-arm.sh $$(ARM_DIR)/unit-$(1)-$(2).log $(call arm-shard-word,$(1),$(2)) $$<

endef

$(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),$(eval $(call UNIT_ARM,$(t),$(i)))))
$(foreach m,torture mark,$(foreach g,$(TORTURE_GRANULES),$(foreach t,$(TORTURE_SUITES),$(foreach i,$(call arm-shards,$(t)),$(eval $(call GRANULE_ARM,$(m),$(g),$(t),$(i)))))$(eval $(call GRANULE_CHECK,$(m),$(g)))))
$(foreach t,$(TORTURE_SUITES),$(foreach i,$(call arm-shards,$(t)),$(eval $(call WEAK_ARM,$(t),$(i)))))

.PHONY: torture-arms mark-arms weak-arms unit-arms
unit-arms: $(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),arm-unit-$(t)-$(i)))
torture-arms: $(foreach g,$(TORTURE_GRANULES),granule-torture-$(g))
mark-arms: $(foreach g,$(TORTURE_GRANULES),granule-mark-$(g))
weak-arms: $(foreach t,$(TORTURE_SUITES),$(foreach i,$(call arm-shards,$(t)),arm-weak-$(t)-$(i)))

test-torture: $(TORTURE_EXECUTABLES) ## Every heap-making suite with collection and relocation at every GC point and verify aborting, under each page granule (needs RELOCATE_PREFIX)
	@if [ -z "$(RELOCATE_PREFIX)" ]; then \
		printf 'test-torture: RELOCATE_PREFIX is not set. It names the prefix of a runtime-heap built and installed with RELOCATE=yes (make install RELOCATE=yes PREFIX=<it> in runtime-heap); without it nothing moves, and the gate would pass for the wrong reason.\n' >&2; exit 1; \
	fi
	@if [ -z "$(strip $(TORTURE_SUITES))" ]; then printf 'test-torture: no suite makes a heap, so this gate measures nothing\n' >&2; exit 1; fi
	+@$(MAKE) --no-print-directory $(TORTURE_PARALLEL) torture-arms ARM_RUN=$(ARM_RUN)

test-mark-torture: $(TORTURE_EXECUTABLES) ## Every heap-making suite with a marking step at every GC point, under each page granule
	@if [ -z "$(strip $(TORTURE_SUITES))" ]; then printf 'test-mark-torture: no suite makes a heap, so this gate measures nothing\n' >&2; exit 1; fi
	+@$(MAKE) --no-print-directory $(TORTURE_PARALLEL) mark-arms ARM_RUN=$(ARM_RUN)

test-weak-poison: $(TORTURE_EXECUTABLES) ## Every heap-making suite with weak slots poisoned in memory: a read of one that is not the weak-read entry reads a wrong word
	@if [ -z "$(strip $(TORTURE_SUITES))" ]; then printf 'test-weak-poison: no suite makes a heap, so this gate measures nothing\n' >&2; exit 1; fi
	+@$(MAKE) --no-print-directory $(TORTURE_PARALLEL) weak-arms ARM_RUN=$(ARM_RUN)

examples: $(EXAMPLE_EXECUTABLES) ## Build and run every example
	@for example in $(EXAMPLE_EXECUTABLES); do \
		printf '\n### %s ###\n\n' "$$(basename $$example)"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$example || exit 1; \
	done

####################################################################
# Benchmarks
####################################################################

BENCH_SOURCES := $(shell find bench -type f -name '*.c' 2>/dev/null | sort)
BENCH_EXECUTABLES := $(patsubst bench/%.c,$(APP_DIR)/bench/%$(EXE_EXTENSION),$(BENCH_SOURCES))
-include $(patsubst bench/%.c,$(APP_DIR)/bench/%.d,$(BENCH_SOURCES))

# The libraries after the archive that needs them: a linker that drops an unreferenced one (--as-needed) would
# otherwise lose libm, which only the engine's objects name.
$(APP_DIR)/bench/%$(EXE_EXTENSION): bench/%.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -MMD -MP -MF $(@D)/$(*F).d -o $@ $< $(ECMALIBRARY) $(LDFLAGS)

# The speed gate (tools/check-perf.py): each script of bench/perf/ run by glecma-perf-run, its instructions and the
# engine's counters an operation held to bench/perf/budgets.tsv.
PERF_RUNNER := $(APP_DIR)/glecma-perf-run$(EXE_EXTENSION)
$(PERF_RUNNER): tools/perf_run.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -MMD -MP -MF $@.d -o $@ tools/perf_run.c $(ECMALIBRARY) $(LDFLAGS)
-include $(PERF_RUNNER).d

# What the budgets are of: the compiler's own first line and the optimization level.
PERF_COMPILER = $(shell $(CC) --version | head -1 | sed 's/^[^(]*(\([^)]*\)) /\1 /'), $(OPT_CFLAGS)

check-perf: $(PERF_RUNNER) ## Fail if a case of bench/perf/ costs more than its budget, or 20% less, or its counters differ
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-perf.py --runner $(PERF_RUNNER) --compiler "$(PERF_COMPILER)"

perf-budgets: $(PERF_RUNNER) ## Rewrite bench/perf/budgets.tsv from a run (in the pinned build image)
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" python3 tools/check-perf.py --runner $(PERF_RUNNER) --compiler "$(PERF_COMPILER)" --update

bench: $(BENCH_EXECUTABLES) $(PERF_RUNNER) ## Run the benchmark harness (prints a calibration result first)
	@if [ -z "$(strip $(BENCH_EXECUTABLES))" ]; then \
		printf 'bench: no benchmark sources under bench/, so this measures nothing\n' >&2; exit 1; \
	fi
	@for b in $(BENCH_EXECUTABLES); do \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$b || exit 1; \
	done
	@printf '\nbench/perf, wall time; load %s\n' "$$(cut -d' ' -f1-3 /proc/loadavg 2>/dev/null || echo unknown)"
	@for c in bench/perf/*.js; do \
		n=$$(sed -n '1s/^\/\/ n: //p' $$c); \
		printf '%-24s ' "$$(basename $$c .js)"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $(PERF_RUNNER) --time --n $$((n * 10)) $$c | tail -1 || exit 1; \
	done

check-bench: $(BENCH_EXECUTABLES) ## Fail if bench/ is empty; build and smoke-run the harness
	@if [ -z "$(strip $(BENCH_EXECUTABLES))" ]; then \
		printf 'check-bench: no benchmark harness under bench/ (a benchmark harness is required)\n' >&2; exit 1; \
	fi
	@for b in $(BENCH_EXECUTABLES); do \
		printf '\n### Benchmark smoke %s ###\n\n' "$$(basename $$b $(EXE_EXTENSION))"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$b --smoke || exit 1; \
	done

####################################################################
# ASan + UBSan, in their own tree
####################################################################

UBSAN_CHECKS := undefined,float-cast-overflow
ASAN_UBSAN_FLAGS := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1
COV_BUILD_DIR := ./build/$(BUILD)-cov
ASAN_BUILD_DIR := ./build/$(BUILD)-asan
ASAN_OBJ_DIR := $(ASAN_BUILD_DIR)/objects
ASAN_FLAGS_STAMP := $(ASAN_OBJ_DIR)/.flags
ASAN_APP_DIR := $(ASAN_BUILD_DIR)/apps
ASAN_LIBOBJECTS := $(patsubst src/%.c,$(ASAN_OBJ_DIR)/%.o,$(SOURCES)) $(ASAN_OBJ_DIR)/builtins/image_data.o
ASAN_DEPFILES := $(ASAN_LIBOBJECTS:.o=.d) \
    $(foreach pair,$(TEST_PAIRS),$(ASAN_OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
-include $(ASAN_DEPFILES)
ASAN_ARCHIVE := $(ASAN_APP_DIR)/$(STATIC_TARGET)
ASAN_ECMALIBRARY := -Wl,--whole-archive $(ASAN_ARCHIVE) -Wl,--no-whole-archive $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS)
ASAN_CFLAGS := $(CFLAGS) $(ASAN_UBSAN_FLAGS) -DGLECMA_BUILD
ASAN_CXXFLAGS := $(CXXFLAGS) $(ASAN_UBSAN_FLAGS)
ASAN_LDFLAGS := $(LDFLAGS) $(ASAN_UBSAN_FLAGS)
ifeq ($(UNAME_S), Linux)
	ASAN_CFLAGS += -fPIC
endif

$(ASAN_OBJ_DIR)/%.o: src/%.c $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_OBJ_DIR)/builtins/image_data.o: $(IMAGE_C) $(ASAN_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(ASAN_ARCHIVE): $(ASAN_LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

$(ASAN_OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(ASAN_CXXFLAGS) -DGLECMA_TEST_BUILD $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define asan-test-executable-rule
ASAN_TEST_OBJ_$1 := $(ASAN_OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(ASAN_APP_DIR)/$2$(EXE_EXTENSION): $$(ASAN_TEST_OBJ_$1) $(ASAN_ARCHIVE)
	@mkdir -p $$(@D)
	$(CXX) $(ASAN_CXXFLAGS) -o $$@ $$(ASAN_TEST_OBJ_$1) $(ASAN_LDFLAGS) $(TEST_LDFLAGS) $(ASAN_ECMALIBRARY) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call asan-test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

ASAN_TEST_EXECUTABLES := $(addprefix $(ASAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))
ASAN_RUNTIME := $(shell $(CXX) -print-file-name=libasan.so 2>/dev/null)
ASAN_LD_PATH := $(ASAN_APP_DIR):$(RHEAP_LIBDIR):$(RCORE_LIBDIR):$(UNICODE_LIBDIR):$(REGEX_LIBDIR):$(SECURITY_LIBDIR):$(LOCALE_LIBDIR):$(CHRON_LIBDIR):$(MATH_LIBDIR):$(CUTIL_LIBDIR):$(LIB_INSTALL_PATH)/$(SUITE)
# The runtime is preloaded into the test process, never into the wrapper
# script's shell, whose own allocations LeakSanitizer would then report.
ifneq ($(findstring clang,$(shell $(CXX) --version 2>/dev/null)),)
ASAN_PRELOAD = GTEST_FULL_TEST_LD_PRELOAD= LD_PRELOAD=
else
ASAN_PRELOAD = GTEST_FULL_TEST_LD_PRELOAD="$(ASAN_RUNTIME)$${LD_PRELOAD:+:$$LD_PRELOAD}" LD_PRELOAD=
endif

test-asan: $(ASAN_TEST_EXECUTABLES) ## Build with ASan+UBSan and run the tests
	+@$(MAKE) --no-print-directory $(SANITIZER_PARALLEL) asan-arms ARM_RUN=$(ARM_RUN)
	@LD_PRELOAD= ASAN_OPTIONS=detect_leaks=0 LD_LIBRARY_PATH="$(ASAN_LD_PATH)" tools/check-arms.sh $(ARM_DIR) asan $(ASAN_TEST_EXECUTABLES)
	@$(MAKE) --no-print-directory fuzz-replay-asan
	@printf '\nASan+UBSan suite clean.\n'

####################################################################
# ThreadSanitizer, in its own tree
####################################################################

TSAN_FLAGS := -fsanitize=thread -fno-omit-frame-pointer -g -O1
TSAN_BUILD_DIR := ./build/$(BUILD)-tsan
TSAN_OBJ_DIR := $(TSAN_BUILD_DIR)/objects
TSAN_FLAGS_STAMP := $(TSAN_OBJ_DIR)/.flags
TSAN_APP_DIR := $(TSAN_BUILD_DIR)/apps
TSAN_LIBOBJECTS := $(patsubst src/%.c,$(TSAN_OBJ_DIR)/%.o,$(SOURCES)) $(TSAN_OBJ_DIR)/builtins/image_data.o
TSAN_DEPFILES := $(TSAN_LIBOBJECTS:.o=.d) \
    $(foreach pair,$(TEST_PAIRS),$(TSAN_OBJ_DIR)/tests/$(basename $(notdir $(word 1,$(subst |, ,$(pair))))).d)
-include $(TSAN_DEPFILES)
TSAN_ARCHIVE := $(TSAN_APP_DIR)/$(STATIC_TARGET)
TSAN_ECMALIBRARY := -Wl,--whole-archive $(TSAN_ARCHIVE) -Wl,--no-whole-archive $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS)
TSAN_CFLAGS := $(CFLAGS) $(TSAN_FLAGS) -DGLECMA_BUILD
TSAN_CXXFLAGS := $(CXXFLAGS) $(TSAN_FLAGS)
TSAN_LDFLAGS := $(LDFLAGS) $(TSAN_FLAGS)
ifeq ($(UNAME_S), Linux)
	TSAN_CFLAGS += -fPIC
endif

$(TSAN_OBJ_DIR)/%.o: src/%.c $(TSAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(TSAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(TSAN_OBJ_DIR)/builtins/image_data.o: $(IMAGE_C) $(TSAN_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(TSAN_CFLAGS) $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

$(TSAN_ARCHIVE): $(TSAN_LIBOBJECTS)
	@mkdir -p $(@D)
	@rm -f $@
	ar rcs $@ $^

$(TSAN_OBJ_DIR)/tests/%.o: tests/unit/%.cpp $(TSAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CXX) $(TSAN_CXXFLAGS) -DGLECMA_TEST_BUILD $(INCLUDE) -c $< -MMD -MP -MF $(@:.o=.d) -o $@

define tsan-test-executable-rule
TSAN_TEST_OBJ_$1 := $(TSAN_OBJ_DIR)/tests/$(basename $(notdir $1)).o

$(TSAN_APP_DIR)/$2$(EXE_EXTENSION): $$(TSAN_TEST_OBJ_$1) $(TSAN_ARCHIVE)
	@mkdir -p $$(@D)
	$(CXX) $(TSAN_CXXFLAGS) -o $$@ $$(TSAN_TEST_OBJ_$1) $(TSAN_LDFLAGS) $(TEST_LDFLAGS) $(TSAN_ECMALIBRARY) $(TESTFLAGS)
endef

$(foreach pair,$(TEST_PAIRS),\
	$(eval $(call tsan-test-executable-rule,$(word 1,$(subst |, ,$(pair))),$(word 2,$(subst |, ,$(pair))))))

TSAN_TEST_EXECUTABLES := $(addprefix $(TSAN_APP_DIR)/,$(addsuffix $(EXE_EXTENSION),$(TEST_NAMES)))
TSAN_RUN_ENV := GLECMA_TEST_SLOW=1 LD_PRELOAD= LD_LIBRARY_PATH="$(TSAN_APP_DIR):$(RHEAP_LIBDIR):$(RCORE_LIBDIR):$(UNICODE_LIBDIR):$(REGEX_LIBDIR):$(SECURITY_LIBDIR):$(LOCALE_LIBDIR):$(CHRON_LIBDIR):$(MATH_LIBDIR):$(CUTIL_LIBDIR):$(LIB_INSTALL_PATH)/$(SUITE)" \
	TSAN_OPTIONS="halt_on_error=1:history_size=7:second_deadlock_stack=1"

test-tsan: $(TSAN_TEST_EXECUTABLES) ## Build with TSan and run the tests (Linux only)
ifeq ($(OS_NAME), Linux)
	+@$(MAKE) --no-print-directory $(SANITIZER_PARALLEL) tsan-arms ARM_RUN=$(ARM_RUN)
	@$(TSAN_RUN_ENV) tools/check-arms.sh $(ARM_DIR) tsan $(TSAN_TEST_EXECUTABLES)
	@printf '\nTSan suite clean.\n'
else
	@printf 'ThreadSanitizer builds are only supported on Linux\n' >&2; exit 1
endif

# Every place of the adversarial harness under Valgrind, the sweeps' units shared among the parts (GLECMA_TEST_PART);
# tools/check-dense.py fails a run in which a unit was taken twice or not at all, or a place was left out.
VALGRIND_PARTS ?= 48
VALGRIND_DENSE_TIMEOUT ?= 43200
VALGRIND_PART_NUMBERS := $(shell seq 0 $$(($(VALGRIND_PARTS) - 1)))

# $(1) part number.
define VALGRIND_PART
.PHONY: arm-valgrind-dense-$(1)
arm-valgrind-dense-$(1): $(APP_DIR)/testAdversarial$(EXE_EXTENSION)
	@GLECMA_TEST_DENSE=1 GLECMA_TEST_PART=$(1)/$(VALGRIND_PARTS) GTEST_FULL_TIMEOUT=$$$${GTEST_FULL_TIMEOUT:-$(VALGRIND_DENSE_TIMEOUT)} $$(ARM_ENV_valgrind) \
		tools/run-arm.sh $$(ARM_DIR)-dense/valgrind-testAdversarial-$(1).log - $$(ARM_WRAP_valgrind) $$<

endef

$(foreach i,$(VALGRIND_PART_NUMBERS),$(eval $(call VALGRIND_PART,$(i))))

.PHONY: valgrind-dense-arms test-valgrind-dense
valgrind-dense-arms: $(addprefix arm-valgrind-dense-,$(VALGRIND_PART_NUMBERS))

test-valgrind-dense: $(APP_DIR)/testAdversarial$(EXE_EXTENSION) ## Run every place of the adversarial harness under Valgrind, in parts
	+@$(MAKE) --no-print-directory -k $(SANITIZER_PARALLEL) valgrind-dense-arms ARM_RUN=$(ARM_RUN)
	@python3 tools/check-dense.py --parts $(VALGRIND_PARTS) $(ARM_DIR)-dense testAdversarial

# The arms of test-valgrind, test-asan and test-tsan, defined here, after the trees they run are named.
# Arms at once when the caller gave no -j: half as many as the torture gates', for an instrumented arm is the larger.
SANITIZER_JOBS ?= $(shell echo $$(( ($(TORTURE_JOBS) + 1) / 2 )))
SANITIZER_PARALLEL = $(if $(filter -j% --jobserver%,$(MAKEFLAGS)),,-j$(SANITIZER_JOBS))

ARM_DENSE_asan = GLECMA_TEST_DENSE=1
ARM_DENSE_tsan = GLECMA_TEST_DENSE=1
ARM_ENV_valgrind = GLECMA_TEST_SLOW=1 LD_LIBRARY_PATH="$(TEST_LD_PATH)"
ARM_ENV_asan = $(ASAN_PRELOAD) LD_LIBRARY_PATH="$(ASAN_LD_PATH)"
ARM_ENV_tsan = $(TSAN_RUN_ENV)
ARM_LIMIT_valgrind = $(VALGRIND_TIMEOUT)
ARM_LIMIT_asan = $(SANITIZER_TIMEOUT)
ARM_LIMIT_tsan = $(SANITIZER_TIMEOUT)
ARM_WRAP_valgrind = valgrind $(VALGRIND_FLAGS)
ARM_APPS_valgrind = $(APP_DIR)
ARM_APPS_asan = $(ASAN_APP_DIR)
ARM_APPS_tsan = $(TSAN_APP_DIR)

# $(1) mode, $(2) suite, $(3) shard number.
define CHECKED_ARM
.PHONY: arm-$(1)-$(2)-$(3)
arm-$(1)-$(2)-$(3): $(ARM_APPS_$(1))/$(2)$(EXE_EXTENSION)
	@$$(if $$(filter testAdversarial,$(2)),$$(ARM_DENSE_$(1))) GTEST_FULL_TIMEOUT=$$$${GTEST_FULL_TIMEOUT:-$$(ARM_LIMIT_$(1))} $$(ARM_ENV_$(1)) \
		tools/run-arm.sh $$(ARM_DIR)/$(1)-$(2)-$(3).log $(call arm-shard-word,$(2),$(3)) $$(ARM_WRAP_$(1)) $$<

endef

$(foreach m,valgrind asan tsan,$(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),$(eval $(call CHECKED_ARM,$(m),$(t),$(i))))))

.PHONY: valgrind-arms asan-arms tsan-arms
valgrind-arms: $(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),arm-valgrind-$(t)-$(i)))
asan-arms: $(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),arm-asan-$(t)-$(i)))
tsan-arms: $(foreach t,$(TEST_NAMES),$(foreach i,$(call arm-shards,$(t)),arm-tsan-$(t)-$(i)))

# The one suite of test-tsan that `make test` also runs: agents of separate
# contexts on separate threads make realms, errors and bindings and collect
# at once, which only ThreadSanitizer can see to be wrong. One test, seconds.
TSAN_AGENTS_TEST := Agent.AgentsOnSeparateThreadsShareNothing

ifeq ($(OS_NAME), Linux)
check-tsan-agents: $(TSAN_APP_DIR)/testAgent$(EXE_EXTENSION) ## Run the separate-agents test under TSan
	@out=$$($(TSAN_RUN_ENV) timeout 600 $(TSAN_APP_DIR)/testAgent$(EXE_EXTENSION) --gtest_filter=$(TSAN_AGENTS_TEST) 2>&1); rc=$$?; \
	if [ $$rc -ne 0 ] || ! printf '%s\n' "$$out" | grep -q '^\[  PASSED  \] 1 test\.'; then \
		printf '%s\n' "$$out" >&2; \
		printf 'check-tsan-agents: %s did not pass under ThreadSanitizer (exit %s)\n' '$(TSAN_AGENTS_TEST)' "$$rc" >&2; exit 1; \
	fi; \
	printf 'check-tsan-agents: %s passed under ThreadSanitizer\n' '$(TSAN_AGENTS_TEST)'
else
check-tsan-agents: ## Run the separate-agents test under TSan
	@printf 'check-tsan-agents: ThreadSanitizer is Linux only; not run\n'
endif

####################################################################
# Fuzzing. Each tests/fuzz/fuzz_<name>.c is a libFuzzer harness (`make
# fuzz-<name>`, clang) and, with tests/fuzz/replay_main.c, a plain program
# that `make fuzz-replay` runs over every seed and every input a campaign
# once found. The replay needs no clang and no libFuzzer, so a regression a
# fuzzer caught is a failing test and not a campaign to repeat; it is part of
# `make test`, and `make test-asan` runs it again under ASan and UBSan.
####################################################################

FUZZ_SOURCES := $(wildcard tests/fuzz/fuzz_*.c)
FUZZERS := $(patsubst tests/fuzz/fuzz_%.c,%,$(FUZZ_SOURCES))
FUZZ_REPLAYS := $(foreach f,$(FUZZERS),$(APP_DIR)/fuzz/replay_$(f)$(EXE_EXTENSION))
FUZZ_INPUTS = $(shell find tests/fuzz/corpus -type f 2>/dev/null | sort)
-include $(foreach f,$(FUZZERS),$(APP_DIR)/fuzz/replay_$(f).d)

$(APP_DIR)/fuzz/replay_%$(EXE_EXTENSION): tests/fuzz/fuzz_%.c tests/fuzz/replay_main.c $(APP_DIR)/$(STATIC_TARGET) $(FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(INCLUDE) -MMD -MP -MF $(@D)/replay_$*.d -o $@ tests/fuzz/fuzz_$*.c tests/fuzz/replay_main.c $(LDFLAGS) $(ECMALIBRARY)

fuzz-replay: $(FUZZ_REPLAYS) ## Feed every corpus file once through each fuzz entry point
	@if [ -z "$(strip $(FUZZ_REPLAYS))" ] || [ -z "$(strip $(FUZZ_INPUTS))" ]; then \
		printf 'fuzz-replay: no fuzz harness or no corpus file, so this measures nothing\n' >&2; exit 1; \
	fi
	@python3 tests/fuzz/corpus-seeds.py --known $(sort $(FUZZERS))
	@find tests/fuzz/corpus -type f | sort > $(APP_DIR)/fuzz/inputs.txt
	@for r in $(FUZZ_REPLAYS); do \
		printf '\n### Fuzz replay %s ###\n' "$$(basename $$r $(EXE_EXTENSION))"; \
		LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$r @$(APP_DIR)/fuzz/inputs.txt || { printf 'fuzz-replay: %s failed\n' "$$r" >&2; exit 1; }; \
	done

# The same replay in the ASan and UBSan tree.
ASAN_FUZZ_REPLAYS := $(foreach f,$(FUZZERS),$(ASAN_APP_DIR)/fuzz/replay_$(f)$(EXE_EXTENSION))

$(ASAN_APP_DIR)/fuzz/replay_%$(EXE_EXTENSION): tests/fuzz/fuzz_%.c tests/fuzz/replay_main.c $(ASAN_ARCHIVE) $(ASAN_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(CC) $(ASAN_CFLAGS) $(INCLUDE) -o $@ tests/fuzz/fuzz_$*.c tests/fuzz/replay_main.c $(ASAN_LDFLAGS) $(ASAN_ECMALIBRARY)

fuzz-replay-asan: $(ASAN_FUZZ_REPLAYS) ## Replay the corpus under ASan and UBSan
	@if [ -z "$(strip $(ASAN_FUZZ_REPLAYS))" ] || [ -z "$(strip $(FUZZ_INPUTS))" ]; then \
		printf 'fuzz-replay-asan: no fuzz harness or no corpus file, so this measures nothing\n' >&2; exit 1; \
	fi
	@find tests/fuzz/corpus -type f | sort > $(ASAN_APP_DIR)/fuzz/inputs.txt
	@for r in $(ASAN_FUZZ_REPLAYS); do \
		printf '\n### ASan+UBSan fuzz replay %s ###\n' "$$(basename $$r $(EXE_EXTENSION))"; \
		LD_LIBRARY_PATH="$(ASAN_APP_DIR):$(RHEAP_LIBDIR):$(RCORE_LIBDIR):$(UNICODE_LIBDIR):$(REGEX_LIBDIR):$(SECURITY_LIBDIR):$(LOCALE_LIBDIR):$(CHRON_LIBDIR):$(MATH_LIBDIR):$(CUTIL_LIBDIR):$(LIB_INSTALL_PATH)/$(SUITE)" \
			$$r @$(ASAN_APP_DIR)/fuzz/inputs.txt || { printf 'fuzz-replay-asan: %s failed\n' "$$r" >&2; exit 1; }; \
	done

# The sanitizer trees are built with their own flags (-O1 and the
# instrumentation), and with -Werror a warning that only those flags raise
# fails test-asan or test-tsan while `make test` passes; that goes unseen until
# someone runs one of them, because nothing else builds those trees. So `make
# test` builds every ASan+UBSan and ThreadSanitizer test program and the
# ASan+UBSan fuzz replay programs (test-asan runs them through
# fuzz-replay-asan; that target's own run is left to test-asan), library
# objects and test objects and the link, without running them: running is
# test-asan's and test-tsan's job. test-tsan links against the plain
# dependencies in PREFIX, so the link needs nothing built with ThreadSanitizer.
# Linux only, where both sanitizers are part of the toolchain.
check-sanitizer-build: ## Fail if the ASan+UBSan or ThreadSanitizer test programs stop building
ifeq ($(OS_NAME), Linux)
check-sanitizer-build: $(ASAN_TEST_EXECUTABLES) $(ASAN_FUZZ_REPLAYS) \
		$(TSAN_TEST_EXECUTABLES)
	@printf 'The ASan+UBSan and ThreadSanitizer test programs and the ASan+UBSan fuzz replays build.\n'
else
	@printf 'check-sanitizer-build: skipped (Linux only)\n'
endif


FUZZ_CC ?= clang
FUZZ_CXX ?= clang++
FUZZ_CC_OK := $(shell which $(FUZZ_CC) 2>/dev/null)
# Undefined behaviour stops a fuzzer: a report that only prints leaves a campaign passing.
FUZZ_SAN := -fsanitize=address,$(UBSAN_CHECKS) -fno-sanitize-recover=$(UBSAN_CHECKS) -fno-omit-frame-pointer -g -O1 -fstrict-aliasing -ffp-contract=off $(call arch-fp-flags,$(FUZZ_CC))
FUZZ_LIB_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer-no-link
FUZZ_BIN_FLAGS := $(FUZZ_SAN) -fsanitize=fuzzer
FUZZ_DIR := $(BUILD_DIR)/fuzz
FUZZ_OBJ_DIR := $(FUZZ_DIR)/objects
FUZZ_FLAGS_STAMP := $(FUZZ_OBJ_DIR)/.flags
FUZZ_APP_DIR := $(FUZZ_DIR)/apps
FUZZ_OBJECTS := $(patsubst src/%.c,$(FUZZ_OBJ_DIR)/%.o,$(SOURCES)) $(FUZZ_OBJ_DIR)/builtins/image_data.o
FUZZ_CORPUS := tests/fuzz/corpus
FUZZ_TIME ?= 5

$(FUZZ_OBJ_DIR)/%.o: src/%.c $(FUZZ_FLAGS_STAMP) | $(LIBVER_GEN)
	@mkdir -p $(@D)
	$(FUZZ_CC) $(FUZZ_LIB_FLAGS) -std=c17 -fvisibility=hidden -DGLECMA_BUILD $(INCLUDE) -c $< -o $@

$(FUZZ_OBJ_DIR)/builtins/image_data.o: $(IMAGE_C) $(FUZZ_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(FUZZ_CC) $(FUZZ_LIB_FLAGS) -std=c17 -fvisibility=hidden -DGLECMA_BUILD $(INCLUDE) -c $< -o $@

define fuzz-rule
fuzz-$2: $$(FUZZ_APP_DIR)/fuzz_$2 ## Build the $2 fuzzer

$$(FUZZ_APP_DIR)/fuzz_$2: tests/fuzz/fuzz_$2.c $$(FUZZ_OBJECTS) $$(FUZZ_FLAGS_STAMP) | $(LIBVER_GEN)
	@if [ -z "$$(FUZZ_CC_OK)" ]; then \
		echo "fuzzing requires $$(FUZZ_CC)"; \
		exit 1; \
	fi
	@mkdir -p $$(@D) $$(FUZZ_CORPUS)/$2
	$$(FUZZ_CC) $$(FUZZ_BIN_FLAGS) -std=c17 $(INCLUDE) \
		-o $$@ $$< $$(FUZZ_OBJECTS) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS)

fuzz-run-$2: $$(FUZZ_APP_DIR)/fuzz_$2 ## Run the $2 fuzzer for $$(FUZZ_TIME) seconds
	@mkdir -p $$(FUZZ_CORPUS)/$2
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$(FUZZ_APP_DIR)/fuzz_$2 $$(FUZZ_CORPUS)/$2 \
		-max_total_time=$$(FUZZ_TIME) -print_final_stats=1
endef

$(foreach f,$(FUZZERS),$(eval $(call fuzz-rule,$(f),$(f))))

fuzz: $(addprefix fuzz-run-,$(FUZZERS)) ## Build and run every fuzzer briefly
ifeq ($(strip $(FUZZERS)),)
	@printf 'fuzz: no fuzzers in tests/fuzz\n' >&2; exit 1
endif

# A campaign: one harness under libFuzzer for FUZZ_CAMPAIGN_SECONDS (a day by
# default), from a scratch copy of its committed seeds, slices of the
# real-world corpus (tests/fuzz/corpus-seeds.py; `make fetch-corpus` first) and
# the dictionary of tokens. The corpus it grows, every input that crashed or
# timed out and the log (the figures at its end: the executions, the seconds,
# the coverage) are under $(FUZZ_CAMPAIGN_DIR)/<harness>/, never the committed
# seeds. An input that crashed is a regression test once it is copied to
# tests/fuzz/corpus/<harness>/ with its fix. The inputs may be large (a real
# file's slice), so -max_len is large, and a unit that runs for FUZZ_UNIT_TIMEOUT
# seconds is a finding.
FUZZ_CAMPAIGN_SECONDS ?= 86400
FUZZ_CAMPAIGN_DIR ?= $(BUILD_DIR)/fuzz-campaign
FUZZ_CAMPAIGN_SEEDS ?= 900
FUZZ_MAX_LEN ?= 65536
FUZZ_UNIT_TIMEOUT ?= 30
FUZZ_RSS_MB ?= 2048
FUZZ_DICT := tests/fuzz/ecmascript.dict

define fuzz-campaign-rule
fuzz-campaign-$2: $$(FUZZ_APP_DIR)/fuzz_$2 ## Run the $2 fuzzer for FUZZ_CAMPAIGN_SECONDS from the seeds and the corpus's slices
	@rm -rf $$(FUZZ_CAMPAIGN_DIR)/$2
	@mkdir -p $$(FUZZ_CAMPAIGN_DIR)/$2/corpus $$(FUZZ_CAMPAIGN_DIR)/$2/crashes
	@cp $$(FUZZ_CORPUS)/$2/* $$(FUZZ_CAMPAIGN_DIR)/$2/corpus/
	@python3 tests/fuzz/corpus-seeds.py $2 $$(FUZZ_CAMPAIGN_DIR)/$2/corpus --count $$(FUZZ_CAMPAIGN_SEEDS)
	@printf 'started %s, %s seconds, harness $2\n' "$$$$(date -u +%FT%TZ)" "$$(FUZZ_CAMPAIGN_SECONDS)" > $$(FUZZ_CAMPAIGN_DIR)/$2/log
	@LD_LIBRARY_PATH="$(TEST_LD_PATH)" $$(FUZZ_APP_DIR)/fuzz_$2 $$(FUZZ_CAMPAIGN_DIR)/$2/corpus \
		-dict=$$(FUZZ_DICT) -max_len=$$(FUZZ_MAX_LEN) -timeout=$$(FUZZ_UNIT_TIMEOUT) -rss_limit_mb=$$(FUZZ_RSS_MB) \
		-max_total_time=$$(FUZZ_CAMPAIGN_SECONDS) -use_value_profile=1 -print_final_stats=1 \
		-artifact_prefix=$$(FUZZ_CAMPAIGN_DIR)/$2/crashes/ >> $$(FUZZ_CAMPAIGN_DIR)/$2/log 2>&1; \
	status=$$$$?; printf 'finished %s, exit status %s\n' "$$$$(date -u +%FT%TZ)" "$$$$status" >> $$(FUZZ_CAMPAIGN_DIR)/$2/log; \
	grep -E '^(Done|stat::number_of_executed_units|stat::average_exec_per_sec|started|finished)' $$(FUZZ_CAMPAIGN_DIR)/$2/log; \
	exit $$$$status
endef

$(foreach f,$(FUZZERS),$(eval $(call fuzz-campaign-rule,$(f),$(f))))

fuzz-campaign: $(addprefix fuzz-campaign-,$(FUZZERS)) ## Every harness's campaign; `make -j<harnesses> fuzz-campaign` runs them side by side

fuzz-clean: ## Remove the fuzz build
	-@rm -rf $(FUZZ_DIR)

####################################################################
# Install
####################################################################

LDCONF_INSTALL_PATH ?= /etc/ld.so.conf.d
PC_REQUIRES := $(CUTIL_PC) $(UNICODE_PC) $(REGEX_PC) $(SECURITY_PC) $(LOCALE_PC) $(CHRON_PC) $(MATH_PC) $(RCORE_PC) $(RHEAP_PC)
PKGCONFIG_INSTALL_PATH ?= $(PC_INSTALL_PATH)

CHECK_INSTALL_PREFIX ?= $(if $(PREFIX),$(PREFIX),/usr/local)
CHECK_INSTALL_MODULE ?= ghoti.io-lang-ecmascript$(BRANCH)
check-install: ## Verify an installed consumer using pkg-config and the public umbrella header
	@tools/check-install.sh "$(CHECK_INSTALL_PREFIX)" "$(CHECK_INSTALL_MODULE)"

install: all ## Install the library
	@mkdir -p $(LIB_INSTALL_PATH)/$(SUITE)
ifeq ($(OS_NAME), Linux)
	@cp $(APP_DIR)/$(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/
	@ln -f -s $(TARGET) $(LIB_INSTALL_PATH)/$(SUITE)/$(SO_NAME)
	@ln -f -s $(SO_NAME) $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then mkdir -p $(LDCONF_INSTALL_PATH); fi
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then echo "$(LIB_INSTALL_PATH)/$(SUITE)" > $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf; fi
endif
ifeq ($(OS_NAME), Windows)
	@mkdir -p $(BIN_INSTALL_PATH) $(LIB_INSTALL_PATH)/$(SUITE)
	@cp $(APP_DIR)/$(TARGET).a $(LIB_INSTALL_PATH)/$(SUITE)/
	@cp $(APP_DIR)/$(TARGET) $(BIN_INSTALL_PATH)/
endif
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@mkdir -p $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@if [ -d include/ghoti.io ]; then \
		cp -r include/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@if [ -d $(GEN_DIR)/ghoti.io ]; then \
		cp -r $(GEN_DIR)/ghoti.io $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)/ ; \
	fi
	@mkdir -p $(PKGCONFIG_INSTALL_PATH)
	@cat pkgconfig/$(SUITE)-$(PROJECT).pc | sed 's/(SUITE)/$(SUITE)/g; s/(PROJECT)/$(PROJECT)/g; s/(BRANCH)/$(BRANCH)/g; s/(VERSION)/$(VERSION)/g; s|(PC_LIB_DIR)|$(PC_LIB_DIR)|g; s|(PC_INCLUDE_DIR)|$(PC_INCLUDE_DIR)|g; s|(REQUIRES)|$(PC_REQUIRES)|g' > $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
ifeq ($(OS_NAME), Linux)
	@if [ -n "$(LDCONF_INSTALL_PATH)" ]; then ldconfig >> /dev/null 2>&1; fi
endif
	@echo "Ghoti.io $(PROJECT)$(BRANCH) installed"

uninstall: ## Delete the installed files
ifeq ($(OS_NAME), Linux)
	@rm -f $(LIB_INSTALL_PATH)/$(SUITE)/$(BASE_NAME)*
	@rm -f $(LDCONF_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).conf
endif
	@rm -rf $(INCLUDE_INSTALL_PATH)/$(SUITE)/$(PROJECT)$(BRANCH)
	@rm -f $(PKGCONFIG_INSTALL_PATH)/$(SUITE)-$(PROJECT)$(BRANCH).pc
	@echo "Ghoti.io $(PROJECT)$(BRANCH) has been uninstalled"

docs: ## Generate documentation under docs/
	doxygen

docs-pdf: docs ## Generate the PDF manual
	cd ./docs/latex/ && make
	mv -f ./docs/latex/refman.pdf ./docs/$(SUITE)-$(PROJECT)$(BRANCH)-docs.pdf

cloc: ## Count the lines of code used in the project
	cloc src include tests Makefile

# One shell command, so the restoration runs whatever fails: --coverage
# objects left in the tree would be linked into the next ordinary build.
coverage: ## Build instrumented, run the tests, and report line coverage
	@rm -rf $(COV_BUILD_DIR)/objects/*.gcda \
		$(COV_BUILD_DIR)/objects/*/*.gcda 2> /dev/null || true
	@status=0; \
	$(MAKE) --no-print-directory test TEST_GATES= \
		BUILD_DIR=$(COV_BUILD_DIR) \
		EXTRA_CFLAGS="--coverage -O0 -fprofile-update=atomic" \
		EXTRA_LDFLAGS="--coverage" > /dev/null || status=$$?; \
	if [ $$status -eq 0 ]; then \
		tools/coverage.sh $(COV_BUILD_DIR)/objects || status=$$?; \
	else \
		printf 'coverage: the instrumented test run failed; no report\n' >&2; \
	fi; \
	exit $$status

clean: ## Remove the build directories
	-@rm -rf ./build

help: ## Display this help
	@grep -E '^[ a-zA-Z_-]+:.*?## .*$$' Makefile | sort | sed 's/\([^:]*\):.*## \(.*\)/\1:\2/' | awk -F: '{printf "%-22s %s\n", $$1, $$2}'

####################################################################
# Flag stamps. At the end so they are not the default goal.
####################################################################

.PHONY: force-flags

$(FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(LIB_CFLAGS) $(CFLAGS) $(CXXFLAGS) $(LDFLAGS) $(INCLUDE) $(ECMALIBRARY) $(RCORE_LIBS) $(RCORE_CFLAGS) $(UNICODE_LIBS) $(REGEX_LIBS) $(UNICODE_CFLAGS) $(REGEX_LIBS) $(REGEX_CFLAGS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(SECURITY_CFLAGS) $(LOCALE_CFLAGS) $(MATH_CFLAGS) $(RHEAP_LIBS) $(RHEAP_CFLAGS) $(CUTIL_LIBS) $(CUTIL_CFLAGS) $(TESTFLAGS) $(TEST_LDFLAGS) $(OS_SPECIFIC_LIBRARY_NAME_FLAG)' | tools/write-if-changed.sh $@

$(ASAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(ASAN_CFLAGS) $(ASAN_CXXFLAGS) $(ASAN_LDFLAGS) $(INCLUDE) $(ASAN_ECMALIBRARY) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS) $(TESTFLAGS) $(TEST_LDFLAGS)' | tools/write-if-changed.sh $@

$(TSAN_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(CC) $(CXX) $(TSAN_CFLAGS) $(TSAN_CXXFLAGS) $(TSAN_LDFLAGS) $(INCLUDE) $(TSAN_ECMALIBRARY) $(RHEAP_LIBS) $(RCORE_LIBS) $(UNICODE_LIBS) $(REGEX_LIBS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(CUTIL_LIBS) $(TESTFLAGS) $(TEST_LDFLAGS)' | tools/write-if-changed.sh $@

$(FUZZ_FLAGS_STAMP): force-flags
	@mkdir -p $(@D)
	@printf '%s\n' '$(FUZZ_CC) $(FUZZ_CXX) $(FUZZ_LIB_FLAGS) $(FUZZ_BIN_FLAGS) $(INCLUDE) $(RCORE_LIBS) $(RCORE_CFLAGS) $(UNICODE_LIBS) $(REGEX_LIBS) $(UNICODE_CFLAGS) $(REGEX_LIBS) $(REGEX_CFLAGS) $(SECURITY_LIBS) $(LOCALE_LIBS) $(CHRON_LIBS) $(MATH_LIBS) $(SECURITY_CFLAGS) $(LOCALE_CFLAGS) $(MATH_CFLAGS) $(RHEAP_LIBS) $(RHEAP_CFLAGS) $(CUTIL_LIBS) $(FUZZ_SAN)' | tools/write-if-changed.sh $@
