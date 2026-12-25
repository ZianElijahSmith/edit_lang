CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE
SOURCES := src/ast.c src/syntax_elixir.c src/codegen.c src/runtime.c src/main.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

.PHONY: all clean test sandbox

# edit_sandbox (sandbox/) ships with edit_lang, the way pip ships with Python.
all: $(TARGET) sandbox

sandbox:
	$(MAKE) -C sandbox

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS)

src/%.o: src/%.c src/edit.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(TARGET) sandbox
	bash tests/run_tests.sh
	bash sandbox/tests/run_tests.sh

clean:
	rm -f $(OBJECTS) $(TARGET)
	$(MAKE) -C sandbox clean
