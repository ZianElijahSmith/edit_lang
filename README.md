# Edit_lang 
A language that can edit itself! <br>
Comes with a sandbox (melbox) for dealing with unverified code from hardware!<br>
Can deal with 64 bit raw machine code!<br>

https://github.com/user-attachments/assets/256fa035-e474-4dc2-9dcc-fb45918e2dd9

**In Experimental phase**<br>
Currently works on Linux x86-64 and ARM64 (tested on an Android phone in Termux)<br>

Inspired by Mel Kaye, who wrote self-rewriting programs in raw hexadecimal on the LGP-30, **Edit_lang** is a self-rewriting programming language built around raw 64-bit machine words that can edit itself.

Edit_lang uses Elixir like syntax and compiles straight to native machine code (x86-64, or ARM64 on a Raspberry Pi or an Android phone), no bytecode interpreter, no hidden type tags, and no guessing what a word means.

Like Perl, Edit_lang believes that **there is more than one way to do it**. You can write a choice as an `if`, a `cond`, a `case` or a function with several definitions, and change a running function as source code, as a tree or as single bytes. Take the way that fits your program and your head.

You can rewrite functions at the language level while they run **at runtime**, or read and patch your own live machine code byte by byte and bit by bit **without re-compiling**.

For example, this function does its work once, and then replaces itself with the answer:

```elixir
def total() do
  sum = 0
  n = 0
  while n < 100000000 do
    n += 1
    sum += n
  end
  alter total() do bake(sum) end   # from now on, total is only this number
  sum
end

total()          # 5000000050000000, after about 650 ms
total()          # 5000000050000000, in 0 ms
:source total    # the loop is gone
:revert total    # the loop is back
```

After the first call, `:source total` shows what's left of it:

```elixir
def total() do
  5000000050000000
end
```

Edit_lang is the bare-metal sibling to **Alter**:
- **Alter** uses 63-bit tagged values, built-in lists/tuples, and its own `def`/`cell`/`$` syntax.
- **Edit** uses raw 64-bit words and Elixir-like syntax, keeping a one-to-one match between the numbers you write and the bytes sitting in x86-64 memory.

Neither approach is "better", they make different trade-offs for different kinds of work.

## What Edit_lang is useful for

Because every value is a raw word, a byte Edit_lang reads is exactly that byte.
There's no translation layer between your program and the data. 
That makes Edit_lang a good fit for:

- **Reverse engineering and binary formats:** Open a firmware dump, an executable, or an unknown file format, map it into memory with `map_file`, and walk its structures at the prompt with `load_16`, `load_32`, `load_word`, `byte_swap` and `hex_dump`. Once you've worked out a structure, script it in a `.edit` file. [06_elf_header.edit](06_elf_header.edit) reads the ELF header and section table of `/bin/ls` this way and matches `readelf` field for field.

- **Code of other machines, from 8-bit to 64-bit:** Edit_lang itself is 64-bit raw machine code, and it can read the code of other machines: `disassemble(read_file("kernel7.img"), "arm", 0x8000)` shows the kernel of a Raspberry Pi 2 Model B V1.1 as instructions. It knows the 6502, Z80, Game Boy, AVR (Arduino Uno), 8086, 80386, x86-64, 32-bit ARM, Thumb and ARM64. `instructions` gives the same as a list of maps, so your own program can follow the jumps and calls, and `find_texts` finds the texts in a ROM. [11_other_machines.edit](11_other_machines.edit) does it for a Pi, DOS and a Commodore 64.

