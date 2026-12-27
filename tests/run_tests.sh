#!/usr/bin/env bash
# edit test suite: raw 64-bit words, Elixir-like syntax.
set -u
cd "$(dirname "$0")/.."
BIN=${EDIT_BIN:-./edit_lang}
# Which machine code edit_lang makes: x86_64 or aarch64 (EDIT_MACHINE=aarch64 when testing an ARM64 build under qemu).
MACHINE=${EDIT_MACHINE:-$(uname -m)}
TMP=$(mktemp -d)
trap '[ -z "${prompt_tests:-}" ] || kill "$prompt_tests" 2>/dev/null; rm -rf "$TMP"' EXIT
pass=0; fail=0

assert_eq() {  # name expected actual
    if [ "$2" == "$3" ]; then pass=$((pass + 1)); echo "PASS $1"
    else fail=$((fail + 1)); echo "FAIL $1"; echo "  expected: $(printf '%q' "$2")"; echo "  actual:   $(printf '%q' "$3")"; fi
}
run() { "$BIN" "$1" 2>&1; }
code() { "$BIN" -e "$1" 2>&1; }

# the prompt at a terminal has its own tests, which wait a lot: they run next to these
prompt_tests=
if command -v python3 > /dev/null; then python3 tests/prompt.py "$BIN" > "$TMP/prompt.txt" 2>&1 & prompt_tests=$!; fi

# 1: words: wrap-around, hex, true/false, interpolation
assert_eq "words" $'-9223372036854775808\n0xff\n2\n6 * 7 = 42' \
  "$(code $'print(9223372036854775807 + 1)\nprint_hex(255)\nprint(true + true)\nprint_string("6 * 7 = #{6 * 7}")')"

# 2: 10 is the byte 0a in the machine code (x86-64: inside the mov; ARM64: its 8-byte literal slot)
if [ "$MACHINE" = aarch64 ]; then
  assert_eq "10 is 0x0a" "1" "$("$BIN" -e $'def f(x) do: x + 10\ninspect_asm(:f)' | grep -c '0a 00 00 00 00 00 00 00 .*\.quad 0xa')"
else
  assert_eq "10 is 0x0a" "1" "$("$BIN" -e $'def f(x) do: x + 10\ninspect_asm(:f)' | grep -c 'c7 c0 0a 00 00 00')"
fi

# 3: strings are addresses: == compares addresses, string_equal compares bytes
assert_eq "strings are addresses" $'0\n1\n104' \
  "$(code $'a = "hello"\nb = "hel" <> "lo"\nprint(a == b)\nprint(string_equal(a, b))\nprint(load_byte(a))')"

# Android marks the highest byte of the addresses it hands out, unless it's asked not to
assert_eq "addresses are ordinary numbers above 0" "1 1 1" \
  "$(code $'x = allocate(8)\nprint(x > 0)\nprint("a" <> "b" > 0)\nprint([1] >>> 48 == 0)' | paste -sd' ')"

# 4: memory words compile inline
assert_eq "memory" $'16\n65\n1' \
  "$(code $'cell = allocate(16)\nstore_word(cell, 7)\nstore_word(cell + 8, 9)\nprint(load_word(cell) + load_word(cell + 8))\nstore_byte(cell, 0x41)\nprint(load_byte(cell))\nfree(cell)\nprint(1)')"
if [ "$MACHINE" = aarch64 ]; then
  assert_eq "load_word is one instruction" "1" "$("$BIN" -e $'def get(a) do: load_word(a)\ninspect_asm(:get)' | grep -c '00 00 40 f9 .*load_word')"
else
  assert_eq "load_word is one instruction" "1" "$("$BIN" -e $'def get(a) do: load_word(a)\ninspect_asm(:get)' | grep -c '48 8b 00 .*load_word')"
fi

# 5-9: the examples
assert_eq "example 01" $'10\n0xa\n-9223372036854775808\n2\nhello\n104\n0\n1\n1\n6 * 7 = 42\n2432902008176640000\n-4249290049419214848' \
  "$(run 01_words.edit | sed '5d')"
assert_eq "example 02 (lists by hand)" $'[1, 2, 3]\n3\n6\n[3, 2, 1]\n[2, 4, 6]\n1\n2\ngrace' "$(run 02_lists_by_hand.edit)"
assert_eq "example 03 (tuples by hand)" $'(3, 2)\n2\nindex out of range\n0\n(10, 20, 30)\n3\n42\nforty-two' "$(run 03_tuples_by_hand.edit)"
if [ "$MACHINE" = aarch64 ]; then
  assert_eq "example 04 (Mel patch, ARM64)" $'15\nthe 10 is byte 56\n47\n48\n15' "$(run 04_mel_patch_arm64.edit | grep -v '^  +0x\|^---')"
else
  assert_eq "example 04 (Mel patch)" $'15\nthe 10 is byte 35\n47\n48\n15' "$(run 04_mel_patch.edit | grep -v '^  +0x\|^---')"
fi
assert_eq "example 05 (self-rewrite)" $'100\n105\ndef price(x) do\n  (x + 5)\nend\n2\n10\n99\nhello (only on the first call)\n100' "$(run 05_self_rewrite.edit)"

# 10: functions are keyed by name and arity
assert_eq "name/arity" $'1\n3' "$(code $'def f(x) do: x\ndef f(x, y) do: x + y\nprint(f(1))\nprint(f(1, 2))')"

# 11: undefined function and wrong arity are errors, not crashes
assert_eq "undefined function" "edit: undefined function ghost/1, called from top level, line 2" \
  "$(code $'x = 1\nghost(1)')"
assert_eq "wrong arity names what exists" "edit: undefined function f/2, called from top level, line 2 (defined: f/1)" \
  "$(code $'def f(x) do: x\nf(1, 2)')"

# 12: errors name the function and line
assert_eq "division by zero" "edit: arithmetic fault (division by zero, or the smallest integer divided by -1) in d/1, line 3" \
  "$(code $'def d(x) do\n  y = x + 1\n  y / 0\nend\nd(5)')"
assert_eq "bad address" "edit: segmentation fault (a word was used as an address that is not readable or writable) in bad/0, line 2" \
  "$(code $'def bad() do\n  load_word(16)\nend\nbad()')"
assert_eq "a number where a text belongs" 'edit: print_string: this is a number, not a text (print(x) shows a number, and "#{x}" makes a text of it), called from show/0, line 1
edit: string_length: there'"'"'s no text at this address. It'"'"'s a number ("#{x}" makes a text of a number), or a text that was freed, called from length_of/1, line 1
edit: <>: one of these is a number, not a text ("#{x}" makes a text of a number), called from top level, line 1
edit: format_time: one of these is a number, not a text ("#{x}" makes a text of a number), called from top level, line 1
caught string_upper: this is a number' \
  "$(code $'def show() do: print_string(12345)\nshow()'; code $'def length_of(x) do: string_length(x)\nlength_of(5000000)'; code 'print_string("a" <> 5)'; code 'format_time(1, 2)'
     code $'try do\n  string_upper(2.5)\nrescue e\n  print_string("caught " <> string_slice(e, 0, 30))\nend')"
assert_eq "crash inside a builtin" "edit: segmentation fault (a word was used as an address that is not readable or writable) in hex_dump, called from show/0, line 1" \
  "$(code $'def show() do: hex_dump(12345, 4)\nx = 1\nshow()' | head -1)"
assert_eq "no clause matched" "edit: no clause of only_one/1 matched its arguments (it starts at line 1)" \
  "$(code $'def only_one(1) do: 1\nonly_one(2)')"

# 13: the six-letter rule
assert_eq "puts is not a word" "edit: line 1: edit writes out words of 6 letters or fewer: use print_string (text) or print (a number), not puts" "$(code 'puts("x")')"
assert_eq "str_len is not a word" "edit: line 1: edit writes out words of 6 letters or fewer: use string_length, not str_len" "$(code 'print(str_len("abc"))')"

# 14: old limits: @attr sites (was 1,020), rewrites (was ~65,500), functions (was 256)
cat > "$TMP/attr.edit" << 'EOF'
def get() do: @k
def loop(0) do: 0
def loop(n) do
  alter get() do @k end
  loop(n - 1)
end
@k = 5
loop(3000)
@k = 100
print(get())
print(versions(:get))
EOF
assert_eq "@k after 3000 recompiles; history capped" $'100\n257' "$(run "$TMP/attr.edit")"
cat > "$TMP/many.edit" << 'EOF'
def next(n) do: n + 1
def spin(0, total) do: total
def spin(n, total) do
  alter next(n) do n + bake(n) end
  spin(n - 1, total + next(1))
end
print(spin(100000, 0))
print(next(1))
EOF
assert_eq "100,000 live rewrites" $'5000150000\n2' "$(run "$TMP/many.edit")"
cat > "$TMP/functions.edit" << 'EOF'
def make(0) do: 0
def make(n) do
  rewrite("def f_" <> integer_to_string(n) <> "() do: " <> integer_to_string(n * 10))
  make(n - 1)
end
make(600)
print(f_1() + f_599() + f_600())
EOF
assert_eq "600 functions" "12000" "$(run "$TMP/functions.edit")"

