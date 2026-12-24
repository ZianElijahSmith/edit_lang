# Edit Design Notes

A running log of why Edit exists, how the raw 64-bit engine works, and what's still open.

## 2026-12-23: Splitting into Two Languages

While building Alter, I ran into a real architectural split between two goals:
- **Alter:** 63-bit tagged values, built-in lists/tuples/destructuring, runtime type checks, and its own `def`/`cell`/`$` syntax.
- **Edit** (this repo): raw untagged 64-bit machine words and Elixir-like syntax, keeping the Mel Kaye feel where `10` is literally `0x0a` in hex and every bit belongs to the number.

Rather than compromising both in one compiler, I split them into sibling languages.

Core design choices for Edit:
- **Raw 64-bit words only:** Every register holds one raw 64-bit word with no hidden tag bits. The program decides what a word means. Lists and tuples are built by hand from raw memory (`02_lists_by_hand.edit`, `03_tuples_by_hand.edit`).
- **Command name:** `edit_lang` (because Debian already ships `/usr/bin/edit`), with `.edit` source files.
- **Six-letter rule everywhere:** Any word of 6 letters or fewer is spelled out across builtins, REPL commands, and C source (`offset`, `length`, `string_length`, `print_string`, etc.).

## Engine Architecture

Edit keeps the bare-metal raw-word design while bringing in full production engine reliability:

- **Growable dual-mapped `W^X` memory:** Executable code arenas and trampoline tables grow automatically in chunks (no 4 MB ceiling or 256-function cap), mapped once `RX` and once `RW`.
- **Growable `@attr` patch tables:** Machine code loads the pointer to the site table indirectly so `@attr` sites can grow without going stale across thousands of recompiles, and replaced code drops old sites cleanly.
- **`name/arity` dispatch + undefined stubs:** `f/1` and `f/2` are distinct functions. Calling an undefined function hits an explicit stub (`undefined function g/1, called from ..., line N (defined: g/2)`) instead of segfaulting on zeroed memory.
- **Line-accurate errors and crash recovery:** Every emitted instruction records its source line. Faults inside Edit code — or inside C builtins/libc called from Edit — walk the frame chain (with stack-scan fallback for `call r10`) to report the exact function and line, plus a `:revert` hint when raw-patched code crashes.
- **Capped version history & clean `revert`:** Keeps the last 256 versions per function. `revert` recompiles the previous AST instead of restoring stale raw bytes, so `@attr` values stay accurate and raw patches undo cleanly.
- **No guessing on strings:** `print` prints a word as a number, `print_string` prints it as text, and `#{x}` always formats `x` as decimal. String literals are interned; dynamically created strings belong to the program and can be freed with `free(s)`.
- **Raw-patch safety warnings:** Non-blocking warnings fire if a raw hex or bit patch touches a function's prologue or epilogue.
- **Inline memory primitives:** `allocate`, `free`, `load_word`, `store_word`, `load_byte`, `store_byte` (each load/store compiles inline to a single x86-64 instruction), plus `print_hex`.
- **Live self-modification:** Dual-mapped `W^X`, `once` (self-patching `jmp`), `@attributes` stored inside `mov rax, imm64`, and all four live inspection layers (`ast`, `asm`, `hex`, `binary`).

## Benchmarks & Testing (2026-12-23)

- `fib(35)`: 0.15 s.
- 100,000 live rewrites: 0.27 s, 16 MB peak memory.
- Test suite: 26 tests passing (`make test`, ~0.3 s).
- Examples and stress tests run clean under AddressSanitizer and UBSan.

## Known Gaps and Open Questions

- **Error locations after tail calls:** "called from" names the caller's caller because a tail jump doesn't push a new return address.
- **Builtins taking `:name`:** `inspect_asm(:f)`, `revert(:f)`, etc. currently pick the first defined `f` when multiple arities exist; there's no `f/2` form there yet.
- **Dynamic string lifetime:** Strings created by `<>` or `#{}` inside loops stay allocated unless freed with `free(s)`.
- **Clause prepending syntax:** The engine already has `EXPR_CLAUSE_PREPEND`, but Edit's Elixir-like syntax doesn't expose an operator for it yet.
- **No floats yet.**
- **Shared core with Alter:** None yet. Once both languages settle, the dual-mapped arenas, trampolines, and signal handler could become a shared C base.
