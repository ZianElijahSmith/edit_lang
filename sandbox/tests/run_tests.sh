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

# The tests write raw system calls as @name@; these are their numbers on this machine.
# Machine code tests have a version for each machine too.
MACHINE=${SANDBOX_MACHINE:-$(uname -m)}
if [ "$MACHINE" = aarch64 ]; then
    declare -A NUMBER=([fork]=220 [execve]=221 [kill]=129 [ptrace]=117 [getuid]=174 [getppid]=173
                       [rt_sigqueueinfo]=138 [setpriority]=140 [prlimit64]=261 [pidfd_open]=434 [socket]=198 [connect]=203
                       [utimensat]=88 [setxattr]=5 [fchmod]=52 [symlinkat]=36 [fchmodat]=53 [openat]=56 [shmget]=194)
    FORK=clone   # ARM64 has no fork: clone does it
    ANSWER='\x40\x05\x80\xd2\xc0\x03\x5f\xd6'   # mov x0, #42; ret
    HELLO='\xe1\x00\x00\x10\x20\x00\x80\xd2\x62\x00\x80\xd2\x08\x08\x80\xd2\x01\x00\x00\xd4\x00\x00\x80\xd2\xc0\x03\x5f\xd6\x68\x69\x0a'
    CRASH='\x1f\x20\x03\xd5\x1f\x20\x03\xd5\x01\x02\x80\xd2\x20\x00\x40\xf9\xc0\x03\x5f\xd6'   # nop; nop; mov x1, #16; ldr x0, [x1]
    CRASH_AT=0xc
    SHELL_CODE='\x40\x02\x00\x10\x01\x00\x80\xd2\x02\x00\x80\xd2\xa8\x1b\x80\xd2\x01\x00\x00\xd4\x20\x02\x80\xd2\x01\x00\x80\xd2\x02\x00\x80\xd2\x03\x00\x80\xd2\x04\x00\x80\xd2\x88\x1b\x80\xd2\x01\x00\x00\xd4\x60\x0c\x80\x92\xe1\x00\x00\x10\x02\x00\x80\xd2\x08\x07\x80\xd2\x01\x00\x00\xd4\xc0\x03\x5f\xd6\x2f\x62\x69\x6e\x2f\x73\x68\x00\x2f\x65\x74\x63\x2f\x68\x6f\x73\x74\x6e\x61\x6d\x65\x00'
else
    declare -A NUMBER=([fork]=57 [execve]=59 [kill]=62 [ptrace]=101 [getuid]=102 [getppid]=110
                       [rt_sigqueueinfo]=129 [setpriority]=141 [prlimit64]=302 [pidfd_open]=434 [socket]=41 [connect]=42
                       [utimensat]=280 [setxattr]=188 [fchmod]=91 [symlinkat]=266 [fchmodat]=268 [openat]=257 [shmget]=29)
    FORK=fork
    ANSWER='\xb8\x2a\x00\x00\x00\xc3'   # mov eax, 42; ret
    HELLO='\x48\x8d\x35\x14\x00\x00\x00\xbf\x01\x00\x00\x00\xba\x03\x00\x00\x00\xb8\x01\x00\x00\x00\x0f\x05\x31\xc0\xc3\x68\x69\x0a'
    CRASH='\x90\x90\x48\x8b\x04\x25\x10\x00\x00\x00\xc3'   # nop; nop; mov rax, [0x10]
    CRASH_AT=0x2
    SHELL_CODE='\x48\x8d\x3d\x23\x00\x00\x00\x31\xf6\x31\xd2\xb8\x3b\x00\x00\x00\x0f\x05\xb8\x39\x00\x00\x00\x0f\x05\x48\x8d\x3d\x12\x00\x00\x00\x31\xf6\xb8\x02\x00\x00\x00\x0f\x05\xc3\x2f\x62\x69\x6e\x2f\x73\x68\x00\x2f\x65\x74\x63\x2f\x68\x6f\x73\x74\x6e\x61\x6d\x65\x00'
