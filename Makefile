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

SOURCES := src/ast.c src/syntax_elixir.c src/builtins.c $(BACKEND) src/runtime.c src/main.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

.PHONY: all clean test sandbox

# edit_sandbox (sandbox/) ships with edit_lang, the way pip ships with Python.
# Its seccomp filter and system call list are x86-64's, so it's built there only (for now).
all: $(TARGET) sandbox

sandbox:
ifeq ($(MACHINE),x86_64)
	$(MAKE) -C sandbox
else
	@echo "edit_sandbox: x86-64 only for now, skipped on $(MACHINE)"
endif

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS)

src/%.o: src/%.c src/edit.h src/builtins.h src/arm64.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(TARGET) sandbox
	bash tests/run_tests.sh
ifeq ($(MACHINE),x86_64)
	bash sandbox/tests/run_tests.sh
endif

clean:
	rm -f src/*.o $(TARGET)
	$(MAKE) -C sandbox clean
