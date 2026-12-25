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

## 2026-12-24: Prompt Variables and Crash Reports

- **Top-level variables keep their values.** Every prompt input compiles into its own little function, so a variable that lived in that function's stack frame was gone by the next input (`x = 5`, then `x` was undefined). Now a variable assigned outside any `def` lives at a fixed address in the runtime: `x = 5` compiles to `mov rcx, <address>; mov [rcx], rax`, and reading `x` to `mov rax, <address>; mov rax, [rax]`. Variables inside functions still live in the stack frame, and functions still can't see top-level variables (like Elixir). An input that fails to compile leaves no new variables behind. `-i FILE` now hands the file's variables to the prompt.
- **"Called from" after a crash in a builtin is reliable now.** The frame walk and the `call r10` stack scan used to run after `siglongjmp`, reading a stack region the error-reporting code was already reusing, so they found the caller only when the frame sizes happened to line up. The signal handler (on its own alternate stack) now copies the crashed stack first (up to 64 KB, skipped for stack overflows), and both searches read that copy.
- Test suite: 31 tests.

## 2026-12-24: Files, Devices, and edit_sandbox

I think Edit's best use is reverse engineering and hardware work: reading binary formats, firmware and device registers, where a byte you read is exactly that byte. So Edit can now open files and devices.

- **Files and devices:** `open`, `read`, `write`, `seek`, `close`, `ioctl`, `file_size`, `read_file`, `write_file`, `map_file`, `unmap`, `error_text`. They answer the way the kernel does: a failure is a negative error code (`-2` is "no such file"), and `error_text(code)` says what it means. `read_file` and `map_file` give back an address, so they stop with an error instead. `map_file` maps shared, so a store changes the file or the device.
- **`system_call(number, a, b, c, d, e)`:** Linux passes system call arguments in six registers too, so one builtin with six parameters reaches every system call that takes up to five arguments. Nothing about the six-argument limit had to change.
- **Sizes and byte order:** `load_16`, `load_32`, `store_16`, `store_32` compile to one instruction each, like `load_word`. `byte_swap`, `byte_swap_32`, `byte_swap_16` are one `bswap` (or `rol`) for big-endian data. `>>>` shifts in zeros (`shr`) where `>>` keeps the sign (`sar`), and `bits(value, start, count)` pulls out a bit field.
- **`hex_dump(address, length)`:** like `xxd`.
- **`06_elf_header.edit`:** reads the ELF header and section table of `/bin/ls` by hand; it matches `readelf` field for field.
- **A fix found on the way:** with `-fsanitize=address`, a crash inside a C function lost its "called from" line, because the address of a local variable can be on ASan's separate "fake stack". The entry point is now `__builtin_frame_address(0)`, which is always the real stack.

**edit_sandbox** (`sandbox/`) is a separate program that ships with Edit, the way pip ships with Python. It's for code I don't trust yet:
- `edit_sandbox check FILE.edit` reads code without running it (with Edit's own parser) and lists every call that reaches outside, by line.
- `edit_sandbox run FILE.edit` runs it in a child process the kernel locks down and reports what it tried. Landlock fences in files (read: the code, edit_lang and the system libraries; write: a scratch folder; more with `--read` / `--write`), TCP, signals, and abstract sockets. seccomp stops the interesting system calls so the supervisor can write them down and refuse the dangerous ones (other programs, new processes or threads, ptrace, mounts, kernel modules, io_uring, x32 calls). It also limits CPU time, memory, file size and wall-clock time. Output passes through with control bytes shown as `\xNN`, so code can't send escape sequences to my terminal.
- `edit_sandbox bytes FILE` runs raw x86-64 machine code (with `--offset` / `--length` to cut it out of a firmware image) the same way, and says where it crashed or what it returned.
- Who enforces what: the kernel enforces everything (Landlock and seccomp). The supervisor can only refuse more, never allow more. If it dies, every watched call fails. It can trust what it reads from the child's memory only because the child can't start threads or processes, so nothing can change those bytes while the child waits.
- What `check` can't see: code compiled from text at runtime (`rewrite`), and what raw stores or raw system calls do. `run` is the real test.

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
