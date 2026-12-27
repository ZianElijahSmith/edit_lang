# gcc where there is one; cc otherwise (Termux on Android has clang as cc). make CC=... picks another.
CC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo cc)
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE
# The folder it's built in stays out of edit_lang, and so out of the programs that --build makes of it.
CFLAGS += -ffile-prefix-map=$(CURDIR)=.

# One machine code backend, for the machine edit_lang is built for:
# codegen.c for x86-64, arm64.c for ARM64 (a 64-bit Raspberry Pi OS, Android in Termux).
MACHINE ?= $(shell uname -m)
ifeq ($(MACHINE),x86_64)
BACKEND := src/codegen.c
else ifeq ($(MACHINE),aarch64)
BACKEND := src/arm64.c
else
$(error edit makes x86-64 or ARM64 machine code; this machine is $(MACHINE) (a 32-bit OS on a Raspberry Pi says armv7l: install the 64-bit one))
endif

SOURCES := src/ast.c src/locations.c src/syntax_elixir.c src/builtins.c $(BACKEND) src/runtime.c src/library.c src/processes.c src/hardware.c src/table.c src/elf.c src/trace.c src/hashes.c src/file_types.c src/forensics.c src/functions.c src/decimals.c src/json.c src/web.c src/disassemble.c src/disassemble_8bit.c src/disassemble_x86.c src/disassemble_arm.c src/disassemble_arm64.c src/own_code.c src/packages.c src/build.c src/help.c src/help_details.c src/colors.c src/history.c src/complete.c src/line_editor.c src/prompt.c src/main.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

# Where "make install" puts the programs: $(PREFIX)/bin. Termux sets PREFIX itself.
# For every user of the computer: make install PREFIX=/usr/local SUDO=sudo
# (only the copying is done by sudo; the build and the tests run as you).
PREFIX ?= $(HOME)/.local
BIN_FOLDER = $(DESTDIR)$(PREFIX)/bin
SUDO ?=

.PHONY: all clean test test-memory sandbox install install-files uninstall

# edit_sandbox (sandbox/, also called melbox) ships with edit_lang, the way pip ships with Python.
# It has system call tables for x86-64 and ARM64, the same machines edit_lang runs on.
all: $(TARGET) sandbox

sandbox:
	$(MAKE) -C sandbox CC=$(CC)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS) -ldl -lm

src/%.o: src/%.c src/edit.h src/builtins.h src/arm64.h src/colors.h src/prompt.h src/web.h src/disassemble.h src/own_code.h src/packages.h src/build.h src/hashes.h src/file_types.h Makefile
	$(CC) $(CFLAGS) -c -o $@ $<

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
	clang -std=c11 -O1 -g -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize=function -o edit_checked $(SOURCES) -ldl -lm
	ulimit -s 65536; ASAN_OPTIONS=$(MEMORY_CHECKS) EDIT_BIN=./edit_checked bash tests/run_tests.sh

# Builds, runs all the tests, and installs only if every test passed.
install: test
	@$(MAKE) --no-print-directory install-files

# Only the copying. "install" takes an old file or link away first, so it never writes through a link.
install-files:
	$(SUDO) mkdir -p "$(BIN_FOLDER)"
	$(SUDO) install -m 755 $(TARGET) sandbox/edit_sandbox "$(BIN_FOLDER)"
	$(SUDO) ln -sf edit_sandbox "$(BIN_FOLDER)/melbox"
	@echo "Installed edit_lang, edit_sandbox and melbox in $(BIN_FOLDER)"
	@found=$$(command -v edit_lang); \
	if [ -z "$$found" ]; then echo "That folder isn't on your PATH yet. Add it: export PATH=\"$(BIN_FOLDER):\$$PATH\""; \
	elif ! [ "$$found" -ef "$(BIN_FOLDER)/edit_lang" ]; then echo "But \"edit_lang\" still runs another one, which comes first on your PATH: $$found"; fi

uninstall:
	$(SUDO) rm -f "$(BIN_FOLDER)/edit_lang" "$(BIN_FOLDER)/edit_sandbox" "$(BIN_FOLDER)/melbox"

clean:
	rm -f src/*.o $(TARGET) edit_checked
	$(MAKE) -C sandbox clean