# 15: patches: prologue warning, crash hint, revert
if [ "$MACHINE" = aarch64 ]; then
  # brk #0 is 00 00 20 d4: four bytes over the first instruction, so four warnings
  assert_eq "patching setup code warns; crash gives a hint" \
    "$(for b in 0 1 2 3; do echo "edit: warning: raw patch at +0x$b changes the setup code of f/1 (stp x29, x30, [sp, #-16]!)"; done)
edit: breakpoint trap (brk) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f goes back to the previous version)" \
    "$(code $'def f(x) do: x + 1\npatch_hex(:f, 0, 0x00, 0x00, 0x20, 0xd4)\nf(1)')"
  TEN_AT=56
else
  assert_eq "patching setup code warns; crash gives a hint" \
    $'edit: warning: raw patch at +0x0 changes the setup code of f/1 (push rbp)\nedit: breakpoint trap (int3 / 0xcc) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f goes back to the previous version)' \
    "$(code $'def f(x) do: x + 1\npatch_hex(:f, 0, 0xcc)\nf(1)')"
  TEN_AT=35
fi
assert_eq "revert after patch and after alter" $'15\n47\n15\n1005\n15' \
  "$(code "def add_ten(x) do: x + 10
print(add_ten(5))
patch_hex(:add_ten, $TEN_AT, 0x2a)
print(add_ten(5))
revert(:add_ten)
print(add_ten(5))
alter add_ten(x) do x + 1000 end
print(add_ten(5))
revert(:add_ten)
print(add_ten(5))")"

# 16: control flow
assert_eq "guards, case, cond, once" $'600\n60\n99\nonce\n7' \
  "$(code $'def kind(0) do: 100\ndef kind(n) when n < 0 do: 200\ndef kind(_) do: 300\nprint(kind(0) + kind(-5) + kind(9))\ndef pick(x) do\n  case x do\n    1 -> 10\n    :two -> 20\n    _ -> 30\n  end\nend\nprint(pick(1) + pick(:two) + pick(7))\ndef sign(x) do\n  cond do\n    x < 0 -> -1\n    x == 0 -> 0\n    true -> 1\n  end\nend\nprint(sign(-4) + sign(0) * 10 + sign(8) * 100)\ndef tick() do\n  once do\n    print_string("once")\n  end\n  7\nend\ntick()\nprint(tick())')"

# 17: the prompt
assert_eq "prompt" $'sq(x) is defined\n=> 81\n  sq/1\nerror: unknown command :bin (did you mean :binary?)' \
  "$(printf 'def sq(x) do\n  x * x\nend\nsq(9)\n:history functions\n:bin sq\n:quit\n' | "$BIN" 2>&1 | sed 's/ *v1 .*//')"

# top-level variables keep their values between prompt inputs
assert_eq "prompt keeps variables" $'=> 5\n=> 6\n=> 10\n=> 100\n=> 110' \
  "$(printf 'x = 5\nx + 1\ny = x * 2\nx = 100\nx + y\n' | "$BIN" 2>&1)"
assert_eq "a failed input leaves no variable" $'error: line 1: undefined variable \'nosuch\'\nerror: line 1: undefined variable \'z\'' \
  "$(printf 'z = nosuch + 1\nz\n' | "$BIN" 2>&1)"
assert_eq "functions don't see top-level variables" "error: line 1: undefined variable 'x' (functions don't see the variables outside them: use a parameter or an @attribute)" \
  "$(printf 'x = 1\ndef f() do: x\n' | "$BIN" 2>&1 | grep error)"
assert_eq "a case clause variable shadows a top-level one" $'=> 7\n=> 30\n=> 7' \
  "$(printf 'x = 7\ncase 3 do\n  x -> x * 10\nend\nx\n' | "$BIN" 2>&1)"
printf 'number = 41\n' > "$TMP/vars.edit"
assert_eq "-i hands a file's variables to the prompt" "=> 42" "$(printf 'number + 1\n' | "$BIN" -i "$TMP/vars.edit" 2>&1)"

# :f/2 names one function when several share a name; a plain :f is then an error, never a guess
TWO_F=$'def f(x) do: x\ndef f(x, y) do: x + y\nrewrite("def f(x, y) do: x * y")\n'
WHICH="edit: more than one function is named f: say which one (:f/1, :f/2)"
assert_eq "revert(:f/2) reverts f/2" $'12\n2\n7\n1\n3' \
  "$(code "$TWO_F"$'print(f(3, 4))\nprint(versions(:f/2))\nrevert(:f/2)\nprint(f(3, 4))\nprint(versions(:f/1))\nprint(f(3))')"
assert_eq "a plain :f with two f's says so and changes nothing" \
  "edit: revert: ${WHICH#edit: }"$'\n0\n'"$WHICH"$'\n-1\n'"$WHICH"$'\n0\n12' \
  "$(code "$TWO_F"$'print(revert(:f))\nprint(code_length(:f))\nprint(rename(:f, :x, :z))\nprint(f(3, 4))')"
assert_eq "source, rename, code_address, read_byte take :f/2" $'def f(left, y) do\n  (left * y)\nend\n\n1\n1' \
  "$(code "$TWO_F"$'rename(:f/2, :x, :left)\nprint_string(source(:f/2))\nprint(load_byte(code_address(:f/2)) == read_byte(:f/2, 0))\nprint(code_address(:f/1) != code_address(:f/2))')"
assert_eq "a plain :f still works for the only f; an unknown one is an error" \
  $'2\nedit: revert: unknown function :f/3\n0\n2' \
  "$(code $'def f(x) do: x\nalter f(x) do x + 1 end\nprint(versions(:f))\nprint(revert(:f/3))\nprint(f(1))')"
assert_eq ":f / 2 with spaces is still a division" "1" "$(code 'print(:f / 2 == :f >>> 1)')"
assert_eq "the prompt takes f/2" $'f(x) is defined\nf(x, y) is defined\n=> 2\nreverted f/2 to v1\n=> 7' \
  "$(printf 'def f(x) do: x\ndef f(x, y) do: x + y\nrewrite("def f(x, y) do: x * y")\n:revert f/2\nf(3, 4)\n' | "$BIN" 2>&1)"
# snapshot names the arity of a patched function, so its patches go back into the right one
assert_eq "snapshot keeps a patch on f/2" $'305419823\n305419823\n5' \
  "$(code "def f(x) do: x
def f(x, y) do: x + 0x12345678
at = 0
while load_32(code_address(:f/2) + at) != 0x12345678 do
  at = at + 1
end
patch_hex(:f/2, at, 0x2a)
print(f(5, 0))
snapshot(\"$TMP/two.edit\")"; printf 'print(f(5, 0))\nprint(f(5))\n' >> "$TMP/two.edit"; run "$TMP/two.edit")"

# a variable first set in code that didn't run is 0, never what was left on the stack
assert_eq "set only in an if, while, once, and, or, else" $'10\n0\n1\n0\n5\n0\n5\n0\n0\n5\n0\n6' \
  "$(code $'def noise(a, b, c, d, e, g) do: ((a * b) + (c * d)) * ((e * g) + (a * c)) + 987654321
def in_if(x) do
  if x > 0 do
    y = 10
  end
  y
end
def in_while(x) do
  while x > 0 do
    y = x
    x = x - 1
  end
  y
end
def in_once() do
  once do
    y = 5
  end
  y
end
def in_and(x) do
  x and (y = 5)
  y
end
def in_or(x) do
  x or (y = 5)
  y
end
def in_else(x) do
  if x do
    1
  else
    y = 6
  end
  y
end
def dirty() do: noise(1234567, 7654321, 1111111, 2222222, 3333333, 4444444)
dirty()
print(in_if(1))\ndirty()\nprint(in_if(0))\ndirty()\nprint(in_while(3))\ndirty()\nprint(in_while(0))
dirty()\nprint(in_once())\ndirty()\nprint(in_once())\ndirty()\nprint(in_and(1))\ndirty()\nprint(in_and(0))
dirty()\nprint(in_or(1))\ndirty()\nprint(in_or(0))\ndirty()\nprint(in_else(1))\ndirty()\nprint(in_else(0))')"
assert_eq "a loop keeps a variable set in an earlier round" "2" \
  "$(code $'def last(i) do
  while i < 5 do
    if i == 2 do
      y = i
    end
    i = i + 1
  end
  y
end
print(last(0))')"
assert_eq "an if's variable doesn't pick up a case arm's" "0" \
  "$(code $'def f(a, b, c) do
  if a do
    case b do
      1 -> v = 5
    end
    if c do
      v = 6
    end
  end
  v
end
print(f(1, 1, 0))')"
assert_eq "reading a variable before any code sets it is still an error" "edit: line 3: undefined variable 'y'" \
  "$(code $'def f(x) do
  while x > 0 do
    print(y)
    y = x
  end
end')"

# what source prints reads back as the same program
assert_eq "source keeps \\#{ as text" $'#{x} 7\n#{x} 7\n1' \
  "$(code $'def f(x) do: "\\#{x} #{x}"\nprint_string(f(7))\nbefore = source(:f)\nrewrite(before)\nprint_string(f(7))\nprint(string_equal(before, source(:f)))')"

# nothing you write is quietly changed: it's kept, or it's an error
assert_eq "a number that fits in 64 bits is kept" $'-1\n-1\n-9223372036854775808' \
  "$(code $'print(0xffffffffffffffff)\nprint(18446744073709551615)\nprint(-9223372036854775808)')"
assert_eq "a number that doesn't fit is an error" \
  $'edit: line 1:7: this number doesn\'t fit in 64 bits\nedit: line 1:7: this number doesn\'t fit in 64 bits' \
  "$(code 'print(18446744073709551616)'; code 'print(0x1ffffffffffffffff)')"
assert_eq "escapes: \\e, \\xNN, punctuation" $'27\n65\n255\n4\n#{x} "q" \'' \
  "$(code $'s = "\\e\\x41\\xff\\\\"\nprint(load_byte(s))\nprint(load_byte(s + 1))\nprint(load_byte(s + 2))\nprint(string_length(s))\nprint_string("\\#{x} \\"q\\" \\\'")')"
assert_eq "an unknown escape is an error" \
  'edit: line 2:10: unknown escape in a string (use \n \t \r \e \" \\ \# or \xNN)
edit: line 1:16: unknown escape in a string (use \n \t \r \e \" \\ \# or \xNN)
edit: line 1:16: \x needs two hex digits, like \x41' \
  "$(code $'x = 1\nprint("ab\\q")'; code $'print("#{1 + 1}\\q")'; code $'print("#{1 + 1}\\x4")')"
NO_ZERO="a string ends at its first 0 byte, so it can't hold one (a binary can: <<\"a\", 0, \"b\">>)"
assert_eq "a 0 byte in a string is an error" "edit: line 1:9: $NO_ZERO"$'\n'"edit: line 1:9: $NO_ZERO" \
  "$(code $'print("a\\0b")'; code $'print("a\\x00b")')"
assert_eq "source writes control bytes as escapes, and they read back" $'def f() do\n  "\\e[1m\\t\\x07\\x7f"\nend\n\n1' \
  "$(code $'def f() do: "\\e[1m\\t\\x07\\x7f"\nprint_string(source(:f))\nbefore = f()\nrewrite(source(:f))\nprint(string_equal(before, f()))')"
NAME_63=$(printf 'n%.0s' $(seq 63))
assert_eq "names: 63 characters work, 64 are an error" $'7\nedit: line 1:5: this name is 64 characters long (at most 63)' \
  "$(code "def $NAME_63(x) do: x
print($NAME_63(7))"; code "def n$NAME_63(x) do: x")"
assert_eq "rename to a name that's too long changes nothing" $'edit: rename: a name can be at most 63 characters long\n5' \
  "$(code "def f(x) do: x
rename(:f, :x, :n$NAME_63)
print(f(5))")"

# free: only what edit handed out, and only once; an error, not the end of the program
assert_eq "a double free is an error with a line; the prompt goes on" \
  $'=> 0\nerror: free(ADDRESS): that memory is already free, or edit never handed it out, called from top level, line 1\n=> 42' \
  "$(printf 'x = allocate(8); free(x)\nfree(x)\n42\n' | "$BIN" 2>&1 | sed 's/0x[0-9a-f]*/ADDRESS/')"
assert_eq "free names the function it was called from" \
  "edit: free(0x5): that memory is already free, or edit never handed it out, called from drop/1, line 2" \
  "$(code $'def drop(x) do\n  free(x)\n  1\nend\ndrop(5)')"
assert_eq "free takes everything edit hands out" "0" \
  "$(code "def f(x) do: x
free(allocate(8))
free(\"a\" <> \"b\")
free(string_slice(\"abc\", 1, 1))
free(integer_to_string(5))
free(hex_to_string(5))
free(error_text(-2))
free(source(:f))
free(source(:nosuch))
free(read_file(\"tests/run_tests.sh\"))
free(tcp_recv(-1, 5))
free(\"#{5} and #{6}\")
print(free(0))")"
assert_eq "out of memory is an error; the prompt goes on" $'error: out of memory (asked for 4611686018427387904 bytes)\n=> 1' \
  "$(printf 'allocate(1 << 62)\n1\n' | ASAN_OPTIONS="${ASAN_OPTIONS:-}:allocator_may_return_null=1" "$BIN" 2>&1 | grep -v 'WARNING\|^ \|^$\|SUMMARY\|==')"

# break and return
assert_eq "break leaves the innermost while, which gives 0" $'3\n6\n0' "$(code 'i = 0
total = 0
result = while true do
  i = i + 1
  j = 0
  while j < 10 do
    if j == 2 do: break
    j = j + 1
    total = total + 1
  end
  cond do
    i == 3 -> break
    true -> 0
  end
end
print(i)
print(total)
print(result)')"
assert_eq "return leaves the function from inside loops, case and arguments" $'402\n0\n7\n1' "$(code 'def find(n) do
  i = 0
  while true do
    j = 0
    while j < 10 do
      if i * 10 + j == n do: return i * 100 + j
      j = j + 1
    end
    i = i + 1
    if i > 9 do: return
  end
end
def early(x) do
  y = 1 + case x do
    1 -> return 7
    _ -> print_string(if x == 2 do: return(1) else: "no")
  end
  y
end
print(find(42))
print(find(999))
print(early(1))
print(early(2))')"
assert_eq "return f(x) takes no stack" "5" "$(code 'def down(n) do
  while true do
    if n == 0 do: return 5
    return down(n - 1)
  end
end
print(down(3000000))')"
assert_eq "break and return out of once: it still runs one time" $'1\n7\n9\n100\n1\n0' "$(code 'def f(x) do
  once do
    print(1)
    while true do
      if x do: return 3 + 4
    end
  end
  9
end
print(f(1))
print(f(1))
i = 0
while i < 3 do
  i = i + 1
  once do
    print(i * 100)
    break
  end
end
print(i)
def g() do: once do return end
print(g())')"
assert_eq "break and return where they have no place" "edit: line 2: break only works inside a while or a for
edit: line 1: break only works inside a while or a for
edit: line 1: return only works inside a function (exit(code) ends the program)
edit: alter f/0 failed: line 3: break only works inside a while or a for" \
  "$(code $'x = 1\nbreak'; code 'def f() do break end'; code 'return 5'; code $'def f() do: 1\nwhile f() do\n  alter f() do break end\nend')"
assert_eq "source keeps break, return, and the parentheses around x = 5" 'def f(x) do
  while 1 do
    if ((y = x) > 3) do
      break
    end
    return
  end
  return ((1 + (z = (y * 2))) + -(@k = 1))
end

2
8 8' "$(code 'def f(x) do
  while true do
    if (y = x) > 3 do: break
    return
  end
  return 1 + (z = y * 2) + -(@k = 1)
end
print_string(source(:f))
before = f(4)
print(rewrite(source(:f)))
print_string("#{before} #{f(4)}")')"

# calling the machine code at an address
assert_eq "address.(arguments)" $'42\n10\n14\n61\n8' "$(code 'def twice(x) do: x * 2
def six(a, b, c, d, e, f) do: a + b * 2 + c * 3 + d * 4 + e * 5 - f
def both(g, a) do: g.(a) + g.(a + 1)
def pick(n) do: if n do: code_address(:twice) else: code_address(:six)
g = code_address(:twice)
print(both(g, 10))
print(5 |> g.())
print(g.(3) + (g).(4))
print(pick(0).(1, 2, 3, 4, 7, 4))
@g = g
print(@g.(4))')"
# so many calls that even the smallest frame (16 bytes) would fill the stack of 8 MB; an emulator takes minutes for 3 million
DEEP=$([ -n "${EDIT_RUNNER:-}" ] && echo 600000 || echo 3000000)
assert_eq "an address stays with its version; a call to it at the end takes no stack" $'2\n3\n0' "$(code 'def f(x) do: x * 2
old = code_address(:f)
alter f(x) do x * 3 end
print(old.(1))
print(code_address(:f).(1))
def down(n) do: if n == 0 do: 0 else: code_address(:down).(n - 1)
print(down('"$DEEP"'))')"
assert_eq "a call to an address without code" "edit: segmentation fault (0x10 was called, but there is no code there) in f/1, line 2
edit: segmentation fault (0x0 was called, but there is no code there) in top level, line 1
edit: line 1: :f is a name, not an address: use f(...) or code_address(:f).(...)
edit: line 1: too many arguments (max 6)
edit: line 1:4: unexpected character '.' (a number has only one point)" \
  "$(code $'def f(x) do\n  y = x.(1)\n  y\nend\nf(16)'; code 'code_address(:none).()'; code ':f.(1)'; code '9.(1, 2, 3, 4, 5, 6, 7)'; code '1.2.3')"
assert_eq "a line can start with @name and any operator" $'=> 7\n=> 1\n=> 1\n=> 3\n=> 3' \
  "$(printf '@x = 7\n@x %% 2\n@x and 1\n@x >> 1\n@x 3\n' | "$BIN" 2>&1)"
assert_eq "--version" "yes" "$("$BIN" --version | grep -qE '^edit_lang [0-9]+\.[0-9]+\.[0-9]+ \((x86-64|ARM64)\)$' && echo yes)"

# arguments: what follows the file (or -e CODE) on the command line
cat > "$TMP/arguments.edit" << 'EOF'
print(argument_count())
i = 0
while argument(i) do
  print_string(argument(i))
  i = i + 1
end
print(argument(-1) == nil and argument(99) == nil)
EOF
assert_eq "argument(n), argument_count()" $'4\none\ntwo words\n\n--help\n1' "$("$BIN" "$TMP/arguments.edit" one 'two words' '' --help 2>&1)"
assert_eq "arguments after run FILE, -e and -i; none is 0" $'1\nx\n42\n0\n=> 7' \
  "$("$BIN" run "$TMP/arguments.edit" x 2>&1 | head -2; "$BIN" -e 'print(string_to_integer(argument(0)))' 42 2>&1; "$BIN" -e 'print(argument_count())' 2>&1
     printf 'string_to_integer(argument(0))\n' | "$BIN" -i "$TMP/vars.edit" 7 2>&1)"

# exit
assert_eq "exit(code) stops there, output and all" $'a\nb 3 0 255' \
  "$(printf '%s %s' "$("$BIN" -e $'print_string("a")\nwrite_string("b")\nexit(3)\nprint_string("c")' 2>&1; echo " $?")" \
     "$("$BIN" -e 'exit(0)'; printf '%s ' $?; "$BIN" -e $'def f(x) do: exit(x)\nf(255)'; printf $?)")"
assert_eq "an exit code that doesn't fit is an error" $'edit: exit(256): the code goes from 0 to 255, called from top level, line 2\nedit: exit(-1): the code goes from 0 to 255, called from top level, line 1' \
  "$(code $'x = 1\nexit(256)'; code 'exit(-1)')"
printf 'def helper(x) do: x * 2\ndef stop(n) do: exit(n)\ndef main() do\n  write_string("use: ...")\n  try do: exit(2) rescue: print(99)\nend\n' > "$TMP/exits.edit"
printf 'load_file("exits.edit")\nmain()\nprint(98)\n' > "$TMP/outer.edit"
ENDED="ended the program, but not the prompt. Its functions are still here, and :quit leaves)"
assert_eq "exit in a loaded file or a function ends that, and the prompt goes on" \
"use: ...
(exit(2) $ENDED
=> 42
(exit(0) $ENDED
use: ...
(exit(2) $ENDED
=> 5
 0" "$(printf ':load "%s"\nhelper(21)\nstop(0)\n:load %s\n5\n' "$TMP/exits.edit" "$TMP/outer.edit" | "$BIN" 2>&1; printf " $?")"
assert_eq "exit in a file before the prompt (-i), and in a program" $'use: ...\n(exit(2) '"$ENDED"$'\n=> 42\n 0\nuse: ... 2' \
  "$(echo 'helper(21)' | "$BIN" -i "$TMP/exits.edit" 2>&1; echo " $?"; "$BIN" "$TMP/exits.edit" 2>&1; printf " $?")"
assert_eq "exit at the prompt" $'=> 1\n 4' "$(printf '1\nexit(4)\n2\n' | "$BIN" 2>&1; printf " $?")"
assert_eq "a function can't take a builtin's name" $'edit: line 2: exit is one of edit\'s own functions: give yours another name' \
  "$(code $'x = 1\ndef exit(a, b) do: a')"

# load_file
mkdir -p "$TMP/main/lib/deep"
cat > "$TMP/main/program.edit" << 'EOF'
print(load_file("lib/lists.edit"))
print(double(21))
print(@limit)
EOF
cat > "$TMP/main/lib/lists.edit" << 'EOF'
# relative to this file's folder, not program.edit's
load_file("deep/more.edit")
@limit = 10
def double(x) do: twice(x)
def crash(x) do
  load_word(x)
end
def only(1) do: 1
print_string("loading")
double(4) + 1
EOF
printf 'def twice(x) do: x * 2\n' > "$TMP/main/lib/deep/more.edit"
assert_eq "load_file: functions, @attributes, the last value, relative paths" $'loading\n9\n42\n10' "$(run "$TMP/main/program.edit")"
assert_eq "load_file from another folder" $'loading\n9\n42\n10' "$(cd / && "$(cd "$OLDPWD" && realpath "$BIN")" "$TMP/main/program.edit" 2>&1)"
SEGFAULT="segmentation fault (a word was used as an address that is not readable or writable)"
FROM_LIST="load_file(\"$TMP/main/lib/lists.edit\")"
assert_eq "errors in a loaded file name it" \
  "edit: $SEGFAULT in crash/1 (lists.edit), line 6
edit: no clause of only/1 (lists.edit) matched its arguments (it starts at line 8)" \
  "$(code "$FROM_LIST"$'\ncrash(16)' | tail -1; code "$FROM_LIST"$'\nonly(2)' | tail -1)"
printf 'x = 1\nload_word(16)\n' > "$TMP/main/bad_top.edit"
printf 'x = 1\ny = (2\n' > "$TMP/main/bad_text.edit"
printf 'def f(x) do\n  nosuch\nend\n' > "$TMP/main/bad_name.edit"
printf 'x = 1\n\0y = 2\n' > "$TMP/main/zero.edit"
assert_eq "errors while loading, and the line that loaded it" \
  "edit: $SEGFAULT in the top level of bad_top.edit, line 2
edit: load_file(\"$TMP/main/bad_text.edit\"): line 3:1: expected ')', called from top level, line 2
edit: load_file(\"$TMP/main/bad_name.edit\"): line 2: undefined variable 'nosuch', called from top level, line 2
edit: load_file(\"$TMP/main/zero.edit\"): line 2: there's a 0 byte here, so this isn't a text file, called from top level, line 2
edit: load_file(\"$TMP/main/none.edit\"): No such file or directory, called from top level, line 2
edit: load_file(\"$TMP/main\"): Is a directory, called from top level, line 2" \
  "$(for name in /bad_top.edit /bad_text.edit /bad_name.edit /zero.edit /none.edit ""; do code $'x = 1\n'"load_file(\"$TMP/main$name\")"; done)"
printf 'print(1)\nload_file("loop_b.edit")\n' > "$TMP/main/loop_a.edit"
printf 'print(2)\nload_file("loop_a.edit")\n' > "$TMP/main/loop_b.edit"
assert_eq "files that load each other are an error" \
  $'1\n2\n'"edit: $TMP/main/loop_a.edit: load_file(\"$TMP/main/loop_a.edit\"): it's already running (it would load itself without end), called from the top level of loop_b.edit, line 2" \
  "$(run "$TMP/main/loop_a.edit")"
assert_eq "after an error in a loaded file, the prompt and its lines go on" \
  "error: $SEGFAULT in the top level of bad_top.edit, line 2
loading
=> 9
=> 6
error: $SEGFAULT in top level, line 1" \
  "$(printf 'load_file("%s")\n%s\ntwice(3)\nload_word(16)\n' "$TMP/main/bad_top.edit" "$FROM_LIST" | "$BIN" 2>&1)"
assert_eq "loading again replaces the functions; revert goes back" $'loading\nloading\n2\n0\n8' \
  "$(code "$FROM_LIST
alter double(x) do 0 end
$FROM_LIST
print(versions(:double) - 1)
revert(:double)
print(double(4))
revert(:double)
print(double(4))")"
assert_eq ":load at the prompt" $'loading\nloaded lists.edit (4 new functions: :history functions lists them)\n=> 10\nerror: /none.edit: No such file or directory' \
  "$(printf ':load %s\ndouble(5)\n:load /none.edit\n' "$TMP/main/lib/lists.edit" | "$BIN" 2>&1 | sed "s|$TMP/main/lib/||")"

# the prompt reads long lines whole, and goes on while a ( is open
assert_eq "a 5,000-character line at the prompt" "=> 5000" \
  "$(printf 'string_length("%s")\n' "$(printf 'x%.0s' $(seq 5000))" | "$BIN" 2>&1)"
assert_eq "an open ( continues on the next line" $'=> 7\n=> 1' "$(printf '(3 +\n4\n)\n1\n' | sed 's/^(3 +$/bits(7,/; s/^4$/0, 8/' | "$BIN" 2>&1)"
assert_eq "a stray ) is reported right away" $'error: line 1:2: expected newline\n=> 2' "$(printf '1)\n2\n' | "$BIN" 2>&1)"
assert_eq "input that ends inside a block says so" "error: line 3:1: expected 'end'" "$(printf 'if true do\n1\n' | "$BIN" 2>&1)"

# code nested without end is an error, not a crash; what fits also survives source and rewrite
repeat() { printf "%0$2d" 0 | sed "s/0/$1/g"; }
TOO_DEEP="this is nested too deeply (at most 2000 levels of parentheses, blocks and operators in a row)"
printf 'print(%s1%s)\n' "$(repeat '(' 100000)" "$(repeat ')' 100000)" > "$TMP/parentheses.edit"
printf 'print(%s1)\n' "$(repeat '1 + ' 100000)" > "$TMP/sum.edit"
printf 'print(%s1)\n' "$(repeat '- ' 100000)" > "$TMP/minus.edit"
printf '%s1\n' "$(repeat 'if 1 do\n' 100000)" > "$TMP/blocks.edit"
assert_eq "nesting without end is an error" "4" \
  "$(for name in parentheses sum minus blocks; do run "$TMP/$name.edit"; done | grep -c "$TOO_DEEP")"
{ printf 'def f(x) do: %sx\n' "$(repeat 'x + ' 1900)"; printf 'print(f(1))\nrewrite(source(:f))\nprint(f(2))\n'; } > "$TMP/long.edit"
assert_eq "1,900 operators in a row, through source and rewrite" $'1901\n3802' "$(run "$TMP/long.edit")"

# files, devices and system calls
assert_eq "write_file, file_size, read_file" $'5\n5\nbytes' \
  "$(code "print(write_file(\"$TMP/a.bin\", \"bytes\", 5))
print(file_size(\"$TMP/a.bin\"))
text = read_file(\"$TMP/a.bin\")
print_string(text)
free(text)")"
assert_eq "open, seek, read, write, close" $'3\n6\n3\n2\nabc\n0' \
  "$(code "fd = open(\"$TMP/b.bin\", :write)
print(write(fd, \"abcdef\", 3))
close(fd)
fd = open(\"$TMP/b.bin\", :append)
write(fd, \"xyz\", 3)
close(fd)
print(file_size(\"$TMP/b.bin\"))
fd = open(\"$TMP/b.bin\", :read)
buffer = allocate(8)
print(read(fd, buffer, 3))
print(seek(fd, -4, :end))
seek(fd, 0, :start)
read(fd, buffer, 3)
print_string(buffer)
print(close(fd))")"
assert_eq "failures are negative error codes" $'-2\nNo such file or directory\n-9' \
  "$(code $'code = open("/no/such/file", :read)\nprint(code)\nprint_string(error_text(code))\nprint(close(9999))')"
assert_eq "read_file names the file when it fails" "edit: read_file(\"/no/such/file\"): No such file or directory" \
  "$(code 'read_file("/no/such/file")' | head -1)"
# system call numbers are the machine's own: getpid is 39 on x86-64, 172 on ARM64
GETPID=39; [ "$MACHINE" = aarch64 ] && GETPID=172
assert_eq "system_call: getpid is the process id" "1" "$(code "print(system_call($GETPID, 0, 0, 0, 0, 0) > 1)")"
assert_eq "ioctl on a file that isn't a terminal" "-25" "$(code "fd = open(\"$TMP/a.bin\", :read)
print(ioctl(fd, 0x5401, allocate(64)))")"
printf 'ABCDEFGH' > "$TMP/m.bin"
assert_eq "map_file: stores change the file" $'0x44434241\nABzzEFGH' \
  "$(code "m = map_file(\"$TMP/m.bin\", 0, 0)
print_hex(load_32(m))
store_16(m + 2, 0x7a7a)
unmap(m, 8)")$(printf '\n'; cat "$TMP/m.bin")"

# sized loads and stores, byte order, shifts, bits
assert_eq "load_16, load_32, store_16, store_32" $'0x7788\n0x55667788\n0xcafebabe5566beef' \
  "$(code $'m = allocate(8)\nstore_word(m, 0x1122334455667788)\nprint_hex(load_16(m))\nprint_hex(load_32(m))\nstore_16(m, 0xbeef)\nstore_32(m + 4, 0xcafebabe)\nprint_hex(load_word(m))')"
if [ "$MACHINE" = aarch64 ]; then
  assert_eq "load_32 is one instruction" "1" "$("$BIN" -e $'def get(a) do: load_32(a)\ninspect_asm(:get)' | grep -c '00 00 40 b9 .*load_32')"
else
  assert_eq "load_32 is one instruction" "1" "$("$BIN" -e $'def get(a) do: load_32(a)\ninspect_asm(:get)' | grep -c '8b 00 .*load_32')"
fi
assert_eq "byte_swap, byte_swap_32, byte_swap_16" $'0x807060504030201\n0x78563412\n0x3412' \
  "$(code $'print_hex(byte_swap(0x0102030405060708))\nprint_hex(byte_swap_32(0x12345678))\nprint_hex(byte_swap_16(0x1234))')"
assert_eq ">> keeps the sign, >>> shifts in zeros" $'-16\n15\n0xff' \
  "$(code $'print(-256 >> 4)\nprint(-256 >>> 60)\nprint_hex(0xff00000000000000 >>> 56)')"
assert_eq "source shows >>>" $'def top(x) do\n  (x >>> 60)\nend' "$(code $'def top(x) do: x >>> 60\nprint_string(source(:top))')"
assert_eq "bits(value, start, count)" $'188\n0xf\n0' "$(code $'print(bits(0xabcd, 4, 8))\nprint_hex(bits(-1, 60, 4))\nprint(bits(5, 64, 1))')"
assert_eq "hex_dump" $'00000000: 6865 6c6c 6f2c 0a01 ff11 2233 4455 6677  hello,....\"3DUfw\n00000010: 2121                                     !!' \
  "$(code $'m = allocate(18)\nstore_word(m, 0x010a2c6f6c6c6568)\nstore_word(m + 8, 0x77665544332211ff)\nstore_16(m + 16, 0x2121)\nhex_dump(m, 18)')"
# example 06 reads /bin/ls, or edit_lang itself where it can't (Android). It prints the size of the file it
# read; compare with readelf on the file of that size (Termux may send readelf's /bin/... somewhere else).
got=$(run 06_elf_header.edit)
size=$(sed -n 's/^size in bytes *//p' <<< "$got")
LS=
if command -v readelf >/dev/null 2>&1 && [ -n "$size" ]; then
  for candidate in /bin/ls /system/bin/ls "$BIN"; do
    if [ "$(stat -L -c %s "$candidate" 2>/dev/null)" = "$size" ] && readelf -h "$candidate" >/dev/null 2>&1; then LS=$candidate; break; fi
  done
fi
want_entry=; want_count=
if [ -n "$LS" ]; then
  want_entry=$(readelf -h "$LS" 2>/dev/null | sed -n 's/.*Entry point address: *//p')
  want_count=$(readelf -h "$LS" 2>/dev/null | sed -n 's/.*Number of section headers: *//p')
fi
if [ -n "$want_entry" ] && [ -n "$want_count" ]; then
  assert_eq "example 06 (ELF header) agrees with readelf" "$want_entry $want_count" \
    "$(sed -n 's/^entry point *//p' <<< "$got") $(sed -n 's/^section header count *//p' <<< "$got")"
else
  echo "SKIP example 06 (no readelf, or no file of the size it read, $size bytes:" \
       "$(for candidate in /bin/ls /system/bin/ls "$BIN"; do printf '%s %s; ' "$candidate" "$(stat -L -c %s "$candidate" 2>&1)"; done))"
fi

if [ "${EDIT_MACHINE:-$(uname -m)}" = "$(uname -m)" ] && [ -r /proc/self/mem ]; then   # under qemu, /proc/self is qemu's
  assert_eq "example 08 finds a word in real memory (its own: PID self)" "1" \
    "$("$BIN" 08_memory_scan.edit self mel-was-here-1959 2>&1 | grep -cE '^found at 0x[0-9a-f]+  \(range 0x[0-9a-f]+, r' | sed 's/^[1-9][0-9]*$/1/')"
fi
assert_eq "example 08 (memory scan: usage and exit code)" $'use: edit_lang 08_memory_scan.edit PID WORD\n2' \
  "$("$BIN" 08_memory_scan.edit 2>&1; echo $?)"

assert_eq "example 07 (a tool with arguments)" $'00000000: 6263                                     bc\nusage: edit_lang 07_hex_tool.edit FILE [OFFSET [COUNT]]\n/none: No such file or directory\n9 is outside the file (4 bytes)\n0 2 1 1' \
  "$(printf abcd > "$TMP/abcd"; codes=; for words in "$TMP/abcd 1 2" "" "/none" "$TMP/abcd 9"; do "$BIN" 07_hex_tool.edit $words 2>&1; codes="$codes $?"; done; echo ${codes# })"

# ---------- --build: a program that runs by itself ----------
# EDIT_RUNNER: what starts a program of the machine edit_lang is for (run-arm64 under qemu); usually nothing
mkdir -p "$TMP/build/from/lib/deep" "$TMP/build/to"
cat > "$TMP/build/from/tool.edit" << 'EOF_TOOL'
load_file("lib/lists.edit")
def answer() do
  very_private_name = 41
  alter answer() do bake(very_private_name + 1) end
  very_private_name
end
answer()
print_string("#{answer()} #{double(4)} #{__loaded__} #{argument_count()}")
if argument_count() > 0 do: print_string(argument(0))
if argument_count() > 1 do: crash(16)
exit(3)
EOF_TOOL
printf 'load_file("deep/../deep/more.edit")\ndef double(x) do: twice(x)\ndef crash(x) do\n  load_word(x)\nend\n' > "$TMP/build/from/lib/lists.edit"
printf 'def twice(x) do: x * 2\n' > "$TMP/build/from/lib/deep/more.edit"
assert_eq "--build says what it made" "made $TMP/build/to/tool from tool.edit, lib/lists.edit and lib/deep/more.edit (run it with $TMP/build/to/tool)" \
  "$("$BIN" --build "$TMP/build/from/tool.edit" -o "$TMP/build/to/tool" 2>&1)"
"$BIN" --build "$TMP/build/from/tool.edit" -o "$TMP/build/to/twin" > /dev/null
# An address of this run that stayed in the file would be another one the next time: Linux puts everything somewhere else.
assert_eq "--build twice: the same bytes" "same" "$(cmp "$TMP/build/to/tool" "$TMP/build/to/twin" && echo same)"
mv "$TMP/build/from" "$TMP/build/away"
built() { ${EDIT_RUNNER:-} "$@" 2>&1; }
assert_eq "a built program needs no .edit files, and can still rewrite itself" $'42 8 1 1\n--version\nexit 3' \
  "$(built "$TMP/build/to/tool" --version; echo "exit $?")"
assert_eq "an error in a built program names the file and the line" "edit: tool.edit: $SEGFAULT in crash/1 (lists.edit), line 4" \
  "$(built "$TMP/build/to/tool" a b | tail -1 | sed 's/ (hint.*//')"
assert_eq "a built program doesn't tell where it was made" "0" "$(grep -c "$TMP/build/from" "$TMP/build/to/tool")"
printf 'def f(very_private_name) do\n  other_private_name = very_private_name  # a very private comment\n  other_private_name\nend\nprint(f(5))\n' > "$TMP/build/bare.edit"
assert_eq "it has the names of parameters in it, but not the source" "5 0" \
  "$("$BIN" --build "$TMP/build/bare.edit" -o "$TMP/build/to/bare" > /dev/null; echo "$(built "$TMP/build/to/bare") $(grep -c 'other_private\|very private comment' "$TMP/build/to/bare")")"
# the machine code is in the file, under the name of its function, and other tools find it there
[ "$MACHINE" = aarch64 ] && first_bytes=fd7bbfa9 || first_bytes=554889e5
assert_eq "the file has the machine code of each function, with its name" "$first_bytes f/1 top_level:bare.edit" \
  "$("$BIN" -e 'path = argument(0)
print_string(string_slice(bytes_to_hex(map_get(elf_function(path, "f/1"), "code")), 0, 8) <> " " <> list_join(list_filter(list_map(elf_symbols(path), func s -> map_get(s, "name") end), func n -> string_contains(n, "f/1") or string_contains(n, "top_level:") end), " "))' "$TMP/build/to/bare" 2>&1)"
if command -v objdump > /dev/null && [ "$MACHINE" = x86_64 ] && [ "$(uname -m)" = x86_64 ]; then
  assert_eq "objdump shows it too, and finds nothing wrong with the file" "1" "$(objdump -d "$TMP/build/to/bare" 2>&1 | grep -c '<f/1>:$\|^objdump:')"
fi
if command -v strip > /dev/null && [ -z "${EDIT_RUNNER:-}" ] && strip -o "$TMP/build/to/stripped" "$TMP/build/to/tool" 2> /dev/null; then
  assert_eq "a stripped program still runs" "42 8 1 0" "$(built "$TMP/build/to/stripped")"
fi

printf 'print_string(__file__)\nname = "plugin"\nload_file("#{name}.edit")\nload_file("later.edit")\n' > "$TMP/build/open.edit"
assert_eq "--build says which files it can't put in" "edit: open.edit: line 3: this load_file gets its path while the program runs, so that file can't be put in: the program will look for it next to itself
edit: open.edit: line 4: load_file(\"later.edit\"): No such file or directory, so it isn't put in: the program will look for it next to itself" \
  "$("$BIN" --build "$TMP/build/open.edit" -o "$TMP/build/to/open" 2>&1 > /dev/null)"
printf 'print(7)\n' | tee "$TMP/build/to/plugin.edit" > "$TMP/build/to/later.edit"
ln -s to/open "$TMP/build/link"
assert_eq "it finds them next to itself, also when a link starts it" "$(realpath "$TMP/build/to")/open.edit"$'\n7\n7' "$(cd / && built "$TMP/build/link")"
printf 'print(1)\nload_file("wrong.edit")\n' > "$TMP/build/first.edit"
printf 'x = 1\nprint(nosuch)\n' > "$TMP/build/wrong.edit"
printf 'print(5)\n' > "$TMP/build/plain"
assert_eq "--build stops at a mistake, and writes nothing over its own files" "edit: wrong.edit: line 2: undefined variable 'nosuch'
1
edit: --build: this would write over open.edit itself: choose another name with -o NAME
edit: --build: to is a folder: choose another name with -o NAME
edit: --build: plain doesn't end in .edit, so say what to call the program: --build plain -o NAME
usage: edit_lang --build FILE.edit [-o NAME] [--target=ARM64 or x86-64]
first.edit link open.edit plain to wrong.edit" \
  "$(self=$(realpath "$BIN"); cd "$TMP/build" && rm -r away bare.edit && { "$self" --build first.edit; echo $?; "$self" --build open.edit -o open.edit; "$self" --build open.edit -o to
     "$self" --build plain; "$self" --build plain extra; } 2>&1 | grep -v 'next to itself'; ls | paste -sd' ')"

mkdir -p "$TMP/build/calls/lib"
cat > "$TMP/build/calls/calls.edit" << 'EOF_CALLS'
defmodule Shop do
  def total(x) do: tax(x) + 1
  def tax(x) do: x
end
def greet(name) do: name
load_file("lib/more.edit")
f = func x -> x end
rewrite("def fresh(x) do: x + 1")
print(Shop.total(1) + fresh(1) + f.(2) + later(3))
def unused() do
  gret("Mel")
  gret("Ada")
  f(3)
  greet(1, 2)
  list_map([1], func y -> zork(y) end)
end
EOF_CALLS
printf 'def later(x) do: soon(x)\ndef soon(x) do: tax(x)\nif 1 == 2 do: soon(1)\nrewrite("def tax(x) do: x")\n' > "$TMP/build/calls/lib/more.edit"
assert_eq "--build warns about calls of functions that aren't there, once each" "line 11: gret/1 (did you mean greet?)|line 13: f/1 (f is a variable: f.(...) calls the function in it)|line 14: greet/2 (there's greet/1)|line 15: zork/1" \
  "$("$BIN" --build "$TMP/build/calls/calls.edit" -o "$TMP/build/calls/calls" 2>&1 > /dev/null | sed -E "s/^edit: calls.edit: //;s/warning: there's no function //;s/\. The program stops here.*//" | paste -sd'|')"
assert_eq "... and makes the program all the same" "9" "$(built "$TMP/build/calls/calls")"

# Everything that needs something from outside its machine code: patterns, funcs, @names, once, for, try, special names, errors
cat > "$TMP/build/hard.edit" << 'EOF_HARD'
defmodule Money do
  @rate = 3
  def add(a, b) do: a + b * @rate
  def rate(x) do: @rate = x
end
def shape([w, h | _]) when w > 100 do: "big #{w}x#{h}"
def shape([w, h]) do: "small #{w}x#{h}"
def shape("text") do: "a text"
def shape(3.5) do: "a decimal"
def shape(:atom) do: "an atom"
def header(<<4::4, size::4, rest::binary-size(size), "end">>) do: "#{size} #{rest}"
def header(_) do: "no"
def nested(n) do
  outer = func x -> lambda y -> x * y + n end end
  inner = outer.(10)
  inner.(4)
end
def loops() do
  total = 0
  for x in range(1, 10) do
    if x == 3 do: continue
    if x == 7 do: break
    total = total + x
  end
  for key, value in %{"a" => 1, "b" => 2} do: total = total + value + string_length(key)
  total
end
def why(f) do
  try do
    f.()
  rescue problem
    problem
  end
end
print(Money.add(1, 2))
Money.rate(100)
print(Money.add(1, 2))
print_string("#{shape([200, 5, 6])}, #{shape([1, 2])}, #{shape("te" <> "xt")}, #{shape(3.5)}, #{shape(:atom)}")
print_string("#{header(<<0x43, "abc", "end">>)} #{header("?")} #{nested(5)} #{loops()}")
load_file("again.edit")
load_file("again.edit")
print(versions(:again))
print_string(why(func -> shape(17) end))
print_string(why(func -> missing(17) end))
print_string(why(func -> load_word(16) end))
print_string("#{__file__} #{__machine__} #{__line__} #{__pci__} #{__version__} #{__debug__length__}")
__debug__length__ = 3
rewrite("def fresh(x) do: x + 1000")
print(fresh(1))
print(list_reduce(list_map([1, 2, 3], func x -> x * 2 end), 0, func a, b -> a + b end))
assert([1, 2] == [3])
EOF_HARD
printf 'def again(x) do\n  once do print_string("once in #{__file__}") end\n  x + 1\nend\nagain(5)\n' > "$TMP/build/again.edit"
WANT=$("$BIN" "$TMP/build/hard.edit" 2>&1 | sed "s|^edit: $TMP/build/|edit: |")
"$BIN" --build "$TMP/build/hard.edit" -o "$TMP/build/hard" > /dev/null 2>&1
assert_eq "a built program does what the file does: patterns, funcs, @names, once, try, errors" "$WANT" "$(built "$TMP/build/hard")"
assert_eq "... and that's not only errors" "7" "$(head -1 <<< "$WANT")"

# A program that looks at itself
cat > "$TMP/build/look.edit" << 'EOF_LOOK'
def f(x) do
  y = x + 5
  y * 2
end
alter f(x) do x + bake(40 + 2) end
print_string(source(:f))
print_string("#{revert(:f)} #{f(1)}")
rename(:f, :y, :why)
inspect_all(:f)
EOF_LOOK
hide_addresses() { sed -E 's/0x[0-9a-f]{6,}/ADDRESS/g; s/^(  \+0x[0-9a-f]+: ).*(ADDRESS.*)$/\1\2/'; }
assert_eq "source goes in when the program asks for it, and --build says so" "edit: look.edit: line 6: source needs the source of functions while the program runs, so that goes in too" \
  "$("$BIN" --build "$TMP/build/look.edit" -o "$TMP/build/look" 2>&1 > /dev/null)"
assert_eq "then source, revert, rename and inspect_all work as ever" "$("$BIN" "$TMP/build/look.edit" 2>&1 | hide_addresses | grep -v '^  +0x[0-9a-f]*:[0-9a-f ]*$')" \
  "$(built "$TMP/build/look" | hide_addresses | grep -v '^  +0x[0-9a-f]*:[0-9a-f ]*$')"
printf 'def f(x) do: x\nrewrite("def show(x) do: print_string(source(x))")\nrewrite("def asm(x) do: inspect_asm(x)")\nasm(:f)\nshow(:f)\n' > "$TMP/build/late.edit"
assert_eq "code that comes later can ask for a source that isn't there: a clear error, and a listing without comments" "1 1" \
  "$("$BIN" --build "$TMP/build/late.edit" -o "$TMP/build/late" > /dev/null; built "$TMP/build/late" > "$TMP/build/late.txt"
     echo "$(grep -c "source: the source of f/1 isn't in this program. edit_lang --build puts it in when" "$TMP/build/late.txt") $(grep -cE '\+0x[0-9a-f]+: .* ret$' "$TMP/build/late.txt")")"

# ---------- --build --target: for another processor ----------
machine_of() { od -An -tx1 -j18 -N1 "$1" | tr -d ' '; }   # in an ELF file: 3e is x86-64, b7 is ARM64
[ "$MACHINE" = aarch64 ] && { here=b7; other=x86-64; other_number=3e; } || { here=3e; other=ARM64; other_number=b7; }
[ "$here" = b7 ] && names="arm64 ARM64 aarch64" || names="x86-64 X86_64 amd64"
assert_eq "--target with a name for this computer: the same as without" "same same same" \
  "$(for name in $names; do "$BIN" --build --target=$name "$TMP/build/hard.edit" -o "$TMP/build/other" > /dev/null 2>&1; cmp "$TMP/build/other" "$TMP/build/hard" && echo same; done | paste -sd' ')"
assert_eq "--target: unknown" "edit: --build: --target=mips: edit makes programs for x86-64 and for ARM64" "$("$BIN" --build "$TMP/build/hard.edit" --target mips 2>&1)"
cp "$BIN" "$TMP/build/alone" 2> /dev/null
if [ -z "${EDIT_RUNNER:-}" ]; then
  assert_eq "--target without the edit_lang for it says what to do" "edit: --build: a program for $other needs an edit_lang for $other in it, and there's none here. \"make targets\" in edit's source folder makes $(realpath "$TMP/build")/targets/edit_lang-$other. README.md says what it needs, under \"Programs for another processor\"" \
    "$(HOME=/nosuch XDG_DATA_HOME= "$TMP/build/alone" --build "$TMP/build/hard.edit" --target=$other -o "$TMP/build/other" 2>&1 | grep -v ": warning: ")"
  mkdir -p "$TMP/build/targets"; cp "$TMP/build/alone" "$TMP/build/targets/edit_lang-$other"
  assert_eq "an edit_lang for the wrong processor isn't used" "1" "$("$TMP/build/alone" --build "$TMP/build/hard.edit" --target=$other -o "$TMP/build/other" 2>&1 | grep -c "is an edit_lang for .*, and not for $other")"
fi
if [ -f "$(dirname "$BIN")/targets/edit_lang-$other" ]; then
  assert_eq "--target=$other makes a program for $other" "made $TMP/build/other for $other from hard.edit and again.edit (it runs on Linux on $other) $other_number" \
    "$("$BIN" --build "$TMP/build/hard.edit" --target=$other -o "$TMP/build/other" 2> /dev/null) $(machine_of "$TMP/build/other")"
  # RUN_ARM64: what can run such a program here, for example "qemu-aarch64 -L /usr/aarch64-linux-gnu"
  if [ "$other" = ARM64 ] && [ -n "${RUN_ARM64:-}" ]; then
    assert_eq "and it does the same there" "${WANT//x86-64/ARM64}" "$($RUN_ARM64 "$TMP/build/other" 2>&1)"
    "$BIN" --build "$TMP/build/look.edit" --target=ARM64 -o "$TMP/build/look64" > /dev/null 2>&1
    assert_eq "also when it looks at itself" "$("$BIN" "$TMP/build/look.edit" 2>&1 | head -5)" "$($RUN_ARM64 "$TMP/build/look64" 2>&1 | head -5)"
  fi
fi

# ---------- __file__, __loaded__ and __pwd__ ----------
mkdir -p "$TMP/special/lib"
SPECIAL=$(cd "$TMP/special" && pwd)
PROGRAM=$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")
[ "$MACHINE" = aarch64 ] && change_folder=49 || change_folder=80
cat > "$TMP/special/program.edit" <<'END'
def where() do: __file__
load_file("lib/../lib/part.edit")
print_string(__file__)
print_string(where())
print_string(from_part())
print(string_equal(__file__, where()))
print(__loaded__)
print_string(__pwd__)
END
printf 'def from_part() do: __file__ <> " " <> integer_to_string(__loaded__)\n' > "$TMP/special/lib/part.edit"
assert_eq "__file__, __loaded__ and __pwd__ in a program" \
  "$SPECIAL/program.edit"$'\n'"$SPECIAL/program.edit"$'\n'"$SPECIAL/lib/part.edit 1"$'\n1\n1\n'"$SPECIAL/lib" \
  "$(cd "$SPECIAL/lib" && "$PROGRAM" ./../program.edit 2>&1)"
assert_eq "__loaded__ is false in the interpreter: the prompt, -i, :load and -e" $'=> 0\n=> 0\n=> 0|1|0 0' \
  "$(printf '__loaded__\n__file__\n' | "$BIN" 2>&1
     printf 'print(__loaded__)\n0\n' > "$TMP/special/loaded.edit"
     printf '' | "$BIN" -i "$TMP/special/loaded.edit" 2>&1 | sed 's/^/=> /' | tr -d '\n'; echo -n '|'; "$BIN" run "$TMP/special/loaded.edit" | tr -d '\n'; echo -n '|'
     echo ":load $TMP/special/loaded.edit" | "$BIN" 2>&1 | head -1 | tr '\n' ' '; "$BIN" -e 'print(__loaded__)')"
assert_eq "a function keeps its __file__ when it changes" "$(for i in 1 2 3 4; do echo "$SPECIAL/program.edit"; done)" \
  "$(printf 'rewrite(source(:where)); print_string(where())\nalter where() do 5; __file__ end\nprint_string(where())\nrevert(:where); print_string(where())\n' \
     | "$BIN" -i "$TMP/special/program.edit" 2>&1 | grep '^/.*program.edit$' | tail -n +2)"
folder=/usr; [ -d "$folder" ] || folder=/system   # Android has no /usr
assert_eq "__pwd__ follows a change of folder" "$folder"$'\n/' \
  "$(code "system_call($change_folder, \"$folder\", 0, 0, 0, 0); print_string(__pwd__); system_call($change_folder, \"/\", 0, 0, 0, 0); print_string(__pwd__)")"
assert_eq "the special names can't be used for something else" $'6\n1\n1' \
  "$(for c in '__file__ = 5' 'def f(__pwd__) do: 1' 'def __loaded__() do: 1' 'alter __file__(x) do x end' 'case 5 do __pwd__ -> 1 end' 'x = (__file__ = 2)'; do code "$c"; done | grep -c 'gets its value from edit'
     code '__pwd__()' | grep -c 'leave out the ( )'
     code $'def f(x) do: x\nrename(:f, :x, :__file__)' | grep -c 'belongs to edit')"
assert_eq "source keeps the names" $'def f() do\n  __file__ <> __pwd__\nend' "$(code $'def f() do: __file__ <> __pwd__\nprint_string(source(:f))' | sed '/^$/d;s/[()]*\(__file__ <> __pwd__\)[()]*/\1/')"

# ---------- The prompt, as a person uses it ----------

prompt() { printf '%s\n' "$@" | "$BIN" 2>&1; }
ADD='def add(x, y) do: x + y'

assert_eq "commands work without the colon, and with ()" "$(prompt "$ADD" ':history functions' ':source add' ':help add' | sed 's/@ .*//')" \
  "$(prompt "$ADD" 'history functions' 'source add' 'help(add)' 'quit()' '99' | sed 's/@ .*//')"
assert_eq "quit() leaves, however it's typed" "" \
  "$(for c in 'quit()' ':quit()' 'quit' ':quit' 'exit()' 'quit ()' 'quit( )' ' quit() ' 'quit();' 'quit()  # bye'; do prompt "$c" 'print("still here: '"$c"'")'; done
     prompt 'quit = 3' 'quit()' '99' | tail -n +2)"
assert_eq "a quit() of your own is yours, and :quit still leaves" $'=> 5\n=> 5' \
  "$(prompt 'def quit() do: 5' 'quit()' 'quit ();' ':quit' '99' | tail -n +2)"
assert_eq "a command's name can be a variable" $'=> 3\n=> 4\n  functions = 3' "$(prompt 'functions = 3' 'functions + 1' ':history variables')"
assert_eq "source(:add) is still code" "=> 1" "$(prompt "$ADD" 'string_contains(source(:add), "x + y")' | tail -1)"
assert_eq "all ways to name a function" "1" \
  "$(for name in add :add add/2 '"add"' 'add(1, 2)' 'add()'; do prompt "$ADD" ":source $name" | cksum; done | sort -u | grep -c .)"
assert_eq "a command without its function says which ones there are" \
  $'error: which function? For example :asm add, after def add(x, y) do: x + y\nadd(x, y) is defined\nerror: which function? For example :asm add' \
  "$(prompt ':asm' "$ADD" 'asm')"
assert_eq "unknown commands" $'error: unknown command :func (did you mean :functions?)\nerror: unknown command :hepl (did you mean :help?)\nerror: unknown command :print (print is a function: print(x))\nerror: unknown command :zzz (try :help)' \
  "$(prompt :func :hepl :print :zzz)"

assert_eq "a function's name without its ( )" \
  $'error: line 1: undefined variable \'print\' (print is a function: print(x) calls it, and :print is its name)\nadd(x, y) is defined\nerror: line 1: undefined variable \'add\' (add is a function: add(x, y) calls it, and :add is its name)' \
  "$(prompt print "$ADD" 'inspect_asm(add)')"
assert_eq "too few or too many arguments" \
  $'error: line 1: print(x) takes 1 argument, but got 0\nerror: line 1: store_byte(address, x) takes 2 arguments, but got 1\nerror: line 1: byte_swap(x) takes 1 argument, but got 2\nerror: line 1: poke(:f, offset, byte, ...) takes at least 3 arguments, but got 0\nerror: line 1: argument_count() takes 0 arguments, but got 1' \
  "$(prompt 'print()' 'store_byte(1)' 'byte_swap(1, 2)' 'poke()' 'argument_count(1)')"
assert_eq "names that are nearly right" \
  $'=> 5\nerror: line 1: undefined variable \'totl\' (did you mean total?)\nerror: undefined function prnt/1, called from top level, line 1 (did you mean print?)\nedit: unknown function :ad' \
  "$(prompt 'total = 5' 'totl' 'prnt(1)' 'inspect_asm(:ad)')"
assert_eq "what isn't a function of the program" \
  $'edit: this takes a function\'s name, like :f, and 4 is a number\nedit: no edit code for :print (print is one of edit\'s own, written in C: inspect_asm(:print) shows its machine code)' \
  "$(prompt 'inspect_ast(4)' 'inspect_ast(:print)')"
assert_eq "code people try from other languages" \
  $'error: line 1:7: expected newline (a call needs parentheses: print(...))\nerror: line 1:1: unexpected character \'{\' (a list is [1, 2] and a map is %{"a" => 1}; 03_tuples_by_hand.edit makes tuples from memory)\nerror: line 1:7: unexpected character \'\xe2\x80\x9c\' (a text goes in straight double quotes)\nerror: line 1:1: expected expression, but here is \'end\'\nerror: line 1:4: expected expression, but the line ends here' \
  "$(prompt 'print 5' '{1, 2}' $'print(\xe2\x80\x9chi\xe2\x80\x9d)' 'end' '1 +')"

assert_eq "do: and else: without a comma" $'=> 2\n=> 5\n=> 3\nf(x) is defined\n=> 0\n=> 2\n=> 5\n=> 9' \
  "$(prompt 'if 0 do: 1 else: 2' 'if 0 do: 1 else: if 1 do: 5 else: 6' 'unless 0 do: 3' 'def f(x) do: if x do: return else: 2' 'f(1)' 'f(0)' \
     'i = 0; while 1 do: if i > 4 do: break else: i = i + 1; i' 'once do: 9')"
assert_eq "a comma before do: or else: is an error that says so" \
  $'error: line 1:14: leave out the comma before \'do:\'\nerror: line 1:5: leave out the comma before \'do:\'\nerror: line 1:11: leave out the comma before \'else:\'\nerror: line 1:8: leave out the comma before \'do:\'\nerror: line 1:20: leave out the comma before \'do:\'' \
  "$(prompt 'def add(x, y), do: x' 'if 1, do: 5' 'if 1 do: 5, else: 6' 'while 1, do: 5' 'def f(x) when x > 1, do: 5')"
assert_eq "a value that's a text shows the text" $'=> N  "a\\"b\\n"\nN\n(that\'s the address of "hi": print_string shows the text)\n=> N\n  name = N  "a\\"b\\n"\n  memory = N' \
  "$(prompt 'name = "a\"b\n"' 'print("h" <> "i")' 'memory = allocate(8)' ':history variables' | sed -E 's/[0-9]{6,}/N/')"
assert_eq "freed text isn't read" "=> 0" "$(prompt 'a = "x" <> "y"; free(a)' 'a' | grep -v '=> [0-9]*[1-9][0-9]*$')"
assert_eq "a new version says so" $'add(x, y) is defined\nadd is now version 2 (:revert add goes back)\nadd is now version 3 (:revert add goes back)\nadd(x) is defined\nadd/2 is now version 4 (:revert add/2 goes back)' \
  "$(prompt "$ADD" "$ADD" 'alter add(x, y) do x - y end' 'def add(x) do: x' "$ADD")"
assert_eq "main() doesn't run each time a function is typed" $'main() is defined\nf() is defined\n=> 7' \
  "$(prompt 'def main() do: 7' 'def f() do: 1' 'main()')"
assert_eq "output without a new line" $'abc\n=> 2\nabc\nerror: line 1: x' "$(prompt 'write_string("abc")' '1 + 1' 'write_string("abc")' 'print()' | sed 's/print(x).*/x/')"

# every builtin has an entry in src/help.c, with as many arguments as it takes
builtins=$(grep -oE 'BUILTIN\("[a-z_0-9]+", +[0-9]' src/builtins.c | sed -E 's/BUILTIN\("//; s/", +/ /')
missing=
names=$(cut -d' ' -f1 <<< "$builtins")
sed 's/^/:help /' <<< "$names" | "$BIN" 2>&1 > "$TMP/help.txt"
while read -r name count; do
  got=$(grep -E "^ *$name\(" "$TMP/help.txt" | sed -E "s/^ *$name\(([^)]*)\).*/\1/" | awk -F, '{ print ($0 == "" ? 0 : NF) }' | sort -u | paste -sd'|')
  [[ "|$got|" == *"|$count|"* ]] || missing="$missing $name:$got"
done <<< "$(grep -v "^peek \|^import " <<< "$builtins")"   # peek(...) is read_byte, and import money has no parentheses
for name in $(grep -oE '"(load|store|byte_swap|patch|poke)[a-z_0-9]*"' src/builtins.c | tr -d '"' | sort -u) def alter once while case cond if bake; do
  prompt ":help $name" | grep -q "^error" && missing="$missing $name"
done
assert_eq "every builtin has its help" "50 or more:" "$([ "$(wc -l <<< "$builtins")" -ge 50 ] && echo "50 or more:$missing")"

# ... and so does every word of the language, with a longer text and an example (src/help_details.c)
names="$("$BIN" -e 'print_string(__builtins__)') _ main address.() atom comment + - * / % & | ^ << >> >>> <> == != < <= > >= && || ! = @ # |> [ %{ +. -. *. /. <. <=. >. >=. ==. !=. float decimal += -= *= /= %= <<= >>= >>>= &= |= ^= +.= -.= *.= /.= \"\"\" [|] processes hardware locations build --build --target"
missing=$(set -f; for name in $names; do safe=${name//#/\\#}; printf 'print_string("=== %s")\n:help %s\n' "${safe//\"/\\\"}" "$name"; done | "$BIN" 2>&1 |
  awk '/^=== / { if (name != "" && !seen) print name; name = $2; seen = 0 } /^Example$/ { seen = 1 } END { if (!seen) print name }')
assert_eq "every word and builtin has a longer help text" "" "$missing"

# Each example prints what its comments say. A comment in parentheses is only a remark.
full_path=$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")
mkdir -p "$TMP/examples"
(set -f; for name in $names; do echo ":help $name"; done) | "$BIN" 2>&1 | awk -v folder="$TMP/examples" '
  /^See also$/ { if (inside && !(code in done)) { done[code] = 1; file = folder "/" ++count ".edit"; printf "%s", code > file; close(file) } inside = 0 }
  inside { line = $0; sub(/^  /, "", line); code = code line "\n" }
  /^Example$/ { inside = 1; code = "" }'
wrong=
for file in "$TMP/examples"/*.edit; do
  want=$(sed -nE '/^ *#/d; s/^.* # +([^(].*)$/\1/p' "$file" | paste -sd'\t' | sed 's/\t/, /g')
  got=$(cd "$TMP" && "$full_path" -e "$(cat "$file")" 2>&1 < /dev/null | sed 's/^ *//' | paste -sd'\t' | sed 's/\t/, /g')
  if grep -q '# (' "$file"; then [[ "$got" == *"$want"* && "$got" != *"edit: "* ]]; else [ "$got" = "$want" ]; fi ||
    wrong="$wrong[$(head -3 "$file") ... want: $want, got: ${got:0:200}]"
done
assert_eq "every example in :help is right" "100 or more:" "$([ "$(ls "$TMP/examples" | wc -l)" -ge 100 ] && echo "100 or more:$wrong")"

own=$(prompt :functions | grep '^  ' | grep -oE '[a-z_0-9]+\(' | sort -u)
missing=
for name in $(cut -d' ' -f1 <<< "$builtins" | grep -vx import) $(grep -oE '"(load|store|byte_swap|patch|poke)[a-z_0-9]*"' src/builtins.c | tr -d '"' | sort -u); do
  grep -qx "$name(" <<< "$own" || missing="$missing $name"
done
assert_eq ":functions lists every builtin, and nothing of yours" "0" "$(prompt "$ADD" functions | grep -c ' add(')$missing"
assert_eq ":variables shows the special names, not yours" $'  true                1\n  false               0\n  nil                 0, for "nothing"\n1' \
  "$(prompt 'mine = 5' ':variables' > "$TMP/special.txt"; sed -n '13,15p' "$TMP/special.txt"; grep -c 'def defmodule alter' "$TMP/special.txt"; grep -w mine "$TMP/special.txt")"

# ---- __builtins__, __debug__, __debug__length__ ----
assert_eq "__debug__length__ reads 16 and can be set, at top level and in a function" $'16\n42\n7' \
  "$(code 'print(__debug__length__)'
     code $'__debug__length__ = 42\nprint(__debug__length__)'
     code $'def bump() do: __debug__length__ = 7\nbump()\nprint(__debug__length__)')"
assert_eq "__builtins__ is a text of builtin names" $'1\n1\n1\n0' \
  "$(code 'print(string_contains(__builtins__, "print_string"))'
     code 'print(string_contains(__builtins__, "while"))'
     code 'print(string_contains(__builtins__, "__debug__"))'
     code 'print(string_contains(__builtins__, "notabuiltin"))')"
assert_eq "asking whether one name is built in" "-1 -1 1 1" \
  "$(code 'names = string_split(__builtins__, " ")
print(list_find(names, "load")); print(list_find(names, "int")); print(list_find(names, "while") >= 0); print(list_find(names, "range") >= 0)' | paste -sd' ')"
assert_eq "__debug__length__ takes 1 to 1000 lines, and stays as it was after another value" "this is a text|this is -1|this is 0|this is 1001|16|1000" \
  "$(code $'def set(n) do: __debug__length__ = n\nfor n in ["x", -1, 0, 1001] do\n  try do\n    set(n)\n  rescue e\n    print_string(string_slice(e, string_find(e, "this is"), string_find(e, ", called") - string_find(e, "this is")))\n  end\nend\nprint(__debug__length__); set(1000); print(__debug__length__)' | paste -sd'|')"
assert_eq "__debug__ is nil until an error, then holds the last one" $'0\ninput: nope\nlast error: line 1: undefined variable \'nope\'' \
  "$(code 'print(__debug__)'
     prompt 'nope' 'print_string(__debug__)' | tail -n +2)"
assert_eq "__debug__ also has the errors of :load and of a refused rename, and no warnings" \
  $'last error: /nope.edit: No such file or directory\nlast error: rename: __file__ belongs to edit\nlast error: rename: __file__ belongs to edit' \
  "$(prompt ':load /nope.edit' 'print_string(__debug__)' 2>&1 | tail -1
     prompt 'def f(x) do: x' 'rename(:f, :x, :__file__)' 'print_string(__debug__)' 'rename(:f, :nope, :y)' 'print_string(__debug__)' | grep '^last error' | cut -d: -f1-3 | sed "s/ edit.*/ edit/")"
assert_eq "__debug__ shows a block as it was typed, and no input in a program" \
  $'input: if 1 do\n   ...:   nope\n   ...: end\nlast error: line 2: undefined variable \'nope\'\nlast error: rename: __file__ belongs to edit' \
  "$(prompt $'if 1 do\n  nope\nend' 'print_string(__debug__)' | tail -n +2
     code $'def f(x) do: x\nrename(:f, :x, :__file__)\nprint_string(__debug__)' | tail -1 | sed 's/ edit: it.*/ edit/')"
# ---- binaries: <<1, x::16, "text">> ----
HEX='def hex(b) do
  i = 0
  while i < string_length(b) do
    print(string_byte(b, i))
    i = i + 1
  end
  0
end
'
bytes() { "$BIN" -e "$HEX$1" 2>&1 | paste -sd' '; }
assert_eq "a binary holds bytes, 0 bytes too" "1 0 255 3" "$(bytes $'x = <<1, 0, 255>>\nhex(x)\nprint(string_length(x))')"
assert_eq "sizes in bits: big first, little turns it around" "1 2 2 1 18 52 86 120 120 86 52 18 69 44" \
  "$(bytes 'hex(<<258::16, 258::16-little, 0x12345678::32, 0x12345678::32-little, 4::4, 5::4, 300>>)')"
assert_eq "a whole word, a negative number and single bits" "255 255 255 255 255 255 255 254 255 251 160" \
  "$(bytes 'hex(<<-2::64, -5::16-big, 1::1, 0::1, 1::1, 0::5>>)')"
assert_eq "texts in a binary" "65 100 97 0 110 53 98 99 7" \
  "$(bytes $'name = "Ada"\nhex(<<name::binary, 0, "n#{5}", "b" <> "c", <<7>>>>)')"
assert_eq "an empty binary, and a nested one" "0 1 0 2" "$(bytes $'print(string_length(<<>>))\nhex(<<<<1, 0>>, 2>>)')"
assert_eq "the string functions see past a 0 byte" "1 0 2 0 1 1 2 2 0 9 0" \
  "$(bytes $'hex(<<1, 0>> <> <<2>>)\nx = <<1, 0, 2>>\nprint(string_equal(x, <<1, 0, 3>>))\nprint(string_equal(x, <<1, 0, 2>>))\nprint(string_contains(x, <<0, 2>>))\nprint(string_byte(x, 2))\nprint(string_length(string_slice(x, 1, 5)))\nhex(string_slice(<<9, 0, 9, 0>>, 1, 3) <> "")' | sed 's/^\(.*\)$/\1/')"
assert_eq "print_string writes every byte" "610062000a" "$("$BIN" -e 'print_string(<<"a", 0, "b", 0>>)' | od -An -tx1 | tr -d ' \n')"
assert_eq "<< and >> are still shifts, also inside a binary's parentheses" "16 4 16 1 4 8 2" \
  "$(bytes $'x = 1\nprint(x << 4)\nprint(1 << 4 >> 2)\nprint(256 >> 4)\nprint((-1) >>> 63)\nhex(<<(16 >> 2), 1 << 3, abs(<<(4 >> 1)>>)>>)\ndef abs(b) do: string_byte(b, 0)')"
assert_eq "source shows a binary the way it reads back" $'def f(b) do\n  <<string_length(b)::16, b::binary, 7::12, (1 + 2)::4, 5::32-little, "x">>\nend\n0 2 0 0 0 115 5 0 0 0 120' \
  "$(code $'def f(b) do: <<string_length(b)::16, b::binary, 7::12-big, 1 + 2::4, 5::32-little, "x">>\nwrite_string(source(:f))'
     bytes $'def f(b) do: <<string_length(b)::16, b::binary, 7::12-big, 1 + 2::4, 5::32-little, "x">>\nrewrite(source(:f))\nhex(f(<<0, 0>>))')"
assert_eq "unquote is bake here, and a free name" $'edit: alter f/1 failed: line 3: edit calls it bake, not unquote: alter price(x) do x + bake(fee) end\n6\nedit: line 1: bake(...) only works inside an alter' \
  "$(code $'def f(x) do: x\nn = 1\nalter f(x) do x + unquote(n) end'; code $'def unquote(x) do: x + 1\nprint(unquote(5))'; code 'bake(1)')"
assert_eq "a binary in alter, with bake" "9 97 98" \
  "$(bytes $'def f() do: 1\nn = 9\nalter f() do <<bake(n), bake("ab")::binary>> end\nhex(f())')"
assert_eq "mistakes in a binary say what's wrong" \
"edit: line 1:7: a binary holds whole bytes, and these sizes leave 3 bits over (add 0::5 to fill the last byte)
edit: line 1:12: this text would start in the middle of a byte: the sizes before it leave 4 bits over
edit: line 1:6: after :: comes a number of bits from 1 to 64, little, big, float or binary, like x::16 or x::32-little
edit: line 1:15: little turns whole bytes around, so the bits have to be 8, 16, 24, ... 64
edit: line 1:9: the >> before this ends the binary (a shift inside << >> needs parentheses: <<(x >> 1)>>)
edit: <<...>> = x takes a text or a binary apart, and this is 5 (bytes_at(address, length) makes a binary from memory), called from top level, line 1
edit: line 1:2: :: gives a value its size inside a binary, like <<x::16>>
edit: there's a text in << >>, and 8 bits can't hold its address: write ::binary after it, like <<name::binary>>, called from top level, line 1" \
  "$(for c in '<<1::3>>' '<<1::4, "a">>' '<<1::99>>' '<<1::12-little>>' '<<16 >> 2>>' '<<a>> = 5' '5::8' 'n = "Ada"; <<n>>'; do code "$c"; done)"
assert_eq "the prompt shows the bytes, and the text if they are one" $'<<1, 0>>\n<<72, 105>>  "Hi"\n<<>>\n<<1, 2>>' \
  "$(prompt '<<1, 0>>' '<<72, 105>>' '<<>>' '<<1,' '2' '>>' | sed 's/^=> [0-9]*  //')"
assert_eq "a freed binary is forgotten" "0" "$(prompt 'x = <<1, 0>>' 'free(x)' 'x' | tail -1 | grep -c '<<')"
assert_eq ":help knows binaries" "1 1 1" "$(for n in '<<' binary little; do prompt ":help $n" | grep -c 'x::32-little'; done | paste -sd' ')"
assert_eq "__debug__length__ trims __debug__ to its last lines" "1" \
  "$(prompt '__debug__length__ = 1' 'oops' 'print(string_contains(__debug__, "oops"))' | grep -c '^1$')"
assert_eq "the special values can't be assigned, except __debug__length__" $'3\n1' \
  "$(for c in '__builtins__ = 1' '__debug__ = 1' '__file__ = 1'; do code "$c"; done | grep -c 'gets its value from edit'
     code $'__debug__length__ = 5\nprint(1)' | grep -c '^1$')"
assert_eq ":builtins has keywords, functions and variables" $'1\n1\n1' \
  "$(prompt ':builtins' | grep -c '^Keywords$'
     prompt ':builtins' | grep -c '^Functions$'
     prompt ':builtins' | grep -c 'Variables (__vars__)')"
assert_eq ":help explains a command" $'1 1 2 1' \
  "$(for c in load :colors history quit; do prompt ":help $c" | grep -c '^  :'; done | paste -sd' ')"
# the example in :help, typed as it stands there
prompt ':help' | sed -n '/^  def total/,/^  :revert total/p' | sed -E 's/^  //; s/^(total\(\)|:source total|:revert total)  .*/\1/' > "$TMP/total.txt"
assert_eq "the function in :help that replaces itself with its answer" "14|=> 5000000050000000|=> 5000000050000000|def total() do|  5000000050000000|end|reverted total/0 to v1" \
  "$(wc -l < "$TMP/total.txt" | tr -d ' ')|$("$BIN" < "$TMP/total.txt" 2>&1 | grep -E '^(=>|def|end|  5|reverted)' | paste -sd'|')"
assert_eq ":help processes explains it, also by its other names" "1 1 1" \
  "$(for c in processes :process ps; do prompt ":help $c" | tr '\n' ' ' | grep -c 'Android hides.*melbox run refuses.*process_info()'; done | paste -sd' ')"
assert_eq ":help knows the new names" "0 0 0" \
  "$(for n in __builtins__ __debug__ __debug__length__; do prompt ":help $n" | grep -c '^error'; done | paste -sd' ')"

assert_eq "source and versions of a builtin say it's written in C, not a blank" 2 \
  "$(for c in 'source(:print)' 'versions(:code_address)'; do code "$c"; done | grep -c "written in C: inspect_asm(:")"
# edit's own functions have machine code too: what the C compiler made of them
code 'inspect_asm(:source)' > "$TMP/own.txt"
assert_eq "inspect_asm(:source): edit's own functions" "1 1 1" \
  "$(for line in "^--- .* \[source/1, one of edit's own, in C: rt_builtin_source, [0-9]* bytes @ 0x" '  ; copy_string$' ' ret$'; do grep -c -- "$line" "$TMP/own.txt"; done | paste -sd' ')"
assert_eq "inspect_asm(source) says how to write it" "edit: line 1: undefined variable 'source' (source is a function: source(:f) calls it, and :source is its name)" "$(code 'inspect_asm(source)')"
assert_eq ":help says that a function's name needs its colon" "1 1 1" \
  "$(for topic in '' ' inspect_asm' ' machine'; do prompt ":help$topic" | tr '\n' ' ' | grep -c 'inspect_asm(source).*inspect_asm(:source)\|inspect_asm(:source).*variable'; done | paste -sd' ')"
sed -nE 's/^ *BUILTIN\("([a-z_0-9]+)", *([0-9]+),.*/inspect_asm(:\1\/\2)/p' src/builtins.c > "$TMP/own.edit"
run "$TMP/own.edit" > "$TMP/own.txt"
assert_eq "all of edit's own functions can be shown, to their last byte" "all of them, 0 unknown" \
  "$([ "$(grep -c '^--- ' "$TMP/own.txt")" = "$(wc -l < "$TMP/own.edit" | tr -d ' ')" ] && echo "all of them, $(grep -cE ' \.(byte|word) |^edit:' "$TMP/own.txt") unknown")"
assert_eq "edit's own functions: which one, none, and no patches" \
"edit: more than one function is named range: say which one (:range/1, :range/2, :range/3)
edit: unknown function :range/9 (there's :range/1, :range/2, :range/3)
edit: load_word has no code of its own: edit puts its instruction right into the function that uses it, and inspect_asm of that function shows it
edit: patch_hex: print is one of edit's own: its machine code can be read, but not changed
edit: patch_bit: print is one of edit's own: its machine code can be read, but not changed
edit: revert: no edit code for :print (print is one of edit's own, written in C: inspect_asm(:print) shows its machine code)" \
  "$(for c in 'code_length(:range)' 'inspect_hex(:range/9)' 'inspect_asm(:load_word)' 'patch_hex(:print, 0, 1)' 'patch_bit(:print, 0, 0, 1)' 'revert(:print)'; do code "$c"; done)"
assert_eq "source still works on your functions, and stays lenient for unknown names" $'def f(x) do\n  (x + 1)\nend\n\n0' \
  "$(code $'def f(x) do: x + 1\nprint_string(source(:f))'
     code 'print(versions(:nope))')"
assert_eq ":history lets you choose" $'(1)|(2)\nx = 5|@limit = 7\n2|functions/1' \
  "$(prompt "$ADD" 'x = 5' '@limit = 7' ':history' | grep -oE '\([0-9]+\)$' | paste -sd'|'
     prompt 'x = 5' '@limit = 7' 'history variables' | sed -n 's/^  //p' | paste -sd'|'
     { prompt "$ADD" "$ADD" ':history add' | grep -c '^=== add/2'; prompt 'def functions(x) do: x' ':history :functions' | grep -oE 'functions/1'; } | paste -sd'|')"

# ---------- try and rescue ----------
RISKY=$'def risky(n) do\n  if n == 0 do: raise("zero is not allowed")\n  100 / (n - 1)\nend\n'
assert_eq "rescue catches raise, a fault, an unknown function and a builtin's error" \
"25
zero is not allowed
arithmetic fault (division by zero, or the smallest integer divided by -1) in risky/1, line 3
undefined function nope/1, called from top level, line 6
free(0x5): that memory is already free, or edit never handed it out, called from top level, line 6" \
  "$(code "$RISKY"$'def ask(n) do\n  try do\n    print(risky(n))\n  rescue problem\n    print_string(problem)\n  end\nend\nask(5); ask(0); ask(1)' 2>&1
     for c in 'nope(1)' 'free(5)'; do code "$RISKY"$'try do\n'"$c"$'\nrescue problem\nprint_string(problem)\nend'; done)"
assert_eq "try gives a value, also on one line and without a name" "7 5 0" \
  "$(code $'print(try do: load_word(8) rescue: 7)\nprint(try do: 5 rescue: 7)\ntry do\n  raise("x")\nrescue\nend\nprint(0)' | paste -sd' ')"
assert_eq "tries in tries, and an error in a rescue" "outer from inner" \
  "$(code $'try do\n  try do\n    raise("inner")\n  rescue e\n    raise("outer from " <> e)\n  end\nrescue e\n  print_string(e)\nend')"
assert_eq "break, return and once leave a try behind them" "11 22 33 1 zz" \
  "$(code $'def early(n) do\n  while true do\n    try do\n      if n == 1 do: return 11\n      if n == 2 do: break\n      load_word(8)\n    rescue\n      return 33\n    end\n  end\n  22\nend
print(early(1)); print(early(2)); print(early(3))
@runs = 0\ndef only() do\n  try do\n    once do\n      @runs = @runs + 1\n    end\n  rescue\n    0\n  end\nend\nonly(); only(); print(@runs)
try do: raise("zz") rescue: 0\nraise("zz")' 2>&1 | sed 's/^edit: .*: zz, called.*/zz/;s/^edit: zz, called.*/zz/' | paste -sd' ')"
assert_eq "an error 200,000 times, and one that's as deep as the stack" $'200000\nstack overflow' \
  "$(code $'i = 0\nwhile i < 200000 do\n  try do: raise("x") rescue: 0\n  i = i + 1\nend\nprint(i)\ndef deep(n) do: 1 + deep(n + 1)\ntry do\n  deep(0)\nrescue e\n  print_string(string_slice(e, 0, 14))\nend')"
assert_eq "a file with a mistake doesn't stop the program that loads it" "3" \
  "$(printf 'x = = 5\n' > "$TMP/broken.edit"; code "$(printf 'n = 0\ntry do: load_file("%s") rescue: n = n + 1\ntry do: load_file("/nope.edit") rescue: n = n + 1\ntry do: read_file("/nope") rescue: n = n + 1\nprint(n)' "$TMP/broken.edit")" 2>/dev/null)"
assert_eq "uncaught, raise says where, and __debug__ has a caught one too" $'edit: no money, called from pay/0, line 1\nexit 1\nlast error: a' \
  "$(code $'def pay() do: raise("no money")\npay()'; echo "exit $("$BIN" -e 'raise("x")' > /dev/null 2>&1; echo $?)"
     code $'try do: raise("a") rescue: 0\nprint_string(string_slice(__debug__, 0, 13))')"
assert_eq "source, alter and rename know try, lists and maps" $'def f(x) do\n  try do\n    [x, %{"a" => (x + 1)}]\n  rescue problem\n    problem\n  end\nend\n[4, %{"a" => 5}]\n[9, %{9 => 9}]' \
  "$(code $'def f(x) do\n  try do\n    [x, %{"a" => x + 1}]\n  rescue problem\n    problem\n  end\nend\nwrite_string(source(:f))\nrewrite(source(:f))\nrename(:f, :x, :y)\nrename(:f, :problem, :trouble)\nprint_value(f(4))\nn = 9\nalter f(x) do try do: [x, %{bake(n) => bake(n)}] rescue: 0 end\nprint_value(f(9))' | grep -v '^$')"

# ---------- lists and maps ----------
assert_eq "a list: get, set, add, remove, find, length, join" \
'3 2 [1, "zwei", 3, 4] "zwei" [1, 3, 4] 1 -1 "1, 3, 4" []' \
  "$(code $'x = [1, "two", 3]\nprint(list_length(x))\nprint(list_find([5, 6, "a" <> "b"], "ab"))\nlist_set(x, 1, "zwei")\nx |> list_add(4) |> print_value\nprint_value(list_remove(x, 1))\nprint_value(x)\nprint(list_find(x, 3))\nprint(list_find(x, 9))\nprint_value(list_join(x, ", "))\nprint_value([])' | paste -sd' ')"
assert_eq "sorting: numbers, then texts" '[-3, 0, 10, 200, "Z", "a", "ab", "b"]' "$(code 'print_value(list_sort(["b", 200, "a", -3, "ab", 10, "Z", 0]))')"
assert_eq "a list of 100,000 and a list on more lines" $'100000 99999\n[1, 2, [3]]' \
  "$(code $'x = []\ni = 0\nwhile i < 100000 do\n  list_add(x, i)\n  i = i + 1\nend\nprint(list_length(x)); print(list_get(x, 99999))\nfree(x)' | paste -sd' '; code $'print_value([\n  1,\n  2,\n  [3]\n])')"
assert_eq "a map: texts are compared as text, and the order stays" \
'1 2 0 0 1 %{"a" => 5, 2 => "b", "c" => 3} 5 %{2 => "b", "c" => 3} [2, "c"] 2' \
  "$(code $'x = %{"a" => 1, 2 => "b"}\nprint(map_get(x, "" <> "a")); print(map_length(x)); print(map_get(x, "z")); print(map_has(x, "z")); print(map_has(x, 2))\nx |> map_set("a", 5) |> map_set("c", 3) |> print_value\nprint(map_remove(x, "a"))\nprint_value(x)\nprint_value(map_keys(x)); print(map_length(x))' | paste -sd' ')"
assert_eq "a map keeps its own copy of a key" '9 %{"k1" => 9} "k1"' \
  "$(code $'m = %{}\nk = "k#{1}"\nmap_set(m, k, 9)\nstore_byte(k, 90)\nfree(k)\nprint(map_get(m, "k1"))\nprint_value(m)\nq = map_keys(m)\nfree(m)\nprint_value(list_get(q, 0))' | paste -sd' ')"
assert_eq "a map of 50,000, most of them removed again" "16667 49998 0 1" \
  "$(code $'m = %{}\ni = 0\nwhile i < 50000 do\n  k = "k#{i}"\n  map_set(m, k, i)\n  free(k)\n  i = i + 1\nend\ni = 0\nwhile i < 50000 do\n  if i % 3 > 0 do: map_remove(m, "k#{i}")\n  i = i + 1\nend\nprint(map_length(m)); print(map_get(m, "k49998")); print(map_get(m, "k1")); print(map_has(m, "k3"))\nfree_all(m)' | paste -sd' ')"
assert_eq "an argument as a key" "5" "$("$BIN" -e 'print(map_get(%{"key" => 5}, argument(0)))' key)"
assert_eq "a list that holds itself can be shown and freed" "[1, [1, [1, [1, [1, [1, [1, [1, [...]]]]]]]]]" "$(code $'x = [1]\nlist_add(x, x)\nprint_value(x)\nfree_all(x)')"
assert_eq "mistakes with lists and maps say what's wrong" \
"list_get: there's no item 2, the list has 0 to 1
list_get: there's no item 0, the list is empty
list_add: this isn't a list, but a map
map_get: this isn't a map, but a list
list_length: this isn't a list, but a text
list_get: this isn't a list, but 0
print_string: this is a list, not a text (print_value shows it)
string_length: this is a map, not a text (map_length counts its keys)" \
  "$(for c in 'list_get([1, 2], 2)' 'list_get([], 0)' 'list_add(%{}, 1)' 'map_get([1], 1)' 'list_length("abc")' 'list_get(0, 0)' 'print_string([1])' 'string_length(%{})'; do code "$c"; done | sed 's/^edit: //;s/, called from.*//')"
assert_eq "a list used after free, and a key given to free" "2" \
  "$(for c in $'x = [1]\nfree(x)\nlist_get(x, 0)' $'def grab(k) do: free(k)\nx = %{"a#{1}" => 1}\nfree(list_get(map_keys(x), 0))\nlist_get(x, 0)'; do code "$c"; done | grep -c "this isn't a list")"
assert_eq "syntax that other languages have says what edit has" \
"line 1:2: there's no x[0]: list_get(x, 0) reads an item of a list, and map_get(x, key) one of a map
[a, b] = x doesn't fit: this isn't a list, but 5, called from top level, line 1
line 1:4: expected '=>' and the value for this key, like %{\"a\" => 1}
line 1:10: a try needs a rescue: try do: x rescue: y
line 1:10: leave out the comma before 'rescue:'" \
  "$(for c in 'x[0]' '[a, b] = 5' '%{1}' 'try do: 5' 'try do: 5, rescue: 6'; do code "$c"; done | sed 's/^edit: //')"
assert_eq "the prompt shows lists and maps, cut off when they're long" $'[1, "b"]\n%{"a" => [1]}\n1\n[1, 2]' \
  "$(prompt '[1, "b"]' '%{"a" => [1]}' 'string_split("1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21", ",")' '[1,' '2]' | sed 's/^=> [0-9]*  //;s/.*, \.\.\.\]  (21 items)$/1/')"

# ---------- for and range ----------
assert_eq "for goes through a list, and through numbers without making a list" '1 "two" [3] 0 1 2 2 5050' \
  "$(code $'for x in [1, "two", [3]] do\n  print_value(x)\nend\nfor i in range(0, 3) do: print(i)\nprint(i)\ndef total(list) do\n  sum = 0\n  for x in list do: sum = sum + x\n  sum\nend\nprint(total(range(1, 101)))' | paste -sd' ')"
assert_eq "break, return and try in a for" "0 10 11 20 two 4" \
  "$(code $'def grid(n) do\n  for a in range(0, n) do\n    for b in range(0, n) do\n      if b > a do: break\n      if a == 2 do: return a * 10 + b\n      print(a * 10 + b)\n    end\n  end\nend\nprint(grid(5))\nfor x in range(1, 9) do\n  try do\n    if x == 2 do: raise("two")\n    if x == 4 do: break\n  rescue e\n    print_string(e)\n  end\nend\nprint(x)' | paste -sd' ')"
assert_eq "range: up to but not with the end, empty ones, and the largest numbers" "[2, 3] [] [] [-2, -1, 0] 9223372036854775805 9223372036854775806" \
  "$(code $'print_value(range(2, 4)); print_value(range(4, 4)); print_value(range(5, 2)); print_value(range(-2, 1))\nfor i in range(9223372036854775805, 9223372036854775807) do: print(i)\nfor i in range(5, 2) do: print(i)' | paste -sd' ')"
assert_eq "a for can count further than any list (range alone refuses that many)" "1000" \
  "$(code $'def far() do\n  for i in range(0, 3000000000) do: if i == 1000 do: return i\nend\nprint(far())')"
assert_eq "a for doesn't mind a change of its list, or of its own name" "[1, 2, 3, 4, 5, 6] 0 10 20 hi hi 0" \
  "$(code $'l = [1, 2, 3]\nfor x in l do: if x < 4 do: list_add(l, x + 3)\nprint_value(l)\nfor i in range(0, 3) do\n  i = i * 10\n  print(i)\nend\nfor _ in range(0, 2) do: print_string("hi")\ndef none() do\n  for y in [] do: z = 5\n  y + z\nend\nprint(none())' | paste -sd' ')"
assert_eq "source, rename and alter know for" $'def f(x) do\n  for y in x do\n    print(y)\n  end\nend\n1\n2\n7\n8' \
  "$(code $'def f(x) do: for y in x do: print(y)\nwrite_string(source(:f))\nrewrite(source(:f))\nrename(:f, :y, :item)\nf([1, 2])\nn = 7\nalter f(x) do for y in range(bake(n), x) do: print(y) end\nf(9)')"
assert_eq "mistakes with for and range say what edit has" \
"for goes through a list or a map, and this is 5 (for x in range(5) counts from 0 to 4)
for goes through a list or a map, and this is a text (string_split(x, \"\") is a list of its letters)
for: the list was freed while for went through it
range: a list of 999999999999 numbers is too long (for x in range(...) can count that far, because it makes no list)
line 1:7: expected 'in' after the name: for x in list do
line 1:5: after for comes a name for the item: for x in list do
line 1: range takes 1 to 3 arguments, but got 4: range(max) range(min, max) range(min, max, step)
range: a step of 0 never gets anywhere" \
  "$(for c in 'for x in 5 do: x' 'for x in "abc" do: x' 'q = [1, 2]; for x in q do: free(q)' 'range(0, 999999999999)' 'for x <- [1] do: x' 'for 5 in x do: 1' 'for i in range(1, 2, 3, 4) do: i' 'range(5, 1, 0)'; do code "$c"; done | sed 's/^edit: //;s/, called from.*//')"

# ---------- text, input, time, the system ----------
assert_eq "find, replace, split, upper, lower" '2 -1 0 "a+b+" "abc" ["a", "b", "", "c"] ["h", "é"] ["abc"] "HÉ!"|"abc1"' \
  "$(code $'print(string_find("hello", "llo")); print(string_find("hello", "z")); print(string_find("a", ""))\nprint_value(string_replace("a-b-", "-", "+")); print_value(string_replace("abc", "", "x"))\nprint_value(string_split("a,b,,c", ",")); print_value(string_split("h\xc3\xa9", "")); print_value(string_split("abc", ";"))\nwrite_string("\\"" <> string_upper("h\xc3\x89!") <> "\\"|"); print_value(string_lower("ABC1"))' | paste -sd' ')"
assert_eq "they see past a 0 byte in a binary" '2 <<65, 0, 66>> [<<97>>, <<98>>]' \
  "$(code $'print(string_find(<<1, 0, 2>>, <<2>>))\nprint_value(string_upper(<<"a", 0, "b">>))\nprint_value(string_split(<<"a", 0, "b">>, <<0>>))' | sed 's/>>  "."/>>/g' | paste -sd' ')"
assert_eq "read_line: lines, an empty one, one without an end, and no more" '"one" "" "three" 0' \
  "$(printf 'one\r\n\nthree' | "$BIN" -e 'i = 0
while i < 4 do
  print_value(read_line())
  i = i + 1
end' | paste -sd' ')"
assert_eq "time, sleep and random" "1 1 1 10 1" \
  "$(code $'print(time() > 1700000000 and time() - time_milliseconds() / 1000 < 2)\nt = time_milliseconds()\nsleep(60)\nt = time_milliseconds() - t\nprint(t >= 60); sleep(-1); print(random(1) == 0)\nseen = %{}\ni = 0\nwhile i < 1000 do\n  map_set(seen, random(10), 1)\n  i = i + 1\nend\nprint(map_length(seen))\nprint(try do: random(0) rescue: 1)' | paste -sd' ')"
assert_eq "environment, run_command, command_output, list_folder" 'before|hi|3|"out\n"|"yes"|0|["a", "b.txt"]|refused' \
  "$(mkdir -p "$TMP/folder"; touch "$TMP/folder/b.txt" "$TMP/folder/a"
     EDIT_TEST_SETTING=yes "$BIN" -e 'print_string("before"); run_command("echo hi"); print(run_command("exit 3")); print_value(command_output("echo out"))
print_value(environment("EDIT_TEST_SETTING")); print(environment("EDIT_TEST_NOTHING")); print_value(list_folder(argument(0)))
print_string(try do: list_folder("/nope") rescue: "refused")' "$TMP/folder" | paste -sd'|')"
assert_eq "__line__, __function__, __version__ and __machine__" "2 where 0 $("$BIN" --version | grep -oE '[0-9]+\.[0-9]+\.[0-9]+') 1" \
  "$(code $'def where() do: __function__\nprint(__line__)\nprint_string(where())\nprint(__function__)\nprint_string(__version__)\nprint(string_equal(__machine__, "x86-64") or string_equal(__machine__, "ARM64"))' | paste -sd' ')"
assert_eq "x86-64 or ARM64 is the right one" "$([ "${EDIT_MACHINE:-$(uname -m)}" = x86_64 ] && echo x86-64 || echo ARM64)" "$(code 'print_string(__machine__)')"

# a real server and client: one request makes an error, and the server lives on
cat > "$TMP/server.edit" <<'EOF'
def answer(request) do
  if string_equal(request, "crash") do: load_word(8)
  if string_equal(request, "raise") do: raise("not that")
  "you said " <> request
end
fd = tcp_listen("127.0.0.1", string_to_integer(argument(0)))
if fd < 0 do: exit(7)
print_string("ready")
n = 0
while n < 4 do
  client = tcp_accept(fd)
  request = tcp_recv(client, 100)
  tcp_send(client, try do: answer(request) rescue: "sorry")
  tcp_close(client)
  n = n + 1
end
tcp_close(fd)
EOF
cat > "$TMP/client.edit" <<'EOF'
for_each = [argument(1), argument(2), argument(3), <<"a", 0, "b">>]
while list_length(for_each) > 0 do
  fd = tcp_connect("127.0.0.1", string_to_integer(argument(0)))
  tcp_send(fd, list_remove(for_each, 0))
  print_string(tcp_recv(fd, 100))
  tcp_close(fd)
end
EOF
for attempt in 1 2 3 4 5; do   # another program may have the port
  port=$((20000 + RANDOM % 12000))
  timeout 60 "$BIN" "$TMP/server.edit" "$port" > "$TMP/server.txt" 2>&1 &
  server=$!
  for wait in $(seq 100); do grep -q ready "$TMP/server.txt" && break; kill -0 "$server" 2>/dev/null || break; sleep 0.05; done
  grep -q ready "$TMP/server.txt" && break
done
answers=$(timeout 20 "$BIN" "$TMP/client.edit" "$port" hello crash raise 2>&1 | tr -d '\0' | paste -sd'|')
wait "$server"; server_exit=$?
assert_eq "a server answers over TCP, and gets past two bad requests" "you said hello|sorry|sorry|you said ab 0" "$answers $server_exit"

assert_eq "a command doesn't get the program's files and connections" "same" \
  "$("$BIN" -e 'a = command_output("ls /proc/self/fd | wc -l"); fd = open("/dev/null", :read); s = tcp_listen("127.0.0.1", 0)
print_string(if string_equal(a, command_output("ls /proc/self/fd | wc -l")) do: "same" else: "more")')"

# the copying part of "make install", into an empty folder. (MAKEFLAGS: these tests may run inside "make install PREFIX=...")
if [ "$BIN" = ./edit_lang ] && [ -x sandbox/edit_sandbox ]; then
  put() { env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL "${MAKE:-make}" -s "$1" DESTDIR= SUDO= PREFIX="$TMP/a place" 2>&1; }
  mkdir -p "$TMP/a place/bin" "$TMP/a place/edit_lang"      # a folder named edit_lang above melbox isn't the program
  echo precious > "$TMP/precious"; ln -s "$TMP/precious" "$TMP/a place/bin/edit_lang"
  put install-files > "$TMP/install.txt"
  assert_eq "make install: the programs work from there, and an old link isn't written through" "42 precious 42 1" \
    "$("$TMP/a place/bin/edit_lang" -e 'print(6 * 7)') $(cat "$TMP/precious") $(echo 'print(6 * 7)' > "$TMP/six.edit"
       PATH=/usr/bin:/bin "$TMP/a place/bin/melbox" run "$TMP/six.edit" 2>/dev/null | grep -x 42) $(grep -c '^Installed edit_lang' "$TMP/install.txt")"
  put uninstall
  assert_eq "make uninstall takes only its own files" "0 precious" "$(ls "$TMP/a place/bin" | wc -l) $(cat "$TMP/precious")"
fi

# ---- continue, range with steps, texts in texts, long lines ----

assert_eq "continue, in a while, a for and a try" $'1 3 5 7\n0 8\n200 600' \
  "$(code $'x = []\nfor i in range(10) do\n  if i % 2 == 0 do: continue\n  if i > 7 do: break\n  list_add(x, i)\nend\nprint_string(list_join(x, " "))\nx = []\nfor i in range(0, 10, 4) do\n  if i == 4 do: continue\n  list_add(x, i)\nend\nprint_string(list_join(x, " "))\nx = []\nn = 0\nwhile n < 6 do\n  n = n + 1\n  if n % 2 do: continue\n  try do\n    if n == 4 do: continue\n    list_add(x, n * 100)\n  rescue\n    0\n  end\nend\nprint_string(list_join(x, " "))')"
assert_eq "an error after continue left a try still reaches the outer one" "outer 3" \
  "$(code $'n = 0\ntry do\n  while true do\n    n = n + 1\n    if n == 3 do: raise("outer #{n}")\n    try do: continue rescue: print(99)\n  end\nrescue e\n  print_string(string_slice(e, 0, 7))\nend' )"
assert_eq "range with 1, 2 and 3 numbers" "[0, 1, 2]|[2, 3]|[5, 3, 1]|[0, 3, 6]|[]|[]|9 6 3 |the last one" \
  "$(code $'print_value(range(3)); print_value(range(2, 4)); print_value(range(5, 0, -2)); print_value(range(0, 7, 3)); print_value(range(-2)); print_value(range(0, 5, -1))\nfor i in range(9, 0, -3) do: write_string("#{i} ")\nprint_string("")\nlargest = 9223372036854775807\nfor i in range(largest - 1, largest, 5) do: print_string("the last one")' | paste -sd'|')"
assert_eq "#{...} takes a text, also one with quotes, braces and another #{...}" 'hi Ada, 3, }{ and <ADA!>|nested deep 2 }|a0x' \
  "$(code $'name = "Ada"\nprint_string("hi #{name}, #{1 + 2}, #{"}{"} and #{"<#{string_upper("#{name}!")}>"}")\nprint_string("#{"nested #{"deep #{1 + 1} }"}"}")\nprint_string("a#{0}x")' | paste -sd'|')"
assert_eq "#{...} refuses a list, and shows the line of a mistake inside" \
  $'edit: #{...} puts a number or a text in, and this is a list (list_join(x, ", ") makes a text of it), called from top level, line 1\nedit: line 2: undefined variable \'zz\'' \
  "$(code 'print_string("#{[1]}")'; code $'x = 1\ny = "#{zz}"')"
assert_eq "a #{...} keeps the 0 bytes of a binary" '<<97, 0, 98, 33>>' "$(code 'print_value("#{<<"a", 0, "b">>}!")' | sed 's/>>.*/>>/')"
assert_eq "a line that ends in an operator goes on" "7|1|abc|3|-1" \
  "$(code $'print(1 +\n  2 *   # why\n\n  3)\nok = 1 == 1 and\n  2 > 1\nprint(ok)\nx = "a" <>\n  "b" <>\n  "c"\nprint_string(x)\ny =\n  3\nprint(y)\nz = 1\n-1 |> print()' | paste -sd'|')"
assert_eq "a ; ends the line all the same" "edit: line 1:5: expected expression, but the line ends here" "$(code '1 + ; 2')"
assert_eq "the prompt waits for the rest" $'=> 3\nerror: line 1:4: expected expression, but the line ends here' "$(prompt $'1 +\n2' $'1 +')"

# ---- taking a binary apart ----

assert_eq "<<...>> = x" "0xcafe 2 5 abc defg 0x1 0x234 -5 -1 251" \
  "$(code $'header = <<0xcafe::16, 2, 5::16-little, 3, "abcdefg">>\n<<magic::16, version, size::16-little, n, name::binary-size(n), rest::binary>> = header\nprint_hex(magic); print(version); print(size); print_string(name); print_string(rest)\n<<a::4, b::12, _::binary>> = <<0x1234::16, 9>>\nprint_hex(a); print_hex(b)\n<<t::16-signed, u::8-signed>> = <<-5::16, 255>>\nprint(t); print(u)\n<<t>> = <<-5>>\nprint(t)' | paste -sd' ')"
assert_eq "whole words, and the bytes of any address" "-2 0x1122334455667788 0x8877665544332211 0x2211" \
  "$(code $'<<a::64, b::64-little, c::64>> = <<-2::64, 0x1122334455667788::64-little, 0x8877665544332211::64>>\nprint(a); print_hex(b); print_hex(c)\nm = allocate(8)\nstore_16(m, 0x2211)\n<<d::16-little>> = bytes_at(m, 2)\nprint_hex(d)' | paste -sd' ')"
assert_eq "a real file: the ELF header of edit_lang" "2 1 1" \
  "$("$BIN" -e '<<"\x7fELF", class, order, version, _::binary>> = read_file(argument(0))
print(class); print(order); print(version)' "$(command -v bash)" 2>&1 | paste -sd' ')"
assert_eq "binary patterns in def, case and func" "get /index|elf 2|other|other|107 118|7|none|66" \
  "$(code $'def kind(<<"GET ", path::binary>>) do: "get " <> path\ndef kind(<<0x7f, "ELF", bits, _::binary>>) do: "elf #{bits}"\ndef kind(_) do: "other"\nprint_string(kind("GET /index")); print_string(kind(<<0x7f, "ELF", 2, 1, 1>>)); print_string(kind(5)); print_string(kind("zzz"))\ncase "k=v" do\n  <<k, "=", v>> -> print_string("#{k} #{v}")\n  _ -> print(0)\nend\ncase <<7, 8>> do\n  <<a, b>> when a > b -> print(0)\n  <<a, _>> -> print(a)\nend\ncase "abc" do\n  <<_, _>> -> print(0)\n  _ -> print_string("none")\nend\nf = func <<a, _::binary>> -> a + 1 end\nprint(f.("Ab"))' | paste -sd'|')"
assert_eq "what doesn't fit says why" "there's a 97 where 1 has to be|it's too short, only 1 byte|1 byte is left over|it wants 9 bytes, and there are 2 left|this is a list" \
  "$(for c in '<<1, y>> = "ab"' '<<1, y>> = <<1>>' '<<1>> = <<1, 2>>' '<<n, x::binary-size(n)>> = <<9, 1, 2>>' '<<x>> = [1]'; do code "$c"; done | grep -oE "there's a 97 where 1 has to be|it's too short, only 1 byte|1 byte is left over|it wants 9 bytes, and there are 2 left|this is a list" | paste -sd'|')"
assert_eq "mistakes in a pattern" $'1:6: a is there twice: every part needs a name of its own (or _)\n1:6: 300 doesn\'t fit in 8 bits, so it can never be there\n1:7: a binary holds whole bytes, and these sizes leave 3 bits over (add _::5 for the rest of the last byte)\n1:12: a ::binary takes all the bytes that are left, so it has to come last (x::binary-size(4) takes 4)\n1:13: size(...) counts the bytes of a ::binary, like x::binary-size(4); a number is x::32\n1:13: signed and size(...) are for taking a binary apart: <<x::16-signed, y::binary-size(4)>> = z' \
  "$(for c in '<<a, a>> = "ab"' '<<300>> = "a"' '<<a::3>> = "a"' '<<r::binary, x>> = "abc"' '<<x::size(4)>> = "abcd"' 'y = <<1::16-signed>>'; do code "$c"; done | sed 's/^edit: line //')"

# ---- func and lambda ----

assert_eq "func and lambda" "42 13 5 18 1 3628800" \
  "$(code $'f = func x -> x * 2 end\nprint(f.(21))\nn = 10\ng = lambda x, y -> x + y + n end\nn = 1000\nprint(g.(1, 2))\nprint(func -> 5 end.())\ndef adder(n) do: func x -> x + n end\nprint(adder(5).(6) + adder(6).(1))\nh = func (x, y) when x > y ->\n  z = x - y\n  z\nend\nprint(h.(3, 2))\nfact = func self, k -> if k < 2 do: 1 else: k * self.(self, k - 1) end\nprint(fact.(fact, 10))' | paste -sd' ')"
assert_eq "a func in a func, return, while and try in one" "27 0 16 6 once" \
  "$(code $'def nest(n) do\n  func x ->\n    k = x * n\n    func y -> y + k + n end\n  end\nend\nprint(nest(3).(4).(12))\ndown = func k -> while k > 0 do k = k - 1 end; k end\nprint(down.(5))\nsafe = func x ->\n  if x > 5 do: return x * 2\n  try do\n    raise("no")\n  rescue e\n    6\n  end\nend\nprint(safe.(8)); print(safe.(1))\none = func -> once do print_string("once") end end\none.(); one.()' | paste -sd' ')"
assert_eq "a freed func isn't called, and other funcs aren't touched" "7 2|this func was freed, so it can't be called anymore|7" \
  "$(code $'n = 5\na = func x -> x + n end; b = func x -> x + n + 0 end\nplain = func x -> x * 2 end\nprint_string("#{a.(2)} #{plain.(1)}")\nfree(a)\ntry do\n  a.(2)\nrescue e\n  print_string(string_slice(e, 0, string_find(e, ", called")))\nend\nprint(b.(2))' | paste -sd'|')"
[ -n "${ASAN_OPTIONS:-}" ] || [ "$MACHINE" != "$(uname -m)" ] ||   # AddressSanitizer keeps freed memory for a while, and qemu keeps translated code
assert_eq "200,000 funcs that are freed take no memory" "1" \
  "$(code $'def pages() do: string_to_integer(list_get(string_split(read_file("/proc/self/statm"), " "), 1))\ndef many() do\n  for i in range(200000) do\n    f = func x -> x + i end\n    if f.(1) != i + 1 do: raise("wrong")\n    free(f)\n  end\nend\nmany()\nbefore = pages()\nmany()\nprint(pages() - before < 50)')"
assert_eq "source, print_value and a snapshot show a func" $'func x -> x * 2 end\nfunc x -> x + n end  (n = 5)\ndef double(list) do\n  list_map(list, func x -> x * 2 end)\nend\n[2, 4]' \
  "$(code $'def double(list) do: list_map(list, func x -> x * 2 end)\nn = 5\nprint_value(func x -> x * 2 end); print_value(func x -> x + n end)\nwrite_string(source(:double))\nrewrite(source(:double))\nprint_value(double([1, 2]))')"
assert_eq "a func in a live rewrite" "[16]|def h(x) do|  list_map([x], func q -> (q * 7) + x end)|end" \
  "$(code $'def h(x) do: x\nn = 7\nalter h(x) do list_map([x], func q -> q * bake(n) + x end) end\nprint_value(h(2))\nwrite_string(source(:h))' | paste -sd'|')"
assert_eq "mistakes with a func" "1:9: a func has -> where Python has a colon, and an end: func x -> x * 2 end|1:12: expected 'end': func x -> x * 2 end|undefined variable 'zz'|(f is a variable: f.(...) calls the function in it)|this is a function, not a text (f.(...) calls it, print_value shows it)" \
  "$(for c in 'lambda x: x + 1' 'func x -> x' 'f = func x -> x + zz end' 'f = func x -> x end; f(3)' 'print_string(func x -> x end)'; do code "$c"; done | sed -E "s/^edit: (line 1:? ?)?//;s/.*(\(f is)/\1/;s/^print_string: //;s/, called from.*//" | sed -E 's/^([0-9]+:)/1:\1/' | paste -sd'|')"
assert_eq "the prompt and funcs" $'=> N  func x -> ... end  (n = 5)\n--- source [func/1 v1] ---\nfunc x ->\n  y = (x * n)\n  (y + 1)\nend\n=> 11' \
  "$(prompt 'n = 5' $'f = func x ->\n  y = x * n\n  y + 1\nend' ':source f' 'f.(2)' | tail -n +2 | sed -E 's/[0-9]{9,}/N/')"

assert_eq "list_map, list_filter, list_reduce, and list_sort in your own order" "[10, 6, 18, 2]|[10, 6, 18, 2]|[10, 6, 18, 2]|[5, 9]|18|[9, 5, 3, 1]|[\"a\", \"bb\", \"cc\", \"ddd\"]|[5, 3, 9, 1]" \
  "$(code $'x = [5, 3, 9, 1]\ndef twice(n) do: n * 2\nprint_value(list_map(x, func n -> n * 2 end)); print_value(list_map(x, :twice)); print_value(list_map(x, code_address(:twice)))\nprint_value(list_filter(x, func n -> n > 3 end))\nprint(list_reduce(x, 0, func sum, n -> sum + n end))\ny = list_map(x, func n -> n end)\nprint_value(list_sort(y, func a, b -> a > b end))\nprint_value(list_sort(["ddd", "bb", "cc", "a"], func a, b -> string_length(a) < string_length(b) end))\nprint_value(x)' | paste -sd'|')"
assert_eq "list functions say what they need" $'list_map: this isn\'t a function (func x -> x * 2 end makes one, and :name is one of yours)\nlist_map: the function has to take 1 value, and this one takes 2\nlist_map: there\'s no function :print_value of yours (edit\'s own print_value needs a func around it: func x -> print_value(x) end)\nlist_map: this isn\'t a list, but 5' \
  "$(for c in 'list_map([1], 5)' 'list_map([1], func a, b -> a end)' 'list_map([1], :print_value)' 'list_map(5, func x -> x end)'; do code "$c"; done | sed 's/^edit: //;s/, called from.*//')"
assert_eq "the hint for one of edit's own functions has as many values as the func gets" "(edit's own maximum needs a func around it: func a, b -> maximum(a, b) end)|(it's one of edit's own, but maximum(a, b) takes 2 arguments, but got 1)|(edit's own load_byte needs a func around it: func x -> load_byte(x) end)|(store_byte is one of edit's own, and doesn't take 1 value)" \
  "$(for c in 'list_reduce([1], 0, :maximum)' 'list_map([1], :maximum)' 'list_map([1], :load_byte)' 'list_map([1], :store_byte)'; do code "$c"; done | sed -E 's/.*of yours //;s/, called from.*//' | paste -sd'|')"
assert_eq "a function that changes the list, or raises, does no harm" "refused 1" \
  "$(code $'x = [1, 2, 3]\nfor f in [func n -> free(x) end, func n -> raise("no") end] do\n  try do\n    if list_length(x) do: list_map(x, f)\n  rescue\n    0\n  end\nend\nwrite_string("refused ")\ntry do: list_sort([3, 1, 2], func a, b -> raise("no") end) rescue: print(1)' | tail -1)"

# ---- C libraries ----

assert_eq "functions of the C library" "5|-7|-7|<|0 2 3 4|[1, 2]|forty-two is 42" \
  "$(code $'c = library_open("")\nprint(library_function(c, "strlen").("hello"))\natoi = library_function(c, "atoi"); print(signed_32(atoi.("-7"))); print(signed_32(0xfffffff9))\nprint_string("" <> library_function(c, "strchr").("a<", string_byte("<", 0)))\nm = allocate(32)\nfor i in range(4) do: store_word(m + i * 8, (7 * i + 3) % 5)\nzero = 0\nlibrary_function(c, "qsort").(m, 4, 8, func a, b -> load_word(a) - load_word(b) + zero end)\n<<p::64-little, q::64-little, r::64-little, s::64-little>> = bytes_at(m, 32)\nprint_string("#{p} #{q} #{r} #{s}")\nprint_value(list_map([-1, 2], library_function(c, "abs")))\nlibrary_function(c, "printf").("%s is %d\\n", "forty-two", 42)' | paste -sd'|')"
assert_eq "mistakes with C libraries" $'library_function: there\'s no "nope" in this library\nlibrary_function: this isn\'t an open library (library_open("libm.so.6") opens one)\nlibrary_function: this isn\'t an open library (library_open("libm.so.6") opens one)\n1' \
  "$(for c in 'library_function(library_open(""), "nope")' 'library_function(5, "a")' 'c = library_open(""); library_close(c); library_function(c, "strlen")' 'library_open("libnope.so")'; do code "$c"; done | sed "s/^edit: //;s/, called from.*//;s/^library_open: .*libnope.so.*/1/")"
assert_eq "an error in C code, and one that leaves C code, get to the rescue" "segmentation fault stop 1" \
  "$(code $'c = library_open("")\ntry do\n  library_function(c, "strlen").(5)\nrescue e\n  write_string(string_slice(e, 0, 18) <> " ")\nend\nm = allocate(16)\ntry do\n  library_function(c, "qsort").(m, 2, 8, func a, b -> raise("stop") end)\nrescue e\n  print_string(string_slice(e, 0, 4) <> " 1")\nend')"

# ---- decimals ----

assert_eq "decimals: + - * /, their order, and minus" "7.7|0.30000000000000004|0.5|-9.0|-1.5|-2.5|2.0" \
  "$(code $'x = 1.5\nprint_float(3.5 +. 4.2); print_float(0.1 +. 0.2); print_float(10.0 /. 4.0 -. 1.0 *. 2.0)\nprint_float((1.0 -. 4.0) *. 3.0); print_float(-.x); print_float(-2.5); print_float(3.5 -.x)' | paste -sd'|')"
assert_eq "decimals: comparing, also with nan and -0.0" "[1, 0, 0, 1, 1, 0]|[0, 0, 1, 1, 0, 1]|[1, 0, 0, 1, 1]|[0, 0, 0, 0, 0, 1]|infinity -infinity nan" \
  "$(code $'nan = 0.0 /. 0.0\ndef all(a, b) do: print_value([a <. b, a >. b, a ==. b, a !=. b, a <=. b, a >=. b])\nall(1.0, 2.0)\nprint_value([2.0 <. 1.0, 2.0 <=. 1.0, 2.0 >. 1.0, 2.0 >=. 1.0, 2.0 ==. 1.0, 2.0 !=. 1.0])\nprint_value([0.0 ==. -0.0, 0.0 !=. -0.0, 1.5 >. 1.5, 1.5 >=. 1.5, 1.5 <=. 1.5])\nprint_value([nan <. 1.0, nan <=. 1.0, 1.0 >. nan, nan >=. nan, nan ==. nan, nan !=. nan])\nprint_string(float_to_string(1.0 /. 0.0) <> " " <> float_to_string(-1.0 /. 0.0) <> " " <> float_to_string(nan))' | paste -sd'|')"
assert_eq "decimals are written so that they read back the same" "1000.25 1.5e-7 1.0e20 123456789.125 1.7976931348623157e308 2.2250738585072014e-308 5.0e-324 0.1 0.3333333333333333|0x3ff8000000000000" \
  "$(code $'for x in [1_000.25, 1.5e-7, 1.0E+20, 123456789.125, 1.7976931348623157e308, 2.2250738585072014e-308, 5.0e-324, 0.1, 1.0 /. 3.0] do: write_string(float_to_string(x) <> " ")\nprint_string("")\nprint_hex(1.5)' | sed 's/ $//' | paste -sd'|')"
assert_eq "decimals: rounding, a half goes away from 0" "3.0 -3.0 0.0 3.14 2.68 1.0 5.0|2.50 0.13 -0.13 0.00 3 1.00 100000000000000000000.0 -721370819895969.63 10 -1.00" \
  "$(code $'for x in [float_round(2.5), float_round(-2.5), float_round(-0.2), float_round(3.14159, 2), float_round(2.6751, 2), float_round(1.005, 2), float_round(5.0, 20)] do: write_string(float_to_string(x) <> " ")\nprint_string("")\nfor x in [float_to_string(2.5, 2), float_to_string(0.125, 2), float_to_string(-0.125, 2), float_to_string(-0.001, 2), float_to_string(2.5, 0), float_to_string(1.005, 2), float_to_string(1.0e20, 1), float_to_string(-721370819895969.625, 2), float_to_string(9.5, 0), float_to_string(-0.99609375, 2)] do: write_string(x <> " ")\nprint_string("")' | sed 's/ $//' | paste -sd'|')"
assert_eq "decimals to whole numbers, texts, and back" "-3|7.0|2.5 5.0 0.0 -0.5|3.0|9223372036854774784" \
  "$(code $'print(float_to_integer(-3.99)); print_float(integer_to_float(7))\nprint_string("#{float_to_string(string_to_float("2.5 kg"))} #{float_to_string(string_to_float("5"))} #{float_to_string(string_to_float("x"))} #{float_to_string(string_to_float(" -.5"))}")\nprint_float(float_sqrt(9.0)); print(float_to_integer(9223372036854774784.0))' | paste -sd'|')"
assert_eq "mix-ups of decimals and whole numbers say what to write" "line 1:5: + is for whole numbers, and one side is a decimal: use +.
line 1:3: +. is for decimals, and 2 is a whole number: write 2.0
line 1:10: /. is for decimals, and one side is a whole number: integer_to_float(...) makes a decimal of it
line 1:5: == is for whole numbers, and one side is a decimal: use ==.
line 1:5: % is for whole numbers, and one side is a decimal
line 1:1: - is for whole numbers, and this is a decimal: use -.
line 1:1: a decimal needs a digit before its point: -0.5
line 1:1: print is for whole numbers: use print_float for a decimal
line 1:5: print is for whole numbers: use print_float for a decimal
line 1:1: float_sqrt takes a decimal, and 2 is a whole number: write 2.0
line 1:1: print_float takes a decimal, and this is a whole number: integer_to_float(...) makes a decimal of it
line 1:9: a decimal in a text needs float_to_string: \"#{float_to_string(1.5)}\"
line 1:1: unexpected character '.' (a decimal needs a digit before its point: 0.5)
line 1:2: unexpected character '.' (a decimal needs a digit after its point: 5.0)
line 1:1: this number is too big for a decimal (the biggest is about 1.8e308)
float_to_integer: 1.0e30 doesn't fit in a 64-bit whole number
float_to_integer: nan doesn't fit in a 64-bit whole number
float_round: 0 to 20 digits behind the point, not 21" \
  "$(for c in '1.5 + 2' 'x +. 2' '1.5 *. x /. list_length(y)' '1.5 == x' '1.5 % 2.0' '-(x +. 1.0)' '-.5' 'print(1.5)' '1.5 |> print' 'float_sqrt(2)' 'print_float(1 + 2)' '"#{1.5}"' '.5' '5.' '1.0e999' 'float_to_integer(1.0e30)' 'float_to_integer(0.0 /. 0.0)' 'float_round(1.5, 21)'; do code "$c"; done | sed 's/^edit: //;s/, called from.*//')"
assert_eq "decimals in <<...>>" "<<63, 192, 0, 0, 0, 0, 0, 0, 0, 0, 2, 64, 64, 12, 0, 0, 0, 0, 0, 0, 205, 204, 204, 61>>|1.5 2.25 3.5 0.10000000149011612|8|<<31, 224, 0, 0, 0>>|1.5" \
  "$(code $'b = <<1.5::32-float, 2.25::64-float-little, 3.5::float, 0.1::32-little-float>>\nprint_value(b)\n<<w::32-float, x::64-little-float, y::float, z::little-float-32>> = b\nfor n in [w, x, y, z] do: write_string(float_to_string(n) <> " ")\nprint_string("")\nprint(string_length(<<1.5::float>>))\ns = <<0::1, 1.5::32-float, 0::7>>\n<<_::1, r::32-float, _::7>> = s\nprint_value(s)\nprint_float(r)' | sed 's/ $//' | paste -sd'|')"
assert_eq "mistakes with decimals in <<...>>" "a decimal needs ::64-float or ::32-float after it, like <<1.5::64-float>>
::float writes a decimal, and this is a whole number: write 2.0, or integer_to_float(x)
a float has 32 or 64 bits: x::32-float, x::64-float
a float can always be below 0, so leave out the signed
a decimal can't be a part that has to be there: give the part a name (<<x::32-float>>), and compare it with ==." \
  "$(for c in '<<1.5>>' '<<2::32-float>>' '<<2.0::16-float>>' '<<x::32-float-signed>> = "abcd"' '<<1.5::32-float>> = "abcd"'; do code "$c"; done | sed 's/^edit: line [0-9:]* //')"
assert_eq "decimals in case, when, bake, source, rewrite and snapshot" "yes 12.56636 0.0|121.0 121.0|((p *. 1.21) -. -.p)|(x /. (1.0 /. 0.0))|221.0" \
  "$(code $'def area(r) when r >. 0.0 do: 3.14159 *. r *. r\ndef area(_) do: 0.0\ndef price(p) do: p\ndef none(x) do: x /. 1.0\nwrite_string(case 1.5 do\n  2.5 -> "no"\n  1.5 -> "yes"\nend <> " ")\nprint_string(float_to_string(area(2.0)) <> " " <> float_to_string(area(-1.0)))\nrate = 1.21\nalter price(p) do p *. bake(rate) end\nwrite_string(float_to_string(price(100.0)) <> " ")\nrewrite(source(:price))\nprint_float(price(100.0))\nalter price(p) do p *. bake(rate) -. -.p end\nprint_string(string_slice(source(:price), 18, 20))\nalter none(x) do x /. bake(1.0 /. 0.0) end\nprint_string(string_slice(source(:none), 17, 19))\nsnapshot("'"$TMP"$'/float_snapshot.edit")\nload_file("'"$TMP"$'/float_snapshot.edit")\nprint_float(price(100.0))' | paste -sd'|')"
assert_eq "decimals at the prompt" "=> 4.5|=> 1.5|=> 4609434218613702656  (as a decimal: 1.5)|[4609434218613702656 (1.5), 2]|=> 5|2.5" \
  "$(prompt '3.5 +. 1.0' 'x = 1.5' 'x' '[1.5, 2]' '5' 'print_float(2.5)' | sed 's/^=> [0-9]*  \[/[/' | paste -sd'|')"
assert_eq "C functions with decimals: the line from C" "1024.0|24.0|1.5|3|10.5|-7|1.5 2 2.5 3 4|[2.0, 3.0]|5|-5 1" \
  "$(code $'c = library_open("")\nprint_float(library_function(c, "double pow(double x, double y)").(2.0, 10.0))\nprint_float(library_function(c, "double ldexp(double, int)").(1.5, 4))\nprint_float(library_function(c, "extern float sqrtf(float x);").(2.25))\nprint(library_function(c, "long lround(double)").(2.5))\nprint_float(library_function(c, "float fmaf(float, float, float)").(2.0, 3.0, 4.5))\nprint(library_function(c, "int atoi(const char *text)").("-7"))\nlibrary_function(c, "int printf(const char *format, double a, int b, double c, int d, long e)").("%g %d %g %d %ld\\n", 1.5, 2, 2.5, 3, 4)\nroots = list_map([4.0, 9.0], library_function(c, "double sqrt(double)"))\nprint_string("[" <> float_to_string(list_get(roots, 0)) <> ", " <> float_to_string(list_get(roots, 1)) <> "]")\nprint(library_function(c, "size_t strlen(const char *)").("hello"))\nabsolute = library_function(c, "double fabs(double)")\nprint_string("#{library_function(c, "int atoi(const char *)").("-5")} #{absolute == library_function(c, "double fabs(double x)")}")' | paste -sd'|')"
assert_eq "mistakes in the line from C" "edit can't pass the C type \"foo\" (it can: int, long, char, double, float, ..., and every pointer)
the line from C needs a type before every name, like \"double pow(double x, double y)\"
write what you give it, and not ...: \"int printf(const char *format, double x)\"
the line from C has no ) at its end, like \"double pow(double x, double y)\"
edit can't pass the C type \"long double\" (it can: int, long, char, double, float, ..., and every pointer)
the line from C needs the name of the function before its (, like \"double pow(double x, double y)\"
there's no \"nope\" in this library
f takes more than 6 values, and that's the most edit can give
segmentation fault" \
  "$(for c in 'double pow(foo x)' 'pow(double)' 'int printf(const char *, ...)' 'double f(double' 'long double f(double)' '(double)' 'double nope(double)' 'int f(int, int, int, int, int, int, double)'; do code "library_function(library_open(\"\"), \"$c\")"; done | sed 's/^edit: library_function: //;s/, called from.*//'
     code 'library_function(library_open(""), "double strtod(const char *text, void *end)").(5, 0)' | grep -oE 'segmentation fault|called from top level, line 2')"
assert_eq "example 10 (decimals)" "7.7|0x3ff8000000000000|average: 21.6|21.5 C is 70.7 F|19.0 C is 66.2 F|24.3 C is 75.7 F|sensor 7: 21.5 C, 1013.25 hPa|1024.0|0.5|3" "$(run 10_decimals.edit | paste -sd'|')"

# A program from the lines below the call, joined with | (or the separator you give)
program() { cat > "$TMP/program.edit"; run "$TMP/program.edit" | sed 's/^edit: [^ ]*program.edit: /edit: /' | paste -sd"${1:-|}"; }

# ---- edit's own functions as machine code ----
assert_eq "the numbers about edit's own functions agree with their bytes" "1 1 -1 1" "$(program <<'EOF'
size = code_length(:absolute)
code = bytes_at(code_address(:absolute), size)
same = string_length(code) == size and read_byte(:absolute, size - 1) == string_byte(code, size - 1)
total = 0
for i in instructions(code, if string_equal(__machine__, "ARM64") do: "arm64" else: "x86-64") do: total += map_get(i, "length")
print_string("#{same} #{total == size} #{peek(:absolute, size)} #{code_address(:absolute).(-5) == 5}")
EOF
)"

# ---- taking lists apart ----
assert_eq "[a, b] = x and [first | rest] = x" "3|5 [6, 7]|[]|two 9|1 2 [3]" "$(program <<'EOF'
[a, b] = [1, 2]
print(a + b)
[first | rest] = [5, 6, 7]
write_string("#{first} ")
print_value(rest)
[_ | none] = [1]
print_value(none)
["name", word, [_, n]] = ["name", "two", [8, 9]]
print_string("#{word} #{n}")
[x, y | z] = [1, 2, 3]
write_string("#{x} #{y} ")
print_value(z)
EOF
)"
assert_eq "lists in def, case and func, with when" "6|empty|one 5|equal|big 9|other|7" "$(program <<'EOF'
def sum([]) do: 0
def sum([x | others]) do: x + sum(others)
print(sum([1, 2, 3]))
def what([]) do: "empty"
def what([x]) do: "one #{x}"
def what([x, x]) do: "equal"
def what([x | _]) when x > 8 do: "big #{x}"
def what(_) do: "other"
print_string(what([]))
print_string(what([5]))
print_string(what([4, 4]))
print_string(what([9, 1]))
print_string(what(77))
print(case [3, 4] do
  [1, _] -> 0
  [a, b] -> a + b
end)
EOF
)"
assert_eq "a list that doesn't fit is an error that says why" "2 items|a list|there" \
  "$(for c in '[a, b, c] = [1, 2]' '[a, b] = 5' '[1, b] = [2, 3]'; do code "$c" | grep -oE "2 items|a list|there" | head -1; done | paste -sd'|')"
assert_eq "the everyday functions for lists" '["a", "b", "c"]|[6, 7] [8] []|[1, 2, 3]|[3, 2, 1]|0 1 0 1|[36, 40]|1 0' "$(program <<'EOF'
x = ["a", "c"]
list_insert(x, 1, "b")
print_value(x)
y = [5, 6, 7, 8]
write_string("[6, 7] ")
assert(list_equal(list_slice(y, 1, 2), [6, 7]))
assert(list_equal(list_slice(y, 3, 100), [8]))
write_string("[8] ")
print_value(list_slice(y, 4, 1))
print_value(list_concat([1, 2], [3]))
print_value(list_reverse([1, 2, 3]))
print_string("#{[1] == [1]} #{list_equal([1, ["a"]], [1, ["a"]])} #{list_equal([1], [1, 2])} #{list_equal([], [])}")
print_value(map_values(%{"Ada" => 36, "Mel" => 40}))
print_string("#{map_equal(%{1 => 2, 3 => 4}, %{3 => 4, 1 => 2})} #{map_equal(%{1 => 2}, %{1 => 3})}")
EOF
)"

# ---- for with two names, +=, """ and assert ----
assert_eq "for key, value: maps, lists, ranges, _" "Ada 36|Mel 40|0 x|1 y|5|3|2" "$(program <<'EOF'
for name, age in %{"Ada" => 36, "Mel" => 40} do: print_string("#{name} #{age}")
for i, x in ["x", "y"] do: print_string("#{i} #{x}")
for _, x in [5] do: print(x)
def count(map) do
  n = 0
  for key, _ in map do: n += key
  n
end
print(count(%{1 => 0, 2 => 0}))
for key in %{2 => 3} do: print(key)
EOF
)"
assert_eq "x += 5 and the others, for @names and decimals too" "15 12 24 6 2 8 2 3 1 7 5|1 3.5|11" "$(program <<'EOF'
x = 10
def show(x) do: write_string("#{x} ")
x += 5
show(x)
x -= 3
show(x)
x *= 2
show(x)
x /= 4
show(x)
x %= 4
show(x)
x <<= 2
show(x)
x >>= 2
show(x)
x |= 1
show(x)
x &= 5
show(x)
x ^= 6
show(x)
print(5)
write_string("1 ")
y = 1.5
y +.= 2.0
print_float(y)
@n = 10
def more() do: @n += 1
more()
print(@n)
EOF
)"
assert_eq "+= with a decimal, and without a value yet, say what to write" "line 1:12: += is for whole numbers, and one side is a decimal: use +.=" \
  "$(code 'y = 1.5; y += 1.5' | sed 's/^edit: //')"
assert_eq 'texts of several lines: """' $'Dear Ada,\n  you said "hi".\n42\n--\none line\nno end' "$(cat > "$TMP/long.edit" <<'EOF'
name = "Ada"
write_string("""
  Dear #{name},
    you said "hi".
  #{6 * 7}
  """)
print_string("--")
print_string("""one line""")
print_string("""
  no end""")
EOF
run "$TMP/long.edit")"
assert_eq "assert says what was on both sides" "fine|assert failed: 5 == 6|assert failed: mine|assert failed" "$(program <<'EOF'
def add(a, b) do: a + b
assert(add(2, 3) == 5)
print_string("fine")
try do
  assert(add(2, 3) == 6)
rescue problem
  print_string("assert failed: #{if string_contains(problem, "5") and string_contains(problem, "6") do: "5 == 6" else: problem}")
end
try do
  assert(false, "mine")
rescue problem
  print_string(string_slice(problem, 0, 19))
end
print_string(try do: assert(list_equal([1], [2])) rescue: "assert failed")
EOF
)"

# ---- modules ----
assert_eq "defmodule: names of its own, inside and outside" "60 7|75|20|60|12|2" "$(program <<'EOF'
defmodule Money do
  @tax = 20
  def tax(x) do: x * @tax / 100
  def total(x) do: x + tax(x)
end
defmodule Time do
  def total(x) do: x + 2
end
print_string("#{Money.total(50)} #{Time.total(5)}")
alter Money.tax(x) do x / 2 end
print(Money.total(50))
print(@Money.tax)
revert(:Money.tax)
print(Money.total(50))
defmodule Shop do
  defmodule Cart do
    def add(x) do: x + 10
  end
  def go(x) do: Cart.add(x)
end
print(Shop.go(2))
def total(x) do: x
print(total(2))
EOF
)"
assert_eq "defmodule: main runs, snapshot keeps the names" "hello from main|60" "$( (printf 'defmodule App do\n  def main() do: print_string("hello from main")\nend\n' > "$TMP/app.edit"; run "$TMP/app.edit"
  printf 'defmodule Money do\n  @tax = 20\n  def tax(x) do: x * @tax / 100\n  def total(x) do: x + tax(x)\nend\nsnapshot("%s")\n' "$TMP/money_snapshot.edit" > "$TMP/money.edit"; run "$TMP/money.edit" > /dev/null
  echo 'print(Money.total(50))' >> "$TMP/money_snapshot.edit"; run "$TMP/money_snapshot.edit") | paste -sd'|')"
assert_eq "defmodule: mistakes say what to write" "could be Door.free or edit's own|a capital letter|it's called Money.tax" \
  "$(for c in $'defmodule Door do\n  def free(x) do free(x) end\nend' $'defmodule money do\nend' $'defmodule Money do\n  def tax(x) do: x\nend\ntax(1)'; do code "$c" | grep -oE "could be Door.free or edit's own|a capital letter|it's called Money.tax" | head -1; done | paste -sd'|')"

# ---- everyday functions ----
assert_eq "texts: trim, pad, repeat, starts, ends" "[hi there] [] [Ada   ] [   42] [007] [Adaline] [é  ] [ababab] [] |1 0 1 0 1" "$(program <<'EOF'
for x in [string_trim("  hi there \n"), string_trim(" \t "), string_pad("Ada", 6), string_pad_left("42", 5), string_pad_left("7", 3, "0"), string_pad("Adaline", 3), string_pad("é", 3), string_repeat("ab", 3), string_repeat("ab", 0)] do: write_string("[#{x}] ")
print_string("")
print_string("#{string_starts("photo.jpg", "photo")} #{string_starts("a", "ab")} #{string_ends("photo.jpg", ".jpg")} #{string_ends("photo.JPG", ".jpg")} #{string_ends("x", "")}")
EOF
)"
assert_eq "numbers: absolute, minimum, maximum" "5 5 -8 3|2.5 1.5 2.5" "$(program <<'EOF'
print_string("#{absolute(-5)} #{absolute(5)} #{minimum(3, -8)} #{maximum(3, -8)}")
print_string("#{float_to_string(float_absolute(-2.5))} #{float_to_string(float_minimum(1.5, 2.5))} #{float_to_string(float_maximum(1.5, 2.5))}")
EOF
)"
assert_eq "files: write, append, exists, rename, delete, folders" "6 4|hello|you|0 1 0|0 0 0|File exists|No such file or directory" "$(cd "$TMP" && cat > files.edit <<'EOF'
print_string("#{write_file("a.txt", "hello\n")} #{append_file("a.txt", "you\n")}")
write_string(read_file("a.txt"))
print_string("#{rename_file("a.txt", "b.txt")} #{file_exists("b.txt")} #{file_exists("a.txt")}")
write_string("#{delete_file("b.txt")} #{make_folder("new")} ")
problem = error_text(make_folder("new"))
print(delete_file("new"))
print_string(problem)
print_string(error_text(delete_file("new")))
EOF
"$full_path" files.edit 2>&1 | paste -sd'|')"
assert_eq "format_time, in the time zone of the computer" "1976-05-03 19:33:20|19:33|1970-01-01 00:00:00" \
  "$(TZ=UTC0 code $'print_string(format_time(200000000))\nprint_string(format_time(200000000, "%H:%M"))\nprint_string(format_time(0))' | paste -sd'|')"

# ---- JSON ----
assert_eq "JSON to values and back" '{"name":"Ada","list":[1,-2,2.5,[]],"map":{}}|1 0 0 é A 1000.0|{"a\"b":"x\ny","t":true,"f":false,"n":null}' "$(program <<'EOF'
x = json_to_value("{\"name\": \"Ada\", \"list\": [1, -2, 2.5, []], \"map\": {}}")
print_string(value_to_json(x))
free_all(x)
[t, f, n, e, a, d] = json_to_value("[true, false, null, \"\\u00e9\", \"\\u0041\", 1e3]")
print_string("#{t} #{f} #{n} #{e} #{a} #{float_to_string(d)}")
print_string(value_to_json(%{"a\"b" => "x\ny", "t" => json_true(), "f" => json_false(), "n" => json_null()}))
EOF
)"
assert_eq "JSON: a mistake says what and where" "line 2 of the text: expected ',' or ']', but here is '2'|line 1 of the text: expected the end, but here is 'x'|line 1 of the text: expected a value, but the text ends here" \
  "$(for c in '"[1\n 2]"' '"[] x"' '""'; do code "json_to_value($c)"; done | sed 's/^edit: json_to_value: //;s/, called from.*//' | paste -sd'|')"

# ---- the programs that run: a sleep with an awkward name, and a code for the terminal in its arguments ----
cat > "$TMP/we) ird" <<'EOF'
#!/bin/sh
sleep 60 &
trap 'kill $!; exit' TERM
wait
EOF
chmod +x "$TMP/we) ird"
"$TMP/we) ird" $'look\e[2Jhere' "edit-test-$$" & odd=$!   # $$: no other command line has that in it
for i in $(seq 50); do grep -q "edit-test-$$" "/proc/$odd/cmdline" 2> /dev/null && break; sleep 0.1; done
assert_eq "process_list(text) and process_info(pid)" "1 we) ird|yes yes yes yes yes|1 yes" "$(program <<EOF
found = process_list("EDIT-Test-$$")
p = list_get(found, 0)
print_string("#{list_length(found)} " <> map_get(p, "name"))
yes = func x -> if x do: "yes" else: "no" end
write_string(yes.(map_get(p, "pid") == $odd) <> " ")
write_string(yes.(map_get(p, "parent") == $$) <> " ")
write_string(yes.(map_get(p, "memory") > 0 and map_get(p, "threads") == 1) <> " ")
write_string(yes.(absolute(time() - map_get(p, "started")) < 300) <> " ")
print_string(yes.(string_ends(map_get(p, "command"), "edit-test-$$")))
one = process_info($odd)
same = map_get(one, "pid") == $odd and string_length(map_get(one, "program")) > 0 and string_equal(map_get(one, "folder"), __pwd__)
print_string("#{map_length(one) - map_length(p) - 1} " <> yes.(same))
free_all(one)
free_all(found)
EOF
)"
assert_eq ":processes shows them, without the codes" "2|1|look?[2Jhere|1|1" \
  "$(prompt ":processes edit-test-$$" > "$TMP/processes.txt"; echo "$(wc -l < "$TMP/processes.txt" | tr -d ' ')|$(grep -c "^ *$odd .*we) ird " "$TMP/processes.txt")|$(grep -o 'look.*here' "$TMP/processes.txt")|$(prompt "processes $odd" | grep -c '^  name      we) ird$')|$(prompt ':processes' | grep -c '^       pid  user')")"
kill "$odd"; wait "$odd" 2> /dev/null
assert_eq "mistakes with processes" "edit: process_info: there's no process 0
edit: process_info: there's no process $odd
edit: process_info takes the number of a process; process_list(\"bash\") searches for a name
edit: process_list takes a text to search for, like \"firefox\"; process_info(pid) takes a number
error: there's no process $odd
error: no process has \"no-such-$$\" in its name or command" \
  "$(for c in 'process_info(0)' "process_info($odd)" 'process_info("bash")' 'process_list(5)'; do code "$c" | sed 's/, called from.*//'; done; prompt ":processes $odd" ":processes no-such-$$")"
assert_eq ":clear needs a terminal, and a clear() of your own is yours" $'error: only a terminal can be cleared\nerror: only a terminal can be cleared\nclear() is defined\n=> 7' \
  "$(prompt ':clear' 'clear()' 'def clear() do: 7' 'clear()')"

assert_eq "a JSON number that does not fit in 64 bits keeps its digits, as a text" '["18446744073709551615", 9223372036854775807, "-9223372036854775809", -9223372036854775808]' \
  "$(code 'print_value(json_to_value("[18446744073709551615, 9223372036854775807, -9223372036854775809, -9223372036854775808]"))')"
# ---- the hardware: compared with what the shell finds in the same files ----
count_in() { ls "$1" 2> /dev/null | wc -l | tr -d ' '; }
disks=$(for d in /sys/block/*/device; do d=${d%/device}; d=${d##*/}; [[ $d == sr* || $d == *boot* || $d == *rpmb* || $d == "*" || $(cat "/sys/block/$d/size" 2> /dev/null || echo 0) == 0 ]] || echo "$d"; done | sort -V | paste -sd' ')
assert_eq "hardware_info() says what the files say" \
  "$(grep -c ^processor /proc/cpuinfo) $(awk '/^MemTotal/ { print $2 * 1024 }' /proc/meminfo) $(count_in /sys/bus/pci/devices) $(ls -d /sys/bus/usb/devices/*/idVendor 2> /dev/null | wc -l | tr -d ' ') [$disks]" \
  "$(program <<'EOF'
h = hardware_info()
write_string("#{map_get(h, "threads")} #{map_get(h, "memory")} #{list_length(map_get(h, "pci"))} #{list_length(map_get(h, "usb"))} ")
names = list_map(map_get(h, "disks"), func d -> map_get(d, "name") end)
print_string("[" <> list_join(names, " ") <> "]")
assert(map_get(h, "cores") >= 1 and map_get(h, "cores") <= map_get(h, "threads"))
assert(map_get(h, "memory_free") > 0 and map_get(h, "memory_free") < map_get(h, "memory"))
for t in map_get(h, "temperatures") do: assert(map_get(t, "degrees") > -300 and map_get(t, "degrees") < 1000)
free_all(h)
EOF
)"
assert_eq "a place of the hardware is a path, at top level, in a function and in a text" "/sys/bus/pci/devices|/dev/mem|/dev/i2c-1/x" \
  "$(code $'def where() do: __physical_memory__\nprint_string(__pci__)\nprint_string(where())\nprint_string("#{__i2c__}1/x")' | paste -sd'|')"
assert_eq "these names can't get another value" "3" \
  "$(for c in '__pci__ = 1' 'def f(__cpu__) do: 1' 'def __disks__() do: 1'; do code "$c"; done | grep -c 'gets its value from edit')"
prompt ':locations' > "$TMP/locations.txt"
places=$(grep -o '{ "__[a-z0-9_]*__"' src/locations.c | tr -d '{ "' | sort)
assert_eq ":locations and :variables show each of them once" "$(paste -sd' ' <<< "$places")|$(paste -sd' ' <<< "$places")" \
  "$(grep -o '^│ __[a-z0-9_]*__' "$TMP/locations.txt" | tr -d '│ ' | sort | paste -sd' ')|$(prompt ':variables' | grep -E '^  __[a-z0-9_]+__ +"/' | awk '{ print $1 }' | sort | paste -sd' ')"
assert_eq ":locations knows what can be read" "yes yes" \
  "$(sed -n '/^You can read/,/^└/p' "$TMP/locations.txt" | grep -q __cpu_info__ && echo yes) $([ "$(id -u)" = 0 ] || [ ! -e /proc/iomem ] && echo yes || sed -n '/^These need/,/^└/p' "$TMP/locations.txt" | grep -q '__physical_map__.*(root)' && echo yes)"
assert_eq "the lines of a table are equally long" "1" \
  "$(prompt ':hardware' | sed -n '1,/^└/p' | (LC_ALL=C.UTF-8; while IFS= read -r line; do echo "${#line}"; done) | sort -u | wc -l | tr -d ' ')"
assert_eq ":help explains a place, and both commands" "1 1 1" \
  "$(prompt ':help __pci__' | grep -c '__pci__  "/sys/bus/pci/devices"') $(prompt ':help hardware' | grep -c '^  hardware_info locations') $(prompt ':help locations' | grep -c 'usermod')"

# ---- code of other machines ----
assert_eq "disassemble: 32-bit ARM, with the constants behind the code" "$(cat <<'EOF'
0x00008000: 04 00 9f e5  ldr r0, [pc, #4]               ; 0x20200000
0x00008004: 01 18 a0 e3  mov r1, #0x10000
0x00008008: 1e ff 2f e1  bx lr
0x0000800c: 00 00 20 20  .word 0x20200000
3
EOF
)" "$(code 'print(disassemble(<<4, 0, 0x9f, 0xe5, 1, 0x18, 0xa0, 0xe3, 0x1e, 0xff, 0x2f, 0xe1, 0, 0, 0x20, 0x20>>, "arm", 0x8000))')"
# one line for every processor. The expected ones come from llvm-objdump, binutils, ndisasm and da65, spelled edit's way
shown() { code "for i in instructions(<<$2>>, \"$1\", ${3:-0}) do: write_string(map_get(i, \"text\") <> \"; \")" | sed 's/; $//'; }
assert_eq "6502" "lda #0x05; sta 0xd020; bne 0x1000; lda (0x10),y; jmp (0x1234); .byte 0x02; rts" "$(shown 6502 '0xa9, 5, 0x8d, 0x20, 0xd0, 0xd0, 0xf9, 0xb1, 0x10, 0x6c, 0x34, 0x12, 2, 0x60' 0x1000)"
assert_eq "z80" "ld a,0x05; ld (0x4000),a; ld a,(ix-0x02); bit 3,(iy+0x01); ldir; djnz 0x0100; ret" "$(shown z80 '0x3e, 5, 0x32, 0, 0x40, 0xdd, 0x7e, 0xfe, 0xfd, 0xcb, 1, 0x5e, 0xed, 0xb0, 0x10, 0xf0, 0xc9' 0x100)"
assert_eq "gameboy" "ld a,0x91; ldh (0xff40),a; ld (hl+),a; swap a; jr nz,0x0150; reti" "$(shown gameboy '0x3e, 0x91, 0xe0, 0x40, 0x22, 0xcb, 0x37, 0x20, 0xf7, 0xd9' 0x150)"
assert_eq "avr" "ldi r24, 0x20; out 0x04, r24; sbi 0x05, 5; call 0x68; rjmp 0x2; ret" "$(shown avr '0x80, 0xe2, 0x84, 0xb9, 0x2d, 0x9a, 0x0e, 0x94, 0x34, 0, 0xfb, 0xcf, 8, 0x95')"
assert_eq "8086" "mov ah, 0x9; mov dx, 0x109; int 0x21; mov ax, [es:bx+si+0x10]; rep movsw; loop 0x100; ret" "$(shown 8086 '0xb4, 9, 0xba, 9, 1, 0xcd, 0x21, 0x26, 0x8b, 0x40, 0x10, 0xf3, 0xa5, 0xe2, 0xf1, 0xc3' 0x100)"
assert_eq "80386" "push ebp; mov ebp, esp; mov eax, [ebp+0x8]; lea edx, [eax+eax*4+0x10]; movzx eax, byte [edx]; jz 0x1000; fld qword [esp]; ret" "$(shown 80386 '0x55, 0x89, 0xe5, 0x8b, 0x45, 8, 0x8d, 0x54, 0x80, 0x10, 0x0f, 0xb6, 2, 0x74, 0xf1, 0xdd, 4, 0x24, 0xc3' 0x1000)"
assert_eq "arm: conditions, shifts, many registers, decimals, the system" "push {r4, lr}; addeq r0, r1, r2, lsl #2; ldrb r3, [r4], #1; vadd.f32 s0, s1, s2; mrc p15, #0, r0, c0, c0, #0; svc #0" \
  "$(shown arm '0x10, 0x40, 0x2d, 0xe9, 2, 1, 0x81, 0, 1, 0x30, 0xd4, 0xe4, 0x81, 0x0a, 0x30, 0xee, 0x10, 0x0f, 0x10, 0xee, 0, 0, 0, 0xef')"
assert_eq "thumb" "push {r4, lr}; movs r0, #5; ldr r1, [pc, #4]; bl 0x100; pop {r4, pc}; .word 0x20200000" "$(shown thumb '0x10, 0xb5, 5, 0x20, 1, 0x49, 0xff, 0xf7, 0xfb, 0xff, 0x10, 0xbd, 0, 0, 0x20, 0x20' 0x100)"
assert_eq "arm: what ARMv7 added (Raspberry Pi 2)" "movw r0, #4660; movt r0, #16160; ubfx r1, r0, #4, #8; bfi r2, r1, #0, #5; udiv r3, r1, r2; mls r4, r3, r2, r1; dmb sy; vfma.f64 d16, d17, d18; vmov.f32 s0, #1" \
  "$(shown arm '0x34, 2, 1, 0xe3, 0x20, 0x0f, 0x43, 0xe3, 0x50, 0x12, 0xe7, 0xe7, 0x11, 0x20, 0xc4, 0xe7, 0x11, 0xf2, 0x33, 0xe7, 0x93, 0x12, 0x64, 0xe0, 0x5f, 0xf0, 0x7f, 0xf5, 0xa2, 0x0b, 0xe1, 0xee, 0, 0x0a, 0xb7, 0xee')"
assert_eq "x86-64" "push r12; mov rbp, rsp; sub rsp, 0x10; mov r13, [rbp-0x8]; lea rax, [rel 0x401020]; mov rcx, 0x1122334455667788; movsd xmm0, qword [rax]; cvtsi2sd xmm1, rdx; movzx eax, r9b; call 0x401000; syscall; ret" \
  "$(shown x86-64 '0x41, 0x54, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x10, 0x4c, 0x8b, 0x6d, 0xf8, 0x48, 0x8d, 5, 0x0c, 0, 0, 0, 0x48, 0xb9, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xf2, 0x0f, 0x10, 0, 0xf2, 0x48, 0x0f, 0x2a, 0xca, 0x41, 0x0f, 0xb6, 0xc1, 0xe8, 0xd0, 0xff, 0xff, 0xff, 0x0f, 5, 0xc3' 0x401000)"
assert_eq "arm64" "stp x29, x30, [sp, #-32]!; adrp x8, 0x410000; ldr x0, [x8, #16]; add x1, x2, w3, sxtw #2; mov w0, #42; ubfx x1, x0, #4, #8; cbz x0, 0x400000; fadd d0, d1, d2; ldadd x1, x2, [x3]; bl 0x400000; ret" \
  "$(shown arm64 '0xfd, 0x7b, 0xbe, 0xa9, 0x88, 0, 0, 0x90, 0, 9, 0x40, 0xf9, 0x41, 0xc8, 0x23, 0x8b, 0x40, 5, 0x80, 0x52, 1, 0x2c, 0x44, 0xd3, 0x40, 0xff, 0xff, 0xb4, 0x20, 0x28, 0x62, 0x1e, 0x62, 0, 0x21, 0xf8, 0xf7, 0xff, 0xff, 0x97, 0xc0, 3, 0x5f, 0xd6' 0x400000)"
assert_eq "arm64: a constant of 16 bytes" "ldr q0, 0x8; ret; .double 0x0706050403020100; .double 0x0f0e0d0c0b0a0908" \
  "$(shown arm64 '0x40, 0, 0, 0x9c, 0xc0, 3, 0x5f, 0xd6, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15')"
assert_eq "arm: 32 registers fit in the text" "vldmia r0!, {d0, d15}" "$(shown arm '0x20, 0x0b, 0xb0, 0xec' | sed -E 's/(\{d0), .*, (d15\})/\1, \2/')"
assert_eq "thumb: it, and instructions of 4 bytes" "cmp r0, #0; ite eq; moveq r1, #1; movne r1, #2; push {r4, r5, r6, r7, r8, lr}; ldr r0, [r1, r2, lsl #2]; movw r3, #4660; cbz r0, 0x18; bl 0x100" \
  "$(shown thumb '0, 0x28, 0x0c, 0xbf, 1, 0x21, 2, 0x21, 0x2d, 0xe9, 0xf0, 0x41, 0x51, 0xf8, 0x22, 0, 0x41, 0xf2, 0x34, 0x23, 0, 0xb1, 0, 0xf0, 0x73, 0xf8')"
assert_eq "instructions: what runs next, and where" 'call 36864|branch 32771|next nil 53280|return nil' "$(program <<'EOF'
for i in instructions(<<0x20, 0, 0x90, 0xd0, 0xfe, 0x8d, 0x20, 0xd0, 0x60>>, "6502", 0x8000) do
  flow = map_get(i, "flow")
  target = if map_has(i, "target") do: "#{map_get(i, "target")}" else: "nil"
  print_string("#{flow} #{target}" <> if map_has(i, "data") do: " #{map_get(i, "data")}" else: "")
end
EOF
)"
assert_eq "find_texts and the positions of hex_dump" '%{2 => "hello", 11 => "word"} %{2 => "hello", 8 => "ab", 11 => "word"} %{}|0000c000: 4142 |-1 127 -32768 5' \
  "$(code $'x = <<0, 1, "hello", 0, "ab", 0, "word">>\nwrite_string("")\nprint_value(find_texts(x))\nprint_value(find_texts(x, 2))\nprint_value(find_texts(""))\nhex_dump("AB", 2, 0xc000)\nprint_string("#{signed_8(255)} #{signed_8(127)} #{signed_16(0x8000)} #{signed_16(65541)}")' | sed 's/^\(0000c000: 4142 \).*/\1/' | paste -sd'|' | sed 's/}|%/} %/g')"
assert_eq "mistakes with disassemble" "disassemble doesn't know the processor \"sparc\": it knows \"6502\", \"z80\", \"gameboy\", \"avr\", \"8086\", \"80386\", \"x86-64\", \"arm\", \"thumb\", \"arm64\"
disassemble takes a binary, like <<0x01, 0x10, 0xa0, 0xe3>> or read_file(path); bytes_at(address, length) makes one from memory
instructions takes the name of a processor as a text: \"6502\", \"z80\", \"gameboy\", \"avr\", \"8086\", \"80386\", \"x86-64\", \"arm\", \"thumb\", \"arm64\"
instructions: a z80 has addresses from 0 to 0xffff
find_texts: the shortest text has 1 letter or more, not 0" \
  "$(for c in 'disassemble(<<1>>, "sparc")' 'disassemble(5, "arm")' 'instructions(<<1>>, 5)' 'instructions(<<1>>, "z80", 65536)' 'find_texts("abc", 0)'; do code "$c"; done | sed 's/^edit: //;s/, called from.*//')"
assert_eq "no bytes from outside the code are read, whatever is in it" "10 fine" "$(program <<'EOF'
seed = 7
bytes = allocate(3000)
for i in range(2999) do
  seed = (seed * 1103515245 + 12345) & 0x7fffffff
  store_byte(bytes + i, (seed >> 16) & 255)
end
fine = 0
for processor in ["6502", "z80", "gameboy", "avr", "8086", "80386", "x86-64", "arm", "thumb", "arm64"] do
  all = instructions(bytes_at(bytes, 2999), processor)
  sum = 0
  for i in all do: sum += map_get(i, "length")
  if sum == 2999 do: fine += 1
  free_all(all)
end
print_string("#{fine} fine")
EOF
)"
assert_eq "example 11 (other machines)" "43 0x3f200000: GPIO (the pins and the LED) 0x802c is called 2 times" \
  "$(run 11_other_machines.edit > "$TMP/machines.txt"; wc -l < "$TMP/machines.txt" | tr -d '\n'; grep GPIO "$TMP/machines.txt" | tr -s ' ' | tr -d '\n'; grep '802c is called' "$TMP/machines.txt" | tr -s ' ')"

# ---- trace ----
assert_eq "trace shows each call and its result, until untrace" \
  'fact(2)|  fact(1)|    fact(0)|    => 1|  => 1|=> 2|2|1|0|2|say("Ada")|hello Ada|=> 9' "$(program <<'EOF'
def fact(0) do: 1
def fact(n) do: n * fact(n - 1)
def say(name) do: print_string("hello " <> name)
trace(:fact)
print(fact(2))
print(untrace(:fact))
print(untrace(:fact))
print(fact(2))
trace(:say)
say("Ada")
EOF
)"
assert_eq "trace: all 6 values and the result get through" "six(1, 2, 3, 4, 5, 6)|=> 123456|123456" \
  "$(code $'def six(a, b, c, d, e, f) do: a * 100000 + b * 10000 + c * 1000 + d * 100 + e * 10 + f\ntrace(:six)\nprint(six(1, 2, 3, 4, 5, 6))' | paste -sd'|')"
assert_eq "trace: an error jumps out of the calls, and the next one starts on the left again" \
  'down(1)|  down(0)|bottom|down(0)|bottom|f(1)|  f(0)|edit: line two, called from f/1, line 7' "$(program <<'EOF' | sed 's/f\/1, line [0-9]*/f\/1, line 7/'
def down(n) do
  if n == 0 do: raise("bottom")
  down(n - 1)
end
trace(:down)
for start in [1, 0] do
  try do
    down(start)
  rescue e
    print_string(e)
  end
end
def f(n) do: if n == 0 do: raise("line two") else: f(n - 1)
trace(:f)
f(1)
EOF
)"
assert_eq "trace: a function that rewrites itself stays traced" 'once(1)|=> 10   (once is version 2 now)|once(1)|=> 20|once(1)|=> 10   (once is version 2 now)|=> 1' "$(program <<'EOF' | sed 's/once_/once/g'
def once_(x) do
  alter once_(x) do: x * 20
  x * 10
end
trace(:once_)
once_(1)
once_(1)
revert(:once_)
def g() do: once_(1)
trace(:g)
untrace(:g)
g()
print_string("=> 1")
EOF
)"
assert_eq "trace: only a def has a name to trace" "2" \
  "$( (code $'f = func x -> x end\ntrace(f)'; code 'trace(:nothing)') | grep -cE 'trace takes a function with a name of its own|trace: unknown function :nothing')"
assert_eq ":trace and :untrace" $'each call of add is shown from now on (:untrace add stops that)\nadd(1, 2)\n=> 3\n=> 3\nadd isn\'t traced any more\n=> 7' \
  "$(prompt "$ADD" ':trace add' 'add(1, 2)' ':untrace add' 'add(3, 4)' | tail -n +2)"

# ---- where code can go ----
assert_eq "code_blocks: a loop, a call, constants behind the code, bytes that are no code" \
  '[0,2,"next",[2],[]] [2,4,"branch",[10,6],[]] [6,4,"jump",[2],[]] [10,1,"return",[],[]] |[32768,6,"return",[],[4660]] |[0,8,"return",[],[]] ' "$(program <<'EOF'
def show(blocks) do
  for b in blocks do
    write_value([map_get(b, "address"), map_get(b, "length"), map_get(b, "ends"), map_get(b, "next"), map_get(b, "calls")])
  end
  print_string("")
end
def write_value(x) do: write_string(value_to_json(x) <> " ")
show(code_blocks(<<0x31, 0xc0, 0x85, 0xff, 0x74, 4, 0xff, 0xc0, 0xeb, 0xf8, 0xc3>>, "x86-64"))
show(code_blocks(<<0xa9, 1, 0x20, 0x34, 0x12, 0x60>>, "6502", 0x8000))
show(code_blocks(<<0, 0, 0x9f, 0xe5, 0x1e, 0xff, 0x2f, 0xe1, 0, 0, 0x20, 0x20>>, "arm"))
EOF
)"

# ---- programs and libraries ----
# A file made by hand: 32 bits, the highest byte first, for a processor that edit can't disassemble
assert_eq "elf_info and elf_symbols: 32 bits, big-endian" \
  'object mips 32 big 0 "" [] [".text","",".symtab",".strtab"]|[["start",0,8,"function",0],["table",8,4,"object",0],["outside",0,0,"other",1]]|start mips 0 180 8 0x3e00008000000' "$(program <<'EOF'
names = <<0, "start", 0, "table", 0, "outside", 0, ".text", 0, ".symtab", 0, ".strtab", 0, 0, 0, 0>>
symbols = <<0::32, 0::32, 0::32, 0::32,  7::32, 8::32, 4::32, 0x11, 0, 1::16,  13::32, 0::32, 0::32, 0x10, 0, 0::16,  1::32, 0::32, 8::32, 0x12, 0, 1::16>>
def section(name, type, flags, offset, size, link) do: <<name::32, type::32, flags::32, 0::32, offset::32, size::32, link::32, 1::32, 4::32, 0::32>>
code = <<0x03, 0xe0, 0x00, 0x08, 0::32>>
head = <<0x7f, "ELF", 1, 2, 1, 0, 0::32, 0::32,  1::16, 8::16, 1::32, 0::32, 0::32, 312::32, 0::32, 52::16, 0::16, 0::16, 40::16, 5::16, 4::16>>
gap = <<0::32, 0::32>>
file = head <> symbols <> names
file = file <> <<0::32, 0::32, 0::32, 0::32>>
while string_length(file) < 180 do: file = file <> <<0>>
file = file <> code <> <<0::32>>
while string_length(file) < 312 do: file = file <> <<0>>
file = file <> section(0, 0, 0, 0, 0, 0) <> section(21, 1, 6, 180, 12, 0) <> section(0, 0, 0, 0, 0, 0)
file = file <> section(27, 2, 0, 52, 64, 4) <> section(35, 3, 0, 116, 43, 0)
i = elf_info(file)
sections = list_map(map_get(i, "sections"), func s -> map_get(s, "name") end)
print_string("#{map_get(i, "kind")} #{map_get(i, "processor")} #{map_get(i, "bits")} #{map_get(i, "byte_order")} #{map_get(i, "entry")} \"#{map_get(i, "interpreter")}\" #{value_to_json(map_get(i, "libraries"))} #{value_to_json(sections)}")
print_string(value_to_json(list_map(elf_symbols(file), func s -> [map_get(s, "name"), map_get(s, "address"), map_get(s, "size"), map_get(s, "kind"), map_get(s, "imported")] end)))
f = elf_function(file, "start")
print_string("#{map_get(f, "name")} #{map_get(f, "processor")} #{map_get(f, "address")} #{map_get(f, "offset")} #{map_get(f, "size")} #{hex_to_string(byte_swap(load_word(map_get(f, "code"))) >>> 8)}")
EOF
)"
assert_eq "elf: what can't be read is an error, not a crash" "5" "$({ code 'elf_info("/nosuch")'; code 'elf_symbols("README.md")'; code 'elf_info(5)'; code 'elf_function("/proc/self/exe", "nosuch")'; code 'elf_info("/")'; } |
  grep -cE 'No such file|isn.t an ELF file|takes the path of a file|no function is called nosuch|this is a folder')"
head -c 3000 "$(command -v "$BIN" || echo "$BIN")" > "$TMP/cut_off"
code "try do
  print(list_length(elf_symbols(\"$TMP/cut_off\")))
rescue e
  print_string(e)
end" > "$TMP/cut_off.txt"
assert_eq "elf: a file that was cut off" "1" "$(wc -l < "$TMP/cut_off.txt" | tr -d ' ')"
assert_eq ":elf without a file, and with a file that isn't one" "2" "$(prompt ':elf' ':elf README.md' | grep -cE 'which file|isn.t an ELF file')"

changed=7; [ "$MACHINE" = "$(uname -m)" ] || changed=error   # an emulator can't start the copy as a program of its own
assert_eq "live_function finds a function in this running program, at the bytes the file holds" "1 1 1" "$(program <<'EOF'
me = process_info()
here = live_function(map_get(me, "pid"), "/proc/self/exe", "rt_builtin_maximum")
there = elf_function("/proc/self/exe", "rt_builtin_maximum")
memory = open("/proc/self/mem", :read)
buffer = allocate(map_get(here, "size"))
seek(memory, map_get(here, "address"), :start)
read(memory, buffer, map_get(here, "size"))
offset_matches = map_get(here, "offset") == map_get(there, "offset")
bytes_match = string_equal(bytes_at(buffer, map_get(here, "size")), map_get(there, "code"))
print_string("#{map_get(here, "address") > 0} #{bytes_match} #{offset_matches}")
close(memory)
free(buffer)
free_all(me)
free_all(here)
free_all(there)
EOF
)"
assert_eq "live_function: clear errors (no process, wrong program, no such function, bytes not a path)" "4" \
  "$( { code 'live_function(999999, "/bin/ls", "main")'
        code 'me = process_info()
live_function(map_get(me, "pid"), "/bin/ls", "main")'
        code 'me = process_info()
live_function(map_get(me, "pid"), "/proc/self/exe", "no_such_function_here")'
        code 'me = process_info()
live_function(map_get(me, "pid"), read_file("/proc/self/exe"), "main")'; } | grep -c 'live_function')"

assert_eq "example 12 (programs and libraries): a changed copy of edit" "program 5 1 $changed" \
  "$(run 12_elf_tools.edit > "$TMP/elf.txt"; head -1 "$TMP/elf.txt" | grep -o program) $(grep -c ' bytes  ' "$TMP/elf.txt") $(grep -c '^  uses libc' "$TMP/elf.txt") $(tail -1 "$TMP/elf.txt" | grep -oE '[^ ]+$')"

# ---- https: a server and a visitor, both edit, with a certificate made here ----
if command -v openssl > /dev/null && ! code 'tls_connect("127.0.0.1", 1)' | grep -qi 'openssl'; then
  openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost -addext 'subjectAltName=DNS:localhost' -keyout "$TMP/key.pem" -out "$TMP/certificate.pem" 2> /dev/null
  cat > "$TMP/tls_server.edit" <<'EOF'
folder = argument(0)
port = 20000 + random(20000)
server = tcp_listen("127.0.0.1", port)
while server < 0 do
  port += 1
  server = tcp_listen("127.0.0.1", port)
end
write_file(folder <> "/port.new", "#{port}")
rename_file(folder <> "/port.new", folder <> "/port")
visits = 0
while visits < 3 do
  try do
    fd = tls_accept(server, folder <> "/certificate.pem", folder <> "/key.pem")
    asked = tcp_recv(fd, 4096)
    [first | _] = string_split(asked, "\r\n")
    body = "you asked: #{first}"
    tcp_send(fd, "HTTP/1.1 200 OK\r\nContent-Length: #{string_length(body)}\r\nX-Test: yes\r\nConnection: close\r\n\r\n" <> body)
    tcp_close(fd)
  rescue _
    0
  end
  visits += 1
end
EOF
  rm -f "$TMP/port"
  "$BIN" "$TMP/tls_server.edit" "$TMP" > "$TMP/tls_server.txt" 2>&1 &
  tls_server=$!
  for _ in $(seq 100); do [ -e "$TMP/port" ] && break; sleep 0.1; done
  port=$(cat "$TMP/port")
  assert_eq "https: get and post between two edits, and a certificate nobody vouches for is refused" "200 yes you asked: GET /a?b=1 HTTP/1.1|you asked: POST /new HTTP/1.1|refused" \
    "$(SSL_CERT_FILE="$TMP/certificate.pem" timeout 20 "$BIN" -e "page = http_get(\"https://localhost:$port/a?b=1\")
print_string(\"#{map_get(page, \"status\")} #{map_get(map_get(page, \"headers\"), \"x-test\")} #{map_get(page, \"body\")}\")
print_string(map_get(http_request(\"POST\", \"https://localhost:$port/new\", %{\"X-A\" => \"b\"}, \"hello\"), \"body\"))" 2>&1 | paste -sd'|')|$(SSL_CERT_FILE=/dev/null timeout 20 "$BIN" -e "http_get(\"https://localhost:$port/\")" 2>&1 | grep -q certificate && echo refused)"
  kill $tls_server 2> /dev/null
else
  echo "SKIP https between two edits (no openssl command or library here)"
fi

# the example of EXTENDING.txt, with its C half (EDIT_CC: a compiler for another machine)
CC=${EDIT_CC:-$(command -v gcc || command -v cc)}
if [ -n "$CC" ] && { [ -n "${EDIT_CC:-}" ] || [ "$MACHINE" = "$(uname -m)" ]; }; then
  mkdir -p "$TMP/extend"
  "$CC" -Wall -Wextra -Werror -shared -fPIC -O2 -o "$TMP/extend/09_c_library.so" 09_c_library.c 2>&1
  assert_eq "example 09 (functions in C)" "42 3 hahaha x = 15, y = -10 1000 -5 65" \
    "$(cp 09_c_library.edit "$TMP/extend"; "$BIN" "$TMP/extend/09_c_library.edit" 2>&1 | paste -sd' ')"
  # a program and a .o file, made by the compiler: who calls whom, and what the code uses
  mkdir -p "$TMP/elf"
  cat > "$TMP/elf/t.c" <<'EOF'
#include <stdio.h>
int count = 3;
__attribute__((noinline)) int twice(int x) { __asm__ volatile(""); return x * 2; }
__attribute__((noinline)) int sum(int n) { int s = 0; for (int i = 0; i < n; i++) s += twice(i); return s; }
int main(void) { printf("hello %d\n", sum(count)); return 0; }
EOF
  "$CC" -O1 -o "$TMP/elf/t" "$TMP/elf/t.c" 2> /dev/null
  "$CC" -O1 -c -o "$TMP/elf/t.o" "$TMP/elf/t.c" 2> /dev/null
  assert_eq "elf_symbols, elf_function and code_blocks on a program from a C compiler" "program object|function function function object|1 1 1" "$(program <<EOF
print_string("#{map_get(elf_info("$TMP/elf/t"), "kind")} #{map_get(elf_info("$TMP/elf/t.o"), "kind")}")
kinds = %{}
for s in elf_symbols("$TMP/elf/t") do: map_set(kinds, map_get(s, "name"), s)
print_string(list_join(list_map(["main", "sum", "twice", "count"], func n -> map_get(map_get(kinds, n), "kind") end), " "))
f = elf_function("$TMP/elf/t", "sum")
decisions = 0
calls = 0
back = 0
for b in code_blocks(map_get(f, "code"), map_get(f, "processor"), map_get(f, "address")) do
  decisions += string_equal(map_get(b, "ends"), "branch")
  for c in map_get(b, "calls") do: calls += c == map_get(map_get(kinds, "twice"), "address")
  for n in map_get(b, "next") do: back += n <= map_get(b, "address")
end
print_string("#{decisions > 0} #{calls} #{back > 0}")
EOF
)"
  assert_eq ":elf shows the names and texts that the code uses, also in a .o file" "sum yes printf yes" \
    "$(prompt ":elf $TMP/elf/t main" > "$TMP/elf/main.txt"; prompt ":elf $TMP/elf/t.o main" > "$TMP/elf/object.txt"
       echo "$(grep -o '; sum$' "$TMP/elf/main.txt" | tr -d '; ') $(grep -q '; "hello %d\\n"' "$TMP/elf/main.txt" && echo yes) $(grep -oE '; (__)?printf(_chk)?$' "$TMP/elf/main.txt" | sed 's/; //; s/__printf_chk/printf/') $(grep -q '; sum$' "$TMP/elf/object.txt" && echo yes)")"
else
  echo "SKIP example 09 and two tests of :elf (no C compiler for this machine)"
fi

# a program that's running: find step() in it and rewrite it from x + 1 to x + 100, live
if [ -n "$CC" ] && [ "$MACHINE" = "$(uname -m)" ] && [ "$(uname -m)" = "x86_64" ]; then
  mkdir -p "$TMP/live"
  cat > "$TMP/live/wait.c" <<'EOF'
#include <stdio.h>
__attribute__((noinline)) int step(int x) { __asm__ volatile(""); return x + 1; }
int main(void) { char line[8]; printf("before=%d\n", step(5)); fflush(stdout); if (!fgets(line, sizeof line, stdin)) return 0; printf("after=%d\n", step(5)); fflush(stdout); return 0; }
EOF
  "$CC" -O1 -fno-inline -o "$TMP/live/wait" "$TMP/live/wait.c"
  cat > "$TMP/live/patch.edit" <<'EOF'
pid = string_to_integer(argument(0))
f = live_function(pid, argument(1), "step")
memory = open("/proc/#{pid}/mem", :read_write)
seek(memory, map_get(f, "address"), :start)
code = <<0x8d, 0x47, 0x64, 0xc3>>      # lea eax, [rdi + 0x64]; ret
write(memory, code, string_length(code))
close(memory)
EOF
  rm -f "$TMP/live/fifo"; mkfifo "$TMP/live/fifo"
  "$TMP/live/wait" < "$TMP/live/fifo" > "$TMP/live/out.txt" 2>&1 &
  live_child=$!
  exec 8> "$TMP/live/fifo"
  for _ in $(seq 1 100); do grep -q before= "$TMP/live/out.txt" && break; sleep 0.05; done
  "$BIN" "$TMP/live/patch.edit" "$live_child" "$TMP/live/wait" > "$TMP/live/patch.out" 2>&1
  printf '\n' >&8
  exec 8>&-
  wait "$live_child" 2> /dev/null
  assert_eq "example 13 (rewriting a function in a running program)" "before=6 after=105" \
    "$(tr '\n' ' ' < "$TMP/live/out.txt" | sed 's/ *$//')"
else
  echo "SKIP example 13 (live patch needs a native x86-64 compiler)"
fi

# ---------- import: packages ----------
mkdir -p "$TMP/import/app/packages/shop/parts" "$TMP/import/home/edit_lang/packages/far" "$TMP/import/listed" "$TMP/import/away"
printf 'print_string("money runs")\ndefmodule Money do def add(a, b) do: a + b end\n' > "$TMP/import/app/money.edit"
printf 'load_file("parts/tax.edit")\nimport helper\nimport round_b\ndefmodule Shop do def total(x) do: x + tax(x) + help() end\n' > "$TMP/import/app/packages/shop/shop.edit"
printf 'def tax(x) do: x / 10\n' > "$TMP/import/app/packages/shop/parts/tax.edit"
printf 'def help() do: 1000\n' > "$TMP/import/app/packages/shop/helper.edit"
printf 'import round_a\ndef b() do: 1\n' > "$TMP/import/app/packages/round_b.edit"
printf 'import round_b\ndef a() do: b() + 1\n' > "$TMP/import/app/packages/round_a.edit"
printf 'def away() do: "far away"\n' > "$TMP/import/home/edit_lang/packages/far/far.edit"
printf 'def tool() do: 77\n' > "$TMP/import/listed/my-tools.edit"
printf 'raise("not this one")\n' > "$TMP/import/listed/money.edit"
cat > "$TMP/import/app/app.edit" <<'EOF'
import money
import shop
import far
import round_a
import "my-tools"
def later() do
  import money
  import "my-tools"
end
later()
print_string("#{Money.add(1, 2)} #{Shop.total(100)} #{away()} #{a()} #{tool()}")
write_string(source(:later))
EOF
importing() { XDG_DATA_HOME="$TMP/import/home" EDIT_PATH="/nosuch:$TMP/import/listed" "$@" 2>&1; }
WANT=$'money runs\n3 1110 far away 2 77\ndef later() do\n  import money\n  import "my-tools"\nend'
assert_eq "import finds a package in every place, and runs it once" "$WANT" "$(importing "$BIN" "$TMP/import/app/app.edit"; echo)"
importing "$BIN" --build "$TMP/import/app/app.edit" -o "$TMP/import/away/app" > "$TMP/import/built.txt"
assert_eq "--build puts packages in, wherever they were" "$WANT"$'\n\n0' "$(cd / && built "$TMP/import/away/app"; echo; grep -c "$TMP" "$TMP/import/away/app")"
assert_eq "import that finds nothing says where it looked" \
  "edit: import Money: there's no Money.edit and no Money/Money.edit in $TMP/import/listed, $TMP/import/listed/packages, EDIT_PATH (/nosuch:$TMP/import/listed) or $TMP/import/home/edit_lang/packages (it goes by the name of its file, not of its module: import money?), called from top level, line 1" \
  "$(full=$(realpath "$BIN"); cd "$TMP/import/listed" && importing "$full" -e 'import Money')"
assert_eq "import: what's written in the wrong way gets a hint" "11" "$(for line in 'import' 'import a, b' 'import a as b' 'import my-tools' 'import shop.money' 'import shop/money' 'import("money")' 'import "a#{1}"' \
  'import "../x"' 'import "money.edit"' 'import money 5'; do code "$line"; done | grep -cE 'after import comes|own line|no "as"|in quotes|is import "shop/money"|no parentheses|written out|letters, digits|without the .edit|newline after import')"
printf 'def f() do: 1\nraise("stop")\n' > "$TMP/import/away/broken.edit"
assert_eq "a package that stopped with an error can be imported again" $'5\n5\n2' "$(full=$(realpath "$BIN"); cd "$TMP/import/away" && importing "$full" -e $'print(try do: import broken rescue: 5)\nprint(try do: import broken rescue: 5)\nwrite_file("broken.edit", "def f() do: 2")\nimport broken\nprint(f())')"
assert_eq "melbox check shows what's imported" "2" "$(sandbox/melbox check "$TMP/import/app/app.edit" | grep -c 'import my-tools .*code of a package')"

# ---------- forensics ----------
head -c 1300 "$BIN" > "$TMP/some.bin"
wrong=
for method in md5 sha1 sha256 sha512; do   # with data that ends at every place in a block
  for length in 0 1 55 56 63 64 65 111 112 119 120 127 128 129 1300; do
    [ "$(head -c $length "$TMP/some.bin" > "$TMP/part.bin"; code "print_string(hash_file(\"$TMP/part.bin\", \"$method\"))")" = "$(${method}sum < "$TMP/part.bin" | cut -d' ' -f1)" ] || wrong="$wrong $method:$length"
  done
done
assert_eq "hash_file gives what md5sum, sha1sum, sha256sum and sha512sum give" "" "$wrong"
assert_eq "hash of a text and of a binary" $'900150983cd24fb0d6963f7d28e17f72\n352441c2\n1' \
  "$(code $'print_string(hash("abc", :md5))\nprint_string(hash("abc", "crc32"))\nprint(string_equal(hash(<<1, 0, 2>>, "sha256"), hash(<<1, 0>> <> <<2>>, "sha256")))')"
assert_eq "hex, base64 and xor, there and back" $'00ff10\n<<127, 69, 76>>\naGVsbG8hIQ==\nhello!!\n<<251, 255>>\nsecret' \
  "$(code $'print_string(bytes_to_hex(<<0, 255, 16>>))\nprint_value(hex_to_bytes("7f:45 4C"))\nprint_string(bytes_to_base64("hello!!"))\nprint_string(base64_to_bytes("aGVs\\nbG8hIQ"))\nprint_value(base64_to_bytes("-_8="))\nprint_string(xor_bytes(xor_bytes("secret", "key"), "key"))')"
assert_eq "find_pattern, compare_bytes, find_wide_texts and entropy" $'[0, 2, 4]\n[1, 2]\n[]\n[%{"offset" => 1, "length" => 1}, %{"offset" => 3, "length" => 2}]\n%{1 => "hiya"}\n2.0\n0.0' \
  "$(code $'print_value(find_pattern(<<1, 2, 1, 2, 1, 2, 1>>, "01 02 01"))\nprint_value(find_pattern(<<1, 0x42, 0x4f>>, "4?"))\nprint_value(find_pattern(<<1>>, "01 ??"))\nprint_value(compare_bytes("abc", "aBcde"))\nprint_value(find_wide_texts(<<1, "h", 0, "i", 0, "y", 0, "a", 0>>))\nprint_float(entropy("abcd"))\nprint_float(entropy(""))')"
assert_eq "file_info says what stat says" "$(ln -sf some.bin "$TMP/some.link"; stat -c '%s %A %U %G %i %h %Y %X %Z' "$TMP/some.bin") file link some.bin" \
  "$(code "i = file_info(\"$TMP/some.bin\")
for name in [\"size\", \"rights\", \"owner\", \"group\", \"inode\", \"links\", \"modified\", \"accessed\", \"changed\", \"kind\"] do: write_string(\"#{map_get(i, name)} \")
l = file_info(\"$TMP/some.link\")
print_string(\"#{map_get(l, \"kind\")} #{map_get(l, \"target\")}\")")"
assert_eq "reading evidence doesn't change when it was last read" "0" \
  "$(touch -a -d '2020-01-01' "$TMP/some.bin"; code "hash_file(\"$TMP/some.bin\", \"md5\")
file_type(\"$TMP/some.bin\")
find_files(\"$TMP/some.bin\")
print(map_get(file_info(\"$TMP/some.bin\"), \"accessed\") - $(date -d '2020-01-01' +%s))")"
cat > "$TMP/carve.edit" <<'EOF'
def zeros(count) do: bytes_at(allocate(count), count)
gif = <<"GIF89a", 1::16-little, 1::16-little, 0, 0, 0, 0x2c, 0::64, 0, 2, 2, 0x4c, 1, 0, 0x3b>>
png = <<0x89, "PNG", 13, 10, 26, 10, 13::32, "IHDR", 0::64, 0::40, 0::32, 0::32, "IEND", 0::32>>
bmp = <<"BM", 70::32-little, 0::32, 54::32-little, 40::32-little>> <> zeros(52)
pdf = "%PDF-1.4\n1 0 obj\n%%EOF\nmore\n%%EOF\n"
database = <<"SQLite format 3", 0, 512::16, 0::64, 0::16, 2::32>> <> zeros(992)
broken = <<0x89, "PNG", 13, 10, 26, 10, 0xffffffff::32, "IHDR">>
disk = zeros(77) <> gif <> "BM MZ PK" <> png <> bmp <> zeros(5) <> pdf <> database <> "GIF89a" <> broken
for f in find_files(disk) do: print_string("#{map_get(f, "type")} #{map_get(f, "offset")} #{map_get(f, "length")}")
print_string("#{77 + string_length(gif) + 8} #{string_length(png)} #{string_length(bmp)} #{string_length(pdf)} #{string_length(database)}")
for one in [gif, png, bmp, database, <<"RIFF", 0::32, "WAVE", 0>>, <<0, 0, 0, 20, "ftypmp42", 0>>, <<0xff, 0xfe, 0xfd, 0>>, <<>>] do: write_string("#{file_type(one)} ")
EOF
assert_eq "find_files finds files between other bytes, with their length; file_type names them" \
  $'gif 77 29\npng 114 45\nbmp 159 70\npdf 234 34\nsqlite 268 1024\npng 1298 0\n114 45 70 34 1024\ngif png bmp sqlite wav mp4 unknown empty ' "$(run "$TMP/carve.edit"; echo)"
if command -v sfdisk > /dev/null; then
  truncate -s 64M "$TMP/new.img" "$TMP/old.img"
  printf 'label: gpt\nsize=8M,type=U,name=boot\nsize=10M,type=S\nname="my home",type=L\n' | sfdisk -q "$TMP/new.img"
  printf 'label: dos\nsize=8M,type=c\nsize=8M,type=83\ntype=5\nsize=4M,type=82\nsize=5M,type=83\n' | sfdisk -q "$TMP/old.img"
  # a damaged table: the first partition of new.img starts at a block that no disk has (byte 32 of its entry, which is in block 2)
  cp "$TMP/new.img" "$TMP/bad.img"; printf '\xff\xff\xff\xff\xff\xff\xff\x7f' | dd of="$TMP/bad.img" bs=1 seek=1056 conv=notrunc 2> /dev/null
  assert_eq "disk_partitions: an impossible start is -1" "-1 0" "$(code "p = list_get(disk_partitions(\"$TMP/bad.img\"), 0)
print_string(\"#{map_get(p, \"start\")} #{map_get(p, \"length\")}\")")"
  parts="for p in disk_partitions(argument(0)) do: print_string(\"#{map_get(p, \"start\") / 512} #{map_get(p, \"length\") / 512}\")"
  echo "$parts" > "$TMP/parts.edit"
  assert_eq "disk_partitions says what sfdisk says, for both kinds of tables" \
    "$(for i in new old; do sfdisk -d "$TMP/$i.img" | sed -nE 's/.*start= *([0-9]+), size= *([0-9]+),.*/\1 \2/p'; done)" "$(for i in new old; do "$BIN" "$TMP/parts.edit" "$TMP/$i.img"; done)"
  assert_eq "disk_partitions: types and names" "efi boot, linux swap , linux my home, fat, linux, extended, linux swap, linux" \
    "$(code "for p in disk_partitions(\"$TMP/new.img\") do: write_string(\"#{map_get(p, \"type\")} #{map_get(p, \"name\")}, \")
print_string(list_join(list_map(disk_partitions(\"$TMP/old.img\"), func p -> map_get(p, \"type\") end), \", \"))")"
else
  echo "SKIP disk_partitions against sfdisk (it isn't here)"
fi
assert_eq "time_from and format_time_utc" $'2020-01-01 00:00:00\n1577836800\n978307200\n2020-01-01 12:00:00\n-1\n23:59' \
  "$(code $'print_string(format_time_utc(time_from(132223104000000000, "windows")))\nprint(time_from(13222310400000000, :chrome))\nprint(time_from(0, :apple))\nprint_string(format_time_utc(time_from(0x5021 << 16 | 0x6000, "dos")))\nprint(time_from(-1, "milliseconds"))\nprint_string(format_time_utc(86399, "%H:%M"))')"
assert_eq "the memory of a running program: its regions, and what's in them" $'elf\nfind me here\n1' \
  "$(code $'me = map_get(process_info(), "pid")\nstart = func r -> map_get(r, "offset") == 0 and file_exists(map_get(r, "path")) end\nfirst = list_get(list_filter(memory_regions(), start), 0)\nprint_string(file_type(read_memory(me, map_get(first, "address"), 64)))\ntext = "find me here"\nprint_string(read_memory(me, text, 12))\nprint(list_length(memory_regions(me)) > 5)')"
if [ -r /proc/net/tcp ] && [ -z "${EDIT_RUNNER:-}" ]; then
  assert_eq "network_connections shows an open port, and whose it is" "tcp 127.0.0.1 listening 1" \
    "$(code $'server = tcp_listen("127.0.0.1", 48217)\nfor c in network_connections() do\n  if map_get(c, "port") == 48217 do: print_string("#{map_get(c, "protocol")} #{map_get(c, "address")} #{map_get(c, "state")} #{map_get(c, "pid") == map_get(process_info(), "pid")}")\nend')"
fi
assert_eq "forensics: wrong values are errors with a hint, not crashes" "20" "$(for line in 'hash(5, "md5")' 'hash("a", "md4")' 'hash("a", 5)' 'hash_file("/nosuch", "md5")' 'hash_file("/", "md5")' 'file_type("/nosuch")' 'file_type(7)' \
  'find_pattern(<<1>>, "zz")' 'find_pattern(<<1>>, "?? ??")' 'hex_to_bytes("7")' 'hex_to_bytes("7g")' 'base64_to_bytes("a")' 'base64_to_bytes("a=bc")' 'xor_bytes("a", "")' 'xor_bytes("a", 300)' 'file_info("/nosuch")' \
  'memory_regions(99999999)' 'read_memory(99999999, 0, 5)' 'time_from(5, "x")' 'compare_bytes("a", 5)'; do code "$line"; done | grep -c '^edit: [a-z_0-9]*.* called from top level, line 1$')"
assert_eq "example 14 (forensics, with a package)" $'3 files\nelf\n0\nfound a gif of 29 bytes at 512\nthe same as cat.gif: 1\nhidden in the program: http://bad.example/' \
  "$(run 14_evidence.edit | sed -nE 's/^(3 files) in .*/\1/p; s/.*dog.jpg is really: //p; s/^changed while we looked: //p; /^found|^the same|^hidden/p')"

# ---------- numbers that are too big, too deep or too many (the mistakes found while the types were explained, 2026-12-27) ----------
assert_eq "a file number that no file can have isn't cut to one that is open" "$(code 'print(write(-1, "x", 1))')" "$(code 'print(write(4294967297, "x", 1))')"
assert_eq "an error number that doesn't exist isn't cut to one that does" "Unknown error 4294967298" "$(code 'print_string(error_text(4294967298))')"
assert_eq "string_pad with the smallest number as its width" "ab|ab|" "$(timeout 20 "$BIN" -e 'print_string(string_pad("ab", -9223372036854775807 - 1) <> "|" <> string_pad_left("ab", -9223372036854775807 - 1) <> "|")' 2>&1)"
assert_eq "time_from: a time that doesn't fit is an error, not a wrong time" $'edit: time_from: 9223372036854775807 can\'t be a time of "apple", called from top level, line 1' "$(code 'time_from(9223372036854775807, "apple")')"
assert_eq "hex and base64 with a 0 byte in the middle: an error, and not only the first half" "2" \
  "$({ code 'hex_to_bytes(<<"41", 0, "42">>)'; code 'base64_to_bytes(<<"QUJD", 0, "QUJD">>)'; } | grep -c 'at position [24] there')"
assert_eq "a pattern with a number of 63 bits, and the smallest number of all" $'1\n1\n-9223372036854775808\n1' \
  "$(code $'<<5::63, y::1>> = <<11::64>>\nprint(y)\n<<4611686018427387904::63, z::1>> = <<0x8000000000000001::64>>\nprint(z)\nprint(-9223372036854775808)\ndef low(-9223372036854775808) do: 1\nprint(low(1 << 63))')"
{ printf 'f = %s7%s\nprint(f)\n' "$(repeat 'func -> ' 1900)" "$(repeat ' end' 1900)" | sed 's/print(f)/print(f > 0)/'; } > "$TMP/funcs.edit"
assert_eq "a func in a func, 1,900 deep" "1" "$(run "$TMP/funcs.edit")"
{ printf 'defmodule Deep do\n  def one() do: 1\nend\n'; printf 'x = 5\n%.0s' $(seq 60000); echo 'print(x)'; } > "$TMP/lines.edit"
# with a small stack, so that 60,000 lines show what a million would. On ARM64 one function can't be that long, and an emulator needs more stack
[ "$MACHINE" = aarch64 ] || case $BIN in *edit_checked) ;; *) assert_eq "a program with a module and 60,000 lines" "5" "$(ulimit -s 256; run "$TMP/lines.edit")";; esac
{ printf '<<'; printf '65, %.0s' $(seq 60000); printf '_::binary-size(1), last::binary>> = string_repeat("A", 60000) <> "bcd"\nprint_string(last)\n'; } > "$TMP/parts.edit"
assert_eq "a pattern with 60,002 parts" "cd" "$(run "$TMP/parts.edit")"
# the upper half of the 64 bits is where a kernel is: call +0, a jump back, and (x86-64) a constant of its own
assert_eq "disassemble at an address of a kernel" "$(printf '%s\n' '0xffffffff81000000: call 0xffffffff81000010' '0xffffffff81000005: jmp 0xffffffff81000000' '0xffffffff81000000: bl 0xffffffff81000010' '0xffffffff81000004: b 0xffffffff81000000')" \
  "$(code $'disassemble(<<0xe8, 11::32-little, 0xeb, 0xf9>>, "x86-64", 0xffffffff81000000)\ndisassemble(<<0x94000004::32-little, 0x17ffffff::32-little>>, "arm64", 0xffffffff81000000)' | sed -E 's/: ([0-9a-f]{2} )+ */: /; s/ +$//')"
assert_eq "code_blocks at an address of a kernel" "1 -2130706432" \
  "$(code $'b = list_get(code_blocks(<<0x90, 0xeb, 0xfd>>, "x86-64", 0xffffffff81000000), 0)\nprint_string("#{list_length(map_get(b, "next"))} #{list_get(map_get(b, "next"), 0)}")')"

# ---- text patterns, letters, texts for the web ----

assert_eq "string_match: groups, unused ones, and no match" '["1815", "18", "15"]|0|["b", 0, "b"]|["crème"]|[<<0, 255>>]' \
  "$(code $'print_value(string_match("born 1815", ~r/(\\d\\d)(\\d\\d)/))\nprint_value(string_match("no", ~r/\\d/))\nprint_value(string_match("b", ~r/(a)|(b)/))\nprint_value(string_match("café crème", ~r/[^ ]+$/))\nprint_value(string_match(<<1, 0, 0xff, 7>>, ~r/\\x00[\\x80-\\xff]/))' | paste -sd'|')"
assert_eq "string_matches, string_split_match, string_replace_match" '[["a=1", "a", "1"], ["bc=22", "bc", "22"]]|[""]|["one", "two", "three"]|27.12.2026 costs $5|6 cats, 28 dogs' \
  "$(code $'print_value(string_matches("a=1, bc=22", ~r/(\\w+)=(\\d+)/))\nprint_value(list_get(string_matches("aaa", ~r/a*?/), 3))\nprint_value(string_split_match("one  two,three", ~r/[\\s,]+/))\nprint_string(string_replace_match("2026-12-27", ~r/(\\d+)-(\\d+)-(\\d+)/, "$3.$2.$1 costs $$5"))\nprint_string(string_replace_match("3 cats, 14 dogs", ~r/\\d+/, func m -> "#{string_to_integer(list_get(m, 0)) * 2}" end))' | paste -sd'|')"
assert_eq "~r: a backslash is a backslash, also in #{...}, and the three signs around it" 'a\d#{x}/b|x"y|1 }' \
  "$(code $'print_string(~r/a\\d#{x}\\/b/)\nprint_string(~r|x"y|)\nprint_string("#{list_length(string_matches("a}b", ~r/}/))} }")' | paste -sd'|')"
assert_eq "~r without an end, and ~ alone" "2" "$(for c in $'x = ~r/abc\n' 'x = ~5'; do code "$c"; done | grep -c '^edit: line 1:5: ')"
assert_eq "mistakes in a pattern are errors with their position" "10" \
  "$(for p in '(' ')' '[a' 'a**' '*' 'a{3,2}' '\q' '(.)\1' 'a{1000}{1000}' 'x{'; do code "string_match(\"a\", ~r|$p|)"; done | grep -c "can't be used: .*, at position")"
assert_eq "no pattern can hang edit" "0" "$(code $'print_value(string_match(string_repeat("a", 5000), ~r/^(a+)+$b/))')"
assert_eq "letters, web addresses, HTML" 'café 5 4|233 -1 €|a%20b%26%C3%BC%2F|a b cü%zz|&lt;a href=&#39;x&#39;&gt;&amp;&quot;' \
  "$(code $'print_string("café #{string_length("café")} #{string_letters("café")}")\nprint_string("#{letter_to_integer("é")} #{letter_to_integer("")} #{integer_to_letter(8364)}")\nprint_string(url_encode("a b&ü/"))\nprint_string(url_decode("a%20b+c%C3%BC%zz"))\nprint_string(html_escape("<a href=\'x\'>&\\""))' | paste -sd'|')"
assert_eq "kind_of" "number text binary list map text memory number function" \
  "$(code $'for x in [1, "a", <<1, 0>>, [1], %{}, :a, allocate(8), 2.5, func -> 1 end] do: print_string(kind_of(x))' | paste -sd' ')"

# ---- math, time, chance ----

assert_eq "powers, logarithms, angles" "1.4142135623730951 3.0 8.0 1.0 1.0 2.356194490192345 -3.0 0.0 1.5 1024 -27 64" \
  "$(code $'print_float(float_power(2.0, 0.5))\nprint_float(float_logarithm(1000.0, 10.0))\nprint_float(float_logarithm(256.0, 2.0))\nprint_float(float_sine(float_pi() /. 2.0))\nprint_float(float_exponential(0.0))\nprint_float(float_angle(1.0, -1.0))\nprint_float(float_floor(-2.5))\nprint_float(float_ceiling(-0.5))\nprint_float(float_remainder(7.5, 2.0))\nprint(integer_power(2, 10))\nprint(integer_power(-3, 3))\nprint(count_bits(-1))' | paste -sd' ')"
assert_eq "x |> float_round(2) isn't a mix-up, and 2 |> float_round(2) still is one" "2.56|8.0|write 2.0" \
  "$( (code $'print_float(2.555 |> float_round(2))\nprint_float(2.0 |> float_power(float_round(3.4)))'; code '2 |> float_round(2)' | grep -o 'write 2.0') | paste -sd'|')"
assert_eq "dates, there and back" '%{"year" => 2026, "month" => 12, "day" => 27, "hour" => 0, "minute" => 0, "second" => 5, "weekday" => 7, "day_of_year" => 361}|1798329600|1798329611|1|1' \
  "$( (code $'print_value(time_parts_utc(1798329605))\nprint(string_to_time_utc("2026-12-27", "%Y-%m-%d"))\nprint(string_to_time(format_time(1798329611), "%Y-%m-%d %H:%M:%S"))'; code 'string_to_time("2026-02-30", "%Y-%m-%d")' | grep -c "no such date"; code 'string_to_time("2026-02-03x", "%Y-%m-%d")' | grep -c "doesn't look like") | paste -sd'|')"
assert_eq "random_bytes and time_nanoseconds" "32 1 1" \
  "$(code $'print(string_length(bytes_to_hex(random_bytes(16))))\nprint(compare_bytes(random_bytes(16), random_bytes(16)) != 0)\na = time_nanoseconds()\nsleep(2)\nprint(time_nanoseconds() - a >= 2000000)' | paste -sd' ')"

# ---- other programs, open files, UDP, the keyboard ----

assert_eq "commands as a list: no shell, exit codes, a program that isn't there" 'a; b $HOME|3|1|command_output: no_such_program: No such file or directory' \
  "$( (code $'write_string(command_output(["echo", "a; b", "$HOME"]))\nprint(run_command(["sh", "-c", "exit 3"]))\nprint(run_command(["no_such_program"]) < 0)'; code 'command_output(["no_such_program"])' | sed 's/^edit: //;s/, called.*//') | paste -sd'|')"
assert_eq "start_program: write, read lines, wait" '11|"apple"|"pear"|0|0' \
  "$(code $'p = start_program(["sort"])\nprint(write_text(map_get(p, "input"), "pear\\napple\\n"))\nclose(map_get(p, "input"))\nfor i in range(3) do: print_value(read_line(map_get(p, "output")))\nprint(wait_program(map_get(p, "pid")))' | paste -sd'|')"
assert_eq "send_signal, and writing to a program that's gone" "0 143 Broken pipe" \
  "$(code $'p = start_program(["sleep", "20"])\nprint(send_signal(map_get(p, "pid"), "end"))\nprint(wait_program(map_get(p, "pid")))\nprint_string(error_text(write_text(map_get(p, "input"), "x")))' | paste -sd' ')"
assert_eq "send_signal never means a whole group of programs" "3" "$(for c in '0, "end"' '-1, 9' '5, "nope"'; do code "send_signal($c)"; done | grep -c '^edit: send_signal: ')"
assert_eq "settings, folders, copies" "hi there 0 0 /usr 5 File exists hello" \
  "$(EDIT_COPY="$TMP/copy" code $'c = environment("EDIT_COPY")\nset_environment("EDIT_X", "hi there")\nwrite_string(command_output("echo $EDIT_X"))\nset_environment("EDIT_X", nil)\nprint(environment("EDIT_X"))\nprint(change_folder("/usr"))\nwrite_string(command_output("pwd"))\nwrite_file(c, "hello")\nprint(copy_file(c, c <> "2"))\nprint_string(error_text(copy_file(c, c)))\nprint_string(read_file(c <> "2"))' | paste -sd' ')"
assert_eq "UDP, and names of computers" '3|<<1, 0, 2>>|1|127.0.0.1|0' \
  "$(code $'port = 20000 + random(20000)\na = udp_open("127.0.0.1", 0)\nb = udp_open("127.0.0.1", port)\nprint(udp_send(a, "127.0.0.1", port, <<1, 0, 2>>))\nm = udp_receive(b)\nprint_value(map_get(m, "data"))\nprint(udp_send(b, map_get(m, "address"), map_get(m, "port"), "x"))\nprint_string(host_address("localhost"))\nprint_value(host_address(""))' | paste -sd'|')"
if command -v python3 > /dev/null; then assert_eq "single keys, secrets, the size of the window (tests/keys.py)" "0 failed" "$(python3 tests/keys.py "$BIN" 2>&1)"; fi
assert_eq "melbox check knows the new ways out of the program" "5" \
  "$(echo 'start_program("ls"); udp_open("", 0); send_signal(5, 0); copy_file("a", "b"); run_command(["ls", "-l"])' > "$TMP/out.edit"; sandbox/melbox check "$TMP/out.edit" | grep -cE 'start_program|udp_open|send_signal|copy_file|run_command')"

# the package for SQLite, where there is one
if [[ "$(code $'print(try do: library_open("libsqlite3.so.0") != 0 rescue: 0)')" == 1 ]]; then
  cat > "$TMP/shop.edit" <<'EOF'
import sqlite
db = Sqlite.open(":memory:")
Sqlite.execute(db, "create table fruit (name text, count integer, price real, data blob)")
print(Sqlite.execute(db, "insert into fruit values (?, ?, ?, ?)", ["apple", 3, float_to_string(2.5), <<1, 0, 2>>]))
Sqlite.execute(db, "insert into fruit values (?, ?, ?, ?)", ["x'; drop table fruit; --", 0, Sqlite.null(), ""])
rows = Sqlite.query(db, "select name, count, data from fruit")
print_value(rows)
free_all(rows)
print_float(map_get(Sqlite.first(db, "select price from fruit", []), "price"))
print(Sqlite.last_id(db))
def why(f) do
  try do
    f.()
    "no error"
  rescue e
    e
  end
end
print_string(why(func -> Sqlite.query(db, "selec") end))
print_string(why(func -> Sqlite.query(db, "select ?", []) end))
print_string(why(func -> Sqlite.query(db, "select 1; select 2") end))
print_string(why(func -> Sqlite.transaction(db, func ->
  Sqlite.execute(db, "delete from fruit")
  raise("changed my mind")
end) end))
print(map_get(Sqlite.first(db, "select count(*) as n from fruit", []), "n"))
print(Sqlite.close(db))
EOF
  assert_eq "the package sqlite" "1|[%{\"name\" => \"apple\", \"count\" => 3, \"data\" => <<1, 0, 2>>}, %{\"name\" => \"x'; drop table fruit; --\", \"count\" => 0, \"data\" => \"\"}]|2.5|2|near \"selec\": syntax error, in: selec|1 values belong into this command, not 0: select ?|one command at a time, and this has more: select 1; select 2|changed my mind|2|0" \
    "$(EDIT_PATH="$PWD/packages" run "$TMP/shop.edit" | paste -sd'|')"
else
  echo "SKIP the package sqlite (no libsqlite3)"
fi

# every word of the language has a color and can be finished with Tab
missing=
for word in $(sed -n '/^const char \*special_name/,/^}/p' src/ast.c | grep -oE '"[a-z_]+"' | tr -d '"') $(sed -n '/^static ExTokenKind ex_keyword/,/^}/p' src/syntax_elixir.c | grep -oE '"[a-z]+"' | tr -d '"'); do
  grep -q "{ \"$word\", COLOR_" src/colors.c || missing="$missing $word"
done
assert_eq "every word of the language has its color" "" "$missing"
printf '1 + 1\n:source f\n:help\n:colors dark\n' | EDIT_COLORS=dark EDIT_HISTORY="$TMP/history" "$BIN" > "$TMP/piped.txt" 2>&1
assert_eq "no colors, no history and no Out[1] in a pipe" $'=> 2\n0\nerror: only a terminal has colors' \
  "$(head -1 "$TMP/piped.txt"; { cat "$TMP/piped.txt"; ls "$TMP/history" 2>/dev/null; } | grep -cE $'\e|^/'; tail -1 "$TMP/piped.txt")"

# the lines "This file, table.c, is used by ..." near the top of the source files; they come from the .o files of an ordinary build
if command -v python3 > /dev/null && command -v nm > /dev/null && [ -f src/main.o ]; then
  assert_eq "the source files say who uses them (tests/used_by.py)" "" "$(python3 tests/used_by.py 2>&1)"
fi

if [ -n "$prompt_tests" ]; then
  wait "$prompt_tests" || cat "$TMP/prompt.txt"
  assert_eq "the prompt at a terminal (tests/prompt.py)" "0" "$(tail -1 "$TMP/prompt.txt" | grep -oE '[0-9]+ failed' | cut -d' ' -f1)"
else
  echo "SKIP the prompt at a terminal (no python3)"
fi

echo
echo "edit: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
