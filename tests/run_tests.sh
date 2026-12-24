#!/usr/bin/env bash
# edit test suite: raw 64-bit words, Elixir-like syntax.
set -u
cd "$(dirname "$0")/.."
BIN=./edit_lang
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
pass=0; fail=0

assert_eq() {  # name expected actual
    if [ "$2" == "$3" ]; then pass=$((pass + 1)); echo "PASS $1"
    else fail=$((fail + 1)); echo "FAIL $1"; echo "  expected: $(printf '%q' "$2")"; echo "  actual:   $(printf '%q' "$3")"; fi
}
run() { "$BIN" "$1" 2>&1; }
code() { "$BIN" -e "$1" 2>&1; }

# 1: words: wrap-around, hex, true/false, interpolation
assert_eq "words" $'-9223372036854775808\n0xff\n2\n6 * 7 = 42' \
  "$(code $'print(9223372036854775807 + 1)\nprint_hex(255)\nprint(true + true)\nprint_string("6 * 7 = #{6 * 7}")')"

# 2: 10 is the byte 0a in the machine code
assert_eq "10 is 0x0a" "1" "$("$BIN" -e $'def f(x), do: x + 10\ninspect_asm(:f)' | grep -c 'c7 c0 0a 00 00 00')"

# 3: strings are addresses: == compares addresses, string_equal compares bytes
assert_eq "strings are addresses" $'0\n1\n104' \
  "$(code $'a = "hello"\nb = "hel" <> "lo"\nprint(a == b)\nprint(string_equal(a, b))\nprint(load_byte(a))')"

# 4: memory words compile inline
assert_eq "memory" $'16\n65\n1' \
  "$(code $'cell = allocate(16)\nstore_word(cell, 7)\nstore_word(cell + 8, 9)\nprint(load_word(cell) + load_word(cell + 8))\nstore_byte(cell, 0x41)\nprint(load_byte(cell))\nfree(cell)\nprint(1)')"
assert_eq "load_word is one instruction" "1" "$("$BIN" -e $'def get(a), do: load_word(a)\ninspect_asm(:get)' | grep -c '48 8b 00 .*load_word')"

# 5-9: the examples
assert_eq "example 01" $'10\n0xa\n-9223372036854775808\n2\nhello\n104\n0\n1\n1\n6 * 7 = 42\n2432902008176640000\n-4249290049419214848' \
  "$(run 01_words.edit | sed '5d')"
assert_eq "example 02 (lists by hand)" $'[1, 2, 3]\n3\n6\n[3, 2, 1]\n[2, 4, 6]\n1\n2\ngrace' "$(run 02_lists_by_hand.edit)"
assert_eq "example 03 (tuples by hand)" $'(3, 2)\n2\nindex out of range\n0\n(10, 20, 30)\n3\n42\nforty-two' "$(run 03_tuples_by_hand.edit)"
assert_eq "example 04 (Mel patch)" $'15\nthe 10 is byte 35\n47\n48\n15' "$(run 04_mel_patch.edit | grep -v '^  +0x\|^---')"
assert_eq "example 05 (self-rewrite)" $'100\n105\ndef price(x) do\n  (x + 5)\nend\n2\n10\n99\nhello (only on the first call)\n100' "$(run 05_self_rewrite.edit)"

# 10: functions are keyed by name and arity
assert_eq "name/arity" $'1\n3' "$(code $'def f(x), do: x\ndef f(x, y), do: x + y\nprint(f(1))\nprint(f(1, 2))')"

# 11: undefined function and wrong arity are errors, not crashes
assert_eq "undefined function" "edit: undefined function ghost/1, called from top level, line 2" \
  "$(code $'x = 1\nghost(1)')"
assert_eq "wrong arity names what exists" "edit: undefined function f/2, called from top level, line 2 (defined: f/1)" \
  "$(code $'def f(x), do: x\nf(1, 2)')"

# 12: errors name the function and line
assert_eq "division by zero" "edit: arithmetic fault (division by zero, or the smallest integer divided by -1) in d/1, line 3" \
  "$(code $'def d(x) do\n  y = x + 1\n  y / 0\nend\nd(5)')"
