/* What everything is: the text behind :help, and the hints in error messages. tests/run_tests.sh checks that every
 * builtin has an entry here, and a longer text with an example in help_details.c.
 *
 * This file, help.c, is used by arm64.c, build.c, codegen.c, complete.c, functions.c, image.c, main.c, prompt.c and runtime.c. What
 * they use is declared in builtins.h, edit.h and prompt.h. */
#include "edit.h"
#include "builtins.h"
#include "prompt.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *name, *title; } Topic;

static const Topic TOPICS[] = {
    { "language", "The language" },
    { "program",  "The program and its files" },
    { "printing",    "Printing, and reading what someone types" },
    { "numbers",  "Whole numbers" },
    { "decimals", "Decimals (64-bit floats: 3.5. They have operators of their own, with a point)" },
    { "text",     "Text (a text is the address of its bytes, with a 0 at the end)" },
    { "lists",    "Lists and maps ([1, 2] and %{\"a\" => 1}: like a text, they are addresses. They change in place)" },
    { "memory",   "Memory (a word is an address when you use it as one)" },
    { "files",    "Files and devices (an error is a negative number: error_text says what it means)" },
    { "system",   "Time, chance, and other programs" },
    { "network",  "Network (TCP over IPv4, and https)" },
    { "json",     "JSON" },
    { "change",   "Changing code while it runs (:f names the function f, and :f/2 the one with 2 parameters)" },
    { "library",  "C libraries (EXTENDING.txt shows how to write one, and how to add to edit itself)" },
    { "machine",  "Machine code of your functions, and of edit's own: inspect_asm(:source), with the colon (source alone would be a variable)" },
    { "forensics", "Forensics: what happened on a computer, from what is left on it. Nothing here writes to what it reads" },
    { "reverse",  "Reverse engineering: code of 8-bit, 16-bit, 32-bit and 64-bit machines" },
};
#define TOPIC_COUNT (sizeof(TOPICS) / sizeof(TOPICS[0]))

/* The name of an entry is its usage up to the "(", or "words" where that isn't enough. */
typedef struct { const char *topic, *usage, *words, *text; } HelpEntry;

