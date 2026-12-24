# edit

edit is a self-rewriting language of raw 64-bit words. It has Elixir-like syntax and compiles straight to x86-64 machine code that you can read and patch while it runs, byte by byte, like Mel.

It is alter's sibling:
- **alter** uses 63-bit tagged values and its own syntax.
- **edit** uses raw 64-bit words and Elixir-like syntax.

Neither type of value is better; they trade different things.

```
make                      # builds ./edit_lang
./edit_lang 01_words.edit # run a file
./edit_lang               # the prompt (:help lists everything)
./edit_lang -e 'print(6 * 7)'
make test
```

The command is `edit_lang` because Debian already has an `edit` command.

## Words only

Every value is one 64-bit word, and nothing is tagged:
- **Numbers:** `10` is the byte `0a` in the machine code, and every bit is the number's. Arithmetic wraps around the way the CPU does: `9223372036854775807 + 1` is `-9223372036854775808`.
- **true, false and nil:** these are just `1`, `0` and `0`.
- **Strings:** a string is the address of its bytes (ending in a 0 byte).
  - `print(s)` shows the address; `print_string(s)` shows the text.
  - `==` compares words, so equal text at two addresses is not `==`. Use `string_equal(a, b)`.
- **Atoms:** an atom like `:ok` is an address too, one per name, so `==` works on atoms.
- **Interpolation:** `"#{x}"` writes the word `x` as decimal digits.
- **Lists and tuples:** there are none built in. You build them from memory; see `02_lists_by_hand.edit` and `03_tuples_by_hand.edit`.

Nothing guesses what a word means. If a program mixes kinds of values, it stores the kind itself; `03_tuples_by_hand.edit` shows how.

## Syntax

```elixir
def add(x, y), do: x + y                 # one-line function
def fact(0), do: 1                       # several clauses, matched in order
def fact(n) when n > 0, do: n * fact(n - 1)
def reverse(list), do: reverse(list, 0)  # reverse/1 and reverse/2 are different functions

if x > 0 do ... else ... end
case x do
  1 -> :one
  _ -> :other
end
cond do
  x < 0 -> -1
  true -> 1
end
while i < 10 do ... end
20 |> fact |> print

alter price(x) do x + unquote(fee) end   # replace a function while it runs; unquote bakes in a value
@limit = 10                              # a value stored inside the machine code
once do ... end                          # runs once, then patches its own jump away
```

## Builtins

| What | Names |
|---|---|
| Memory | `allocate(bytes)`, `free(address)`, `load_word(address)`, `store_word(address, value)`, `load_byte`, `store_byte` |
| Output | `print(number)`, `print_hex(number)`, `print_string(text)`, `write_string(text)` (no newline) |
| Text | `string_length`, `string_equal`, `string_concat` (or `<>`), `string_byte`, `string_slice`, `string_contains`, `integer_to_string`, `hex_to_string`, `string_to_integer` |
| Machine code | `inspect_ast`, `inspect_asm`, `inspect_hex`, `inspect_binary`, `inspect_all`, `code_length`, `code_address`, `read_byte`, `patch_hex(:f, offset, byte, ...)`, `patch_bit(:f, offset, bit, value)` |
| Rewriting | `source(:f)`, `rewrite(text)`, `rename(:f, :old, :new)`, `versions(:f)`, `revert(:f)`, `snapshot(path)` |
| Network | `tcp_listen`, `tcp_accept`, `tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close` |

The memory words compile to single instructions. For example, `load_word(a)` is `mov rax, [rax]`.

Text made at run time (by `<>`, `integer_to_string`, `source` and so on) is new memory that belongs to your program. Free it with `free(s)`, or let it live until the program exits.

**The six-letter rule:** every word of 6 letters or fewer is written out: `string_length`, not `str_len`; `print_string`, not `puts`. The old short names give an error that names the full word.

## Errors name the function and the line

```
edit: undefined function f/2, called from top level, line 2 (defined: f/1)
edit: arithmetic fault (division by zero, ...) in d/1, line 3
edit: segmentation fault (a word was used as an address ...) in bad/0, line 2
edit: breakpoint trap (int3 / 0xcc) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f ...)
```

A crash doesn't end the prompt; it reports the error and keeps going.

## Examples

| File | Shows |
|---|---|
| `01_words.edit` | what a word is: numbers, wrap-around, strings as addresses, atoms |
| `02_lists_by_hand.edit` | linked lists from two-word cells: `cons`, `head`, `tail`, `reverse`, freeing |
| `03_tuples_by_hand.edit` | tuples as counted blocks of words, and tagging values by hand |
| `04_mel_patch.edit` | find the byte `0a` in `x + 10`, patch it, flip a bit, revert |
| `05_self_rewrite.edit` | `alter` with `unquote`, `@attributes`, `once`, `revert` |

## Files

| Path | What it is |
|---|---|
| `src/syntax_elixir.c` | the lexer, parser and printer for the Elixir-like syntax |
| `src/codegen.c` | x86-64 code generation, builtins, raw patching |
| `src/runtime.c` | executable memory, functions, `@attributes`, history, errors, builtins |
| `src/ast.c` | syntax-tree helpers |
| `tests/run_tests.sh` | the test suite (`make test`) |
| `NOTES.md` | decisions, what changed from alter_g_002, open questions |
