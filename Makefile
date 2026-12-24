CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE
SOURCES := src/ast.c src/syntax_elixir.c src/codegen.c src/runtime.c src/main.c
OBJECTS := $(SOURCES:.c=.o)
TARGET := edit_lang

.PHONY: all clean test

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS)

src/%.o: src/%.c src/edit.h
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(TARGET)
	bash tests/run_tests.sh

clean:
	rm -f $(OBJECTS) $(TARGET)
