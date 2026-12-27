CC ?= cc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O1 -g -D_GNU_SOURCE
SOURCES := src/main.c src/check.c src/run.c src/system_call_names.c
# check reads edit code with edit's own parser
EDIT_PARSER := ../src/syntax_elixir.c ../src/ast.c ../src/locations.c
TARGET := edit_sandbox
# melbox is edit_lang's other name for the sandbox (after Mel Kaye): the same program
ALIAS := melbox

.PHONY: all clean test

all: $(TARGET) $(ALIAS)

$(TARGET): $(SOURCES) $(EDIT_PARSER) src/sandbox.h ../src/edit.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(EDIT_PARSER)

$(ALIAS): $(TARGET)
	ln -sf $(TARGET) $(ALIAS)

test: $(TARGET) $(ALIAS)
	bash tests/run_tests.sh

clean:
	rm -f $(TARGET) $(ALIAS)
