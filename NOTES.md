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
- **No guessing on strings:** `print` prints a word as a number, `print_string` prints it as text, and `#{x}` puts in a whole number. String literals are interned; dynamically created strings belong to the program and can be freed with `free(s)`.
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

## 2026-12-24: ARM64 (Raspberry Pi and Android)

I want Edit to run on the device itself, not only on my laptop talking to it. A Raspberry Pi with the 64-bit OS and an Android phone are the same machine to Edit (Linux on ARM64), so one backend covers both.

- **ARM has its own files:** `src/arm64.h` (instruction encoders, each checked against `llvm-mc`) and `src/arm64.c` (the emitter: the same six `codegen_*` functions as `codegen.c`). The Makefile builds one or the other by `uname -m` (since 2026-12-27 both are built, and `src/backend.c` picks one). The builtin table moved out of `codegen.c` into `src/builtins.c` / `builtins.h` so both emitters share it. Everything else changed only inside `#if defined(__aarch64__)` blocks: the crash handler reads ARM's `pc`, `sp` and `x29`, the "called from" scan looks for `blr x16` instead of `call r10`, `system_call` uses `svc #0`, and the banner says which machine it is. x86-64 builds exactly as before.
- **Numbers in a pool:** every ARM64 instruction is 4 bytes, so a 64-bit number can't sit inside one the way `mov rax, 10` holds it. Each function keeps its numbers in 8-byte slots after its code and loads each with one `ldr`. That keeps the Mel idea: `10` is still `0a 00 00 00 00 00 00 00` in the machine code, and patching it changes the number. `@attributes` are those slots; `@name = value` rewrites them. Calls load their target from the pool too (`ldr x16, =target; blr x16`).
- **Same registers, new names:** `x0` is the result (`rax`), `x1` the second value (`rcx`), arguments go in `x0`–`x5` (six again), `x29`/`x30` are the frame pointer and return address.
- **Division by zero:** ARM's `sdiv` quietly answers 0, so Edit checks first and raises the same signal x86-64 gives (`SIGFPE`), from inside the function, so the error names the right function and line.
- **The caches:** ARM keeps separate caches for code and data. After any change to code (`once`, `@name =`, `patch_hex`, a rewrite) the CPU is told to drop the old bytes, or it could keep running them.
- **Android:** the Android C library only declares `memfd_create` from Android 11, so on Android Edit asks the kernel for it directly. Termux needs no root; without root, device files are off limits and Android's app filter refuses some system calls.
- **How I tested it:** cross-compiled with `clang --target=aarch64-linux-gnu` and ran under `qemu-aarch64` on my laptop: all 46 tests pass (and with UBSan), all the examples run, 1,000,000 tail calls run in constant stack, and frames bigger than 4 KB work. The x86-64 build still passes 46 + 43 (and under ASan/UBSan).
- **On a real phone:** a Samsung Galaxy (SM-S166V, Android 16) in Termux, no root: it builds with `-Werror`, all 46 tests pass, and a cache check that rewrites one instruction 20,000 times (`add` and `sub`, back and forth) got every answer right, so the CPU really does drop the old code. Android doesn't let apps read `/bin/ls`, so `06_elf_header.edit` reads `edit_lang` itself (`/proc/self/exe`) there.
- **My Raspberry Pi can't run it:** it's a Pi 2 Model B V1.1, a 32-bit Cortex-A7. A Pi 2 V1.2, Pi 3, Zero 2 W, Pi 4 or Pi 5 with the 64-bit OS should work.
- **Still x86-64 only:** `edit_sandbox` (its seccomp filter and system call list are x86-64's), and the x86 Mel example `04_mel_patch.edit` (the ARM64 one is `04_mel_patch_arm64.edit`).

## 2026-12-24: melbox

The sandbox has a second name: **melbox**, after Mel Kaye. `make` builds `sandbox/melbox` as a link to `edit_sandbox`; started as `melbox`, it uses that name in its messages, its report (`--- melbox report ---`) and its hints. Started as `edit_sandbox`, nothing changes. Sandbox tests: 47.

## 2026-12-25: melbox on a real phone, and build_android.sh

melbox ran on my phone (Samsung SM-S166V, Android 16, kernel 5.15, Termux). As expected, Android gives it no Landlock and no namespaces, so it runs on its own path checks, and those held: the code ran, and reading a Termux file it wasn't given was refused. Getting there took four fixes:

- **edit_lang crashed at start inside melbox:** Android's program loader reserves gigabytes of address space for its CFI shadow, and melbox limited the address space to 1 GB. On Android melbox limits the memory a program writes instead (`RLIMIT_DATA`).
- **melbox then stalled forever:** it waited for the seccomp listener to say "nobody left", which Android's kernel seems to say only once the child is collected, and melbox collected it only after waiting. Now it asks directly whether the child has ended. This one was a real bug on any kernel like that.
- **Android's loader and memory allocator read a few system places at start** (`/odm/lib64`, `/product/lib64`, two `/sys/kernel/mm` settings): those are system reads now, not "outside", and not devices for the device log either.
- **Android's own app filter is stricter for two things:** it kills the program (`SIGSYS`) for System V shared memory and for calls newer than melbox's tables, where melbox would only refuse. The report now says `SIGSYS` and names Android's filter; the tests expect that on Android.

Example 06's test now finds the file by the size the example prints, since Termux seems to send other programs' `/bin/...` to its own folder while edit's `open` goes straight to the kernel.

`build_android.sh` builds, tests and installs edit_lang and melbox in Termux: it checks it's on Android, on ARM64, and not in Download (Android won't run programs from there), installs `clang` and `make` if they're missing, and puts both programs on the PATH. On the phone: it built, edit passed 45 (06 skipped), melbox 82 of 85, and the last 3 (the `--ask` tests, thrown off by those `/sys` reads) are fixed here, waiting for the next phone run.

