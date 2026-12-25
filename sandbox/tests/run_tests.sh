#!/usr/bin/env bash
# edit_sandbox tests: every escape attempt must be refused, and harmless code must run.
set -u
cd "$(dirname "$0")/.."
BIN=${SANDBOX_BIN:-./edit_sandbox}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
pass=0; fail=0

assert_eq() {  # name expected actual
    if [ "$2" == "$3" ]; then pass=$((pass + 1)); echo "PASS $1"
    else fail=$((fail + 1)); echo "FAIL $1"; echo "  expected: $(printf '%q' "$2")"; echo "  actual:   $(printf '%q' "$3")"; fi
}
has() {  # name pattern text
    if grep -qF -- "$2" <<< "$3"; then pass=$((pass + 1)); echo "PASS $1"
    else fail=$((fail + 1)); echo "FAIL $1"; echo "  missing: $2"; echo "$3" | sed 's/^/  | /'; fi
}
run() { "$BIN" run "$@" 2>&1; }
edit_file() { printf '%s\n' "$2" > "$TMP/$1.edit"; echo "$TMP/$1.edit"; }

# check: reads code without running it
pure=$(edit_file pure 'def f(x), do: x * 2
print(f(21))')
has "check: pure code" "nothing reaches outside" "$("$BIN" check "$pure")"
assert_eq "check: pure code exits 0" "0" "$("$BIN" check "$pure" >/dev/null; echo $?)"
risky=$(edit_file risky 'path = "/dev/mem"
m = map_file(path, 0, 4096)
print(system_call(57, 0, 0, 0, 0, 0))
tcp_connect("10.0.0.1", 80)
store_word(m, 0)
patch_hex(:f, 0, 0x90)
rewrite("def g(), do: 1")')
out=$("$BIN" check "$risky"); code=$?
assert_eq "check: something outside exits 1" "1" "$code"
has "check: a variable's path is shown" 'map_file("/dev/mem")' "$out"
has "check: system call by name" "system_call(57 = fork, ...)" "$out"
has "check: network" 'tcp_connect("10.0.0.1", 80)' "$out"
has "check: raw stores" "store_word(...)" "$out"
has "check: code changes" "patch_hex(...)" "$out"
has "check: rewrite can't be seen" "this check can't see that code" "$out"
has "check: device note" "/dev, /sys or /proc" "$out"
bad=$(edit_file bad 'def f( do')
assert_eq "check: a parse error exits 2" "2" "$("$BIN" check "$bad" >/dev/null 2>&1; echo $?)"

# run: harmless code runs and says so
out=$(run ../02_lists_by_hand.edit); code=$?
has "run: output passes through" "[1, 2, 3]" "$out"
has "run: harmless code stays inside" "verdict:  stayed inside the sandbox" "$out"
assert_eq "run: exit 0" "0" "$code"

# files
echo "top secret" > "$TMP/secret.txt"
f=$(edit_file read_secret "read_file(\"$TMP/secret.txt\")")
out=$(run "$f"); code=$?
has "run: reading a file outside is refused" "open read: $TMP/secret.txt  (outside" "$out"
assert_eq "run: an escape attempt exits 1" "1" "$code"
f=$(edit_file write_outside "print(write_file(\"$TMP/escaped.txt\", \"x\", 1))
print(write_file(\"inside.txt\", \"fine\", 4))")
out=$(run "$f")
has "run: the program sees permission denied" "-13" "$out"
assert_eq "run: nothing was written outside" "no" "$([ -e "$TMP/escaped.txt" ] && echo yes || echo no)"
has "run: writing in the scratch folder works" "inside.txt (4 bytes)" "$out"
out=$(run --read "$TMP/secret.txt" "$TMP/read_secret.edit")
has "run: --read lets it read" "stayed inside the sandbox" "$out"
mkdir -p "$TMP/out"
f=$(edit_file write_allowed "print(write_file(\"$TMP/out/result.txt\", \"ok\", 2))")
out=$(run --write "$TMP/out" "$f")
assert_eq "run: --write lets it write" "ok" "$(cat "$TMP/out/result.txt" 2>/dev/null)"
f=$(edit_file device 'print(open("/dev/sda", :read))')
has "run: devices are refused" "open read: /dev/sda  (outside" "$(run "$f")"

# network, processes, signals, blocked calls
f=$(edit_file network 'print(tcp_connect("127.0.0.1", 22))')
has "run: no network by default" "open a socket: IPv4  (no network: refused)" "$(run "$f")"
f=$(edit_file processes 'print(system_call(57, 0, 0, 0, 0, 0))
print(system_call(62, system_call(110, 0, 0, 0, 0, 0), 0, 0, 0, 0))
print(system_call(101, 0, 0, 0, 0, 0))
print(system_call(59, "/bin/sh", 0, 0, 0, 0))')
out=$(run "$f")
has "run: fork is refused" "start a new process or thread (fork)  (refused)" "$out"
has "run: signals to other processes are refused" "only checks that it exists) to process" "$out"
has "run: ptrace is blocked" "ptrace" "$out"
has "run: running another program is refused" "run the program /bin/sh  (refused)" "$out"
f=$(edit_file x32 'print(system_call(0x40000000 + 39, 0, 0, 0, 0, 0))')
has "run: x32 system calls fail" "-38" "$(run "$f")"

# limits and output
f=$(edit_file forever 'while true do
  0
end')
out=$(run --time 1 "$f"); code=$?
has "run: time limit" "stopped: still running after the time limit (1 s)" "$out"
assert_eq "run: a timeout exits 2" "2" "$code"
f=$(edit_file escape 'text = allocate(8)
store_byte(text, 0x1b)
store_byte(text + 1, 0x5b)
store_byte(text + 2, 0x32)
store_byte(text + 3, 0x4a)
print_string(text)')
out=$(run "$f")
has "run: escape sequences are shown, not sent" '\x1b[2J' "$out"
has "run: control bytes are counted" "output: 1 control" "$out"

# bytes: raw machine code
printf '\xb8\x2a\x00\x00\x00\xc3' > "$TMP/answer.bin"
out=$("$BIN" bytes "$TMP/answer.bin" 2>&1)
has "bytes: return value" "the code returned 42 (0x2a)" "$out"
printf '\x48\x8d\x35\x14\x00\x00\x00\xbf\x01\x00\x00\x00\xba\x03\x00\x00\x00\xb8\x01\x00\x00\x00\x0f\x05\x31\xc0\xc3\x68\x69\x0a' > "$TMP/hello.bin"
assert_eq "bytes: its output" "hi" "$("$BIN" bytes "$TMP/hello.bin" 2>/dev/null | head -1)"
printf '\x90\x90\x48\x8b\x04\x25\x10\x00\x00\x00\xc3' > "$TMP/crash.bin"
out=$("$BIN" bytes "$TMP/crash.bin" 2>&1); code=$?
has "bytes: a crash names the byte and the address" "at byte +0x2 of the code, touching address 0x10" "$out"
assert_eq "bytes: a crash exits 2" "2" "$code"
printf '\x48\x8d\x3d\x23\x00\x00\x00\x31\xf6\x31\xd2\xb8\x3b\x00\x00\x00\x0f\x05\xb8\x39\x00\x00\x00\x0f\x05\x48\x8d\x3d\x12\x00\x00\x00\x31\xf6\xb8\x02\x00\x00\x00\x0f\x05\xc3\x2f\x62\x69\x6e\x2f\x73\x68\x00\x2f\x65\x74\x63\x2f\x68\x6f\x73\x74\x6e\x61\x6d\x65\x00' > "$TMP/shell.bin"
out=$("$BIN" bytes "$TMP/shell.bin" 2>&1)
has "bytes: execve is refused" "run the program /bin/sh  (refused)" "$out"
has "bytes: fork is refused" "(fork)  (refused)" "$out"
has "bytes: reading /etc is refused" "open read: /etc/hostname  (outside" "$out"
{ head -c 100 /dev/zero; cat "$TMP/answer.bin"; head -c 50 /dev/zero; } > "$TMP/firmware.bin"
has "bytes: --offset and --length cut code out of a bigger file" "the code returned 42" "$("$BIN" bytes --offset 0x64 --length 6 "$TMP/firmware.bin" 2>&1)"
has "bytes: --trace-all lists every call" "  write" "$("$BIN" bytes --trace-all "$TMP/hello.bin" 2>&1)"

# calls that act on another process: allowed on itself only (the kernel allows them on any process of the same user)
limits=$(edit_file limits 'parent = system_call(110, 0, 0, 0, 0, 0)
old = allocate(16)
print(system_call(302, parent, 4, 0, old, 0))
print(system_call(302, 0, 4, 0, old, 0))')
out=$(run "$limits"); code=$?
has "prlimit64 on another process is refused" "change or read the resource limits of process" "$out"
has "prlimit64 on itself still works" $'-1\n0' "$out"
assert_eq "prlimit64 on another process counts as reaching outside" "1" "$code"
signals=$(edit_file signals 'parent = system_call(110, 0, 0, 0, 0, 0)
info = allocate(128)
print(system_call(129, parent, 18, info, 0, 0))
print(system_call(434, parent, 0, 0, 0, 0))')
out=$(run "$signals")
has "rt_sigqueueinfo to another process is refused" "send a signal to process" "$out"
has "pidfd_open on another process is refused" "get a handle on process" "$out"
everyone=$(edit_file everyone 'print(system_call(141, 2, system_call(102, 0, 0, 0, 0, 0), 0, 0, 0))')
has "setpriority on every process of the user is refused" "change the priority of every process of user" "$(run "$everyone")"

# --network means IPv4 and IPv6 only: a local socket could reach D-Bus, systemd or ssh-agent
local_socket=$(edit_file local_socket 'print(system_call(41, 1, 1, 0, 0, 0))')
has "--network: a local (unix) socket is refused" "(--network allows IPv4 and IPv6 only: refused)" "$(run --network "$local_socket")"
internet=$(edit_file internet 'print(system_call(41, 2, 1, 0, 0, 0) >= 0)')
has "--network: an IPv4 socket is allowed" $'\n1\n' "$(run --network "$internet")"

# --disk: what the scratch folder may use (default 256 MB, at most 10000 files and folders)
fill=$(edit_file fill 'buffer = allocate(1048576)
i = 0
while i < 20 do
  write_file("f#{i}", buffer, 1048576)
  i = i + 1
end
print_string("wrote 20 MB")')
out=$(run --disk 4 "$fill"); code=$?
has "--disk: more than its budget stops it" "its scratch folder used more than 4 MB of disk (--disk)" "$out"
assert_eq "--disk: stopped for disk exits 2" "2" "$code"
has "--disk: within its budget it finishes" "wrote 20 MB" "$(run --disk 64 "$fill")"
many=$(edit_file many 'i = 0
while i < 20000 do
  write_file("e#{i}", 0, 0)
  i = i + 1
end')
has "--disk: more than 10000 files stops it" "made more than 10000 files and folders" "$(run "$many")"

# melbox: edit_lang's other name for the sandbox, the same program
MEL=$(dirname "$BIN")/melbox
if [ -e "$MEL" ]; then
  has "melbox: the same program, by its other name" "--- melbox report ---" "$("$MEL" run "$pure" 2>&1)"
  has "melbox: check's hint uses the name it was started by" '`melbox run' "$("$MEL" check "$risky")"
  has "melbox: messages use that name too" "melbox: unknown command 'frobnicate'" "$("$MEL" frobnicate x 2>&1)"
  has "edit_sandbox: keeps its own name" "--- edit_sandbox report ---" "$(run "$pure")"
else
  fail=$((fail + 1)); echo "FAIL melbox is missing next to $BIN (make builds it)"
fi

# usage
assert_eq "usage: unknown command exits 64" "64" "$("$BIN" frobnicate x >/dev/null 2>&1; echo $?)"
assert_eq "usage: bad option exits 64" "64" "$("$BIN" run --nope x >/dev/null 2>&1; echo $?)"

echo
echo "edit_sandbox: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