static const HelpEntry ENTRIES[] = {
    { "language", "def add(x, y) do: x + y",      "def do end",      "a function; or on more lines, do ... end" },
    { "language", "defmodule Money do def add(x, y) do: x + y end", "defmodule", "a group of functions with a name in front: outside it, Money.add(1, 2)" },
    { "language", "def main() do ... end",         "main",            "yours to define: runs by itself in a file that has only functions" },
    { "language", "edit_lang --build FILE.edit",  "build --build --target", "in your shell: makes a program that runs without edit_lang; --target=ARM64 or x86-64 for that processor" },
    { "language", "def f(n) when n > 0 do: 1",    "when",            "a clause with a condition; clauses are tried in order" },
    { "language", "x = 5",                         "=",               "a variable" },
    { "language", "x += 5   -= *= /= %=", "+= -= *= /= %= <<= >>= >>>= &= |= ^= +.= -.= *.= /.=", "x = x + 5; also <<= >>= >>>= &= |= ^= and for decimals +.= -.= *.= /.=" },
    { "language", "@limit = 10",                   "@",               "a value shared by the whole program, kept inside its machine code" },
    { "language", "0xff  \"text\"  :name",         "true false nil atom",  "every value is one 64-bit word; true is 1, false and nil are 0" },
    { "language", "\"5 + 5 = #{5 + 5}\"",          "# #{",               "a number or a text inside a new text" },
    { "language", "\"\"\"  (three quotes)", "\"\"\"", "a text of several lines, up to the next \"\"\"; the spaces that all its lines start with are left out" },
    { "language", "+ - * / %  << >> >>>  & | ^",   "+ - * / % >>> & | ^",         "whole numbers and their bits; / rounds toward 0. A line that ends in an operator goes on on the next" },
    { "language", "== != < <= > >=  and or not",   "== != < <= > >= and or not && || !",      "1 or 0; == compares words, string_equal compares texts" },
    { "language", "3.5 +. x   -. *. /.  <. <=. >. >=. ==. !=.", "+. -. *. /. <. <=. >. >=. ==. !=. float decimal", "decimals: numbers with a point. The point in +. says that both sides are decimals" },
    { "language", "a <> b",                        "<>",              "two texts joined into a new one" },
    { "language", "<<1, x::16, \"text\", 0>>",      "<< >> :: binary little big", "a binary: new memory with these bytes. x::16 is 16 bits, x::32-little turns them around, x::32-float is a decimal, name::binary puts in a text" },
    { "language", "<<a::16, rest::binary>> = x",    "signed size",     "takes a binary or a text apart; also in case and def. a::16-signed can be below 0, name::binary-size(n) is n bytes, a number or \"text\" has to be there" },
    { "language", "[1, \"two\", x]",               "[ ] []",          "a list: list_get(x, 0) is its first item, list_add(x, 5) adds one" },
    { "language", "[first, second | rest] = x", "[|]", "takes a list apart; also in case and def. rest is a new list of what's left" },
    { "language", "%{\"a\" => 1, :b => 2}",        "% %{ { } =>",     "a map from keys to values: map_get(x, \"a\"), map_set(x, \"a\", 5)" },
    { "language", "x |> f(y)",                     "|>",              "f(x, y)" },
    { "language", "if x > 5 do ... else ... end",  "if else unless",  "unless is \"if not\"; short: if x > 5 do: 1 else: 2" },
    { "language", "cond do x < 0 -> 1 ... end",    "cond",            "the first line whose condition is true" },
    { "language", "case x do 1 -> 10 ... end",     "case _",          "the first pattern that fits; _ fits everything" },
    { "language", "for x in list do ... end",     "for in",          "once for each item, and x is the item; for x in range(5) counts from 0 to 4" },
    { "language", "for key, value in map do ... end", "for in", "every key of a map with its value; for a list it's the position and the item" },
    { "language", "while x < 10 do ... end",       "while break continue", "break leaves it (and a for), continue goes on with the next round" },
    { "language", "f = func x -> x * 2 end",       "func lambda",     "a function without a name, as a value: f.(5) calls it. lambda is the same. It keeps the outside variables it uses, as they are now" },
    { "language", "try do ... rescue problem ... end", "try rescue", "an error in the first part runs the second, and problem is the message; short: try do: f() rescue: 0" },
    { "language", "return x",                      "return",          "leaves the function with x" },
    { "language", "~r/[0-9]+/",                   "~r ~",            "a pattern: a text in which a backslash is only a backslash, for string_match and the others" },
    { "language", "address.(x, y)",                "address address. .",         "calls the function at an address: a func, code_address(:f), or one of a C library" },
    { "language", "__file__",                      "__file__",        "the path of the file this code is in; nil (0) at the prompt" },
    { "language", "__line__",                      "__line__",        "the number of the line it's on" },
    { "language", "__function__",                  "__function__",    "the name of the function it's in, as a text; nil in top-level code" },
    { "language", "__version__",                   "__version__",     "the version of edit_lang, as a text" },
    { "language", "__machine__",                   "__machine__",     "\"x86-64\" or \"ARM64\": the machine code edit_lang makes here" },
    { "language", "__loaded__",                    "__loaded__",      "true in a program run with edit_lang FILE, false in the interpreter" },
    { "language", "__pwd__",                       "__pwd__",         "the folder edit_lang is running in" },
    { "language", "__builtins__",                   "__builtins__",    "a text of every builtin name: keywords, functions and variables. list_find(string_split(__builtins__, \" \"), \"range\") >= 0 asks for one" },
    { "language", "__debug__",                      "__debug__",       "the last error and what you typed; nil until one happens: print_string(__debug__)" },
    { "language", "__debug__length__",              "__debug__length__", "how many lines __debug__ keeps (16); you may set it, from 1 to 1000: __debug__length__ = 40" },
    { "language", "# text",                        "# comment",         "a comment, up to the end of the line" },

    { "program", "argument(n)",          NULL, "word n after the file name on the command line (0 is the first), or 0" },
    { "program", "argument_count()",     NULL, "how many words there are after the file name" },
    { "program", "exit(code)",           NULL, "ends the program with this code, 0 to 255; at the prompt it only leaves edit when you type it there yourself" },
    { "program", "import money", "import", "uses a package: runs money.edit, or money/money.edit, the first time. It's found next to this file, in packages, in EDIT_PATH, or with your own packages" },
    { "program", "load_file(path)",      NULL, "runs another file here: its functions and @attributes stay" },
    { "program", "kind_of(x)", NULL, "what x is: \"number\", \"text\", \"binary\", \"list\", \"map\", \"function\" or \"memory\"; a decimal is a \"number\" too" },
    { "program", "raise(text)",          NULL, "stops with this error, or goes to the rescue of the try around it. A number becomes its text" },
    { "program", "assert(condition)", NULL, "stops with an error that shows both sides, if the condition is false: assert(add(2, 3) == 5)" },
    { "program", "assert(condition, text)", NULL, "the same with your own text in the error" },

    { "printing", "print(x)",               NULL, "a number; for a text use print_string" },
    { "printing", "print_hex(x)",           NULL, "a number in hex" },
    { "printing", "print_string(text)",     NULL, "a text and a new line" },
    { "printing", "write_string(text)",     NULL, "a text without the new line" },
    { "printing", "print_value(x)",         NULL, "what x is: a number, a text in quotes, a list or a map with everything in it" },
    { "printing", "read_line()",            NULL, "waits for a line and gives it as a new text; nil (0) at the end (Ctrl+D)" },
    { "printing", "read_key()", NULL, "waits for one key: \"a\", \"enter\", \"up\", \"ctrl+x\"" },
    { "printing", "read_key(milliseconds)", NULL, "the same, and nil if no key is pressed in that time" },
    { "printing", "read_secret(question)", NULL, "asks, and gives a line without showing what's typed: for passwords" },
    { "printing", "window_size()", NULL, "a map with \"width\" and \"height\" in letters, or nil if there's no window" },
    { "printing", "hex_dump(address, length)", NULL, "memory, in hex and as text" },
    { "printing", "hex_dump(address, length, shown)", NULL, "the same, and the positions start at the number shown" },

    { "text", "string_length(text)",     NULL, "its length in bytes" },
    { "text", "string_equal(a, b)",      NULL, "1 if both are the same text, or else 0 (== compares their addresses)" },
    { "text", "string_contains(text, part)", NULL, "1 if part is in it, or else 0" },
    { "text", "string_find(text, part)", NULL, "where part starts (0 is the first byte), or -1" },
    { "text", "string_replace(text, old, new)", NULL, "a new text with every old changed into new" },
    { "text", "string_split(text, separator)", NULL, "a list of the parts between the separators; with \"\" every letter" },
    { "text", "string_upper(text)",      NULL, "a new text with A to Z for a to z" },
    { "text", "string_lower(text)",      NULL, "a new text with a to z for A to Z" },
    { "text", "string_byte(text, n)",    NULL, "byte n (0 is the first), or -1 outside the text" },
    { "text", "string_slice(text, start, length)", NULL, "that part, as a new text" },
    { "text", "string_trim(text)", NULL, "without the spaces, tabs and line ends at its start and end" },
    { "text", "string_pad(text, width)", NULL, "with spaces behind it, until it's so many letters wide" },
    { "text", "string_pad(text, width, filler)", NULL, "the same with your own filler" },
    { "text", "string_pad_left(text, width)", NULL, "with the spaces in front: numbers in a column" },
    { "text", "string_pad_left(text, width, filler)", NULL, "string_pad_left(\"7\", 3, \"0\") is \"007\"" },
    { "text", "string_repeat(text, times)", NULL, "the text so many times: string_repeat(\"-\", 40)" },
    { "text", "string_starts(text, part)", NULL, "1 if the text starts with part, or else 0" },
    { "text", "string_ends(text, part)", NULL, "1 if it ends with part, or else 0" },
    { "text", "string_match(text, pattern)", NULL, "the first place that fits, as a list: all of it, then each group; nil if there's none. string_match(\"a=5\", ~r/(\\w)=(\\d)/)" },
    { "text", "string_matches(text, pattern)", NULL, "every place that fits: a list of what string_match gives" },
    { "text", "string_replace_match(text, pattern, new)", NULL, "a new text with every match changed into new; $1 in it is the first group. new can be a function too" },
    { "text", "string_split_match(text, pattern)", NULL, "a list of the parts between the matches" },
    { "text", "string_letters(text)", NULL, "how many letters: é is one, but two bytes" },
    { "text", "letter_to_integer(text)", NULL, "the number of its first letter in Unicode: \"A\" is 65, \"é\" 233" },
    { "text", "integer_to_letter(x)", NULL, "the letter with this number, as a new text" },
    { "text", "url_encode(text)", NULL, "as it can stand in a web address: \"a b\" is \"a%20b\"" },
    { "text", "url_decode(text)", NULL, "the way back; + is a space" },
    { "text", "html_escape(text)", NULL, "for text from someone else in a web page: < becomes &lt;" },
    { "text", "string_concat(a, b)",     NULL, "a <> b" },
    { "text", "integer_to_string(x)",    NULL, "a number as a text" },
    { "text", "hex_to_string(x)",        NULL, "a number as a text in hex, with 0x" },
    { "text", "string_to_integer(text)", NULL, "the number at the start of a text (0x is hex)" },
    { "numbers", "absolute(x)", NULL, "the number without its minus" },
    { "numbers", "minimum(a, b)", NULL, "the lower one" },
    { "numbers", "maximum(a, b)", NULL, "the higher one" },
    { "numbers", "integer_power(x, n)", NULL, "x times itself, n times: integer_power(2, 10) is 1024" },
    { "numbers", "count_bits(x)", NULL, "how many of its 64 bits are 1" },

    { "decimals", "print_float(x)",          NULL, "shows a decimal: print would show its 64 bits as a whole number" },
    { "decimals", "float_to_string(x)",      NULL, "a decimal as a text: \"#{float_to_string(x)}\"" },
    { "decimals", "float_to_string(x, digits)", NULL, "with so many digits behind the point: float_to_string(2.5, 2) is \"2.50\"" },
    { "decimals", "string_to_float(text)",   NULL, "the decimal at the start of a text" },
    { "decimals", "integer_to_float(x)",     NULL, "a whole number as a decimal: 5 becomes 5.0" },
    { "decimals", "float_to_integer(x)",     NULL, "a decimal as a whole number, without what's behind the point" },
    { "decimals", "float_round(x)",          NULL, "the nearest decimal with nothing behind the point; 2.5 becomes 3.0" },
    { "decimals", "float_round(x, digits)",  NULL, "the same with so many digits: float_round(3.14159, 2) is 3.14" },
    { "decimals", "float_sqrt(x)",           NULL, "the square root" },
    { "decimals", "float_absolute(x)", NULL, "the decimal without its minus" },
    { "decimals", "float_minimum(a, b)", NULL, "the lower decimal" },
    { "decimals", "float_maximum(a, b)", NULL, "the higher decimal" },
    { "decimals", "float_pi()", NULL, "3.141592653589793" },
    { "decimals", "float_sine(x)", NULL, "of an angle in radians: a whole turn is 2.0 *. float_pi()" },
    { "decimals", "float_cosine(x)", NULL, "the same for the cosine" },
    { "decimals", "float_tangent(x)", NULL, "the same for the tangent" },
    { "decimals", "float_angle(y, x)", NULL, "the angle from (0, 0) to the point (x, y), in radians (atan2 in C)" },
    { "decimals", "float_power(x, y)", NULL, "x to the power of y: float_power(2.0, 0.5)" },
    { "decimals", "float_exponential(x)", NULL, "e to the power of x" },
    { "decimals", "float_logarithm(x)", NULL, "the natural one, to the base e" },
    { "decimals", "float_logarithm(x, base)", NULL, "to another base: float_logarithm(1000.0, 10.0) is 3.0" },
    { "decimals", "float_floor(x)", NULL, "the whole number below: -2.5 becomes -3.0" },
    { "decimals", "float_ceiling(x)", NULL, "the whole number above: 2.1 becomes 3.0" },
    { "decimals", "float_remainder(x, y)", NULL, "what's left after dividing, as % does for whole numbers" },

    { "lists", "range(max)",             NULL, "a list of the numbers from 0 to max - 1; in a for it only counts, and makes no list" },
    { "lists", "range(min, max)",        NULL, "the same from min" },
    { "lists", "range(min, max, step)",  NULL, "in steps: range(0, 10, 5) is 0, 5; range(3, 0, -1) is 3, 2, 1" },
    { "lists", "list_length(list)",      NULL, "how many items it has" },
    { "lists", "list_get(list, n)",      NULL, "item n; 0 is the first" },
    { "lists", "list_set(list, n, x)",   NULL, "puts x there instead" },
    { "lists", "list_add(list, x)",      NULL, "adds x at the end; gives the list, so x |> list_add(1) |> list_add(2) works" },
    { "lists", "list_remove(list, n)",   NULL, "takes item n out, and gives it" },
    { "lists", "list_insert(list, n, x)", NULL, "puts x in as item n, and what was there moves up; gives the list" },
    { "lists", "list_slice(list, start, length)", NULL, "that part, as a new list" },
    { "lists", "list_concat(a, b)", NULL, "a new list with the items of both" },
    { "lists", "list_reverse(list)", NULL, "turns it around in place; gives the list" },
    { "lists", "list_equal(a, b)", NULL, "1 if they have the same items, also in lists inside them (== compares addresses)" },
    { "lists", "list_find(list, x)",     NULL, "where x is, or -1; texts are compared as text" },
    { "lists", "list_sort(list)",        NULL, "sorts it in place: numbers, then texts" },
    { "lists", "list_sort(list, function)", NULL, "in your own order: list_sort(x, func a, b -> a > b end) puts the highest first" },
    { "lists", "list_map(list, function)", NULL, "a new list of what the function gives for each item: list_map(x, func n -> n * 2 end)" },
    { "lists", "list_filter(list, function)", NULL, "a new list of the items for which it gives true" },
    { "lists", "list_reduce(list, start, function)", NULL, "one value from all of them: list_reduce(x, 0, func sum, n -> sum + n end)" },
    { "lists", "list_join(list, separator)", NULL, "one new text: list_join([\"a\", 5], \", \") is \"a, 5\"" },
    { "lists", "map_length(map)",        NULL, "how many keys it has" },
    { "lists", "map_get(map, key)",      NULL, "the key's value, or nil (0) without one" },
    { "lists", "map_set(map, key, x)",   NULL, "gives the key this value; gives the map" },
    { "lists", "map_has(map, key)",      NULL, "1 if the key is in it, or else 0" },
    { "lists", "map_remove(map, key)",   NULL, "takes the key out, and gives its value" },
    { "lists", "map_keys(map)",          NULL, "a new list of the keys, in the order they were added" },
    { "lists", "map_values(map)", NULL, "a new list of the values, in the same order" },
    { "lists", "map_equal(a, b)", NULL, "1 if they have the same keys with the same values, in any order" },
    { "lists", "free_all(x)",            NULL, "gives back a list or map and everything in it; free(x) leaves the items" },

    { "memory", "allocate(bytes)",         NULL, "new memory, filled with 0: gives its address" },
    { "memory", "free(address)",           NULL, "gives it back" },
    { "memory", "bytes_at(address, length)", NULL, "a new binary with the bytes that are there" },
    { "memory", "load_word(address)",      NULL, "reads 8 bytes" },
    { "memory", "load_32(address)",        NULL, "reads 4 bytes" },
    { "memory", "load_16(address)",        NULL, "reads 2 bytes" },
    { "memory", "load_byte(address)",      NULL, "reads 1 byte" },
    { "memory", "store_word(address, x)",  NULL, "writes 8 bytes" },
    { "memory", "store_32(address, x)",    NULL, "writes 4 bytes" },
    { "memory", "store_16(address, x)",    NULL, "writes 2 bytes" },
    { "memory", "store_byte(address, x)",  NULL, "writes 1 byte" },
    { "memory", "byte_swap(x)",            NULL, "turns the 8 bytes of a word around" },
    { "memory", "byte_swap_32(x)",         NULL, "turns the low 4 bytes around" },
    { "memory", "byte_swap_16(x)",         NULL, "turns the low 2 bytes around" },
    { "memory", "bits(x, start, count)",   NULL, "count bits of x from bit start, as a number" },
    { "memory", "signed_8(x)", NULL, "the low 8 bits as a number that can be below 0: 0xff is -1" },
    { "memory", "signed_16(x)", NULL, "the same with 16 bits; signed_32 is for 32" },

    { "files", "read_file(path)",          NULL, "the whole file, in new memory" },
    { "files", "write_file(path, text)", NULL, "creates or replaces a file; gives the bytes written" },
    { "files", "write_file(path, address, length)", NULL, "the same with bytes from memory" },
    { "files", "append_file(path, text)", NULL, "adds a text at the end of a file, and makes the file if there is none" },
    { "files", "append_file(path, address, length)", NULL, "the same with bytes from memory" },
    { "files", "file_exists(path)", NULL, "1 if there is a file or folder with this name, or else 0" },
    { "files", "rename_file(path, new_path)", NULL, "a new name or folder for it; gives 0" },
    { "files", "delete_file(path)", NULL, "deletes a file, or an empty folder; gives 0" },
    { "files", "make_folder(path)", NULL, "makes a folder; gives 0" },
    { "files", "file_size(path)",          NULL, "in bytes" },
    { "files", "open(path, mode)",         NULL, "mode is :read, :write, :append or :read_write; gives an fd" },
    { "files", "read(fd, address, length)", NULL, "gives the bytes read, 0 at the end" },
    { "files", "write(fd, address, length)", NULL, "gives the bytes written" },
    { "files", "seek(fd, offset, from)",   NULL, "from is :start, :current or :end; gives the new position" },
    { "files", "close(fd)",                NULL, "closes it" },
    { "files", "ioctl(fd, request, argument)", NULL, "a control request to a device" },
    { "files", "map_file(path, offset, length)", NULL, "the file as memory: storing there changes the file; length 0 is all" },
    { "files", "unmap(address, length)",   NULL, "lets go of it" },
    { "files", "error_text(code)",         NULL, "what an error code means" },
    { "files", "system_call(number, a, b, c, d, e)", NULL, "any Linux system call; 0 for what it doesn't use" },
    { "files", "change_folder(path)", NULL, "from now on, relative paths start here; 0 or an error code" },
    { "files", "copy_file(path, new_path)", NULL, "the bytes copied, or an error code" },
    { "files", "read_text(fd, most)", NULL, "what's there, up to so many bytes, as a new text; \"\" at the end. For files, programs and connections" },
    { "files", "write_text(fd, text)", NULL, "all of it; the bytes written, or an error code" },
    { "files", "read_line(fd)", NULL, "the next line of a file, program or connection, as a new text; nil at the end" },

    { "system", "time()",                NULL, "seconds since the start of 1970" },
    { "system", "time_milliseconds()",   NULL, "the same in milliseconds: to measure how long something takes" },
    { "system", "format_time(seconds)", NULL, "a moment as a text: format_time(time()) is like \"2026-12-26 09:30:00\"" },
    { "system", "format_time(seconds, format)", NULL, "as you like it: format_time(time(), \"%H:%M\")" },
    { "system", "format_time_utc(seconds)", NULL, "the same moment in UTC, which is the same everywhere: for logs and reports" },
    { "system", "format_time_utc(seconds, format)", NULL, "as you like it" },
    { "system", "sleep(milliseconds)",   NULL, "waits: sleep(1000) is a second" },
    { "system", "random(limit)",         NULL, "a number from 0 to limit - 1: random(6) + 1 is a die" },
    { "system", "environment(name)",     NULL, "a setting of the shell, like environment(\"HOME\"), or nil" },
    { "system", "run_command(command)",  NULL, "runs a shell command; gives its exit code (0 is fine). A list needs no shell: run_command([\"rm\", name])" },
    { "system", "command_output(command)", NULL, "runs it and gives what it printed, as a new text" },
    { "system", "list_folder(path)",     NULL, "a sorted list of the names in a folder" },
    { "system", "process_list()",        NULL, "the programs that run on this computer, each as a map; :processes shows them" },
    { "system", "process_list(text)",    NULL, "only those with this text in their name or command" },
    { "system", "process_info(pid)",     NULL, "one of them, as a map; process_info() is this program itself" },
    { "system", "process_info()",        NULL, "this program itself" },
    { "system", "hardware_info()",       NULL, "what this computer is made of, as a map; :hardware shows it" },
    { "system", "time_nanoseconds()", NULL, "a clock that nobody can set back, for measuring" },
    { "system", "time_parts(seconds)", NULL, "a map with \"year\", \"month\", \"day\", \"hour\", \"minute\", \"second\", \"weekday\" (1 is Monday) and \"day_of_year\"" },
    { "system", "time_parts_utc(seconds)", NULL, "the same in UTC" },
    { "system", "string_to_time(text, format)", NULL, "the seconds since 1970 of a date in a text: string_to_time(\"2026-12-27\", \"%Y-%m-%d\")" },
    { "system", "string_to_time_utc(text, format)", NULL, "the same for a time in UTC" },
    { "system", "random_bytes(count)", NULL, "a binary that nobody can guess: for keys and tokens" },
    { "system", "start_program(command)", NULL, "runs it next to this program: a map with \"pid\", \"input\" and \"output\" (write_text and read_line use those)" },
    { "system", "wait_program(pid)", NULL, "waits until it ends, and gives its exit code" },
    { "system", "send_signal(pid, signal)", NULL, "\"end\", \"kill\", \"interrupt\", \"pause\", \"continue\", \"reload\" or a number; 0 or an error code" },
    { "system", "set_environment(name, value)", NULL, "a setting for this program and the ones it starts; nil takes it away" },

    { "network", "tcp_connect(host, port)", NULL, "gives an fd, or -1" },
    { "network", "tcp_listen(address, port)", NULL, "gives an fd, or -1; \"\" is every address" },
    { "network", "tcp_accept(fd)",         NULL, "waits for a connection: its fd, or -1" },
    { "network", "tcp_send(fd, text)",     NULL, "the bytes sent, or -1" },
    { "network", "tcp_recv(fd, most)",     NULL, "what came in, as a new text; \"\" at the end" },
    { "network", "tcp_close(fd)",          NULL, "closes it" },
    { "network", "http_get(url)", NULL, "a web page or file, also with https: a map with \"status\", \"headers\" and \"body\"" },
    { "network", "http_request(method, url, headers, body)", NULL, "the same for \"POST\" and the others; headers is a map, body a text" },
    { "network", "tls_connect(host, port)", NULL, "like tcp_connect, but encrypted, and it checks who answers; then tcp_send, tcp_recv, tcp_close" },
    { "network", "tls_accept(fd, certificate, key)", NULL, "like tcp_accept, for a server of your own; the two are files" },
    { "network", "host_address(name)", NULL, "the IPv4 address of a computer, as a text, or nil" },
    { "network", "udp_open(address, port)", NULL, "a place for UDP packets: an fd, or -1. \"\" is every address, port 0 any that's free" },
    { "network", "udp_send(fd, host, port, data)", NULL, "sends one packet: its bytes, or -1" },
    { "network", "udp_receive(fd)", NULL, "waits for a packet: a map with \"data\", \"address\" and \"port\"" },

    { "json", "json_to_value(text)", NULL, "JSON as lists, maps, texts and numbers" },
    { "json", "value_to_json(x)", NULL, "a list or map as a JSON text" },
    { "json", "json_true()", NULL, "writes true in JSON, where 1 would write 1" },
    { "json", "json_false()", NULL, "writes false" },
    { "json", "json_null()", NULL, "writes null" },

    { "change", "alter add(x, y) do x - y end", "alter", "replaces a function; calls already running finish in the old code" },
    { "change", "alter f(x) do x * bake(y) end", "bake", "works out y once, now, and puts its value into the new code as a fixed number" },
    { "change", "once do ... end",         "once", "runs one time, then patches itself away" },
    { "change", "source(:f)",              NULL, "its source, as a text: print_string(source(:f))" },
    { "change", "rewrite(text)",           NULL, "compiles a text with one or more defs in it" },
    { "change", "revert(:f)",              NULL, "back to the version before" },
    { "change", "versions(:f)",            NULL, "how many versions it has" },
    { "change", "rename(:f, :old, :new)",  NULL, "renames a variable inside it" },
    { "change", "trace(:f)",               NULL, "from now on, shows each call of f with its values and its result" },
    { "change", "untrace(:f)",             NULL, "stops that" },
    { "change", "snapshot(path)",          NULL, "writes the program as it is now to a file" },

    { "library", "library_open(path)",     NULL, "opens one, like \"libm.so.6\" or \"./mine.so\"; \"\" is the C library that's always there" },
    { "library", "library_function(library, name)", NULL, "the address of a function in it: strlen = library_function(c, \"strlen\"); strlen.(\"hi\"). For decimals, the whole line from C goes in: \"double pow(double x, double y)\"" },
    { "library", "library_close(library)", NULL, "closes it; its functions can't be called anymore" },
    { "library", "signed_32(x)",           NULL, "for a C function that gives an int: makes a number of it that can be below 0" },

    { "machine", "inspect_ast(:f)",        NULL, "shows its source" },
    { "machine", "inspect_asm(:f)",        NULL, "shows its instructions" },
    { "machine", "inspect_hex(:f)",        NULL, "shows its bytes" },
    { "machine", "inspect_binary(:f)",     NULL, "shows its bits" },
    { "machine", "inspect_all(:f)",        NULL, "shows its source, instructions, bytes and bits" },
    { "machine", "code_address(:f)",       NULL, "where its machine code is, or 0" },
    { "machine", "code_length(:f)",        NULL, "how many bytes it is, or -1" },
    { "machine", "read_byte(:f, offset)",  "read_byte peek", "a byte of its code" },
    { "machine", "patch_hex(:f, offset, byte, ...)", "patch_hex patch_byte poke", "puts these bytes there; revert(:f) takes them out" },
    { "machine", "patch_bit(:f, offset, bit, value)", NULL, "sets one bit to 0 or 1" },

    { "reverse", "disassemble(binary, processor)", NULL, "shows the instructions in it: disassemble(read_file(\"kernel.img\"), \"arm\")" },
    { "reverse", "disassemble(binary, processor, address)", NULL, "the same for code that starts at this address in its own machine" },
    { "reverse", "instructions(binary, processor)", NULL, "a list of them; each is a map with its address, length, text, flow and target" },
    { "reverse", "instructions(binary, processor, address)", NULL, "the same for code that starts at this address" },
    { "reverse", "code_blocks(binary, processor)", NULL, "the pieces that run without a choice, and where each one can go next" },
    { "reverse", "code_blocks(binary, processor, address)", NULL, "the same for code that starts at this address" },
    { "reverse", "elf_info(path)", NULL, "what kind of program or library a file is, as a map; :elf shows it" },
    { "reverse", "elf_symbols(path)", NULL, "a list of the functions and variables in it, each a map" },
    { "reverse", "elf_function(path, name)", NULL, "the machine code of one, as a map with \"code\", \"processor\" and \"address\"" },
    { "reverse", "live_function(pid, path, name)", NULL, "where that function is in a running program, to read or change it in place" },
    { "reverse", "find_texts(binary)", NULL, "the texts of 4 letters or more in it: a map from the position to the text" },
    { "reverse", "find_texts(binary, shortest)", NULL, "the same with your own shortest length" },

    { "forensics", "hash(data, method)", NULL, "a fingerprint of a text or binary: hash(\"abc\", \"sha256\"). The method is md5, sha1, sha256, sha512 or crc32" },
    { "forensics", "hash_file(path, method)", NULL, "the same for a file of any size, like sha256sum" },
    { "forensics", "file_info(path)", NULL, "who owns a file, its rights, size and four times, as a map" },
    { "forensics", "file_type(file)", NULL, "what a file really is, by its bytes and not by its name: \"png\", \"docx\", \"elf\", ..., \"unknown\". A path or a binary" },
    { "forensics", "find_files(file)", NULL, "the files hidden in a disk image or other file, also deleted ones: a list of maps with \"offset\", \"length\" and \"type\"" },
    { "forensics", "disk_partitions(file)", NULL, "how a disk is divided: a list of maps with \"number\", \"start\", \"length\", \"type\" and \"name\"" },
    { "forensics", "find_pattern(file, pattern)", NULL, "every place with these bytes: find_pattern(\"a.img\", \"7f 45 4c 46 ?? 01\"), where ? is any digit" },
    { "forensics", "find_wide_texts(binary)", NULL, "like find_texts, for the way Windows writes texts: with two bytes for each letter" },
    { "forensics", "find_wide_texts(binary, shortest)", NULL, "the same with your own shortest length" },
    { "forensics", "compare_bytes(a, b)", NULL, "where two binaries differ: a list of maps with \"offset\" and \"length\"; [] when they are the same" },
    { "forensics", "entropy(data)", NULL, "how much disorder there is, from 0.0 to 8.0: above 7.9 it is packed or encrypted" },
    { "forensics", "bytes_to_hex(data)", NULL, "the bytes as hex digits: \"7f454c46\"" },
    { "forensics", "hex_to_bytes(text)", NULL, "a binary of hex digits; spaces and colons between the bytes are fine" },
    { "forensics", "bytes_to_base64(data)", NULL, "the bytes as base64, the letters that mail and web pages use for them" },
    { "forensics", "base64_to_bytes(text)", NULL, "a binary of base64" },
    { "forensics", "xor_bytes(data, key)", NULL, "mixes the data with a key (a text, a binary, or a number up to 255). Doing it again takes it off" },
    { "forensics", "memory_regions(pid)", NULL, "the pieces of memory of a running program: a list of maps with \"address\", \"length\", \"rights\", \"offset\" and \"path\"" },
    { "forensics", "memory_regions()", NULL, "those of this program itself" },
    { "forensics", "read_memory(pid, address, length)", NULL, "the bytes there in a running program, as a binary" },
    { "forensics", "network_connections()", NULL, "the connections of this computer, and the ports that are open: a list of maps with \"address\", \"port\", \"state\", \"pid\", ..." },
    { "forensics", "time_from(value, system)", NULL, "a time that another system wrote, as our seconds: system is \"windows\", \"chrome\", \"firefox\", \"apple\", \"mac\", \"dos\", \"milliseconds\" or \"nanoseconds\"" },
};
#define ENTRY_COUNT (sizeof(ENTRIES) / sizeof(ENTRIES[0]))

