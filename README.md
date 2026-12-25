# Edit (`edit_lang`)

Inspired by Mel Kaye, who wrote self-rewriting programs in raw hexadecimal on the LGP-30, **Edit** is a self-rewriting programming language built around raw 64-bit machine words.

Edit uses Elixir-like syntax and compiles straight to native x86-64 machine code — no bytecode interpreter, no hidden type tags, and no guessing what a word means. You can rewrite functions at the language level while they run, or read and patch your own live machine code byte by byte and bit by bit.

Edit is the bare-metal sibling to **Alter**:
- **Alter** uses 63-bit tagged values, built-in lists/tuples, and its own `def`/`cell`/`$` syntax.
- **Edit** uses raw 64-bit words and Elixir-like syntax, keeping a 1-to-1 match between the numbers you write and the bytes sitting in x86-64 memory.

Neither approach is "better" — they make different trade-offs for different kinds of work.

## Build and run

Needs `gcc` on Linux x86-64, nothing else. The binary is named `edit_lang` because Debian already ships a system `/usr/bin/edit` command.

```sh
make                         # build ./edit_lang
make test                    # run the test suite
./edit_lang 01_words.edit    # run a file
./edit_lang                  # interactive JIT prompt (:help lists all commands)
./edit_lang -e 'print(6 * 7)'
```

## Raw 64-bit words only

Every value in a CPU register is one untagged 64-bit word:

- **Numbers:** `10` is literally the byte `0x0a` in machine code (`48 c7 c0 0a 00 00 00`), and every bit belongs to the number itself. Arithmetic wraps around just like the CPU: `9223372036854775807 + 1` wraps to `-9223372036854775808`.
- **`true`, `false`, and `nil`:** Simply the words `1`, `0`, and `0`.
- **Strings:** A string is just the memory address of its null-terminated bytes.
  - `print(s)` prints the raw address; `print_string(s)` prints the text.
  - `==` compares raw words, so two identical strings at different addresses aren't `==`. Use `string_equal(a, b)` to compare text.
- **Atoms:** An atom like `:ok` is an interned address (one unique address per name), so `==` works directly on atoms.
- **String interpolation:** `"#{x}"` formats the word `x` as a decimal integer.
- **Lists and tuples:** None are built in — you build them yourself out of raw memory blocks. See [02_lists_by_hand.edit](02_lists_by_hand.edit) and [03_tuples_by_hand.edit](03_tuples_by_hand.edit) for working examples.

Nothing behind the scenes tries to guess what a word represents. If a program mixes types, it tags or tracks them explicitly itself (shown in [03_tuples_by_hand.edit](03_tuples_by_hand.edit)).

## Syntax overview

```elixir
def add(x, y), do: x + y                 # one-line function
def fact(0), do: 1                       # multi-clause matching in order
def fact(n) when n > 0, do: n * fact(n - 1)
def reverse(list), do: reverse(list, 0)  # reverse/1 and reverse/2 are separate functions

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

alter price(x) do x + unquote(fee) end   # live AST rewrite; unquote bakes a runtime value in
@limit = 10                              # value lives directly inside x86-64 instructions
once do ... end                          # runs once, then patches its own jump away
```

## Builtins

| Category | Functions |
|---|---|
| Memory | `allocate(bytes)`, `free(address)`, `load_word(address)`, `store_word(address, value)`, `load_byte`, `store_byte`, `load_16`, `store_16`, `load_32`, `store_32` |
| Bits and byte order | `byte_swap(value)`, `byte_swap_32`, `byte_swap_16`, `bits(value, start, count)`, `>>>` (shifts in zeros; `>>` keeps the sign) |
| Files and devices | `open(path, mode)` (`:read`, `:write`, `:append`, `:read_write`), `read(fd, address, length)`, `write(fd, address, length)`, `seek(fd, offset, :start / :current / :end)`, `close(fd)`, `ioctl(fd, request, argument)`, `file_size(path)`, `read_file(path)`, `write_file(path, address, length)`, `map_file(path, offset, length)`, `unmap(address, length)`, `error_text(code)`, `system_call(number, a, b, c, d, e)` |
| Output | `print(number)`, `print_hex(number)`, `print_string(text)`, `write_string(text)` (no newline), `hex_dump(address, length)` |
| Strings | `string_length`, `string_equal`, `string_concat` (or `<>`), `string_byte`, `string_slice`, `string_contains`, `integer_to_string`, `hex_to_string`, `string_to_integer` |
| Machine code | `inspect_ast`, `inspect_asm`, `inspect_hex`, `inspect_binary`, `inspect_all`, `code_length`, `code_address`, `read_byte`, `patch_hex(:f, offset, byte, ...)`, `patch_bit(:f, offset, bit, value)` |
| Rewriting | `source(:f)`, `rewrite(text)`, `rename(:f, :old, :new)`, `versions(:f)`, `revert(:f)`, `snapshot(path)` |
| Networking | `tcp_listen`, `tcp_accept`, `tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close` |

