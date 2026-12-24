# edit: notes

## 2026-12-23: how edit started

The user decided to split the work into two languages:
- **alter** (`alter_c_002`): 63-bit tagged values and its own syntax (`cell { }` blocks and so on), plus Elixir-like features where they fit.
- **edit** (this folder): raw 64-bit words, and the Elixir-like syntax as the only syntax.

Other decisions:
- **Values: option A, words only.** Every value is one 64-bit word, and the program decides what it means. Lists and tuples are built by hand from memory (`02_lists_by_hand.edit`, `03_tuples_by_hand.edit`).
- **Command name:** `edit_lang`, for now, because Debian already ships `/usr/bin/edit`. Files end in `.edit`.
- **The six-letter rule applies everywhere:** builtins, prompt commands, and the C source.

edit started as a copy of `alter_g_002`, which has the raw 64-bit engine. `alter_g_002` itself was not changed. Its native-syntax frontend was left out.

## What changed from alter_g_002

These are the engine fixes from alter_c. None of them depend on tagging; each has a test in `tests/run_tests.sh`.

| alter_g_002 | edit |
|---|---|
| Code memory was a fixed 4 MB, so about 65,500 rewrites gave wrong answers | Code memory grows in chunks: 100,000 rewrites give the right answer (0.27 s, 16 MB) |
| A fixed table of 1,020 `@attr` sites (`@k` went stale) | Machine code holds the address of the table pointer, so the table can grow. Sites in replaced code are dropped. `@k` is right after 3,000 recompiles. |
| At most 256 functions, 512 trampolines | Both grow (600 functions tested) |
| Functions keyed by name only; a wrong argument count ran garbage | Keyed by name and arity (`f/1` and `f/2` are different functions) |
| Calling an undefined function segfaulted | Each new function's trampoline points to a stub that reports `undefined function g/1, called from ..., line N (defined: g/2)` |
| Crashes named an address | Every instruction records its source line. Crashes name the function and line, including crashes inside a builtin or libc (frame walk, then a stack scan for edit's `call r10`). |
| Version history grew forever | 256 versions are kept per function |
| `revert` restored old machine code | `revert` recompiles the previous source, so `@attr` values and raw patches leave no stale bytes |
| `to_string`, `puts` and the REPL guessed whether a word was a string (by searching every string ever made) | Nothing guesses: `print` and `print_string` are separate, and `#{x}` is always a number |
| Every string ever made was kept in one list | Only literals are interned. Text made at run time belongs to the program (`free(s)`). |

Kept from alter_g_002:
- the warnings when a raw patch touches a function's setup (prologue) or exit (epilogue) code
- the crash hint to revert
- dual-mapped W^X memory
- `once`
- `@attributes` stored inside instructions
- the four inspection layers

New:
- `allocate` and `free`
- `load_word`, `store_word`, `load_byte` and `store_byte`, each compiled inline as a single instruction
- `print_hex`

## Numbers (2026-12-23)

- `fib(35)`: 0.15 s.
- 100,000 live rewrites: 0.27 s, 16 MB.
- Tests: 26 pass (`make test`, about 0.3 s).
- The examples and stress tests run clean under AddressSanitizer and UBSan.

## Known gaps and open questions

- **Error locations after tail calls:** "called from" names the caller's caller, because a tail call leaves no return address of its own.
- **Builtins that take `:name`:** `inspect_asm(:f)`, `revert(:f)` and the rest pick the first defined `f` when several arities exist. There's no way to name `f/2` there yet.
- **Leaked text:** text made by `<>` and `#{}` inside a loop is never freed unless the program frees it.
- **No syntax for prepending a clause:** the engine supports it (`EXPR_CLAUSE_PREPEND`), but the Elixir-like syntax has no way to write it.
- **No floats.**
- **Shared code with alter:** none yet. If both settle, the dual-mapped memory, trampolines and crash handling could become one shared core.