/* Whether name is one of the words in a text like "if else unless" */
static bool has_word(const char *words, const char *name) {
    size_t length = strlen(name);
    while (*words) {
        size_t size = strcspn(words, " ");
        if (size == length && memcmp(words, name, length) == 0) return true;
        words += size;
        while (*words == ' ') words++;
    }
    return false;
}

/* Is this the help for this name? */
static bool entry_is(const HelpEntry *entry, const char *name) {
    size_t length = strlen(name);
    if (entry->words) return has_word(entry->words, name);
    return strncmp(entry->usage, name, length) == 0 && entry->usage[length] == '(';
}

/* The help for a name, or NULL. */
static const HelpEntry *find_entry(const char *name) {
    for (size_t i = 0; i < ENTRY_COUNT; i++) if (*name && entry_is(&ENTRIES[i], name)) return &ENTRIES[i];
    return NULL;
}

const char *help_topic(size_t index) { return index < TOPIC_COUNT ? TOPICS[index].name : NULL; }

/* Collects names into a growing space-separated text, for __builtins__. */
/* name_list_add gets it as a void *, because help_each_name calls it, and that one doesn't know what a NameList is. */
typedef struct { char *text; size_t length, capacity; } NameList;
/* Adds a name to a list like "a, b, c". */
static void name_list_add(void *context, const char *name) {
    NameList *list = context;
    size_t need = list->length + strlen(name) + 2;
    if (need > list->capacity) {
        list->capacity = need > list->capacity * 2 ? need : list->capacity * 2;
        list->text = realloc(list->text, list->capacity);
        if (!list->text) { fprintf(stderr, "edit: out of memory\n"); exit(1); }
    }
    if (list->length) list->text[list->length++] = ' ';
    memcpy(list->text + list->length, name, strlen(name));
    list->length += strlen(name);
    list->text[list->length] = '\0';
}