assert_eq "bad address" "edit: segmentation fault (a word was used as an address that is not readable or writable) in bad/0, line 2" \
  "$(code $'def bad() do\n  load_word(16)\nend\nbad()')"
assert_eq "crash inside a builtin" "edit: segmentation fault (a word was used as an address that is not readable or writable) in a builtin called from show/0, line 1" \
  "$(code $'def show(), do: print_string(12345)\nx = 1\nshow()')"
assert_eq "no clause matched" "edit: no clause of only_one/1 matched its arguments (it starts at line 1)" \
  "$(code $'def only_one(1), do: 1\nonly_one(2)')"

# 13: the six-letter rule
assert_eq "puts is not a word" "edit: line 1: edit writes out words of 6 letters or fewer: use print_string (text) or print (a number), not puts" "$(code 'puts("x")')"
assert_eq "str_len is not a word" "edit: line 1: edit writes out words of 6 letters or fewer: use string_length, not str_len" "$(code 'print(str_len("abc"))')"

# 14: old limits: @attr sites (was 1,020), rewrites (was ~65,500), functions (was 256)
cat > "$TMP/attr.edit" << 'EOF'
def get(), do: @k
def loop(0), do: 0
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
def next(n), do: n + 1
def spin(0, total), do: total
def spin(n, total) do
  alter next(n) do n + unquote(n) end
  spin(n - 1, total + next(1))
end
print(spin(100000, 0))
print(next(1))
EOF
assert_eq "100,000 live rewrites" $'5000150000\n2' "$(run "$TMP/many.edit")"
cat > "$TMP/functions.edit" << 'EOF'
def make(0), do: 0
def make(n) do
  rewrite("def f_" <> integer_to_string(n) <> "(), do: " <> integer_to_string(n * 10))
  make(n - 1)
end
make(600)
print(f_1() + f_599() + f_600())
EOF
assert_eq "600 functions" "12000" "$(run "$TMP/functions.edit")"

# 15: patches: prologue warning, crash hint, revert
assert_eq "patching setup code warns; crash gives a hint" \
  $'edit: warning: raw patch at +0x0 changes the setup code of f/1 (push rbp)\nedit: breakpoint trap (int3 / 0xcc) in f/1, line 1 (raw-patched code) (hint: revert(:f) or :revert f goes back to the previous version)' \
  "$(code $'def f(x), do: x + 1\npatch_hex(:f, 0, 0xcc)\nf(1)')"
assert_eq "revert after patch and after alter" $'15\n47\n15\n1005\n15' \
  "$(code $'def add_ten(x), do: x + 10\nprint(add_ten(5))\npatch_hex(:add_ten, 35, 0x2a)\nprint(add_ten(5))\nrevert(:add_ten)\nprint(add_ten(5))\nalter add_ten(x) do x + 1000 end\nprint(add_ten(5))\nrevert(:add_ten)\nprint(add_ten(5))')"

# 16: control flow
assert_eq "guards, case, cond, once" $'600\n60\n99\nonce\n7' \
  "$(code $'def kind(0), do: 100\ndef kind(n) when n < 0, do: 200\ndef kind(_), do: 300\nprint(kind(0) + kind(-5) + kind(9))\ndef pick(x) do\n  case x do\n    1 -> 10\n    :two -> 20\n    _ -> 30\n  end\nend\nprint(pick(1) + pick(:two) + pick(7))\ndef sign(x) do\n  cond do\n    x < 0 -> -1\n    x == 0 -> 0\n    true -> 1\n  end\nend\nprint(sign(-4) + sign(0) * 10 + sign(8) * 100)\ndef tick() do\n  once do\n    print_string("once")\n  end\n  7\nend\ntick()\nprint(tick())')"

# 17: the prompt
assert_eq "prompt" $'=> 81\n  sq/1\nerror: unknown command :bin (try :help)' \
  "$(printf 'def sq(x) do\n  x * x\nend\nsq(9)\n:functions\n:bin sq\n:quit\n' | "$BIN" 2>&1 | sed 's/ *v1 .*//')"

echo
echo "edit: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
