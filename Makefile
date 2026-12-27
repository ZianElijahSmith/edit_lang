# Settings for this computer only, if there are any (git doesn't take this file). For example: CC_ARM64 := /opt/arm64/bin/gcc
-include local.mk

# gcc where there is one; cc otherwise (Termux on Android has clang as cc). make CC=... picks another.
CC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo cc)
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE
# The folder it's built in stays out of edit_lang, and so out of the programs that --build makes of it.
CFLAGS += -ffile-prefix-map=$(CURDIR)=.

# edit_lang has both code generators in it, codegen.c for x86-64 and arm64.c for ARM64 (a 64-bit Raspberry Pi OS, Android in Termux).
# It runs on one of those two, and --build --target makes programs for the other one. For that it needs an edit_lang for the other one:
# "make targets" makes it, with a C compiler for that processor. "make" does the same if that compiler is there.
#   Debian, Ubuntu:  sudo apt install gcc-aarch64-linux-gnu    (on ARM64: gcc-x86-64-linux-gnu)
# Another compiler:  make targets CC_ARM64=...                 (on ARM64: CC_X86_64=...)
CC_ARM64  ?= $(shell command -v aarch64-linux-gnu-gcc 2>/dev/null)
CC_X86_64 ?= $(shell command -v x86_64-linux-gnu-gcc 2>/dev/null)
MACHINE ?= $(shell uname -m)
ifeq ($(MACHINE),x86_64)
OTHER := ARM64
CC_OTHER := $(CC_ARM64)
OTHER_PACKAGE := gcc-aarch64-linux-gnu
else ifeq ($(MACHINE),aarch64)
OTHER := x86-64
CC_OTHER := $(CC_X86_64)
OTHER_PACKAGE := gcc-x86-64-linux-gnu
else
$(error edit makes x86-64 or ARM64 machine code; this machine is $(MACHINE) (a 32-bit OS on a Raspberry Pi says armv7l: install the 64-bit one))
endif