/* __builtins__: the names of all builtins. Made once, then kept. */
int64_t rt_builtins_text(Runtime *rt) {
    /* A text is a word like any other in edit: the address of its bytes. */
    if (rt->builtins_text) return (int64_t)(uintptr_t)rt->builtins_text;
    NameList list = { 0 };
    name_list_add(&list, "");   /* so an empty start still has a 0 byte */
    list.length = 0; if (list.text) list.text[0] = '\0';
    for (size_t i = 0; language_word(i); i++) name_list_add(&list, language_word(i));
    help_each_name(name_list_add, &list);
    rt->builtins_text = (char *)(uintptr_t)rt_intern_string(rt, list.text ? list.text : "");
    free(list.text);
    return (int64_t)(uintptr_t)rt->builtins_text;
}

/* Calls "visit" for each builtin once, also if it can take different numbers of values. */
void help_each_name(void (*visit)(void *context, const char *name), void *context) {
    for (size_t i = 0; i < ENTRY_COUNT; i++) {
        if (strcmp(ENTRIES[i].topic, "language") == 0) continue;
        size_t same = strcspn(ENTRIES[i].usage, "(") + 1;   /* range(max), range(min, max): one name */
        if (i > 0 && strncmp(ENTRIES[i].usage, ENTRIES[i - 1].usage, same) == 0) continue;
        const char *word = ENTRIES[i].words ? ENTRIES[i].words : ENTRIES[i].usage;
        while (*word) {
            char name[EDIT_MAX_NAME];
            size_t length = strcspn(word, " (");
            snprintf(name, sizeof(name), "%.*s", (int)length, word);
            visit(context, name);
            word += length;
            if (*word == '(') break;
            word += strspn(word, " ");
        }
    }
}