## 2026-12-25: melbox gets --ask, a device log, namespaces and ARM64

Two more holes, found while building this round (the report said "refused by the kernel" for the first one, and it wasn't):

- **A file's mode, owner, times and extended attributes:** Landlock doesn't cover them. A probe made a file outside the sandbox `rwxrwxrwx` and set its time to 1970. Now melbox checks `chmod`, `chown`, `utime(s)`, `utimensat`, `setxattr`/`removexattr` (and their `f`/`l` forms) itself: only inside what it may write. `fchmod` on the code file (which it may only read) is refused too, and so is `chattr` through `ioctl`.
- **System V shared memory:** `shmget` and `shmat` reached my desktop programs' shared memory segments. Now the code gets its own IPC namespace, or the calls are refused.

melbox now checks every path itself, not only Landlock: it walks the path the way the kernel will for the code (through the code's own view of the files, following each link), and anything through `/proc` (`/proc/self`, `/dev/fd`) counts as outside, since those links mean something else to melbox. A link in the scratch folder pointing at one of my files gets the file's real path in the report. System calls newer than its tables (after Linux 6.12) are refused as unknown.

New:

- **Namespaces**, when the system lets a user make them (Debian does): its own empty network (without `--network`), its own IPC and hostname, and its scratch folder as a tmpfs in memory, capped by the kernel at twice `--disk` (melbox stops it at `--disk`). `--keep` keeps the folder on disk instead. No PID namespace: the code would become process 1 there, which changes how signals reach it.
- **Device log:** given a device (or a `/sys` file) with `--read`/`--write`, every read, write, memory map and `ioctl` on it is logged, writes with their first bytes in hex, `ioctl`s by name (serial, USB, HID, I2C, SPI, GPIO) or taken apart. `TIOCSTI`, `TIOCLINUX` and `TIOCCONS` (typing into or taking over a terminal) are always refused. Reads and writes are watched only when a device was given, so other code runs at full speed.
- **`--ask`:** y / n / always / never / stop, before anything outside the scratch folder. The time limit pauses while it waits. While testing it, it deadlocked: after a question it read the code's output from an old "there's output" signal, and waited on an empty pipe while the code waited on it. The output pipes don't wait anymore.
- **ARM64:** a system call table for ARM64 (from the kernel's shared table), the ARM64 crash report, and machine-code tests for both machines. It builds for ARM64 Linux and Android with `-Werror`, but qemu can't run seccomp, so it's only been tested for real on x86-64 so far. On Android there's no Landlock and no user namespaces, so it would rely on melbox's own path checks. `MELBOX_PRETEND_NO_LANDLOCK=1` and `MELBOX_PRETEND_NO_NAMESPACES=1` run that way here, and all the tests pass like that too. Android's own app filter answers some calls with `SIGSYS`; during setup melbox turns that into "not supported" and falls back.

Still not covered: `stat` and friends can tell whether a file outside exists and how big it is (they can't read it); for a device, melbox sees what the code asked to read or write, not how much the device really took. Sandbox tests: 87 (and 86 with no namespaces), also under ASan.

## 2026-12-25: Auditing melbox

I tried to break out of melbox with harmless probes, and found holes the report missed (it said "stayed inside the sandbox"):

- **Changing other processes:** `prlimit64` worked on the supervisor, and would have worked on any process of mine (my shell, my browser): the kernel allows it for the same user, and Landlock doesn't cover it. The same goes for `setpriority`, `ioprio_set`, `sched_setaffinity` and the other `sched_*` calls, `migrate_pages`, `move_pages` and `get_robust_list`. Now they work only on the code itself; on anything else they're refused and reported, and the "every process of a user" forms are always refused.
- **Other ways to send signals:** `rt_sigqueueinfo`, `rt_tgsigqueueinfo` and `pidfd_open`. On Linux 6.12, Landlock already blocked the signals, but silently; on older kernels they'd have gone through. Now the supervisor refuses and reports them on every kernel.
- **Local sockets with `--network`:** a Unix socket reached my D-Bus session bus, and through it `systemd --user` could start any program outside the sandbox (ssh-agent would have been reachable the same way). Now `--network` means IPv4 and IPv6 only, for `socket`, `connect`, `bind` and `sendto`.
- **Filling the disk:** each file was limited to 64 MB, but the number of files wasn't. Now the scratch folder has a budget (`--disk`, 256 MB by default, at most 10,000 files and folders), checked whenever the code opens a file for writing, a few times a second, and once more at the end.
- **`bytes` mode** cleared its environment: the machine code runs inside the sandbox's own process, so it could have read my environment variables.

What already held: the child has no terminal (`setsid`), reads `/dev/null`, has every file descriptor past 2 closed, and runs `edit_lang` with a three-variable environment. Sandbox tests: 59.

## 2026-12-25: Three Fixes on the Way to 1.0

- **`:f/2` names one function.** `revert(:f)`, `patch_hex(:f, ...)`, `inspect_asm(:f)` and the rest took the first `f` they found, so with `f/1` and `f/2` both defined, `revert(:f)` could leave the rewritten one as it was. Now `:f/2` (no spaces) is exactly `f/2`, and a plain `:f` that could mean several functions is an error that lists them. `:f / 2` with spaces is still a division. `snapshot` writes raw patches with the arity too.
- **Variables start at 0.** A variable first set inside an `if`, `while`, `once`, a later `cond` test, or the right side of `and`/`or` had a stack slot but no value when that code didn't run, so reading it gave whatever was on the stack. Edit now sets the slot to 0 before the code that may not run (`inspect_asm` shows `y starts as 0`). Functions without such a variable compile to the same bytes as before. Variables set in a `case` or `cond` arm still belong to that arm.
- **`source` keeps `\#{`.** The printer dropped the backslash, so rewriting a function with its own source (or loading a snapshot) turned that text into `#{...}`.

## 2026-12-25: The Other Bugs From the 1.0 List

- **What I write is kept or refused, never quietly changed.** A number over 64 bits wrapped around, `"\0"` and `"\x41"` turned into plain letters, and a name over 63 characters was cut, then reported as undefined. Now each is an error with a line and column. `\e` and `\xNN` are real escapes, and `source` writes control bytes that way, so printing a function's source can't send them to my terminal.
- **`free` knows what Edit handed out.** Every address from `allocate`, the string builtins, `read_file` and so on goes in a small hash set until it's freed. A double `free`, or a `free` of something else, used to make the C library stop the whole program, prompt included; now it's a normal error with the line. Running out of memory in a builtin is one too. Edit still doesn't check stores: writing past a block can damage the heap.
- **The prompt** reads lines of any length (it split them at 1,023 characters), keeps reading while a `(` is open, and says what's missing if the input ends inside a block.
- **Nesting has a limit: 2,000 levels** (`EDIT_MAX_NESTING`) of parentheses, blocks and operators in a row. The parser and the code generator call themselves once per level, so about 20,000 parentheses used to crash Edit. 2,000 fits in the usual 8 MB stack even in an unoptimized or AddressSanitizer build.
- **One operator parser instead of ten.** There was a nearly identical function for each precedence level. Now there's one, with a table (`eprecedence`). On 10,458 random functions the old and new parsers printed the same source.

## 2026-12-25: Arguments, exit, and load_file

What a script needs before it's a tool:

- **`argument(index)` and `argument_count()`:** what follows the file name on the command line, as text. Past the last one it's `0` (`nil`), so `if argument(1)` asks whether it was given.
- **`exit(code)`:** 0 to 255. Linux keeps only the low 8 bits, so `exit(256)` would have said "it worked"; it's an error.
- **`load_file(path)`** runs at the moment it's called, like `rewrite`, not before the program starts. That fits Edit: a running program can load a new version of a file over the old one, and `revert` goes back. The cost is that the loading file is already compiled by then, so it can't use the loaded file's top-level variables by name. Functions and `@attributes` work, since calls find their function when they happen.
- **Relative paths** start from the folder of the file being run, not the current folder, so a program with two files works from anywhere. `read_file`, `open` and the rest still use the current folder, like every other command-line tool.
- **Errors name the loaded file.** A line number alone doesn't say which file. Every function remembers the file it came from (`FnDef.file`), and top-level code is a stack now (`TopCode`), one level per file being loaded. The program's own functions are shown as before.
- **A function can't take a builtin's name.** Calls always went to the builtin, so `def exit(x)` was ignored without a word. New builtins would have made that happen more often.
- **melbox:** `melbox run FILE.edit -- ARGUMENT...` passes arguments on. The `--` keeps them apart from melbox's own options, so nothing meant for the code can loosen the sandbox. A loaded file needs `--read`, and `check` lists `load_file`.

## 2026-12-25: break, return, calls to an address, and --version

- **`break` and `return`** are jumps. `return f(x)` is a tail call, so it takes no stack. Both can sit anywhere a value can (`if n == 0 do: return 5`, `x = y or return`).
- **Leaving `once` early** still marks it as done. The block rewrites its own jump at the end, so a `return` in the middle would have skipped that and run the block again. Now every way out does the rewrite first.
- **`address.(arguments)`** is Elixir's syntax for calling a function value. The dot is needed because `g(x)` already means "the function named g". It's called like a C function, with nothing checked: any address with code works.
- **An address stays with its version.** `code_address(:f)` is where that version's bytes are, and `alter` puts the new version somewhere else. `code_address(:f).(x)` looks it up each time and always runs the newest.
- **A call to a place without code** says so, with the line that called it: the crash is at the address itself, so the return address says where it came from.
- **`source` lost parentheses** around an assignment inside an operator: `(x = 5) + 1` came out as `x = 5 + 1`, which gives `x` another value. `return` would have had the same problem.
- **melbox `check`** lists calls to an address, since it can't see what they run.

## 2026-12-25: a prompt like Eli's

- **One input is a whole block,** not a line. The line editor holds all of it and asks the prompt on Enter whether it's finished (`Question.finished`, which uses the tokenizer). So a line further up can still be changed, and history gives blocks back whole.
- **A text longer than the window** is shown through a window of rows around the cursor. Otherwise its first rows would scroll away, and every key would leave another copy of them behind. When it runs, all of it is drawn once.
- **The colors have their own small lexer** (`colors.c`), because the real one stops at the first error and half-typed code is full of them. It gives every byte a color, so the drawing doesn't need to know anything about code. A test checks that it knows every word the real one knows.
- **Colors are off until the prompt turns them on,** so a file or a pipe gets the same bytes as before.
- **A paste doesn't run by itself** any more, not even its first lines.
- **Ctrl+C together with another key:** the key was read first, though the terminal had thrown away everything typed before Ctrl+C. Now Ctrl+C goes first.

## 2026-12-25: try, lists, maps
- **`try`** is a `setjmp` in the machine code. `rt_try_begin` puts a frame on a list, and an error (from a builtin, or a CPU fault through the signal handler) jumps to the innermost frame instead of to the base. Leaving a try by `break` or `return` closes its frame first, and nothing in it is a tail call.
- **Ctrl+C skips every rescue.** The jump to a rescue counts as C code, like a builtin: a Ctrl+C in it takes effect at the first edit instruction after it.
- **Words stay raw.** Lists and maps are addresses. The table of what `free` accepts now also says what is at each address (text, binary, list, map), and that's all `print_value` and the error messages use.
- **A map** is an array of pairs in the order they came, with an open-addressing index. It copies text keys, so the program can free or change its own.

## 2026-12-26: func, C libraries, and taking binaries apart

- **A `func` without outside variables is only code.** It's compiled once, with the function it's in, and its address is the value. One with outside variables is a small stub (it loads the address of the values and jumps) plus the copied values. So the code is compiled once however many funcs a loop makes, and a million of them that are freed stay at 25 MB. Freed stubs are kept for a while with code that raises "this func was freed", so a late call is an error and not a crash.
- **Copies, not the variables themselves.** `n = 1000` after `func x -> x + n end` doesn't change the func, as in Elixir. Sharing them would need variables that outlive their function, and then somebody has to clean them up.
- **The dot.** `f.(5)` was already the call to an address, so a func, `code_address(:f)` and a C function are all called the same way, with C's calling convention. That's also why C can call a func (`qsort`), and why there's no check on the number of arguments.
- **`<<...>> = x`** is the same pattern as in `case` and `def`. The compiler puts a table of its parts in the runtime, and one C function reads the bits. The names come from Elixir (`binary-size(n)`, `signed`).
- **Memory stays by hand, for good.** Automatic cleanup will never be part of Edit: it would hide what this language wants to show, and people who learn Edit learn how memory works without learning C first.
- **`"#{x}"`** puts in a text now, because Edit knows which addresses are its texts. A C text is only a number to it: `"" <> address` copies it.

## Benchmarks & Testing (2026-12-23)

- `fib(35)`: 0.15 s.
- 100,000 live rewrites: 0.27 s, 16 MB peak memory.
- Test suite: 26 tests passing (`make test`, ~0.3 s).
- Examples and stress tests run clean under AddressSanitizer and UBSan.

## Decimals (64-bit floats)

- **No type tag, so other operators.** A word doesn't say that it's a decimal, and neither does the processor: `add` and `addsd` are different instructions. So the program picks, with `+` or `+.`, as in OCaml. That keeps `10` the byte `0a` and every value a whole word.
- **How they compile.** The words stay in the ordinary registers and on the stack. An operator moves both into `xmm0` and `xmm1` (`d0` and `d1` on ARM64), does one instruction, and moves the result back. Simple, not fast: a chain of operators goes back and forth each time.
- **Mix-ups.** The parser knows some expressions for sure (`1.5`, `a +. b`, `float_sqrt(x)`, `list_length(x)`), and refuses `1.5 + 2`, `print(1.5)` and `"#{1.5}"`. It doesn't follow variables: that would be a type system.
- **nan.** x86-64's `ucomisd` sets the flags for "less" and "equal" with nan, so `<.` and `<=.` compare the other way around, and `==.` and `!=.` also look at the parity flag.
- **C functions.** `library_function(m, "double pow(double x, double y)")` reads the line and makes a small stub that moves words to the registers of the C calling convention. One stub per function and line, never freed.

## 2026-12-26: Android marks its addresses

On my phone 51 tests failed that passed everywhere else, also on ARM64 in the emulator. Android puts `0xb4` in the highest byte of every address that `malloc` gives. The processor ignores that byte, but in Edit a word is its 64 bits: the address of `:f` was a huge number below 0, and `source(:f)` said that it isn't a name.

- **No hidden tag bits, not even Android's:** `edit_lang` asks Android at its start to hand out plain addresses (`mallopt`, `rt_plain_addresses`). If an old Android refuses, the few places that ask "can this be an address?" know the mark.
- **It can be tested without a phone:** the ARM64 build with a `malloc` that adds the mark fails the same tests as the phone did.
- **melbox and names:** programs on Android don't ask a name server themselves, but the system, through the local socket `/dev/socket/dnsproxyd`. With `--network`, melbox lets a program connect to that one, and to no other local socket.

## Modules, https, and code of other machines

- **A module is a name, not a thing.** `Money.total` is an ordinary function whose name has a point in it. The parser turns the short names inside a module into the full ones, so the engine, `alter` and `snapshot` needed nothing new. A call that could mean two things (your `Door.free` or the builtin) is an error, not a guess.
- **`[first | rest]` copies the rest.** Lists are arrays, not linked cells as in Elixir, so `rest` is a new list. Walking a long list that way costs time and memory; `for` doesn't.
- **OpenSSL is opened at run time** (`dlopen`), so Edit still builds and runs without it. Certificates and host names are always checked; there is no switch to turn that off.
- **No time limits on the network** yet, and one connection at a time, on purpose: this isn't what Edit is for.
- **The disassemblers are written for Edit,** without a library, and only read. They were compared with others on random bytes: `llvm-mc` (ARM, Thumb, AVR), `ndisasm` (8086, 80386), GNU binutils (Z80, Game Boy) and `da65` (6502), until every instruction that both knew was the same, apart from spelling. ARM goes up to ARMv7 (the Cortex-A7 of the Pi 2) without NEON, and 32-bit x86 has no MMX and SSE. x86-64 (compared with `ndisasm`) has SSE2 but no AVX; ARM64 (compared with `llvm-objdump`) has no SVE, and only the vector instructions that compilers use most. What isn't valid on the machine is shown as data.
- **One way to write numbers.** `0x10` for every processor, instead of `$10` or `10h`, so that what you read can be typed into Edit.

## Edit's own functions as machine code

- **`inspect_asm(:print)` reads the running program.** The builtins are C, and there's no edit code to show, but there is machine code. The builtin table says where each function starts, and the program's unwind list (`.eh_frame_hdr`) how long it is. That list is there in a stripped program too, so nothing extra is stored when Edit is built.
- **The names behind the `;`** come from the symbol table in the program file and from the relocations (`printf`). A stripped Edit shows fewer of them.
- **Read, not patched.** `patch_hex(:print, ...)` is refused: Edit needs its own functions to keep running, to show the error too.
- **Some builtins have no code of their own.** `load_word`, `store_byte` and `byte_swap` become an instruction in the function that uses them, and `inspect_asm(:load_word)` says so.
- **Checked against** `objdump` and the symbol table: all of them, on x86-64 and ARM64, every instruction.

## Programs, libraries and tracing

The ideas come from ERESI, a set of tools for ELF files, debugging and tracing. Edit has the parts of it that fit a language: reading a program, finding a function, seeing where its code can go, changing a copy, and watching calls.

- **`src/elf.c` believes nothing in the file.** Every number is read by one function and every name by another, and both stay inside the file. 15,400 damaged programs went through it with AddressSanitizer without a problem. Its symbols, sections and libraries are the same as `readelf`'s for programs, libraries and `.o` files, and its library jumps the same as `objdump`'s.
- **The names behind the `;`** in `:elf FILE NAME` come from the symbol table, the relocations, and the jumps to libraries (`.plt`, on x86 and ARM64). In a `.o` file the addresses are still 0, and the relocations say what belongs there.
- **`trace(:f)` uses the trampoline** that every call goes through anyway. While `f` is traced, its trampoline goes to a small stub, which calls C with the same values, and that calls the code. A function that isn't traced costs nothing extra, and `alter` keeps working, because the code is looked up at each call.
- **A running program you own.** `live_function(pid, path, name)` finds where a function of a program that's already running sits in its memory this run (it reads `/proc/PID/maps` and the file; the load address differs every time). `open` on `/proc/PID/mem` then reads or rewrites its code in place — live patching, the way a debugger works. The kernel allows it only for your own programs, or as root. It goes by the function's offset in the file, so it's the same arithmetic for a fixed-address program and one loaded anywhere.
- **Left out on purpose:** reaching into a program you don't own or the kernel, and hiding a change from the program or from the tools that look at it. Edit changes itself, its own files, and programs you run or are allowed to.

## 2026-12-27: `--build`, a program that runs by itself (the first version)

The first two points changed later that day: see "`--build` puts machine code in the file" below.

- **The compiler comes along.** A built program is a copy of `edit_lang` with the text of its files behind it. Machine code alone would be smaller, but `alter`, `rewrite`, `source` and `revert` need the compiler and the source while the program runs, and they are what Edit is for. Compiling at the start takes about a millisecond.
- **A mark in the program says where the text is** (`g_built` in `src/build.c`). `--build` fills in two numbers behind it in the copy. An ordinary `edit_lang` sees a 0 there, and never opens its own file, so nothing changes for it or for melbox.
- **Files keep their names, not their places.** They're kept as seen from the folder of the first file (`lib/lists.edit`), so the program doesn't tell where it was built, and `load_file` finds them as if they lay next to the program.
- **Only written-out paths are put in.** A path that's put together while the program runs can't be known. `--build` says so instead of guessing.

## 2026-12-27: `import`, forensics, and a crash that wasn't one

- **A package is a file, not a format.** `import money` runs `money.edit` or `money/money.edit`, and `src/packages.c` only decides where to look. No list of packages, no version numbers, no installer: `git` does that better. If a tool for it comes one day, it only has to put folders in the right place.
- **The file's own folder comes first**, so a package finds its own parts, also if another package has a file with the same name. That also means a file next to a program can hide a package with its name, as in Python.
- **Once, by the file and not by the name.** Files are told apart by their device and inode, so a package that's reached by two paths still runs once. A file that stops with an error doesn't count as imported.
- **`import` is a word of the language and becomes a call of a builtin** (`EXPR_CALL "import"`), so both code generators got it for free.
- **`src/forensics.c` treats every file as an attack.** Every number is read by a function that knows where the file ends. 12 million damaged files went through `file_types.c` with AddressSanitizer without a problem. Files are opened without changing their "last read" time where Linux allows that (`O_NOATIME`).
- **`list_sort(list, func)` didn't crash.** With clang's `-fsanitize=undefined`, about one run in fifty did. Its "function" check reads the 8 bytes *in front of* every function that's called through a pointer. Edit's functions have nothing there, and one that starts a page has no memory there at all. An ordinary build has no such check: 0 crashes in 3,000 runs. `make test-memory` leaves that check out (`-fno-sanitize=function`): 0 in 800.
- **1,900 operators in a row** failed only with AddressSanitizer too, because it makes the stack frames of C much bigger. `make test-memory` uses a stack of 64 MB.

## 2026-12-27: `--build` puts machine code in the file, also for another processor

The first `--build`, earlier the same day, put the source text in the file and compiled it at every start. Now it works like a C compiler: machine code goes in, and nothing is compiled at the start. A program of 5,000 functions starts in 0.6 seconds instead of 1.3.

- **Three parts.** `src/build.c` finds the files and compiles them. `src/image.c` keeps the machine code, and starts it again in the built program. `src/executable.c` writes the ELF file.
- **Addresses are the hard part.** Machine code is full of them (a builtin, a text, a variable of a `func`), and Linux puts everything somewhere else at each start. So the file has a 0 there and a note beside it, "here goes `rt_builtin_print`", and the start fills it in. Linkers call that a relocation. Both emitters write every address through one function, so none can be forgotten. Building twice gives the same bytes, and the tests compare them: a forgotten address would differ.
- **The code runs from the same memory as ever.** At the start it's copied into Edit's own code memory. So `alter`, `once`, `@name =`, `patch_hex` and `trace` needed no second version.
- **The trees stay out** unless something needs them. `alter` templates and patterns are always in, because they're data for the program. The source of functions is in only if the program uses a builtin that works with source.
- **Both emitters are in every `edit_lang`.** They write bytes and never run them, so the one for ARM64 works on x86-64 too. `src/backend.c` is a table of functions for each.
- **The builtins for the other processor come from an `edit_lang` for it,** because they're C, and Edit has no C compiler. `make targets` makes that file once. It holds a number made from the source (`SOURCE_ID`), and `--build` refuses one from another version, because the numbers of builtins and the layout of the tables could differ.
- **A call of an unknown function is a warning, not a mistake.** Edit's programs can make functions while they run, so nobody can know. `--build` leaves out the ones whose `def` is written out in a `rewrite("...")`.
- **How I tested it:** the whole test suite ran with each piece of code built first and then run, on x86-64 and as `--target=ARM64` in `qemu-aarch64`. 340 of 355 tests gave the same on x86-64, and 336 of 349 on ARM64. I read the others one by one: the order of messages, texts that depend on where the file is, tests about the prompt or about `--build` itself, and one real difference, on purpose: a mistake in a file that `load_file` or `import` runs stops `--build`, where `edit_lang FILE` only gives an error when it gets there (`try` can catch that one). A program built for ARM64 is the same file, byte for byte, whether x86-64 or ARM64 built it. 251 programs with damaged tables ran with AddressSanitizer: no bad use of memory.
- **Not tried yet:** a program built with `--target=ARM64` on a real ARM64 computer.

## Known Gaps and Open Questions

- **Packages have no versions.** `import` takes whatever is in the folder. A program that needs a certain version keeps a copy of it in `packages/`.

- **Error locations after tail calls:** "called from" names the caller's caller because a tail jump doesn't push a new return address.
- **Dynamic string lifetime:** Strings created by `<>` or `#{}` inside loops stay allocated unless freed with `free(s)`.
- **Clause prepending syntax:** The engine already has `EXPR_CLAUSE_PREPEND`, but Edit's Elixir-like syntax doesn't expose an operator for it yet.
- **Shared core with Alter:** None yet. Once both languages settle, the dual-mapped arenas, trampolines, and signal handler could become a shared C base.
