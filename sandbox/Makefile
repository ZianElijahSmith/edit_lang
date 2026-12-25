CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -D_GNU_SOURCE
SOURCES := src/main.c src/check.c src/run.c src/system_call_names.c
# check reads edit code with edit's own parser
EDIT_PARSER := ../src/syntax_elixir.c ../src/ast.c
TARGET := edit_sandbox

.PHONY: all clean test

all: $(TARGET)

$(TARGET): $(SOURCES) $(EDIT_PARSER) src/sandbox.h ../src/edit.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(EDIT_PARSER)

test: $(TARGET)
	bash tests/run_tests.sh

clean:
	rm -f $(TARGET)