/* Does this builtin take a text? It looks at the names of the parameters in the help, so a new one with a text needs a name from this list.
 * Hints for mistakes use it. */
bool help_takes_text(const char *name, int arity) {
    static const char *const TEXTS[] = { "text", "part", "old", "new", "separator", "filler", "path", "new_path", "name", "command",
                                         "format", "host", "address", "method", "url", "headers", "body", "certificate", "key", "processor", "pattern" };
    if (strcmp(name, "<>") == 0) return true;
    if (strncmp(name, "map_", 4) == 0) return false;               /* a key of a map can be a number */
    bool about_texts = strncmp(name, "string_", 7) == 0;            /* string_equal(a, b) */
    bool to_network = strcmp(name, "tcp_listen") == 0;              /* everywhere else, an address is a number */
    for (size_t i = 0; i < ENTRY_COUNT; i++) {
        size_t length = strcspn(ENTRIES[i].usage, "(");
        if (strncmp(ENTRIES[i].usage, name, length) != 0 || name[length] || !ENTRIES[i].usage[length]) continue;
        int count = 0;
        bool found = false;
        for (const char *at = ENTRIES[i].usage + length + 1; *at && *at != ')'; at += strspn(at, ", ")) {
            size_t size = strcspn(at, ",)");
            for (size_t t = 0; t < sizeof(TEXTS) / sizeof(TEXTS[0]); t++)
                if (strlen(TEXTS[t]) == size && strncmp(TEXTS[t], at, size) == 0 && (to_network || *at != 'a')) found = true;
            if (about_texts && size == 1 && (*at == 'a' || *at == 'b')) found = true;
            count++;
            at += size;
        }
        if (found && count == arity) return true;
    }
    return false;
}

/* One line about a name, for Tab at the prompt. */
bool help_describe(const char *name, char *buffer, size_t size) {
    const Location *location = find_location(name);
    if (location) { snprintf(buffer, size, "%s  \"%s\": %s", name, location_path(location), location->text); return true; }
    const HelpEntry *entry = find_entry(name);
    if (!entry) return false;
    snprintf(buffer, size, "%s  %s", entry->usage, entry->text);
    return true;
}

/* One line of help: how it's written, and what it does, in columns. */
static void show_entry(const HelpEntry *entry) {
    int length = (int)strlen(entry->usage);
    fputs("  ", stdout);
    show_code(stdout, entry->usage);
    if (length > 34) printf("\n  %-34s  %s\n", "", entry->text);
    else             printf("%*s  %s\n", 34 - length, "", entry->text);
}

/* A text in lines that fit the window, and a new line where it has one. Letters like é count as one. */
static void show_wrapped(const char *text) {
    size_t columns = screen_columns() < 90 ? screen_columns() : 90, used = 0;
    while (*text) {
        size_t size = strcspn(text, " \n"), letters = 0;
        for (size_t i = 0; i < size; i++) letters += ((unsigned char)text[i] & 0xc0) != 0x80;
        if (used > 0 && used + 1 + letters >= columns) { putchar('\n'); used = 0; }
        used += (size_t)printf(used == 0 ? "  " : " ") + letters;
        fwrite(text, 1, size, stdout);
        text += size;
        if (*text == '\n') { putchar('\n'); used = 0; }
        if (*text) text++;
    }
    putchar('\n');
}

/* The long part of :help NAME */
static void show_detail(const HelpDetail *detail) {
    putchar('\n');
    show_wrapped(detail->text);
    printf("\n%sExample%s\n", color(COLOR_INFO), color_end());
    for (const char *line = detail->example; *line; ) {
        char part[200];
        size_t length = strcspn(line, "\n");
        snprintf(part, sizeof(part), "%.*s", (int)length, line);
        if (length) fputs("  ", stdout);
        show_code(stdout, part);
        putchar('\n');
        line += length + (line[length] == '\n');
    }
    printf("\n%sSee also%s\n", color(COLOR_INFO), color_end());
    show_wrapped(detail->see);
}

/* All of one topic. */
static void show_topic(const Topic *topic) {
    printf("%s%s%s\n", color(COLOR_INFO), topic->title, color_end());
    for (size_t i = 0; i < ENTRY_COUNT; i++) if (strcmp(ENTRIES[i].topic, topic->name) == 0) show_entry(&ENTRIES[i]);
}