Memory primitives compile inline to single x86-64 instructions — for example, `load_word(addr)` emits `mov rax, [rax]` and `load_32(addr)` emits `mov eax, [rax]`. Smaller loads fill the rest of the word with zeros. `byte_swap` is one `bswap` instruction, for reading big-endian numbers (network packets, many file formats and chips).

File and device builtins return a word like the kernel does: a failure is a negative error code (`-2` is "no such file"), and `error_text(code)` says what it means. `read_file` and `map_file` return an address, so they stop with an error instead. `map_file` maps the bytes straight into memory and shared, so a store changes the file or the device; length `0` means "to the end of the file". `system_call` reaches any Linux system call that takes up to five arguments.

Strings allocated at runtime (by `<>`, `integer_to_string`, `source`, etc.) are owned by your program: free them with `free(s)` when you're done, or let the OS reclaim them on exit.

**The six-letter rule:** Words of 6 letters or fewer are written out in full (`string_length` instead of `str_len`, `print_string` instead of `puts`, `offset` instead of `off`). Old short names raise a clear error telling you the full name.

## edit_sandbox: run code you don't trust yet

`sandbox/edit_sandbox` ships with Edit (built by `make`), the way pip ships with Python:

```
edit_sandbox check FILE.edit            # read it without running it: every call that reaches outside, by line
edit_sandbox run [options] FILE.edit    # run it locked down, then report what it tried
edit_sandbox bytes [options] FILE       # the same for raw x86-64 machine code (--offset / --length cut it from a bigger file)
```

By default the code may read only itself, `edit_lang` and the system libraries, may write only a scratch folder, has no network, and gets 10 seconds and 1 GB. `--read PATH`, `--write PATH` (a file, a folder, or a device such as `/dev/ttyUSB0`), `--network`, `--time`, `--memory` widen that; `--trace-all` reports every system call. The kernel enforces it (Landlock for files, TCP and signals; seccomp for system calls); the report lists what was refused:

```
files:
  open read: /home/me/.ssh/id_ed25519  (outside what it may touch: refused by the kernel)
processes and signals:
  run the program /bin/sh  (refused)
verdict:  tried to reach outside the sandbox (2 refused or blocked)
```

Exit status: 0 stayed inside and finished, 1 tried to reach outside, 2 crashed / failed / ran out of time, 3 couldn't set up the sandbox. Needs Linux 5.13+ with Landlock enabled.

## Errors and crash recovery

Runtime errors and CPU faults report the function name and source line without killing the REPL:

```
edit: undefined function f/2, called from top level, line 2 (defined: f/1)
edit: arithmetic fault (division by zero, ...) in d/1, line 3
edit: segmentation fault (a word was used as an address ...) in bad/0, line 2
edit: breakpoint trap (int3 / 0xcc) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f ...)
```

If a raw hex or bit patch breaks an instruction, the signal handler catches it, prints a revert hint, and drops you right back to the prompt.

## Examples

| File | What it demonstrates |
|---|---|
| `01_words.edit` | Raw 64-bit words: wrap-around arithmetic, strings as addresses, atoms |
| `02_lists_by_hand.edit` | Linked lists built from two-word memory cells (`cons`, `head`, `tail`, `reverse`, `free`) |
| `03_tuples_by_hand.edit` | Counted-block tuples and manual value tagging in memory |
| `04_mel_patch.edit` | Scanning `x + 10` for literal `0x0a`, hex-patching, flipping bit 0, and reverting |
| `05_self_rewrite.edit` | High-level `alter`/`unquote`, `@attributes` inside code, `once`, and `revert` |
| `06_elf_header.edit` | Maps `/bin/ls` and reads its ELF header and section table by hand (`map_file`, `load_16`/`load_32`, `hex_dump`); compare with `readelf -h -S -W /bin/ls` |

## Project layout

| Path | Purpose |
|---|---|
| `src/edit.h` | Core AST, arena, and runtime declarations |
| `src/syntax_elixir.c` | Lexer, parser, and pretty-printer for Edit's Elixir-like syntax |
| `src/ast.c` | AST helpers (cloning, freeing, `unquote`, `rename`) |
| `src/codegen.c` | Direct x86-64 emitter, inline memory ops, raw hex/bit patching |
| `src/runtime.c` | Dual-mapped `W^X` arenas, `name/arity` functions, `@attributes`, version history, signal net, builtins |
| `src/main.c` | CLI and interactive JIT REPL |
| `tests/run_tests.sh` | Test suite (`make test` runs it and the sandbox's) |
| `sandbox/` | `edit_sandbox`: `check`, `run`, `bytes` (its own `src/`, `tests/`, `Makefile`; shares Edit's parser) |
| `NOTES.md` | Design notes, benchmarks, and open questions |

Currently targets Linux x86-64.