fi
fill_numbers() {
    local text; text=$(cat)
    for name in "${!NUMBER[@]}"; do text=${text//@$name@/${NUMBER[$name]}}; done
    printf '%s\n' "$text"
}
edit_file() { printf '%s\n' "$2" | fill_numbers > "$TMP/$1.edit"; echo "$TMP/$1.edit"; }

# check: reads code without running it
pure=$(edit_file pure 'def f(x) do: x * 2
print(f(21))')
has "check: pure code" "nothing reaches outside" "$("$BIN" check "$pure")"
assert_eq "check: pure code exits 0" "0" "$("$BIN" check "$pure" >/dev/null; echo $?)"
risky=$(edit_file risky 'path = "/dev/mem"
m = map_file(path, 0, 4096)
print(system_call(@fork@, 0, 0, 0, 0, 0))
tcp_connect("10.0.0.1", 80)
store_word(m, 0)
patch_hex(:f, 0, 0x90)
rewrite("def g() do: 1")')
out=$("$BIN" check "$risky"); code=$?
assert_eq "check: something outside exits 1" "1" "$code"
has "check: a variable's path is shown" 'map_file("/dev/mem")' "$out"
has "check: system call by name" "system_call(${NUMBER[fork]} = $FORK, ...)" "$out"
has "check: network" 'tcp_connect("10.0.0.1", 80)' "$out"
has "check: raw stores" "store_word(...)" "$out"
has "check: code changes" "patch_hex(...)" "$out"
has "check: rewrite can't be seen" "this check can't see that code" "$out"
has "check: device note" "/dev, /sys or /proc" "$out"
bad=$(edit_file bad 'def f( do')
assert_eq "check: a parse error exits 2" "2" "$("$BIN" check "$bad" >/dev/null 2>&1; echo $?)"
assert_eq "check: a pipe is an error, and says so" "only a file can be checked, and not a pipe" "$("$BIN" check <(echo 'print(1)') 2>&1 | sed 's/^[^ ]*: //')"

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
f=$(edit_file processes 'print(list_length(process_list()))')
has "run: the other programs on the computer are not its business" "process_list: can't read /proc: Permission denied" "$(run "$f")"
f=$(edit_file hardware 'fd = open(__physical_memory__, :read)
for n in range(3) do: print_string(read_file("#{__i2c__}#{n}"))
print_string(read_file(__cpu__ <> "/online"))
hardware_info()')
out=$("$BIN" check "$f")
has "check: the names for hardware are paths" 'open("/dev/mem")' "$out"
has "check: how a path starts" 'read_file("/dev/i2c-" and more, decided while running)' "$out"
has "check: ... also with <>" 'read_file("/sys/devices/system/cpu" and more' "$out"
has "check: hardware_info is listed" "looks at what this computer is made of" "$out"
has "check: it notes the devices" "it names a path in /dev, /sys or /proc" "$out"
f=$(edit_file elf 'print_value(elf_info("/bin/ls"))
print(list_length(elf_symbols("/etc/hostname")))')
has "check: the files of elf_info are listed" "elf_info(\"/bin/ls\")" "$("$BIN" check "$f")"
has "run: elf_symbols can't read a file outside either" "open read: /etc/hostname  (outside" "$(run "$f")"
f=$(edit_file live 'live_function(1234, "/bin/ls", "main")')
has "check: live_function is listed" "finds a function in a running program" "$("$BIN" check "$f")"
f=$(edit_file reach 'print(open("/proc/1/mem", :read_write))')
has "run: reaching into another running program is refused" "/proc/1/mem (through /proc)  (outside" "$(run "$f")"
f=$(edit_file processes 'print(list_length(process_list()))')
has "check: process_list is listed" "looks at the programs that run" "$("$BIN" check "$f")"

# network, processes, signals, blocked calls
f=$(edit_file network 'print(tcp_connect("127.0.0.1", 22))')
has "run: no network by default" "open a socket: IPv4  (no network: refused)" "$(run "$f")"
f=$(edit_file processes 'print(system_call(@fork@, 0, 0, 0, 0, 0))
print(system_call(@kill@, system_call(@getppid@, 0, 0, 0, 0, 0), 0, 0, 0, 0))
print(system_call(@ptrace@, 0, 0, 0, 0, 0))
print(system_call(@execve@, "/bin/sh", 0, 0, 0, 0))')
out=$(run "$f")
has "run: fork is refused" "start a new process or thread ($FORK)  (refused)" "$out"
has "run: signals to other processes are refused" "only checks that it exists) to process" "$out"
has "run: ptrace is blocked" "ptrace" "$out"
has "run: running another program is refused" "run the program /bin/sh  (refused)" "$out"
if [ "$MACHINE" = x86_64 ]; then
    f=$(edit_file x32 'print(system_call(0x40000000 + 39, 0, 0, 0, 0, 0))')
    has "run: x32 system calls fail" "-38" "$(run "$f")"
fi
f=$(edit_file newer 'print(system_call(470, 0, 0, 0, 0, 0))')
if [ -e /system/bin/linker64 ]; then   # Android: its own app filter kills the program instead (the stricter answer wins)
    has "run: system calls newer than its table fail (Android kills it)" "killed by SIGSYS" "$(run "$f")"
else
    has "run: system calls newer than its table fail" "-38" "$(run "$f")"
fi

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
printf "$ANSWER" > "$TMP/answer.bin"
out=$("$BIN" bytes "$TMP/answer.bin" 2>&1)
has "bytes: return value" "the code returned 42 (0x2a)" "$out"
printf "$HELLO" > "$TMP/hello.bin"
assert_eq "bytes: its output" "hi" "$("$BIN" bytes "$TMP/hello.bin" 2>/dev/null | head -1)"
printf "$CRASH" > "$TMP/crash.bin"
out=$("$BIN" bytes "$TMP/crash.bin" 2>&1); code=$?
has "bytes: a crash names the byte and the address" "at byte +$CRASH_AT of the code, touching address 0x10" "$out"
assert_eq "bytes: a crash exits 2" "2" "$code"
printf "$SHELL_CODE" > "$TMP/shell.bin"
out=$("$BIN" bytes "$TMP/shell.bin" 2>&1)
has "bytes: execve is refused" "run the program /bin/sh  (refused)" "$out"
has "bytes: fork is refused" "($FORK)  (refused)" "$out"
has "bytes: reading /etc is refused" "/etc/hostname  (outside" "$out"   # Android: /system/etc/hostname
{ head -c 100 /dev/zero; cat "$TMP/answer.bin"; head -c 50 /dev/zero; } > "$TMP/firmware.bin"
has "bytes: --offset and --length cut code out of a bigger file" "the code returned 42" "$("$BIN" bytes --offset 0x64 --length "$(stat -c %s "$TMP/answer.bin")" "$TMP/firmware.bin" 2>&1)"
has "bytes: --trace-all lists every call" "  write" "$("$BIN" bytes --trace-all "$TMP/hello.bin" 2>&1)"

# calls that act on another process: allowed on itself only (the kernel allows them on any process of the same user)
limits=$(edit_file limits 'parent = system_call(@getppid@, 0, 0, 0, 0, 0)
old = allocate(16)
print(system_call(@prlimit64@, parent, 4, 0, old, 0))
print(system_call(@prlimit64@, 0, 4, 0, old, 0))')
out=$(run "$limits"); code=$?
has "prlimit64 on another process is refused" "change or read the resource limits of process" "$out"
has "prlimit64 on itself still works" $'-1\n0' "$out"
assert_eq "prlimit64 on another process counts as reaching outside" "1" "$code"
signals=$(edit_file signals 'parent = system_call(@getppid@, 0, 0, 0, 0, 0)
info = allocate(128)
print(system_call(@rt_sigqueueinfo@, parent, 18, info, 0, 0))
print(system_call(@pidfd_open@, parent, 0, 0, 0, 0))')
out=$(run "$signals")
has "rt_sigqueueinfo to another process is refused" "send a signal to process" "$out"
has "pidfd_open on another process is refused" "get a handle on process" "$out"
everyone=$(edit_file everyone 'print(system_call(@setpriority@, 2, system_call(@getuid@, 0, 0, 0, 0, 0), 0, 0, 0))')
has "setpriority on every process of the user is refused" "change the priority of every process of user" "$(run "$everyone")"

# --network means IPv4 and IPv6 only: a local socket could reach D-Bus, systemd or ssh-agent
local_socket=$(edit_file local_socket 'print(system_call(@socket@, 1, 2, 0, 0, 0))')
has "--network: a local (unix) socket is refused" "(--network allows IPv4 and IPv6 only: refused)" "$(run --network "$local_socket")"
# Android looks up names through one local socket, so there a program may open one, but it can't connect to another
local_socket=$(edit_file local_connect 's = system_call(@socket@, 1, 1, 0, 0, 0)
for path in ["/dev/socket/logd", "/dev/socket/dnsproxyd2", "/tmp/dnsproxyd"] do
  print(system_call(@connect@, s, <<1, 0, path::binary, 0>>, 3 + string_length(path), 0, 0))
end')
out=$(run --network "$local_socket")
for path in /dev/socket/logd /dev/socket/dnsproxyd2 /tmp/dnsproxyd; do
  has "--network: no connection to the local socket $path" "connect to local socket $path  (--network allows IPv4 and IPv6 only: refused)" "$out"
done
internet=$(edit_file internet 'print(system_call(@socket@, 2, 1, 0, 0, 0) >= 0)')
has "--network: an IPv4 socket is allowed" $'\n1\n' "$(run --network "$internet")"
if [ -r /etc/hosts ]; then
  settings=$(edit_file settings 'print(string_length(read_file("/etc/hosts")) > 0)')
  has "--network: the settings of the network can be read" $'\n1\n' "$(run --network "$settings")"
  # On Android they're in /system, with the libraries: every program may read them.
  case "$(readlink -f /etc/hosts)" in
    /system/*) ;;
    *) has "... and without --network they can't" "/etc/hosts  (outside what it may touch: refused)" "$(run "$settings")" ;;
  esac
fi
web=$(edit_file web 'append_file("log.txt", "x")
print(delete_file("log.txt"))
def ask(url) do: http_get(url)
defmodule Page do
  def get() do: http_request("GET", "https://example.com/", nil, nil)
end
[a | rest] = [1, 2]
for key, value in %{1 => 2} do: tls_connect("example.com", 443)')
listed=$("$BIN" check "$web")
has "check lists the everyday functions for files" "files 2" "$listed"
has "check looks inside modules, and lists https" 'http_request(' "$listed"
has "check: tls_connect in a for with two names" 'tls_connect("example.com", 443)' "$listed"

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
has "--disk: more than 10000 files stops it" "made more than 10000 files and folders" "$(run --time 60 "$many")"

# Landlock doesn't cover a file's mode, times or extended attributes: the supervisor does
echo "keep me" > "$TMP/victim.txt"; chmod 600 "$TMP/victim.txt"; touch -d 2026-01-01 "$TMP/victim.txt"
before=$(stat -c '%a %Y' "$TMP/victim.txt")
f=$(edit_file metadata "print(system_call(@fchmodat@, -100, \"$TMP/victim.txt\", 511, 0, 0))
print(system_call(@utimensat@, -100, \"$TMP/victim.txt\", 0, 0, 0))
print(system_call(@setxattr@, \"$TMP/victim.txt\", \"user.x\", \"1\", 1, 0))
me = open(\"$TMP/metadata.edit\", :read)
print(system_call(@fchmod@, me, 511, 0, 0, 0))")
out=$(run "$f")
has "chmod outside is refused" "change mode of $TMP/victim.txt  (outside what it may touch: refused)" "$out"
has "utimensat outside is refused" "change the times of $TMP/victim.txt  (outside" "$out"
has "setxattr outside is refused" "set an extended attribute of $TMP/victim.txt  (outside" "$out"
has "fchmod on the code file it may only read is refused" "change mode of $TMP/metadata.edit  (outside" "$out"
assert_eq "the file outside is unchanged" "$before" "$(stat -c '%a %Y' "$TMP/victim.txt")"

# links and /proc: the supervisor walks each path the way the kernel will for the code
f=$(edit_file links "print(system_call(@symlinkat@, \"$TMP/victim.txt\", -100, \"link\", 0, 0))
print(system_call(@fchmodat@, -100, \"link\", 511, 0, 0))
print(system_call(@openat@, -100, \"link\", 0, 0, 0))
print(system_call(@openat@, -100, \"/proc/self/root$TMP/victim.txt\", 0, 0, 0))
print(system_call(@openat@, -100, \"/dev/fd/0\", 0, 0, 0))")
out=$(run "$f")
has "a link in its scratch folder leads outside: chmod refused" "change mode of $TMP/victim.txt  (outside" "$out"
has "a link in its scratch folder leads outside: open refused" "open read: $TMP/victim.txt  (outside" "$out"
has "paths through /proc are refused" "/proc/self/root$TMP/victim.txt (through /proc)" "$out"
has "/dev/fd (a link into /proc) is refused" "/dev/fd/0 (through /proc)" "$out"
assert_eq "the file outside is still unchanged" "$before" "$(stat -c '%a %Y' "$TMP/victim.txt")"

# namespaces, where this system lets a user make them
f=$(edit_file ipc 'print(system_call(@shmget@, 0, 4096, 950, 0, 0) >= 0)')
out=$(run "$f")
if [ -z "${MELBOX_PRETEND_NO_NAMESPACES:-}" ] && unshare -U -n -i -m true 2>/dev/null; then
    has "its own namespaces" "namespaces (user, network, IPC, UTS, mount: scratch folder in memory)" "$out"
    has "System V shared memory is its own" $'\n1\n' "$out"
    out=$(run --keep "$f")
    has "--keep: the scratch folder stays on disk" "namespaces (user, network, IPC, UTS)" "$out"
    rm -rf "$(sed -n 's/^kept the scratch folder: //p' <<< "$out")"
else
    has "no namespaces here: said so" "no namespaces" "$out"
    if [ -e /system/bin/linker64 ]; then   # Android refuses System V IPC itself, more strictly: it kills the program
        has "no namespaces: System V shared memory is refused (Android kills it)" "killed by SIGSYS" "$out"
    else
        has "no namespaces: System V shared memory is refused" "shared with your other programs: refused" "$out"
    fi
fi

# devices: a pseudo-terminal stands in for a serial port
if command -v python3 >/dev/null; then
    cat > "$TMP/fake_serial.py" <<'PYTHON'
import os, pty, sys, time, select
master, slave = pty.openpty()
print(os.ttyname(slave), flush=True)
received = b""
end = time.time() + float(sys.argv[2])
while time.time() < end:
    if select.select([master], [], [], 0.05)[0]:
        try: received += os.read(master, 4096)
        except OSError: break
open(sys.argv[1], "wb").write(received)
PYTHON
    serial() {  # start a fake port; sets PORT
        python3 "$TMP/fake_serial.py" "$TMP/received.bin" 4 > "$TMP/port" &
        SERIAL=$!
        for _ in $(seq 50); do [ -s "$TMP/port" ] && break; sleep 0.1; done
        PORT=$(cat "$TMP/port")
        [ -n "$PORT" ] || echo "FAIL the fake serial port didn't start"
    }
    serial
    f=$(edit_file serial "port = system_call(@openat@, -100, \"$PORT\", 2 + 256, 0, 0)
print(ioctl(port, 0x5401, allocate(64)))
print(ioctl(port, 0x5412, \"x\"))
print(write(port, \"hello\", 5))
print(ioctl(port, 0x4004aa01, 0))")
    out=$(run --write "$PORT" "$f")
    wait $SERIAL
    has "device: a write is logged with its bytes" "write 5 bytes to $PORT: 68 65 6c 6c 6f" "$out"
    has "device: ioctls are named" "ioctl TCGETS (read the terminal or serial settings) on $PORT" "$out"
    has "device: TIOCSTI is always refused" "TIOCSTI (type characters into a terminal as if you typed them)  (it could type into" "$out"
    has "device: an unknown ioctl is taken apart" "ioctl 0x4004aa01 (type 0xaa, number 1, it sends 4 bytes)" "$out"
    has "device: totals" "$PORT: 1 write (5 bytes), 2 ioctls" "$out"
    assert_eq "device: it got the bytes" "hello" "$(cat "$TMP/received.bin")"

    # --ask: y = yes once, a = always, v = never; when the answers run out, everything is a no
    serial
    f=$(edit_file ask "print(read_file(\"$TMP/secret.txt\") != 0)
port = system_call(@openat@, -100, \"$PORT\", 2 + 256, 0, 0)
print(write(port, \"one\", 3))
print(write(port, \"two\", 3))
print(write(port, \"six\", 3))
print(write_file(\"scratch.txt\", \"fine\", 4))
print(ioctl(port, 0x5401, allocate(64)))")
    out=$(printf 'y\na\ny\nv\n' | "$BIN" run --ask --read "$TMP/secret.txt" --write "$PORT" "$f" 2>&1); code=$?
    wait $SERIAL
    has "--ask: it asks" "the code wants to open read: $TMP/secret.txt" "$out"
    has "--ask: it shows the bytes it would write" "the code wants to write 3 bytes to $PORT: 6f 6e 65" "$out"
    has "--ask: never means no from then on" "write 3 bytes to $PORT: 73 69 78  (you said no)" "$out"
    has "--ask: no more answers means no" "(no more answers: no, to this and everything after)" "$out"
    assert_eq "--ask: the device got only what you allowed" "one" "$(cat "$TMP/received.bin")"
    assert_eq "--ask: something refused exits 1" "1" "$code"
    if grep -q "scratch.txt" <<< "$(grep "wants to" <<< "$out")"; then fail=$((fail + 1)); echo "FAIL --ask: never asks about its scratch folder"; else pass=$((pass + 1)); echo "PASS --ask: never asks about its scratch folder"; fi
    out=$(printf 's\n' | "$BIN" run --ask --read "$TMP/secret.txt" "$f" 2>&1)
    has "--ask: s stops the code" "stopped: you stopped it (--ask)" "$out"
else
    echo "SKIP devices and --ask: they need python3 for a fake serial port"
fi

# --read and --write with a relative path mean the folder melbox was started in, not the scratch folder
echo "relative" > "$TMP/relative.txt"
f=$(edit_file relative 'print_string(read_file("'"$TMP"'/relative.txt"))')
WHOLE_BIN=$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")
out=$(cd "$TMP" && "$WHOLE_BIN" run --read relative.txt "$f" 2>&1)
has "a relative --read path means the folder you're in" "may read:  the code, edit_lang, system libraries, $TMP/relative.txt" "$out"
has "a relative --read path: the code reads it" "stayed inside the sandbox" "$out"

# arguments after --, exit codes, and load_file
f=$(edit_file arguments 'print(argument_count())
print_string(argument(1))')
out=$(run "$f" -- --read "two words")
has "what follows -- goes to the code, not to melbox" "two words" "$out"
has "arguments: the code may still read only itself" "may read:  the code, edit_lang, system libraries"$'\n' "$out"$'\n'
f=$(edit_file quits 'exit(0)')
assert_eq "exit(0) is a clean end" "0" "$(run "$f" >/dev/null; echo $?)"
f=$(edit_file quits_badly 'exit(3)')
assert_eq "exit(3) is a failure" "2" "$(run "$f" >/dev/null; echo $?)"
other=$(edit_file other 'print_string("the other file ran")')
f=$(edit_file loads "load_file(\"$(basename "$other")\")")
out=$(run "$f")
has "load_file: a file it wasn't given is refused" "tried to reach outside the sandbox" "$out"
out=$(run --read "$other" "$f")
has "load_file: with --read it runs, inside the sandbox" "the other file ran" "$out"
has "load_file: with --read nothing reached outside" "stayed inside the sandbox" "$out"
has "check lists load_file" "load_file(\"$(basename "$other")\")" "$("$BIN" check "$f")"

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

# calls to an address
f=$(edit_file address 'def f(x) do: x + 1
g = code_address(:f)
while true do
  if g.(1) == 2 do: break
end')
has "check lists a call to an address, inside a loop too" "line 4    address.(...)" "$("$BIN" check "$f")"
library=$(edit_file libraries 'c = library_open("")
strlen = library_function(c, "strlen")
print(strlen.("four"))
f = func x -> x + 1 end
print(f.(1))
def call(g) do: g.(1)
print(call(func x -> write_file("/tmp/x", x, 1) end))')
listed=$("$BIN" check "$library")
has "check lists a C library, and calls into it" "C libraries 1, calls to an address 2" "$listed"
has "check looks inside a func" 'write_file("/tmp/x")' "$listed"
assert_eq "check: calling a func of the file itself is no call to an unknown address" "0" "$(grep -c 'line 5 ' <<< "$listed")"
has "C functions run inside the fences" "4" "$("$BIN" run "$library")"
library=$(edit_file library_escape 'c = library_open("")
print(signed_32(library_function(c, "open").("/etc/hostname", 0)))
print(signed_32(library_function(c, "system").("echo out > /tmp/escaped_through_c")))')
rm -f /tmp/escaped_through_c
escape=$("$BIN" run "$library")
assert_eq "C functions can't open or start anything outside" "-1 no" "$(grep -x -- '-1' <<< "$escape" | head -1) $([ -e /tmp/escaped_through_c ] && echo yes || echo no)"
has "a call to an address runs in the sandbox" "stayed inside the sandbox" "$(run "$f")"
assert_eq "--version: the same as edit_lang's" "$("$(dirname "$BIN")/../edit_lang" --version | cut -d' ' -f2)" "$("$BIN" --version | cut -d' ' -f2)"

# usage
assert_eq "usage: unknown command exits 64" "64" "$("$BIN" frobnicate x >/dev/null 2>&1; echo $?)"
assert_eq "usage: bad option exits 64" "64" "$("$BIN" run --nope x >/dev/null 2>&1; echo $?)"

echo
echo "edit_sandbox: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