/* :help all */
void help_show_all(void) {
    for (size_t i = 0; i < TOPIC_COUNT; i++) {
        if (i) putchar('\n');
        show_topic(&TOPICS[i]);
    }
}

/* How to call each of edit's own functions, by topic, as many on a line as fit. */
static void show_heading(const char *title);

/* All names by topic, as many in a line as fit. */
static void print_functions_catalog(void) {
    size_t columns = screen_columns() < 100 ? screen_columns() : 100;
    for (size_t i = 0; i < TOPIC_COUNT; i++) {
        size_t used = 0;
        for (size_t j = 0; j < ENTRY_COUNT; j++) {
            if (strcmp(ENTRIES[j].topic, TOPICS[i].name) != 0) continue;
            char name[EDIT_MAX_NAME];
            size_t length = strcspn(ENTRIES[j].usage, "("), size = strlen(ENTRIES[j].usage);
            snprintf(name, sizeof(name), "%.*s", (int)length, ENTRIES[j].usage);
            if (!is_builtin_name(name)) continue;   /* a word of the language */
            if (used == 0) printf("%s%s%s\n", color(COLOR_INFO), TOPICS[i].title, color_end());
            else if (used + 2 + size >= columns) { putchar('\n'); used = 0; }
            fputs("  ", stdout);
            show_code(stdout, ENTRIES[j].usage);
            used += 2 + size;
            for (const char *word = ENTRIES[j].words; word && *word; word += strspn(word, " ")) {   /* its other names */
                size_t other = strcspn(word, " ");
                if (other != length || memcmp(word, name, length) != 0) {
                    if (used + 7 + other >= columns) { putchar('\n'); used = 0; }
                    used += (size_t)printf("  %.*s(...)", (int)other, word);
                }
                word += other;
            }
        }
        if (used > 0) putchar('\n');
    }
}

/* :functions */
void help_show_functions(void) {
    print_functions_catalog();
    printf("%s(:help NAME explains one. :history functions lists yours)%s\n", color(COLOR_INFO), color_end());
}

/* What each reserved word does, for :builtins. true, false and nil are shown among the variables. */
static const char *keyword_description(const char *word) {
    static const struct { const char *word, *text; } MEANINGS[] = {
        { "def",       "define a function (def f(x) do: x, or do ... end)" },
        { "defmodule", "a group of functions with a name in front (Money.add)" },
        { "alter",     "replace a function with new machine code while it runs" },
        { "bake",      "put a value, as it is now, into the code that alter builds" },
        { "once",      "run a block only the first time it is reached" },
        { "import",    "use a package: its functions are there from then on" },
        { "if",        "run a branch when a test is true" },
        { "unless",    "run a branch when a test is false" },
        { "cond",      "take the first branch whose test is true" },
        { "case",      "match a value against patterns" },
        { "while",     "repeat a block while a test holds" },
        { "for",       "run a block for each item of a list (for x in list do ... end)" },
        { "in",        "stands between the name and the list of a for" },
        { "break",     "leave the nearest while or for" },
        { "continue",  "go on with its next round" },
        { "func",      "a function without a name, as a value (f = func x -> x * 2 end, f.(5))" },
        { "lambda",    "another word for func" },
        { "return",    "leave a function with a value" },
        { "try",       "run a block, and catch an error in it" },
        { "rescue",    "what to do after an error in a try" },
        { "do",        "start a block" },
        { "end",       "finish a block" },
        { "else",      "the other branch of if, unless or cond" },
        { "when",      "a guard on a function clause (def f(n) when n > 0 do: ...)" },
        { "and",       "1 only if both sides are true" },
        { "or",        "1 if either side is true" },
        { "not",       "turns 1 into 0 and 0 into 1" },
    };
    for (size_t i = 0; i < sizeof(MEANINGS) / sizeof(MEANINGS[0]); i++)
        if (strcmp(MEANINGS[i].word, word) == 0) return MEANINGS[i].text;
    return NULL;
}

/* The one-line meaning of a name that edit gives a value, for :builtins and :variables. */
static const char *variable_description(const char *name) {
    if (strcmp(name, "__file__") == 0)           return "the path of the file the code is in; nil at the prompt";
    if (strcmp(name, "__line__") == 0)           return "the number of the line it's on";
    if (strcmp(name, "__function__") == 0)       return "the name of the function it's in; nil in top-level code";
    if (strcmp(name, "__version__") == 0)        return "the version of edit_lang";
    if (strcmp(name, "__machine__") == 0)        return "the machine it makes code for";
    if (strcmp(name, "__loaded__") == 0)         return "true in a program run with edit_lang FILE; false in the interpreter";
    if (strcmp(name, "__pwd__") == 0)            return "the folder edit_lang is running in";
    if (strcmp(name, "__builtins__") == 0)       return "a text of every builtin name (keywords, functions, variables)";
    if (strcmp(name, "__debug__") == 0)          return "the last error and what you typed; nil if none yet";
    if (strcmp(name, "__debug__length__") == 0)  return "how many lines __debug__ keeps (16; you may set it)";
    if (strcmp(name, "true") == 0)               return "1";
    if (strcmp(name, "false") == 0)              return "0";
    if (strcmp(name, "nil") == 0)                return "0, for \"nothing\"";
    if (strcmp(name, "_") == 0)                  return "a parameter or pattern that fits everything and isn't kept";
    if (strcmp(name, "main()") == 0)             return "yours to define: runs by itself in a file that has only functions";
    return NULL;
}

/* The names of the places where Linux tells about the hardware, with their paths */
static void show_location_names(void) {
    const Location *location;
    show_heading("Places that tell about the hardware (:locations explains them)");
    for (size_t i = 0; (location = location_at(i)); i++) {
        fputs("  ", stdout);
        show_code(stdout, location->name);
        printf("%*s  %s\"%s\"%s\n", 19 - (int)strlen(location->name), "", color(COLOR_STRING), location_path(location), color_end());
    }
}

/* :builtins -- everything edit gives you, laid out: keywords, then functions, then variables. */
void help_show_builtins(Runtime *rt) {
    (void)rt;
    show_heading("Keywords");
    for (size_t i = 0; language_word(i); i++) {
        const char *word = language_word(i), *meaning = keyword_description(word);
        if (!meaning) continue;   /* true/false/nil and the __names__ are variables, shown below */
        fputs("  ", stdout);
        show_code(stdout, word);
        /* The cast comes before the subtraction: strlen gives a size_t, and there 11 - 12 isn't -1 but the biggest number there is. */
        printf("%*s  %s\n", 11 - (int)strlen(word), "", meaning);
    }
    show_heading("Functions");
    print_functions_catalog();
    show_heading("Variables (__vars__)");
    static const char *const EXTRA[] = { "true", "false", "nil", "_", "main()" };
    for (size_t i = 0; special_name(i); i++) {
        const char *name = special_name(i);
        if (find_location(name)) continue;
        fputs("  ", stdout);
        show_code(stdout, name);
        printf("%*s  %s\n", 18 - (int)strlen(name), "", variable_description(name));
    }
    for (size_t i = 0; i < sizeof(EXTRA) / sizeof(EXTRA[0]); i++) {
        fputs("  ", stdout);
        show_code(stdout, EXTRA[i]);
        printf("%*s  %s\n", 18 - (int)strlen(EXTRA[i]), "", variable_description(EXTRA[i]));
    }
    show_location_names();
    printf("%s(:help NAME explains one)%s\n", color(COLOR_INFO), color_end());
}

/* A line in the color of titles. */
static void show_heading(const char *text) { printf("%s%s%s\n", color(COLOR_INFO), text, color_end()); }

