# gcc where there is one; cc otherwise (Termux on Android has clang as cc). make CC=... picks another.
CC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo cc)
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE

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

SOURCES := src/ast.c src/syntax_elixir.c src/builtins.c $(BACKEND) src/runtime.c src/library.c src/help.c src/colors.c src/history.c src/complete.c src/line_editor.c src/prompt.c src/main.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

.PHONY: all clean test sandbox

# edit_sandbox (sandbox/, also called melbox) ships with edit_lang, the way pip ships with Python.
# It has system call tables for x86-64 and ARM64, the same machines edit_lang runs on.
all: $(TARGET) sandbox

sandbox:
	$(MAKE) -C sandbox CC=$(CC)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS)

src/%.o: src/%.c src/edit.h src/builtins.h src/arm64.h src/colors.h src/prompt.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(TARGET) sandbox
	bash tests/run_tests.sh
	bash sandbox/tests/run_tests.sh

clean:
	rm -f src/*.o $(TARGET)
	$(MAKE) -C sandbox clean