SOURCES := src/ast.c src/locations.c src/syntax_elixir.c src/builtins.c src/backend.c src/codegen.c src/arm64.c src/runtime.c src/library.c src/processes.c src/hardware.c src/table.c src/elf.c src/trace.c src/hashes.c src/file_types.c src/forensics.c src/functions.c src/decimals.c src/json.c src/patterns.c src/outside.c src/web.c src/disassemble.c src/disassemble_8bit.c src/disassemble_x86.c src/disassemble_arm.c src/disassemble_arm64.c src/own_code.c src/packages.c src/build.c src/image.c src/executable.c src/help.c src/help_details.c src/colors.c src/history.c src/complete.c src/line_editor.c src/prompt.c src/main.c
HEADERS := $(wildcard src/*.h)
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

# The other edit_lang, and its parts, which have to be compiled with the other compiler.
OTHER_TARGET := targets/edit_lang-$(OTHER)
OTHER_OBJECTS := $(SOURCES:src/%.c=targets/%.o)

# A number for the source as it is now. The two edit_langs have to be made from the same source, and --build compares their numbers.
SOURCE_ID := $(shell cat $(sort $(SOURCES) $(HEADERS)) | cksum | tr ' ' '-')

# Where "make install" puts the programs: $(PREFIX)/bin. Termux sets PREFIX itself.
# For every user of the computer: make install PREFIX=/usr/local SUDO=sudo
# (only the copying is done by sudo; the build and the tests run as you).
PREFIX ?= $(HOME)/.local
BIN_FOLDER = $(DESTDIR)$(PREFIX)/bin
TARGETS_FOLDER = $(DESTDIR)$(PREFIX)/share/edit_lang/targets
SUDO ?=

.PHONY: all targets clean test test-memory used-by sandbox install install-files uninstall

# edit_sandbox (sandbox/, also called melbox) ships with edit_lang, the way pip ships with Python.
# It has system call tables for x86-64 and ARM64, the same machines edit_lang runs on.
all: $(TARGET) sandbox $(if $(CC_OTHER),$(OTHER_TARGET))

sandbox:
	$(MAKE) -C sandbox CC=$(CC)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS) -ldl -lm

src/%.o: src/%.c $(HEADERS) Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

targets:
	@if [ -z "$(CC_OTHER)" ]; then \
	echo "There's no C compiler for $(OTHER) here. On Debian and Ubuntu: sudo apt install $(OTHER_PACKAGE)"; exit 1; fi
	@$(MAKE) --no-print-directory $(OTHER_TARGET)

$(OTHER_TARGET): $(OTHER_OBJECTS)
	$(CC_OTHER) $(CFLAGS) -o $@ $(OTHER_OBJECTS) -ldl -lm

targets/%.o: src/%.c $(HEADERS) Makefile
	@mkdir -p targets
	$(CC_OTHER) $(CFLAGS) -c -o $@ $<

# This file has the number in it, so it's compiled again when any of the source changed.
src/executable.o targets/executable.o: CFLAGS += -DEDIT_SOURCE_ID='"$(SOURCE_ID)"'
src/executable.o targets/executable.o: $(SOURCES)

test: $(TARGET) sandbox
	bash tests/run_tests.sh
	bash sandbox/tests/run_tests.sh

# The same tests with an edit_lang in which clang checks every use of memory (AddressSanitizer and UBSan). It needs clang, and it's slow.
#  - Its own signal handling is off: edit catches those signals itself, and makes error messages of them.
#  - No report of leaks: what a program has at its end goes back with the program, on purpose.
#  - Not the "function" check: it reads the 8 bytes before each function that C calls through a pointer. The functions edit makes have
#    nothing there, and at the start of a page there's no memory at all. That looked like a rare crash in list_sort(list, func).
#  - A stack of 64 MB: with the checks, each C function needs much more of it, and code nested 1,900 deep needs a lot of them.
MEMORY_CHECKS := detect_leaks=0:handle_segv=0:handle_abort=0:handle_sigfpe=0:handle_sigill=0:handle_sigbus=0:allow_user_segv_handler=1:use_sigaltstack=0
test-memory: sandbox
	clang -std=c11 -O1 -g -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize=function -DEDIT_SOURCE_ID='"$(SOURCE_ID)"' -o edit_checked $(SOURCES) -ldl -lm
	ulimit -s 65536; ASAN_OPTIONS=$(MEMORY_CHECKS) EDIT_BIN=./edit_checked bash tests/run_tests.sh

# Near the top of each source file is a line that says which files use it. This writes those lines again, from the compiled files.
# The tests tell you when it's needed: after a change, a file can use something of another one that it didn't use before.
used-by: $(TARGET)
	@python3 tests/used_by.py --write

# Builds, runs all the tests, and installs only if every test passed.
install: test
	@$(MAKE) --no-print-directory install-files

# Only the copying. "install" takes an old file or link away first, so it never writes through a link.
install-files:
	$(SUDO) mkdir -p "$(BIN_FOLDER)"
	$(SUDO) install -m 755 $(TARGET) sandbox/edit_sandbox "$(BIN_FOLDER)"
	$(SUDO) ln -sf edit_sandbox "$(BIN_FOLDER)/melbox"
	@if [ -f $(OTHER_TARGET) ]; then \
	$(SUDO) mkdir -p "$(TARGETS_FOLDER)" && $(SUDO) install -m 755 $(OTHER_TARGET) "$(TARGETS_FOLDER)" && \
	echo "Installed what edit_lang --build --target=$(OTHER) needs in $(TARGETS_FOLDER)"; fi
	@echo "Installed edit_lang, edit_sandbox and melbox in $(BIN_FOLDER)"
	@found=$$(command -v edit_lang); \
	if [ -z "$$found" ]; then echo "That folder isn't on your PATH yet. Add it: export PATH=\"$(BIN_FOLDER):\$$PATH\""; \
	elif ! [ "$$found" -ef "$(BIN_FOLDER)/edit_lang" ]; then echo "But \"edit_lang\" still runs another one, which comes first on your PATH: $$found"; fi

uninstall:
	$(SUDO) rm -f "$(BIN_FOLDER)/edit_lang" "$(BIN_FOLDER)/edit_sandbox" "$(BIN_FOLDER)/melbox" "$(TARGETS_FOLDER)/edit_lang-$(OTHER)"

clean:
	rm -f src/*.o $(TARGET) edit_checked targets/*.o $(OTHER_TARGET)
	$(MAKE) -C sandbox clean