/* :variables, with the value of each right now. */
void help_show_special_names(Runtime *rt) {
    static const struct { const char *name, *text; } NAMES[] = {
        { "true",   "1" },
        { "false",  "0" },
        { "nil",    "0, for \"nothing\"" },
        { "_",      "a parameter or pattern that fits everything and isn't kept" },
        { "main()", "yours to define: runs by itself in a file that has only functions" },
    };
    static const struct { const char *names, *text; } ATOMS[] = {
        { ":read :write :append :read_write", "for open" },
        { ":start :current :end",             "for seek" },
    };
    show_heading("Special names");
    for (size_t i = 0; special_name(i); i++) {
        const char *name = special_name(i), *now = NULL;
        if (find_location(name)) continue;
        fputs("  ", stdout);
        show_code(stdout, name);
        printf("%*s  %s", 18 - (int)strlen(name), "", variable_description(name));
        if (strcmp(name, "__pwd__") == 0) now = (const char *)(uintptr_t)rt_current_folder(rt);
        else if (strcmp(name, "__version__") == 0) now = EDIT_VERSION;
        else if (strcmp(name, "__machine__") == 0) now = EDIT_MACHINE_NAME;
        else if (strcmp(name, "__debug__length__") == 0 && rt->debug_length != 16) printf(": %lld", (long long)rt->debug_length);
        if (now) printf(": %s\"%s\"%s", color(COLOR_STRING), now, color_end());
        putchar('\n');
    }
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        fputs("  ", stdout);
        show_code(stdout, NAMES[i].name);
        printf("%*s  %s\n", 18 - (int)strlen(NAMES[i].name), "", NAMES[i].text);
    }
    show_location_names();
    show_heading("Names with a meaning for one function");
    for (size_t i = 0; i < sizeof(ATOMS) / sizeof(ATOMS[0]); i++) {
        fputs("  ", stdout);
        show_code(stdout, ATOMS[i].names);
        printf("%*s  %s\n", 33 - (int)strlen(ATOMS[i].names), "", ATOMS[i].text);
    }
    show_heading("Reserved words (they can't be names of yours)");
    size_t columns = screen_columns() < 100 ? screen_columns() : 100, used = 0;
    for (size_t i = 0; language_word(i); i++) {
        const char *word = language_word(i);
        if (used > 0 && used + 1 + strlen(word) >= columns) { putchar('\n'); used = 0; }
        used += (size_t)printf(used == 0 ? "  " : " ") + strlen(word);
        show_code(stdout, word);
    }
    printf("\n%s(:history variables lists yours)%s\n", color(COLOR_INFO), color_end());
}

/* One line of the text below: the code before the gap in it gets its colors, and a command its own. */
static void show_help_line(const char *line) {
    const char *gap = strstr(line + strspn(line, " "), "  ");
    size_t length = gap ? (size_t)(gap - line) : strlen(line), start = strspn(line, " ");
    char part[160];
    snprintf(part, sizeof(part), "%.*s", (int)(length - start), line + start);
    printf("%*s", (int)start, "");
    if (part[0] == ':') {
        size_t word = strcspn(part, " ");
        printf("%s%.*s%s%s", color(COLOR_COMMAND), (int)word, part, color_end(), part + word);
    } else show_code(stdout, part);
    printf("%s\n", gap ? gap : "");
}

static const char *const COMMAND_LINES[] = {
    "  :builtins        keywords, functions and variables, all in one list",
    "  :functions       edit's own functions, and how to call them",
    "  :variables       the names that are special: true, nil, main, ... and the reserved words",
    "  :history         what you made: :history functions, or :history variables",
    "  :source f        a function's source",
    "  :asm f           its instructions; :hex f its bytes, :binary f its bits, :all f everything",
    "  :history f       all versions of f; :revert f goes back to the one before",
    "  :load FILE       runs a file here, like :load tools.edit; its functions stay",
    "  :trace f         shows each call of f while it runs; :untrace f stops that",
    "  :elf FILE        what's in a program or library; :elf FILE NAME shows the code of a function",
    "  :processes NAME  the programs that run now, with this in their name; :processes PID shows one",
    "  :hardware        this computer: processor, memory, temperatures, disks, PCI and USB devices",
    "  :locations       where Linux tells about the hardware, and the variable for each place",
    "  :clear           empties the window (Ctrl+L too, but that one lets you scroll back)",
    "  :colors light    for a light window; or dark, or off (EDIT_COLORS=light is for always)",
    "  :help NAME       one function or word, with an example, like :help bake",
    "  :quit            leaves (Ctrl+D too)",
};
#define COMMAND_LINE_COUNT (sizeof(COMMAND_LINES) / sizeof(COMMAND_LINES[0]))

/* The lines above that have ":name" in them */
bool help_show_command(const char *name) {
    bool found = false;
    size_t length = strlen(name);
    for (size_t i = 0; i < COMMAND_LINE_COUNT; i++) {
        for (const char *at = COMMAND_LINES[i]; (at = strchr(at, ':')); at++) {
            if (strncmp(at + 1, name, length) != 0 || isalnum((unsigned char)at[1 + length])) continue;
            show_help_line(COMMAND_LINES[i]);
            found = true;
            break;
        }
    }
    for (const HelpDetail *detail = HELP_DETAILS; found && detail->names; detail++)
        if (strcmp(detail->names, name) == 0) show_detail(detail);   /* few commands need more than their line */
    return found;
}

/* :help without a name: the first things to know. */
void help_show(void) {
    static const char *const FIRST[] = {
        "  def add(x, y) do: x + y",
        "  add(20, 3)",
        "  :asm add                       its " EDIT_MACHINE_NAME " machine code",
        "  alter add(x, y) do x - y end   replaces it while it runs",
        "  add(20, 3)",
        "  :revert add                    goes back",
    };
    static const char *const SECOND[] = {
        "  def total() do",
        "    sum = 0",
        "    n = 0",
        "    while n < 100000000 do",
        "      n += 1",
        "      sum += n",
        "    end",
        "    alter total() do bake(sum) end",
        "    sum",
        "  end",
        "  total()                        counts to 100 million, so it takes a moment",
        "  total()                        the same answer, at once",
        "  :source total                  the loop is gone: only the number is left",
        "  :revert total                  the loop is back",
    };
    printf("Type code and it runs. For example, line by line:\n");
    for (size_t i = 0; i < sizeof(FIRST) / sizeof(FIRST[0]); i++) show_help_line(FIRST[i]);
    printf("\nWhat makes edit different: this function does its work once, then replaces itself with the answer.\n");
    for (size_t i = 0; i < sizeof(SECOND) / sizeof(SECOND[0]); i++) show_help_line(SECOND[i]);
    printf("\nCommands (functions, help add, quit, ... work without the colon too):\n");
    for (size_t i = 0; i + 1 < COMMAND_LINE_COUNT; i++) show_help_line(COMMAND_LINES[i]);   /* :quit comes last */
    printf("  %s:help%s TOPIC      ", color(COLOR_COMMAND), color_end());
    for (size_t i = 0; i < TOPIC_COUNT; i++) printf("%s%s", TOPICS[i].name, i + 1 < TOPIC_COUNT ? ", " : ", or all\n");
    show_help_line(COMMAND_LINES[COMMAND_LINE_COUNT - 1]);
    printf("\n"
           "Keys\n"
           "  Enter            runs it, or starts a new line in a block that isn't finished (Alt+Enter always does)\n"
           "  Up, Down         the lines of a block, then what you typed before; type a few letters first\n"
           "                   to see only what starts with them. Ctrl+R searches\n"
           "  Tab              finishes a name, or shows which ones there are\n"
           "  Ctrl+_  Ctrl+Y   undoes a change; puts back what Ctrl+K, Ctrl+U or Ctrl+W took out\n"
           "  Ctrl+C           stops what's running, or drops what you're typing\n"
           "\n"
           "Every value is a 64-bit number. A text is the address of its bytes, so print(\"hi\") shows\n"
           "an address, and print_string(\"hi\") shows the text.\n"
           "\n"
           "To look at a function, write its name with a colon: inspect_asm(:source) works, and\n"
           "inspect_asm(source) doesn't, because source without a colon would be a variable. It works for\n"
           "your functions and for edit's own. If a function comes in more than one form, say which one\n"
           "you mean: inspect_asm(:range/2) is the one with 2 arguments.\n");
}

/* ---------- Names that are close to one another ---------- */

/* How many letters have to be added, left out, changed or swapped to make b from a. */
static int name_distance(const char *a, const char *b) {
    size_t a_length = strlen(a), b_length = strlen(b);
    if (a_length >= EDIT_MAX_NAME || b_length >= EDIT_MAX_NAME) return EDIT_MAX_NAME;
    int before[EDIT_MAX_NAME + 1], last[EDIT_MAX_NAME + 1], row[EDIT_MAX_NAME + 1];
    memset(before, 0, sizeof(before));
    for (size_t j = 0; j <= b_length; j++) last[j] = (int)j;
    for (size_t i = 1; i <= a_length; i++) {
        row[0] = (int)i;
        for (size_t j = 1; j <= b_length; j++) {
            int best = last[j - 1] + (a[i - 1] != b[j - 1]);
            if (last[j] + 1 < best) best = last[j] + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && before[j - 2] + 1 < best) best = before[j - 2] + 1;
            row[j] = best;
        }
        memcpy(before, last, sizeof(before));
        memcpy(last, row, sizeof(last));
    }
    return last[b_length];
}