- **Looking inside programs and libraries:** `:elf /bin/ls` shows what a program is made of, and `:elf FILE NAME` the machine code of one of its functions, with the names of the functions it calls and the texts it uses. `elf_info`, `elf_symbols` and `elf_function` give the same to your own program, `code_blocks` shows where the code can go, and `trace(:f)` shows the calls of your own functions while they run. `live_function` goes one step further: it finds where a function sits in a program that is **already running**, so with `open` on `/proc/PID/mem` you can read or rewrite its code in place, the way a debugger or a live patch does (your own programs, or ones you have permission to change). [12_elf_tools.edit](12_elf_tools.edit) rewrites one function in a copy of Edit on disk, and [13_live_patch.edit](13_live_patch.edit) rewrites one in a running program. The ideas come from the [ERESI](https://github.com/thorkill/eresi) tools.

- **Security research, CTFs and cracking:** The same raw reading works on a compiled program's own machine code. Find a function with `elf_function`, read its instructions with `disassemble`, or byte by byte with `load_byte`, `load_32` and `load_word`, and pull constants straight out of them: an XOR key, a length check, the file offset of some hidden data. Then read the whole binary with `read_file`, change the bytes you want with `store_byte` / `store_32`, and write it back with `write_file`, for example rewriting a password check to always pass. The demo video does this to a small password-checking program: it recovers the password out of the bytes of the check (which `strings` can't show, because they're stored scrambled), then writes a copy that opens with any password. It's a quick way to work a capture-the-flag challenge, study a piece of malware, or see how well your own program hides a secret. Do this only on programs you wrote, or that you have permission to test.

- **Hardware development from a Linux machine:** Linux exposes hardware as device files: serial adapters (`/dev/ttyUSB0`), SPI (`/dev/spidev*`), I2C (`/dev/i2c-*`), GPIO, and UIO devices. Edit_lang can `open` them, `read` and `write` them, send `ioctl` control requests, and `map_file` device memory, so you can poke a register, read it back, and try again instantly, the way machine-code monitors and Forth were used for hardware bring-up. Debug probes are reachable too, through OpenOCD's TCP port and Edit's `tcp_*` builtins.

- **Learning and experimenting with machine code:** See how each line compiles (`inspect_asm`, `inspect_hex`, `inspect_binary`), patch instructions by hand (`patch_hex`, `patch_bit`), and explore self-modifying code, hot-patching and JIT techniques.

- **Looking at code you don't trust yet:** `edit_sandbox` (below) reads Edit_lang code without running it, or runs Edit_lang code or raw machine code (for example, bytes cut out of a firmware image) inside a kernel-enforced sandbox and reports everything it tried to do.

Limits to know about:
- Edit runs on Linux on x86-64 and ARM64. 
On a Raspberry Pi or an Android phone it runs on the device itself.
On a microcontroller, it's still the tool on your PC talking to the device.
It doesn't run on a 32-bit computer like the Raspberry Pi 2 Model B V1.1: there, it reads the Pi's code on your PC.
- `edit_lang` itself has no sandbox: code it runs can do anything you can. 
To run code you don't trust or haven't checked, use the separate program `melbox` (also called `edit_sandbox`), which comes with Edit_lang.

Melbox needs more auditing and testing.

## Memory is yours, on purpose

Edit_lang never cleans up memory behind your back, and it never will. You see where memory comes from (`allocate`, a new text, a list), who has it, and when it goes back (`free`, `free_all`). That's what C asks of you too, so Edit_lang is a way to learn it without learning C first: freeing something twice, or something that was never yours, is an error with a line number instead of a silent bug.

## Build and run

Needs `gcc` (or `clang`) and `make` on Linux x86-64 or ARM64, and no libraries besides the C library. `https` uses OpenSSL (`libssl`) if it's there when a program asks for it. The tests also need `bash`, and `python3` for the ones that type at a terminal (without it they are skipped). The binary is named `edit_lang` because Debian already ships a system `/usr/bin/edit` command.

```sh
make                         # build ./edit_lang and sandbox/edit_sandbox
make test                    # run both test suites
make install                 # build, run both test suites, and install if everything passed
./edit_lang 01_words.edit    # run a file
./edit_lang tool.edit a b    # run a file with arguments: argument(0) is "a"
./edit_lang                  # interactive JIT prompt (:help shows how it works)
./edit_lang -e 'print(6 * 7)'
./edit_lang --build tool.edit    # compile it to the program ./tool, which runs without edit_lang
./edit_lang --build tool.edit --target=ARM64    # the same for another processor
```

## Make a program that runs by itself

```sh
edit_lang --build hello.edit                   # makes ./hello (-o NAME gives it another name)
./hello
edit_lang --build hello.edit --target=ARM64    # the same program, for a computer with an ARM64 processor
```

This is what `gcc hello.c -o hello` does for C: your code becomes machine code, and goes into an ordinary Linux executable (ELF). Give it to someone with the same kind of computer, and it runs there without `edit_lang` and without the `.edit` files. Files that the program loads with `load_file("lib/lists.edit")` and packages that it imports are put in too. A mistake in the code shows up before anyone runs it. A call of a function that isn't there gives a warning with the line, and the program is made all the same: `rewrite` could still make that function while it runs.

- **What's in the file:** the machine code of your functions, each under its own name, so `objdump -d hello` and `gdb` show `greet/1`. Next to it is what the code calls, like `print` and `string_split`. In C that's a library. Here it's Edit_lang itself, so the smallest program is about 1 MB.
- **It can still rewrite itself.** `alter`, `rewrite`, `once` and `patch_hex` work as ever, because the compiler comes along. C can't do that.
- **Your source stays with you,** with one exception: a program that uses `source`, `inspect_ast`, `inspect_all`, `rename`, `revert` or `snapshot` has to show or change its own source while it runs, so then the source of its functions goes in. `--build` tells you when it does. The names of functions and the texts in your code can always be read in the file, so don't keep a password in it.
- **What it needs:** Linux, and a C library that isn't older than the one on the computer where `edit_lang` was built.

[LANGUAGE.txt](LANGUAGE.txt), section 1, has the details.

### Programs for another processor

`--target=ARM64` makes a program for ARM64 (Raspberry Pi with a 64-bit system, ARM servers), and `--target=x86-64` one for an ordinary PC. Without `--target`, it's for the computer you're on. `aarch64`, `x86_64` and `amd64` are fine as names too.

Every `edit_lang` can write machine code for both processors. But a program also needs the builtins, which are written in C, so there has to be an `edit_lang` for the other processor to take them from. You make it once, with a C compiler for that processor:

```sh
sudo apt install gcc-aarch64-linux-gnu    # Debian and Ubuntu, on x86-64 (on ARM64: gcc-x86-64-linux-gnu)
make                                      # now also makes targets/edit_lang-ARM64
make install                              # puts it where the installed edit_lang finds it
```

`make targets` makes only that file, and `make targets CC_ARM64=/path/to/compiler` uses another compiler (`CC_X86_64` on ARM64). To keep that setting, write it in a file `local.mk` next to the Makefile. After you change or update Edit_lang, run `make` again: both have to come from the same source, and `--build` checks that.

- **Try it without the other computer:** `sudo apt install qemu-user`, then `qemu-aarch64 -L /usr/aarch64-linux-gnu ./hello`. The tests do that too if you say how: `RUN_ARM64="qemu-aarch64 -L /usr/aarch64-linux-gnu" make test`.
- **Android** has another C library, so such a program doesn't start there. Build it on the phone itself, in Termux: `edit_lang --build hello.edit`.
- **Processors differ in a few places,** and your code decides what to do about them: `system_call` numbers, and the bytes you give to `patch_hex`. `__machine__` is `"ARM64"` or `"x86-64"`, for the computer where the program runs.

## Install and test

`make install` puts `edit_lang`, `edit_sandbox` and `melbox` in `~/.local/bin`, and says so if that folder isn't on your `PATH` yet. If a test fails, nothing is installed. `make install PREFIX=/usr/local SUDO=sudo` installs for every user (only the copying is done with `sudo`), and `make uninstall`, with the same `PREFIX` and `SUDO`, removes them again.

`make test-memory` builds an `edit_lang` in which `clang` checks every use of memory (AddressSanitizer), and runs the tests with it. Do that after a change in the C code: it finds a write past the end of something, which the ordinary tests can miss. The Makefile says why some of its checks are off.

## Running on ARM64 (Raspberry Pi, Android)

The same `make` builds an ARM64 `edit_lang` on an ARM64 machine: `edit_lang` has a code generator for each processor in it (`src/codegen.c` for x86-64, `src/arm64.c` for ARM64), and uses the one for the machine it runs on. The language is the same, and so are the test results; the machine code is ARM's.

- **Raspberry Pi:** needs the 64-bit Raspberry Pi OS (`uname -m` says `aarch64`; the 32-bit one says `armv7l`, and `make` says so). `sudo apt install gcc make`, then `make && make test`.

- **Android phone, no root:** install Termux, put the `edit_lang` folder in Termux's home (`pkg install git`, then `git clone https://github.com/ZianElijahSmith/edit_lang ~/edit_lang`), and run `bash build_android.sh` in it. It installs `clang` and `make` if they're missing, builds `edit_lang` and `melbox`, runs both test suites, and puts both on the PATH (`--no-tests` skips the tests, `--no-path` leaves the PATH alone). By hand it's `pkg install clang make`, then `make && make test`. Without root, Edit_lang still runs, rewrites itself and reads its own files; it can't open hardware device files, and Android's app filter refuses some system calls.

- **Numbers live in a pool:** every ARM64 instruction is 4 bytes, so a 64-bit number doesn't fit inside one. Each function keeps its numbers in 8-byte slots after its code and loads each with one instruction (`ldr x0, =10`). The bytes are still the numbers: `10` is `0a 00 00 00 00 00 00 00` in the code, `@attributes` live in those slots, and `04_mel_patch_arm64.edit` patches one.

- **Division by zero** stops with the same error as on x86-64 (ARM's divide instruction would quietly answer 0).

- **System call numbers are the machine's own:** `getpid` is `39` on x86-64 and `172` on ARM64.
- `edit_sandbox` (melbox) is built on ARM64 too, and runs on an Android phone in Termux. Android gives it no Landlock and no namespaces, so there it relies on its own path checks (the `fences:` line says so), and Android's own app filter kills a program for some calls melbox would only refuse (System V shared memory, calls newer than its tables).

## Raw 64-bit words only

Every value in a CPU register is one untagged 64-bit word:

- **Numbers:** `10` is literally the byte `0x0a` in machine code (`48 c7 c0 0a 00 00 00`), and every bit belongs to the number itself. 
   Arithmetic wraps around just like the CPU: `9223372036854775807 + 1` wraps to `-9223372036854775808`.
   
- **Decimals:** `3.5` is a word too: the 64 bits of a float, `0x400c000000000000`. Nothing marks it, so it has its own operators, with a point: `3.5 +. 4.2`. `+` and `+.` are two different instructions of the CPU, and you pick one. `1.5 + 2` is an error, because the code shows the mix-up. `print_float(x)` shows one.

- **`true`, `false`, and `nil`:** Simply the words `1`, `0`, and `0`.

- **Variables start at `0`:** if a variable is only set inside an `if` or `while` that didn't run, reading it afterwards gives `0` (`nil`).

- **Strings:** A string is just the memory address of its null-terminated bytes.
  - `print(s)` prints the raw address; `print_string(s)` prints the text.
  - `==` compares raw words, so two identical strings at different addresses aren't `==`. Use `string_equal(a, b)` to compare text.
  - Escapes: `\n`, `\t`, `\r`, `\e`, `\"`, `\\`, `\#`, and `\xNN` for any other byte except `0`, which ends a string. An unknown one, like `\q`, is an error.
  
- **Atoms:** An atom like `:ok` is an interned address (one unique address per name), so `==` works directly on atoms.
- **String interpolation:** `"#{x}"` puts in `x`: a text as it is, a whole number as its digits. A decimal needs `float_to_string(x)`.
- **Lists and maps:** `[1, "two", 3]` and `%{"a" => 1}` make them, and `list_get`, `map_set` and the others work on them. The value is an address, like a text. They change in place, and `free_all(x)` gives back one with everything in it.
- **By hand:** you can also build your own out of raw memory blocks. See [02_lists_by_hand.edit](02_lists_by_hand.edit) and [03_tuples_by_hand.edit](03_tuples_by_hand.edit) for working examples.

The words themselves carry no type. Edit remembers which addresses it handed out as a text, a binary, a list or a map, so the prompt and `print_value` can show them, and `list_get(5, 0)` is an error instead of a crash. Machine code never looks at that: `x + 1` adds 1 to whatever `x` is. If a program mixes types of its own, it tags or tracks them explicitly itself (shown in [03_tuples_by_hand.edit](03_tuples_by_hand.edit)).

## Syntax overview

New here? [web_documentation/index.html](web_documentation/index.html) is a tutorial from the first line to patching machine code, with programs to copy, and 30 challenges with answers near the end. Open it in a browser.

[LANGUAGE.txt](LANGUAGE.txt) is a short reference for the whole language: every operator, pattern and builtin, with what it gives back. [EXTENDING.txt](EXTENDING.txt) shows how to call C libraries, write your own, and add a builtin to Edit_lang itself.

```elixir
def add(x, y) do: x + y                  # one-line function
def fact(0) do: 1                        # multi-clause matching in order
def fact(n) when n > 0 do: n * fact(n - 1)
def reverse(list) do: reverse(list, 0)   # reverse/1 and reverse/2 are separate functions

if x > 0 do ... else ... end
case x do
  1 -> :one
  _ -> :other
end
cond do
  x < 0 -> -1
  true -> 1
end
unless x == 0 do ... end                 # "if not"
while i < 10 do ... end                  # break leaves it; continue starts the next round
for x in list do ... end                 # once for each item
for i in range(10) do: print(i)          # 0 to 9, like Python's range; also range(min, max, step)
for key, value in map do ... end         # a map, or the position and item of a list
x += 5                                   # x = x + 5; there's one for every operator
[first | rest] = list                    # takes a list apart; also in case and def
assert(add(2, 3) == 5)                   # an error that shows both sides when it's wrong
defmodule Money do def total(x) do: x * 2 end   # outside: Money.total(5)
page = http_get("https://example.com/")  # map_get(page, "body")
string_match("born 1815", ~r/(\w+) (\d+)/)  # a pattern: ["born 1815", "born", "1815"]
key = read_key()                         # one key, without Enter: "a", "up", "ctrl+x"
p = start_program(["sort"])              # runs next to this one: write_text and read_line talk to it
double = func x -> x * 2 end             # a function as a value; lambda is the same word
double.(21)                              # the dot calls it
list_map([1, 2, 3], func x -> x + n end) # it can use the variables around it
<<magic::16, size, rest::binary>> = data # takes a binary apart; also in case and def
strlen = library_function(library_open(""), "strlen")   # a C function: strlen.("hello")
pow = library_function(library_open(""), "double pow(double x, double y)")   # one with decimals: pow.(2.0, 0.5)
print_float(3.5 +. 4.2)                  # decimals: +. -. *. /. <. <=. >. >=. ==. !=.
<<warm::32-little-float>> = packet       # a 32-bit float from a sensor or a file
try do ... rescue problem ... end        # an error in the first part runs the second
raise("no money left")                   # an error of your own
[1, "two", 3]                            # a list
%{"a" => 1, :b => 2}                     # a map
20 |> fact |> print
x >> 4                                   # shift right, keeping the sign bit (sar)
x >>> 4                                  # shift right, filling with zeros (shr)

alter price(x) do x + bake(fee) end      # live AST rewrite; bake puts a runtime value into the new code
@limit = 10                              # value lives directly inside x86-64 instructions
once do ... end                          # runs once, then patches its own jump away
address.(x, y)                           # call the machine code at an address: code_address(:f).(x, y)
```

A function that adds up a list of any length:

```elixir
def total(numbers) do
  sum = 0
  for each in numbers do
    sum += each
  end
  return sum
end

total([1, 2, 3])       # 6
total(range(1, 101))   # 5050
```

`list_reduce` does the same in one line: it starts at 0, and calls the function once for each item with the sum so far.

```elixir
list_reduce([1, 2, 3], 0, func sum, n -> sum + n end)   # 6
```

## Builtins

| Category | Functions |
|---|---|
| Program | `argument(index)`, `argument_count()`, `exit(code)`, `import name`, `load_file(path)`, `raise(text)`, `assert(condition)` |
| Memory | `allocate(bytes)`, `free(address)`, `bytes_at(address, length)`, `load_word(address)`, `store_word(address, value)`, `load_byte`, `store_byte`, `load_16`, `store_16`, `load_32`, `store_32` |
| Bits and byte order | `byte_swap(value)`, `byte_swap_32`, `byte_swap_16`, `bits(value, start, count)`, `signed_8`, `signed_16`, `>>>` (shifts in zeros; `>>` keeps the sign) |
| Files and devices | `open(path, mode)` (`:read`, `:write`, `:append`, `:read_write`), `read(fd, address, length)`, `write(fd, address, length)`, `seek(fd, offset, :start / :current / :end)`, `close(fd)`, `ioctl(fd, request, argument)`, `file_size(path)`, `read_file(path)`, `write_file(path, text)` or `(path, address, length)`, `append_file`, `file_exists`, `rename_file(path, new_path)`, `delete_file`, `make_folder`, `map_file(path, offset, length)`, `unmap(address, length)`, `error_text(code)`, `system_call(number, a, b, c, d, e)` |
| C libraries | `library_open(path)`, `library_function(library, name)` (or the whole line from C, for `double`), `library_close(library)`, `signed_32(value)` |
| Lists | `range(max)`, `range(min, max)`, `range(min, max, step)`, `list_map(list, function)`, `list_filter(list, function)`, `list_reduce(list, start, function)`, `list_sort(list, function)`, `list_length`, `list_get(list, n)`, `list_set(list, n, x)`, `list_add(list, x)`, `list_insert(list, n, x)`, `list_remove(list, n)`, `list_slice(list, start, length)`, `list_concat(a, b)`, `list_reverse`, `list_equal(a, b)`, `list_find(list, x)`, `list_sort`, `list_join(list, separator)`, `free_all` |
| Maps | `map_length`, `map_get(map, key)`, `map_set(map, key, x)`, `map_has(map, key)`, `map_remove(map, key)`, `map_keys`, `map_values`, `map_equal(a, b)` |
| Time and chance | `time()`, `time_milliseconds()`, `format_time(seconds, "%H:%M")`, `format_time_utc(seconds)`, `time_from(value, system)`, `sleep(milliseconds)`, `random(limit)` |
| Other programs | `run_command(command)`, `command_output(command)`, `environment(name)`, `list_folder(path)`, `process_list()`, `process_list(text)`, `process_info(pid)`, `hardware_info()` |
| Input and output | `read_line()`, `print_value(x)` (texts, lists and maps too), `print(number)`, `print_hex(number)`, `print_string(text)`, `write_string(text)` (no newline), `hex_dump(address, length)` |
| Decimals | `print_float(x)`, `float_to_string(x)`, `float_to_string(x, digits)`, `string_to_float(text)`, `integer_to_float(x)`, `float_to_integer(x)`, `float_round(x)`, `float_round(x, digits)`, `float_sqrt(x)`, `float_absolute`, `float_minimum`, `float_maximum` |
| Numbers | `absolute(x)`, `minimum(a, b)`, `maximum(a, b)` |
| Strings | `string_length`, `string_equal`, `string_concat` (or `<>`), `string_byte`, `string_slice`, `string_contains`, `string_find`, `string_replace`, `string_split`, `string_upper`, `string_lower`, `string_trim`, `string_pad(text, width)`, `string_pad_left`, `string_repeat(text, times)`, `string_starts(text, part)`, `string_ends`, `integer_to_string`, `hex_to_string`, `string_to_integer` |
| Machine code | `inspect_ast`, `inspect_asm`, `inspect_hex`, `inspect_binary`, `inspect_all`, `code_length`, `code_address`, `read_byte`, `patch_hex(:f, offset, byte, ...)`, `patch_bit(:f, offset, bit, value)`. `peek` is another name for `read_byte`, and `patch_byte` and `poke` for `patch_hex`. All but `inspect_ast` and the patches work on Edit's own functions too: `inspect_asm(:print)`, with the colon |
| Rewriting | `source(:f)`, `rewrite(text)`, `rename(:f, :old, :new)`, `versions(:f)`, `revert(:f)`, `snapshot(path)`, `trace(:f)`, `untrace(:f)` |
| Networking | `tcp_listen`, `tcp_accept`, `tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close`, `http_get(url)`, `http_request(method, url, headers, body)`, `tls_connect(host, port)`, `tls_accept(fd, certificate, key)` |
| JSON | `json_to_value(text)`, `value_to_json(x)`, `json_true()`, `json_false()`, `json_null()` |
| Code of other machines | `disassemble(binary, processor, address)`, `instructions(binary, processor, address)`, `find_texts(binary, shortest)`, `code_blocks(binary, processor, address)` |
| Forensics | `hash(data, method)`, `hash_file(path, method)`, `file_info(path)`, `file_type(file)`, `find_files(file)`, `disk_partitions(file)`, `find_pattern(file, "7f 45 ?? 46")`, `find_wide_texts(binary)`, `compare_bytes(a, b)`, `entropy(data)`, `bytes_to_hex`, `hex_to_bytes`, `bytes_to_base64`, `base64_to_bytes`, `xor_bytes(data, key)`, `memory_regions(pid)`, `read_memory(pid, address, length)`, `network_connections()` |
| Programs and libraries | `elf_info(path)`, `elf_symbols(path)`, `elf_function(path, name)`, `live_function(pid, path, name)` |

`:f` names a function. If you have both `f/1` and `f/2`, say which one you mean: `revert(:f/2)`, `patch_hex(:f/2, ...)`, or `:revert f/2` at the prompt. A plain `:f` is then an error, so the wrong one never gets changed.

Memory primitives compile inline to single x86-64 instructions, for example, `load_word(addr)` emits `mov rax, [rax]` and `load_32(addr)` emits `mov eax, [rax]`. Smaller loads fill the rest of the word with zeros. `byte_swap` is one `bswap` instruction, for reading big-endian numbers (network packets, many file formats and chips).

File and device builtins return a word like the kernel does: a failure is a negative error code (`-2` is "no such file"), and `error_text(code)` says what it means. `read_file` and `map_file` return an address, so they stop with an error instead. `map_file` maps the bytes straight into memory and shared, so a store changes the file or the device; length `0` means "to the end of the file". `system_call` reaches any Linux system call that takes up to five arguments.

Strings allocated at runtime (by `<>`, `integer_to_string`, `source`, etc.) are owned by your program: free them with `free(s)` when you're done, or let the OS reclaim them on exit.

**The six-letter rule:** Words of 6 letters or fewer are written out in full (`string_length` instead of `str_len`, `print_string` instead of `puts`, `offset` instead of `off`). Old short names raise a clear error telling you the full name.

## Arguments, exit codes and more than one file

```elixir
load_file("lists.edit")                   # run another file here, then use its functions

path = argument(0)                        # the first word after the file name, or 0 (nil)
if not path do
  print_string("usage: edit_lang tool.edit FILE")
  exit(2)                                 # 0 means it worked; 1 to 255 means it didn't
end
```

- Arguments are text: `string_to_integer(argument(1))` makes one a number.
- `load_file` defines the other file's functions and `@attributes`, runs its top-level code, and gives that code's last value. Loading a file again replaces its functions, like `rewrite` does, and `revert` goes back.
- A relative path starts from the folder of the file being run, so a program works from any folder. At the prompt, it starts from the current folder.
- Variables set at the top level of a loaded file can't be used by name in the file that loads it. Share values through functions, `@attributes`, or the value `load_file` gives back.
- An error in a loaded file names it: `segmentation fault (...) in head/1 (lists.edit), line 6`. Files that load each other in a circle are an error.
- Your own functions can't have a builtin's name.

[07_hex_tool.edit](07_hex_tool.edit) is a small command-line tool made this way. With `#!/usr/bin/env edit_lang` as its first line (and `edit_lang` on your `PATH`), a file runs as a command.

## Packages

A package is Edit code that somebody wrote for others to use: a file `money.edit`, or a folder `money` with a `money.edit` in it. `import` runs it once, and then its functions are there:

```elixir
import evidence                           # packages/evidence/evidence.edit comes with Edit_lang

print_string(Evidence.manifest("photos"))   # the sha256 of every file in a folder
```

Edit looks in the folder of the file with the `import`, in `packages/` next to the program, in the folders of `EDIT_PATH` (with `:` between them), and in `~/.local/share/edit_lang/packages/`. So installing a package is putting its folder in one of those places, for example with `git clone ADDRESS packages/money`. If there's no such package, the error lists all the places.

- Read a package before you run it: it can do whatever your own program can. `sandbox/melbox check packages/money/money.edit` lists every line that reaches outside. `melbox run` needs `--read packages`.
- `--build` puts imported packages into the program, so whoever gets it doesn't need them.
- `import` runs a file once, however often it's imported. `load_file("money.edit")` takes a path and runs the file every time.
- [web_documentation/packages.html](web_documentation/packages.html) is a guide to using, checking, writing and sharing packages.

## Forensics

Edit can look for traces: what a file really is, when it was changed, what was deleted, and what a running program has in memory. Nothing here writes to what it reads.

```elixir
for found in find_files("disk.img") do      # also deleted files: their bytes are often still there
  print_string("#{map_get(found, "type")} at #{map_get(found, "offset")}")
end
print_value(find_pattern("program", "48 8b ?? e8"))   # where these bytes are; ? is any digit
print_string(hash_file("disk.img", "sha256"))         # the same as before: nothing was changed
```

Use it on your own computers, or where you have permission. [web_documentation/forensics.html](web_documentation/forensics.html) solves a small case step by step, and `:help forensics` lists the functions.

## Working with binary data, files and devices

Reading the start of `/bin/ls` at the prompt:

```elixir
file = map_file("/bin/ls", 0, 0)          # the whole file, mapped into memory (read-only here)
hex_dump(file, 16)                        # 00000000: 7f45 4c46 0201 0100 0000 0000 0000 0000  .ELF............
print_hex(load_32(file))                  # 0x464c457f: the magic number, read little-endian
print_hex(byte_swap_32(load_32(file)))    # 0x7f454c46: the same 4 bytes, read big-endian
print(load_16(file + 18))                 # 62: the machine (0x3e is x86-64)
print_hex(load_word(file + 24))           # the entry point
unmap(file, file_size("/bin/ls"))
```

Errors come back as negative numbers, the way the kernel reports them:

```elixir
code = open("/no/such/file", :read)
print(code)                               # -2
print_string(error_text(code))            # No such file or directory
```

What each new builtin does:

| Builtin | What it does |
|---|---|
| `load_16(address)`, `load_32(address)` | Read 2 or 4 bytes; the rest of the word is zero. One instruction each. |
| `store_16(address, value)`, `store_32(address, value)` | Write the low 2 or 4 bytes of `value`; the bytes around them are left alone. |
| `byte_swap(value)` | Reverse all 8 bytes (`bswap`): big-endian ↔ little-endian. |
| `byte_swap_32(value)`, `byte_swap_16(value)` | Reverse the low 4 or 2 bytes; the rest of the word is zero. |
| `bits(value, start, count)` | `count` bits of `value` starting at bit `start`, as an unsigned number: `bits(0xabcd, 4, 8)` is `0xbc` (188). |
| `x >>> n` | Shift right, filling with zeros (`shr`); `>>` keeps the sign bit (`sar`): `-256 >> 4` is `-16`, `-256 >>> 60` is `15`. |
| `hex_dump(address, length)` | Print bytes like `xxd`: offset, hex, and the printable ones as text. |
| `open(path, mode)` | Open a file or device; gives a file descriptor. `mode` is `:read`, `:write` (create or empty it), `:append`, `:read_write`, or a raw number of `O_*` flags. |
| `read(fd, address, length)`, `write(fd, address, length)` | Move bytes between an open file and memory; gives how many bytes moved. |
| `seek(fd, offset, from)` | Move in an open file; `from` is `:start`, `:current` or `:end`. Gives the new position. |
| `close(fd)` | Close a file descriptor. |
| `ioctl(fd, request, argument)` | Send a device a control request (for example, choosing the address of a chip on an I2C bus). |
| `file_size(path)` | A file's size in bytes. |
| `read_file(path)` | The whole file in new memory, with one extra `0` byte at the end so text works with `print_string`. `free` it when done. |
| `write_file(path, text)`, `write_file(path, address, length)` | Create or replace a file with a text or binary, or with `length` bytes from memory. |
| `map_file(path, offset, length)` | Map a file or device into memory, shared: a store changes the file or device. Read-only if you can't write the file. `length` `0` means "to the end of the file". |
| `unmap(address, length)` | Let go of a mapping. |
| `error_text(code)` | What a negative result means, as new text. |
| `system_call(number, a, b, c, d, e)` | Any Linux system call with up to five arguments, by number: `system_call(39, 0, 0, 0, 0, 0)` is `getpid` on x86-64 (`172` on ARM64). Gives the kernel's answer (negative on failure). |

## edit_sandbox (melbox): run code you don't trust yet

`sandbox/edit_sandbox` ships with Edit (built by `make`), the way pip ships with Python. Its other name is **melbox**, after Mel Kaye: `make` also builds `sandbox/melbox`, the same program, and started by that name it calls itself `melbox` in its messages and reports (`melbox check FILE.edit`, `melbox run FILE.edit`, ...):

```
edit_sandbox check FILE.edit            # read it without running it: every call that reaches outside, by line
edit_sandbox run [options] FILE.edit    # run it locked down, then report what it tried (-- ARGUMENT... at the end goes to the code)
edit_sandbox bytes [options] FILE       # the same for raw machine code for this machine, x86-64 or ARM64 (--offset / --length cut it from a bigger file)
```

By default the code may read only itself, `edit_lang` and the system libraries, may write only a scratch folder (256 MB, at most 10,000 files), has no network, and gets 10 seconds and 1 GB of memory. `--read PATH`, `--write PATH` (a file, a folder, or a device such as `/dev/ttyUSB0`), `--network` (IPv4 and IPv6 only: never local sockets such as D-Bus or ssh-agent, which act for you outside the sandbox; on Android also the one local socket that looks up names), `--time`, `--memory`, `--disk` widen that; `--trace-all` reports every system call. It can never start programs or processes, change other processes (signals, resource limits, priorities), or change the mode, owner, times or extended attributes of anything outside its scratch folder. The kernel enforces it:

- **namespaces**, where the system lets a user make them: its own empty network, its own System V shared memory, and its scratch folder in memory, so it can't see or reach those of your other programs;
- **Landlock** for files, TCP and signals;
- **seccomp** for system calls: the watched ones wait for melbox, which checks every path itself (walking links the way the kernel will) before it lets them go on.

The report says which of these it got (`fences:`), and lists what was refused:

```
files:
  open read: /home/me/.ssh/id_ed25519  (outside what it may touch: refused)
processes and signals:
  run the program /bin/sh  (refused)
verdict:  tried to reach outside the sandbox (2 refused or blocked)
```

Exit status: 0 stayed inside and finished, 1 tried to reach outside, 2 crashed / failed / ran out of time, 3 couldn't set up the sandbox. Without Landlock (Android, older kernels) or namespaces it still runs, with melbox's own checks, and the `fences:` line says what's missing.

**Hardware.** Give it a device with `--read` or `--write`, and melbox logs everything that goes to and from it: each write with its first bytes in hex, each read, each memory map, and each `ioctl` by name (serial ports, USB, HID, I2C, SPI, GPIO; an unknown one is taken apart into its type, number and size). `TIOCSTI` (typing into a terminal) is always refused:

```
devices:
  open read and write: /dev/ttyUSB0
  ioctl TCSETS (change the terminal or serial settings) on /dev/ttyUSB0
  write 5 bytes to /dev/ttyUSB0: 68 65 6c 6c 6f
device input and output (totals; how much the device really took or gave isn't seen):
  /dev/ttyUSB0: 1 write (5 bytes), 1 ioctl
```

**`--ask`** stops before anything that reaches outside its scratch folder (opening your files or devices, each write to a device, each `ioctl`, each connection) and asks you first; the time limit waits while you decide:

```
melbox: the code wants to write 5 bytes to /dev/ttyUSB0: 68 65 6c 6c 6f
  allow it? [y]es, [n]o, [a]lways, ne[v]er, [s]top the code:
```

"Always" and "never" remember the kind of call and the device or file, so `a` on a write lets every later write to that device through. Answers can come from a pipe too (`printf 'y\nn\n' | melbox run --ask ...`); when they run out, the answer is no.

## `__file__`, `__loaded__` and `__pwd__`

```elixir
def main() do
  print_string("this is " <> __file__)
  print_string("running in " <> __pwd__)
end

if __loaded__ do: main()
```

- `__file__` is the path of the file the code is in. In a file that `load_file` loads, it's that file. At the prompt it's `nil`.
- `__loaded__` is true in a program run with `edit_lang prog.edit`, and false in the interpreter (the prompt, `:load`, `-i`, `-e`). So `edit_lang -i prog.edit` gives you the functions of the file above without running `main()`.
- `__pwd__` is the folder `edit_lang` is running in.
- `__line__` is the number of the line it's on, and `__function__` the name of the function it's in (`nil` in top-level code): `raise(__function__ <> " needs a number")`.
- `__version__` is the version of `edit_lang`, and `__machine__` is `"x86-64"` or `"ARM64"`.
- `__builtins__` is a text of every builtin name (keywords, functions, variables), space-separated, like Python's `__builtins__`. `list_find(string_split(__builtins__, " "), "while") >= 0` asks whether a name is built in (`string_contains` would also find `load` in `load_file`).
- `<<1, x::16, y::32-little, "text", name::binary>>` makes a binary, as in Elixir: new memory with exactly those bytes. It can hold 0 bytes, because edit remembers its length, and `<>` and the `string_...` functions work on it. On the left of `=`, in `case` and in `def`, the same takes one apart: `<<magic::16, n, name::binary-size(n), rest::binary>> = header`. Edit reads binaries in other ways too: `load_16` and the others, `string_byte`, `hex_dump`, and `inspect_hex` for its own code.
- `__debug__` is the text of the last error: what you typed, then `last error: ...` (up to `__debug__length__` lines); `nil` until one happens. `print_string(__debug__)` shows it. `__debug__length__` is the one special name you can set: `__debug__length__ = 40` (1 to 1000).

`__file__` and `__loaded__` are constants in the machine code. `__pwd__`, `__builtins__` and `__debug__` are asked for each time. At the prompt, `:builtins` prints the keywords (with what each does), the functions, and the variables in one list.

## Looking at the hardware

`:hardware` shows the processor, caches, memory, temperatures, disks, and the PCI and USB devices with their names. It only reads, and needs no root. `hardware_info()` gives the same to a program, as a map.

Linux tells all of this in small files, most of them in `/sys`. Each place has a variable with its path, so you can go further yourself:

```elixir
# The first bytes of each PCI device are its own registers: who made it, and what it is
for name in list_folder(__pci__) do
  <<vendor::16-little, device::16-little, rest::binary>> = read_file("#{__pci__}/#{name}/config")
  print_string("#{name}  #{hex_to_string(vendor)}  #{hex_to_string(device)}")
end
```

`:locations` lists all of them: `__cpu__`, `__disks__`, `__serial_usb__`, `__i2c__`, `__physical_memory__` and 20 more, with what each is for and whether you can read it now. As root, be careful with writing: `__physical_memory__`, `__ports__`, `__msr__` or a disk can stop the computer or destroy data.

## The prompt

`:help` shows how it works, `:help print` explains one function, word or operator with an example, and `:help text` lists a group of them.

```
In [1]: def grade(score) do
   ...:   if score >= 90 do: "top" else: "#{score} points"
   ...: end
grade(score) is defined
In [2]: grade(72)
Out[2]: 94705781874736  "72 points"
In [3]: print
error: line 1: undefined variable 'print' (print is a function: print(x) calls it, and :print is its name)
In [4]: alter grade(score) do "always top" end
grade is now version 2 (:revert grade goes back)
```

A word doesn't know that it's a text. The prompt shows the text next to the number when Edit itself put a text at that address.

It works like [Eli](https://github.com/ZianElijahSmith/Eli):

- **Colors** while you type, and in `:source`, `:asm` and `:help`. `:colors light` is for a light window, `:colors off` turns them off. `EDIT_COLORS=light` (or `dark`, `off`) in your shell's settings is for always; `NO_COLOR` works too.
- **Whole blocks.** Enter runs what's finished, and otherwise starts a new, indented line. `end` moves back to where its block started. The arrow keys go through all the lines. Alt+Enter always starts a new line.
- **Tab** finishes names of functions, variables, `@attributes`, commands and files. On a finished name it shows how to call it.
- **Earlier inputs** are kept between sessions, in `~/.local/share/edit_lang/history` (`EDIT_HISTORY=FILE` for another place, `EDIT_HISTORY=` for none). Type a few letters and press Up to see only what starts with them, or search with Ctrl+R. An input that starts with one space isn't kept.
- **What there is:** `:functions` lists Edit's own functions, and `:variables` the special names and reserved words. `:history functions` and `:history variables` list yours, and `:history f` shows every version of `f`.
- **Programs that run:** `:processes` shows the 20 that use the most memory, `:processes fire` searches, and `:processes 1234` shows one. `process_list` and `process_info` give the same to your program, as maps.
- **Watching a function:** `:trace f` shows each call of `f` with its values and its result, and `:untrace f` stops that.
- **Programs and libraries:** `:elf FILE` shows what's in one, and `:elf FILE NAME` the code of a function in it.
- **Hardware:** `:hardware` shows what the computer is made of, and `:locations` where Linux tells it.
- **`:clear`** empties the window.
- **A paste** is one input, and nothing of it runs before Enter. Ctrl+_ undoes a change, and Ctrl+Y puts back what Ctrl+K, Ctrl+U or Ctrl+W took out.

With a pipe, or a terminal that can't move its cursor, the prompt is a plain `edit>` and results start with `=>`.

## Errors and crash recovery

Runtime errors and CPU faults report the function name and source line without killing the REPL. So does Ctrl+C: it stops the program, and the prompt goes on.

```
edit: undefined function f/2, called from top level, line 2 (defined: f/1)
edit: arithmetic fault (division by zero, ...) in d/1, line 3
edit: segmentation fault (a word was used as an address ...) in bad/0, line 2
edit: breakpoint trap (int3 / 0xcc) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f ...)
```

`try` catches all of these except Ctrl+C, so a server can get past one bad request:

```elixir
while true do
  client = tcp_accept(fd)
  request = tcp_recv(client, 4096)
  answer = try do
    handle(request)
  rescue problem
    print_string("a request failed: " <> problem)
    "error"
  end
  tcp_send(client, answer)
  tcp_close(client)
end
```

If a raw hex or bit patch breaks an instruction, the signal handler catches it, prints a revert hint, and drops you right back to the prompt.

`free` takes only what Edit handed out (`allocate`, the string builtins, `read_file`, ...), and only once. Anything else is an error:

```
edit: free(0x5593c0de2a0): that memory is already free, or edit never handed it out, called from top level, line 3
```

Storing past the end of a block isn't checked: Edit writes where you tell it to.

## Examples

| File | What it demonstrates |
|---|---|
| `01_words.edit` | Raw 64-bit words: wrap-around arithmetic, strings as addresses, atoms |
| `02_lists_by_hand.edit` | Linked lists built from two-word memory cells (`cons`, `head`, `tail`, `reverse`, `free`) |
| `03_tuples_by_hand.edit` | Counted-block tuples and manual value tagging in memory |
| `04_mel_patch.edit` | Scanning `x + 10` for literal `0x0a`, hex-patching, flipping bit 0, and reverting |
| `04_mel_patch_arm64.edit` | The same on ARM64, where the `0a` sits in the function's number pool |
| `05_self_rewrite.edit` | High-level `alter`/`bake`, `@attributes` inside code, `once`, and `revert` |
| `06_elf_header.edit` | Maps `/bin/ls` and reads its ELF header and section table by hand (`map_file`, `load_16`/`load_32`, `hex_dump`); compare with `readelf -h -S -W /bin/ls` |
| `07_hex_tool.edit` | A command-line tool: arguments, a usage message, exit codes (`./edit_lang 07_hex_tool.edit edit_lang 0x10 32`) |
| `08_memory_scan.edit` | Finds a text in another process's memory through `/proc/PID/maps` and `/proc/PID/mem` (`open`/`seek`/`read`), then reads it back (`./edit_lang 08_memory_scan.edit PID WORD`) |
| `09_c_library.edit`, `09_c_library.c` | Calls functions written in C: numbers, texts, memory, a struct, and C calling back into Edit (build the C half first: `cc -shared -fPIC -O2 -o 09_c_library.so 09_c_library.c`) |
| `10_decimals.edit` | Numbers with a point: an average, rounding, a sensor's 32-bit floats, and the C functions `pow` and `sin` |
| `11_other_machines.edit` | Reads machine code of a Raspberry Pi 2 (32-bit), DOS (16-bit) and a Commodore 64 (8-bit), and finds the functions, texts and hardware in it; or a file of yours |
| `12_elf_tools.edit` | Looks inside a program or library: its largest functions, and where one can go. Then writes a copy of Edit with one function changed |
| `13_live_patch.edit` | Reads and rewrites a function in a program that is already running, through `/proc/PID/mem` (`./edit_lang 13_live_patch.edit PID [NAME [HEXBYTES]]`) |
| `14_evidence.edit` | Forensics with the package `evidence`: fingerprints, a timeline, files that aren't what they say, and a deleted picture (`./edit_lang 14_evidence.edit FOLDER`) |

## Working on Edit_lang itself

**Start at [src/edit.h](src/edit.h).** Its first comment is a map: what happens to a line of code, what each file is for, the words that are used everywhere, and where to make common changes. Then read the structs `Expr`, `FnDef`, `CodeCell` and `Runtime` in the same file. After that, every other file makes sense on its own, and each one starts with a comment about its part.

- To follow one path from start to end, take `print(1 + 2)`: `elixir_tokenize` and `eparse_binary` in `src/syntax_elixir.c`, then `emit_expr_inner` in `src/codegen.c` (`EXPR_CALL`, `EXPR_BINARY`), then `rt_builtin_print` in `src/runtime.c`.
- Near the top of each file is a line such as "This file, table.c, is used by disassemble.c, elf.c and hardware.c. What they use is declared in table.h." These are the files to open next to it. The lines are made from the compiled files, so they're exact. When a change makes one of them wrong, `make test` says so, and `make used-by` writes them again.
- Why a value is a `uint8_t *`, a `size_t` or an `int64_t` is explained in `src/edit.h`, under "Why the values have the types they have". Comments at the declarations say what's special there.
- The easiest first change is a new builtin. [EXTENDING.txt](EXTENDING.txt), section 6, shows every step.
- `NOTES.md` says why things are the way they are. Read the part about what you want to change.
- `make test` runs everything. If you changed C code, run `make test-memory` too.
- Comments are for people who see the code for the first time, and for AI that works on it. When you change what a function does, change its comment in the same moment.

## Project layout

| Path | Purpose |
|---|---|
| `src/edit.h` | **Start here.** A map of the source, and what its parts share: the tree, functions, memory, the runtime |
| `src/syntax_elixir.c` | Lexer, parser, and pretty-printer for Edit's Elixir-like syntax |
| `src/ast.c` | AST helpers (cloning, freeing, `bake`, `rename`) |
| `src/codegen.c` | Direct x86-64 emitter, inline memory ops, raw hex/bit patching |
| `src/arm64.c`, `src/arm64.h` | The ARM64 emitter (the same functions as `codegen.c`) and its instruction encoders |
| `src/backend.c`, `src/backend.h` | Picks the emitter: the one for this computer, or for `--target` |
| `src/builtins.c`, `src/builtins.h` | The builtin table (names, arities, C functions), shared by both emitters |
| `src/runtime.c` | Dual-mapped `W^X` arenas, `name/arity` functions, `@attributes`, version history, signal net, builtins |
| `src/library.c` | Lists, maps, and the builtins for text, time and other programs |
| `src/hardware.c` | What the computer is made of: `hardware_info`, `:hardware`, `:locations` |
| `src/table.c`, `src/table.h` | Tables with lines around them, at the prompt |
| `src/elf.c` | Programs and libraries: `elf_info`, `elf_symbols`, `elf_function`, `:elf` |
| `src/trace.c` | `trace(:f)`: shows the calls of a function |
| `src/locations.c` | The special names for the hardware, like `__pci__`, with their paths; melbox uses the list too |
| `src/processes.c` | The programs that run, from `/proc`: `process_list`, `process_info`, `:processes` |
| `src/functions.c` | `func` values, and C libraries |
| `src/decimals.c` | The functions for decimals: showing, rounding, converting |
| `src/packages.c`, `src/packages.h` | Finds the file that `import money` means |
| `src/build.c`, `src/build.h` | `--build`: finds the files of a program and compiles them |
| `src/image.c`, `src/image.h` | The machine code of a program in a form that can lie in a file, and how it starts again |
| `src/executable.c`, `src/executable.h` | Writes the executable (ELF) of a built program |
| `src/forensics.c` | The builtins that look for traces |
| `src/hashes.c`, `src/hashes.h` | md5, sha1, sha256, sha512, crc32 |
| `src/file_types.c`, `src/file_types.h` | What kind of file some bytes are, and where it ends |
| `src/json.c` | JSON to values, and back |
| `src/patterns.c` | Text patterns like `~r/[0-9]+/`, letters in UTF-8, texts for web pages and addresses |
| `src/outside.c` | Other programs, single keys, reading and writing texts, UDP |
| `src/web.c`, `src/web.h` | https: OpenSSL, opened when a program asks for it, and HTTP |
| `src/disassemble.c`, `src/disassemble.h` | Reading code of other processors: `disassemble`, `instructions`, `find_texts`, `code_blocks` |
| `src/disassemble_8bit.c`, `src/disassemble_x86.c`, `src/disassemble_arm.c` | 6502, Z80, Game Boy and AVR; 8086, 80386 and x86-64; ARM and Thumb |
| `src/disassemble_arm64.c` | 64-bit ARM |
| `src/own_code.c`, `src/own_code.h` | Finds and shows the machine code of Edit's own functions: `inspect_asm(:print)` |
| `src/main.c` | The command line |
| `src/prompt.c`, `src/prompt.h` | The interactive prompt: its commands, and what it shows |
| `src/line_editor.c` | Typing at the prompt: blocks, arrow keys, undo, search, pasted text |
| `src/colors.c`, `src/colors.h` | The colors: themes, and which part of the code gets which |
| `src/complete.c`, `src/history.c` | What Tab can add; earlier inputs and their file |
| `src/help.c` | The short lines behind `:help`, and the hints in error messages |
| `src/help_details.c` | The longer text and the example of `:help NAME` (the tests run every example) |
| `tests/run_tests.sh`, `tests/prompt.py` | Test suite (`make test` runs it and the sandbox's); `prompt.py` types at a real terminal |
| `tests/keys.py` | Presses keys for `read_key`, at a real terminal |
| `tests/used_by.py` | Checks and writes the "is used by" lines in the source (`make used-by`) |
| `packages/sqlite/` | SQLite databases, as a package around the C library |
| `packages/evidence/` | A package that comes with Edit_lang, and an example for writing one |
| `web_documentation/` | The tutorial, as web pages: open `index.html`. 21 chapters; the last ones are challenges, their answers, and where to go next |
| `sandbox/` | `edit_sandbox` (also `melbox`): `check`, `run`, `bytes` (its own `src/`, `tests/`, `Makefile`; shares Edit's parser) |
| `LANGUAGE.txt` | A short language reference |
| `EXTENDING.txt` | How to call C libraries, write your own, and add a builtin |
| `NOTES.md` | Design notes, benchmarks, and open questions |
| `LICENSE` | The GNU General Public License, version 2 |

## License

Copyright (C) 2026 Zian Elijah Smith

Edit_lang and melbox are free software under the GNU General Public License, version 2. The full text is in [LICENSE](LICENSE). They come with no warranty.