/* Keeps a name if it's closer to what was typed than those before. Short names have to match better, or everything would be close. */
void closest_offer(Closest *closest, const char *candidate) {
    size_t length = strlen(closest->wanted);
    int most = length < 3 ? 0 : length < 6 ? 1 : 2;
    int distance = name_distance(closest->wanted, candidate);
    if (distance == 0 || distance > most || (closest->name[0] && distance >= closest->distance)) return;
    closest->distance = distance;
    snprintf(closest->name, sizeof(closest->name), "%s", candidate);
}

/* Offers all functions there are. */
static void offer_functions(Runtime *rt, Closest *closest, bool only_own) {
    for (size_t i = 0; i < rt->cell_count; i++) if (rt->cells[i]->ast) closest_offer(closest, rt->cells[i]->name);
    for (size_t i = 0; i < ENTRY_COUNT && !only_own; i++) {
        char name[EDIT_MAX_NAME];
        size_t length = strcspn(ENTRIES[i].usage, "(");
        if (ENTRIES[i].words || length >= sizeof(name)) continue;
        snprintf(name, sizeof(name), "%.*s", (int)length, ENTRIES[i].usage);
        closest_offer(closest, name);
    }
}

/* ---------- Hints for error messages ---------- */

/* "add(x, y)", with the names its definition uses */
void describe_call(const CodeCell *cell, char *buffer, size_t size) {
    size_t used = (size_t)snprintf(buffer, size, "%s(", cell->name);
    for (int i = 0; i < cell->arity && used < size; i++) {
        const char *name = "x";
        for (size_t c = 0; cell->ast && c < cell->ast->clause_count; c++) {
            const Expr *pattern = cell->ast->clauses[c].patterns[i];
            if (pattern && pattern->kind == EXPR_VAR && pattern->as.var.name[0] != '_') { name = pattern->as.var.name; break; }
        }
        used += (size_t)snprintf(buffer + used, size - used, "%s%s", i ? ", " : "", name);
    }
    if (used < size) snprintf(buffer + used, size - used, ")");
}

/* " (print is a function: print(x))": what someone who wrote this name where a variable goes may have meant. Or "". */
void hint_for_variable(Runtime *rt, const char *name, bool top_level, char *buffer, size_t size) {
    buffer[0] = '\0';
    if (!top_level && rt_find_variable(rt, name)) {
        snprintf(buffer, size, " (functions don't see the variables outside them: use a parameter or an @attribute)");
        return;
    }
    const CodeCell *cell = rt_find_cell_by_name(rt, name);
    if (cell && cell->ast) {
        char call[160];
        describe_call(cell, call, sizeof(call));
        snprintf(buffer, size, " (%s is a function: %s calls it, and :%s is its name)", name, call, name);
        return;
    }
    const HelpEntry *entry = is_builtin_name(name) ? find_entry(name) : NULL;
    if (entry) { snprintf(buffer, size, " (%s is a function: %s calls it, and :%s is its name)", name, entry->usage, name); return; }

    Closest closest = { .wanted = name };
    for (size_t i = 0; i < rt->variable_count && top_level; i++) closest_offer(&closest, rt->variables[i]->name);
    for (size_t i = 0; special_name(i); i++) closest_offer(&closest, special_name(i));
    offer_functions(rt, &closest, false);
    if (closest.name[0]) snprintf(buffer, size, " (did you mean %s?)", closest.name);
}

/* " (did you mean print?)" for a call to a function that doesn't exist, or "" */
static const char *in_a_module(Runtime *rt, const char *name) {
    for (size_t i = 0; i < rt->cell_count; i++) {
        const char *point = strrchr(rt->cells[i]->name, '.');
        if (rt->cells[i]->ast && point && strcmp(point + 1, name) == 0) return rt->cells[i]->name;
    }
    return NULL;
}

/* For a call of something that doesn't exist: what was probably meant? It goes from the most certain reason to a guess. */
void hint_for_call(Runtime *rt, const char *name, char *buffer, size_t size) {
    buffer[0] = '\0';
    const char *in_module = in_a_module(rt, name);
    if (in_module) { snprintf(buffer, size, " (outside its module it's called %s)", in_module); return; }
    Closest closest = { .wanted = name };
    offer_functions(rt, &closest, false);
    if (rt_find_variable(rt, name)) snprintf(buffer, size, " (%s is a variable: %s.(...) calls the function in it)", name, name);
    else if (closest.name[0]) snprintf(buffer, size, " (did you mean %s?)", closest.name);
}

/* The same for a :name given to a builtin that wants one of the program's own functions. */
void hint_for_function_name(Runtime *rt, const char *name, char *buffer, size_t size) {
    buffer[0] = '\0';
    if (is_builtin_name(name)) {
        if (is_memory_name(name) || is_byte_swap_name(name)) snprintf(buffer, size, " (%s is one of edit's own: it becomes an instruction in the function that uses it)", name);
        else snprintf(buffer, size, " (%s is one of edit's own, written in C: inspect_asm(:%s) shows its machine code)", name, name);
        return;
    }
    const char *in_module = in_a_module(rt, name);
    if (in_module) { snprintf(buffer, size, " (its whole name is :%s)", in_module); return; }
    Closest closest = { .wanted = name };
    offer_functions(rt, &closest, true);
    if (closest.name[0]) snprintf(buffer, size, " (did you mean :%s?)", closest.name);
}

/* "print(x) takes 1 argument, but got 0" */
void describe_argument_count(const char *name, size_t got, char *buffer, size_t size) {
    size_t least = 0, most = EDIT_MAX_ARGS;
    while (least <= most && !find_builtin_call(name, least)) least++;
    while (most > least && !find_builtin_call(name, most)) most--;
    if (least < most) {   /* range takes 1 to 3 arguments, but got 4: range(max), range(min, max), ... */
        size_t used = (size_t)snprintf(buffer, size, "%s takes %zu %s %zu arguments, but got %zu:", name, least, most - least == 1 ? "or" : "to", most, got);
        for (size_t i = 0; i < ENTRY_COUNT && used < size; i++) {
            if (entry_is(&ENTRIES[i], name)) used += (size_t)snprintf(buffer + used, size - used, " %s", ENTRIES[i].usage);
        }
        return;
    }
    const HelpEntry *entry = find_entry(name);
    const char *arguments = entry ? strchr(entry->usage, '(') : "()";
    bool or_more = strstr(arguments, ", ...") != NULL;
    size_t wanted = arguments[1] == ')' ? 0 : 1;
    for (const char *c = arguments; *c; c++) if (*c == ',') wanted++;
    if (or_more) wanted--;
    /* name, not the usage's: peek and poke are other names of read_byte and patch_hex */
    snprintf(buffer, size, "%s%s takes %s%zu argument%s, but got %zu", name, arguments, or_more ? "at least " : "",
             wanted, wanted == 1 ? "" : "s", got);
}

/* ---------- :help NAME ---------- */

/* :help TOPIC */
bool help_show_topic(Runtime *rt, const char *name) {
    if (strcmp(name, "all") == 0) { help_show_all(); return true; }
    for (size_t i = 0; i < TOPIC_COUNT; i++) {
        if (strcmp(TOPICS[i].name, name) == 0) { show_topic(&TOPICS[i]); return true; }
    }
    bool found = false;
    for (size_t i = 0; i < rt->cell_count; i++) {
        const CodeCell *cell = rt->cells[i];
        if (!cell->ast || strcmp(cell->name, name) != 0) continue;
        char call[160];
        describe_call(cell, call, sizeof(call));
        printf("  %s is yours (version %llu). :source %s shows it, and :asm %s its machine code.\n",
               call, (unsigned long long)cell->version, name, name);
        found = true;
    }
    if (found) return true;
    const Location *location = find_location(name);
    if (location) {
        char who[100];
        LocationState state = location_state(location, who, sizeof(who));
        fputs("  ", stdout);
        show_code(stdout, name);
        printf("  %s\"%s\"%s  %s\n  ", color(COLOR_STRING), location_path(location), color_end(), location->text);
        if (state == LOCATION_READABLE) printf("You can read it now.\n");
        else if (state == LOCATION_CLOSED) printf("It's on this computer. Who can read it: %s.\n", who);
        else printf("There's none on this computer now.\n");
        found = true;
    }
    for (size_t i = 0; i < ENTRY_COUNT; i++) {
        if (!entry_is(&ENTRIES[i], name)) continue;
        show_entry(&ENTRIES[i]);
        found = true;
    }
    for (const HelpDetail *detail = HELP_DETAILS; found && detail->names; detail++)
        if (has_word(detail->names, name)) show_detail(detail);   /* two for %, which divides and makes a map */
    return found;
}
