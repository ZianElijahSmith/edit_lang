#!/usr/bin/env python3
"""Uses the prompt the way a person does: at a terminal, key by key.

    python3 tests/prompt.py [EDIT_LANG] [SEED] [PART OF A TEST'S NAME]

A small screen emulator reads what edit_lang draws. Random typing is compared with a model of the text, and Ctrl+C
comes at random moments. The first word of EDIT_LANG may be a runner (qemu)."""
import concurrent.futures, fcntl, os, pty, random, re, select, shlex, signal, struct, sys, tempfile, termios, time, unicodedata

COMMAND = shlex.split(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "edit_lang"))
SEED = int(sys.argv[2]) if len(sys.argv) > 2 else 1
ONLY = sys.argv[3] if len(sys.argv) > 3 else ""
PATIENCE = 20            # seconds until something counts as stuck
READY = "\x1b[?2004h"    # sent when a line can be typed
ALT_ENTER, UNDO, SEARCH, YANK = "\x1b\r", "\x1f", "\x12", "\x19"
UP, DOWN, RIGHT, LEFT, HOME, END, DELETE = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D", "\x1b[H", "\x1b[F", "\x1b[3~"


def width(letter):
    if letter == "\t": return 2
    if unicodedata.combining(letter): return 0
    return 2 if unicodedata.east_asian_width(letter) in "WF" else 1


class Screen:
    """Enough of a terminal for what the line editor sends."""
    def __init__(self, columns):
        self.columns, self.rows, self.row, self.column = columns, [{}], 0, 0
        self.strict = False      # the line editor has to go to the next row itself

    def feed(self, text):
        place = 0
        while place < len(text):
            letter = text[place]
            if letter == "\x1b":
                found = re.match(r"\x1b\[(\??)([0-9;]*)([A-Za-z])", text[place:])
                if not found: return text[place:]      # the rest hasn't come yet
                place += found.end()
                count = int(found[2] or 1) if found[2].isdigit() or not found[2] else 1
                if found[3] == "A": self.row = max(0, self.row - count)
                elif found[3] == "C": self.column = min(self.columns - 1, self.column + count)
                elif found[3] == "J" and not found[2]:
                    self.rows = self.rows[:self.row + 1]
                    self.rows[self.row] = {c: l for c, l in self.rows[self.row].items() if c < self.column}
                elif found[3] == "J": self.rows = [{}]; self.row = 0
                elif found[3] == "H": self.row = self.column = 0
                continue
            place += 1
            if letter == "\r": self.column = 0
            elif letter == "\n":
                self.row += 1
                while len(self.rows) <= self.row: self.rows.append({})
            else:
                wide = width(letter)
                if wide == 0:
                    self.rows[self.row][self.column - 1] = self.rows[self.row].get(self.column - 1, "") + letter
                    continue
                if self.column + wide > self.columns:
                    if self.strict: raise AssertionError("it wrote past the edge of the screen")
                    self.feed("\r\n")
                self.rows[self.row][self.column] = letter
                if wide == 2: self.rows[self.row][self.column + 1] = ""
                self.column += wide
        return ""

    def text(self):
        return ["".join(row.get(c, " ") for c in range(max(row, default=-1) + 1)).rstrip() for row in self.rows]


class Session:
    def __init__(self, columns=80, arguments=(), terminal="xterm", height=24, environment={}):
        self.columns, self.output, self.screen, self.rest, self.raw = columns, "", Screen(columns), "", b""
        self.process, self.fd = pty.fork()
        if self.process == 0:
            for name in ("NO_COLOR", "EDIT_COLORS"): os.environ.pop(name, None)
            os.environ.update({"TERM": terminal, "EDIT_HISTORY": ""} | environment)    # never the user's own history
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", height, columns, 0, 0))
            os.execvp(COMMAND[0], COMMAND + list(arguments))
        self.started = 0         # how many times it was ready for a line

    def read(self, seconds):
        if not select.select([self.fd], [], [], seconds)[0]: return False
        try: data = os.read(self.fd, 65536)
        except OSError: data = b""
        if not data: raise EOFError
        self.raw += data
        text = self.raw.decode(errors="ignore") if self.whole() else ""
        if text:
            self.raw = b""
            self.output += text
            self.rest = self.screen.feed(self.rest + text)
        return True

    def whole(self):
        try: self.raw.decode(); return True
        except UnicodeDecodeError as error: return len(self.raw) - error.start > 4

    def wait(self, condition, what="?"):
        end = time.time() + PATIENCE
        while not condition():
            if time.time() > end: raise AssertionError(f"no answer: waited for {what}; the end of the output: {self.output[-300:]!r}")
            self.read(0.1)

    def ready(self):
        self.started += 1
        self.wait(lambda: self.output.count(READY) >= self.started, f"line {self.started}")

    def press(self, keys):
        os.write(self.fd, keys.encode())

    def line(self, text, end="\r"):
        """Types something that runs; gives what was shown until the next one can be typed ("Out[1]:" as "=>")."""
        before = len(self.output)
        self.press(text + end)
        self.ready()
        answer = self.output[before:].rsplit(READY, 1)[0]
        answer = re.sub(r"\x1b\[[?0-9;]*[A-Za-z]", "", answer.split("\x1b[?2004l", 1)[-1]).replace("\r", "").strip("\n")
        return re.sub(r"^Out\[\d+\]:", "=>", answer, flags=re.M)

    def shows(self, rows, what="the screen"):
        """Waits until the last rows of the screen are these."""
        try: self.wait(lambda: self.screen.text()[-len(rows):] == rows)
        except AssertionError: raise AssertionError(f"{what}\n    expected {rows}\n    got      {self.screen.text()[-len(rows) - 2:]}") from None

    def typed(self, keys, rows):
        self.press(keys)
        self.shows(rows, repr(keys))

    def ended(self):
        try:
            while self.read(PATIENCE): pass
        except EOFError: pass
        status = os.waitstatus_to_exitcode(os.waitpid(self.process, 0)[1])
        self.process = None
        return status

    def close(self):
        if self.process:
            os.kill(self.process, signal.SIGKILL)
            os.waitpid(self.process, 0)
        os.close(self.fd)


def same(got, expected):
    if got != expected: raise AssertionError(f"\n    expected {expected!r}\n    got      {got!r}")


def session(function):
    def run():
        s = Session()
        try: s.ready(); function(s)
        finally: s.close()
    run.__name__ = function.__name__
    return run


@session
def arrow_keys(s):
    same(s.line("1 + 1"), "=> 2")
    same(s.line("2 + 2"), "=> 4")
    same(s.line(UP + UP), "=> 2")
    same(s.line(UP + UP + UP + UP + UP + DOWN), "=> 4")
    same(s.line("typed" + UP + DOWN + "\x15" + "7"), "=> 7")
    same(s.line("12" + LEFT + "3"), "=> 132")
    same(s.line("5" + HOME + "4" + END + "6"), "=> 456")
    same(s.line("999" + LEFT + LEFT + DELETE), "=> 99")
    same(s.line("998\x7f\x7f"), "=> 9")
    same(s.line("1 + 20\x17" + "3"), "=> 4")
    same(s.line("10 + 20\x1b[1;5D\x0b" + "5"), "=> 15")
    same(s.line("\x1bOA"), "=> 15")
    same(s.line("\x1b[5~\x1b[15~\x1bq8"), "=> 8")   # keys it doesn't know do nothing


@session
def clear_empties_the_window(s):
    for word in (":clear", "clear", "clear()", "cls"):
        s.line(":functions")
        before = len(s.output)
        s.line(word)
        same("\x1b[H\x1b[2J\x1b[3J" in s.output[before:], True)
        s.shows(["In [1]:"], word)
        same([row for row in s.screen.text() if row], ["In [1]:"])
    s.line("clear = 5")
    same(s.line("clear"), "=> 5")     # a variable of yours is yours
    s.line(":clear")
    s.typed("clear + 1", ["In [3]: clear + 1"])


def tables_fit_the_window():
    """In a narrow window, like a phone's, there are no lines around it."""
    for columns, boxes in ((45, False), (80, True), (200, True)):
        s = Session(columns, height=200)
        try:
            s.ready()
            for command in (":locations", ":hardware"):
                text = s.line(command)
                rows = [row for row in text.split("\n") if not row.startswith(("Careful", "("))]    # those are sentences
                same([row for row in rows if len(row) > columns], [])
                same(len(rows) > 10, True)
                if command == ":locations":
                    same("┌" in text, boxes)
                    for word in ("__physical_memory__", "/dev/mem", "/sys/bus/usb/devices"): same(word in text, True)
        finally: s.close()


@session
def files_for_elf(s):
    """Tab finishes any file after :elf, and :load only those of edit."""
    s.typed(":elf src/disassemble_a\t", ["In [1]: :elf src/disassemble_arm"])
    s.typed("6\t", ["In [1]: :elf src/disassemble_arm64."])
    s.line("\x03", "")


@session
def leaving_an_unfinished_block(s):
    s.typed("def f(x) do\r", ["In [1]: def f(x) do", "   ...:"])
    s.typed(":quit\r", ["In [1]: def f(x) do", "   ...:   :quit", "   ...:", "that's now a line of the unfinished code above. Ctrl+C drops all of it"])
    s.line("\x03", "")
    same(s.line("4"), "=> 4")
    s.line("def f(x) do\r\x03", "")
    same(s.line("5"), "=> 5")
    s.line("half a line\x03", "")
    same(s.line(":history functions").split(":")[0], "(no functions of yours yet")
    s.press("\x04")
    same(s.ended(), 0)


@session
def blocks(s):
    """New lines are indented, and end goes back to where its block started."""
    s.typed("def f(x) do\rcase x do\r1 -> 10\r_ ->\r20\rend\rend",
            ["In [1]: def f(x) do", "   ...:   case x do", "   ...:     1 -> 10", "   ...:     _ ->", "   ...:       20", "   ...:   end", "   ...: end"])
    same(s.line(""), "f(x) is defined")
    same(s.line("f(1) + f(2)"), "=> 30")
    s.typed("if f(1) == 10 do\r1\relse\r2\rend", ["In [3]: if f(1) == 10 do", "   ...:   1", "   ...: else", "   ...:   2", "   ...: end"])
    same(s.line(UP + UP + UP + "\x7f" + "5"), "=> 5")            # Enter runs it from any line
    s.typed(UP, ["In [4]: if f(1) == 10 do", "   ...:   5", "   ...: else", "   ...:   2", "   ...: end"])
    same(s.line(UP + UP + UP + "\x7f" + "6"), "=> 6")
    s.typed("x = 1" + ALT_ENTER + "x + 1", ["In [5]: x = 1", "   ...: x + 1"])
    same(s.line(""), "=> 2")
    s.typed('"end" # do\r', ["In [7]:"])                        # not a block


@session
def funcs_and_long_lines(s):
    s.typed("f = func x ->\ry = x * 2\ry + 1\rend", ["In [1]: f = func x ->", "   ...:   y = x * 2", "   ...:   y + 1", "   ...: end"])
    s.press("\r"); s.ready()
    same(s.line("f.(5)"), "=> 11")
    same(s.line("list_map([1, 2], func x -> x + 1 end)").split("  ")[1], "[2, 3]")   # one line, so nothing waits
    s.typed("1 +\r", ["In [4]: 1 +", "   ...:"])
    same(s.line("2"), "=> 3")
    s.typed('x = "a#{"}"}b\r', ["In [5]: x = \"a#{\"}\"}b", "error: line 1:5: unterminated string", "In [6]:"])


@session
def numbers(s):
    """Only code is counted, not commands or empty lines."""
    s.line("7"); s.line(""); s.line(":history variables")
    s.shows(["In [1]: 7", "Out[1]: 7", "In [2]:", "In [2]: :history variables", "(no variables yet: x = 5 makes one)", "In [2]:"])


@session
def undo_and_yank(s):
    s.typed("abc" + LEFT + "\x15", ["In [1]: c"])
    s.typed(UNDO, ["In [1]: abc"])
    s.typed(UNDO + UNDO, ["In [1]:"])
    s.typed("one two three\x17\x17", ["In [1]: one"])
    s.typed(HOME + YANK, ["In [1]: two threeone"])
    s.typed("\x15\x0b" + YANK + YANK, ["In [1]: two threeone two threeone"])
    s.typed("\x15" + "x" + ALT_ENTER + "y" + UP + "\x0b", ["In [1]: xy"])


@session
def finding_earlier_ones(s):
    for code in ("alpha = 1", "beta = 2", "alpha + beta", "if 1 do\r10\rend"): s.line(code)
    s.typed("al" + UP + UP, ["In [5]: alpha = 1"])               # only what starts with "al"
    s.typed(DOWN + DOWN, ["In [5]: al"])
    s.typed("\x15" + SEARCH, ["In [5]:", "history search:   Ctrl+R older, Ctrl+S newer, Enter takes it, Esc goes back"])
    s.typed("ALP", ["In [5]:", "history search (nothing found): ALP"])
    s.typed("\x7f\x7f\x7falp", ["In [5]: alpha + beta", "history search: alp"])
    s.typed(SEARCH, ["In [5]: alpha = 1", "history search: alp"])
    s.typed("\x13", ["In [5]: alpha + beta", "history search: alp"])
    s.typed("\r", ["In [5]: alpha + beta"])
    same(s.line(""), "=> 3")
    s.typed("mine" + SEARCH + "beta", ["In [6]: alpha + beta", "history search: beta"])
    s.typed("\x03", ["In [6]: mine"])                           # Ctrl+C only leaves the search
    s.typed(SEARCH + "10", ["In [6]: if 1 do", "   ...:   10", "   ...: end", "history search: 10"])
    s.typed("\x1b", ["In [6]: mine"])


@session
def tab(s):
    s.line("def gather(count, other) do: count")
    s.line("total = 5; @limit = 7; 0")
    s.typed("tot\t", ["In [3]: total"])
    s.typed("\x15@li\t", ["In [3]: @limit"])
    s.typed("\x15ga\t", ["In [3]: gather"])
    s.typed("\t", ["In [3]: gather", "gather(count, other)"])
    s.typed("(1, 2)", ["In [3]: gather(1, 2)"])
    s.typed("\x15string_sl\t\t", ["In [3]: string_slice", "string_slice(text, start, length)  that part, as a new text"])
    s.typed("\x15string_c\t", ["In [3]: string_con"])
    s.typed("\t", ["In [3]: string_con", "string_concat    string_contains"])
    s.typed("\x15:h\t", ["In [3]: :h", "h         hardware  help      hex       history"])
    s.typed("\x15:source ga\t", ["In [3]: :source gather"])
    s.typed("\x15:he\t decim\t", ["In [3]: :he decim"])           # :he is several commands
    s.typed("\x15__lo\t\t", ["In [3]: __loaded__", "__loaded__  true in a program run with edit_lang FILE, false in the interpreter"])
    s.typed("\x15:history v\t", ["In [3]: :history variables"])
    s.typed("\x15:help mem\t", ["In [3]: :help memory"])
    s.typed("\x15open(path, :ap\t", ["In [3]: open(path, :append"])
    s.typed("\x15inspect_asm(:ga\t", ["In [3]: inspect_asm(:gather"])
    s.typed("\x15inspect_asm(:sou\t", ["In [3]: inspect_asm(:source"])    # edit's own functions have machine code too
    s.typed("\x15:asm free_\t", ["In [3]: :asm free_all"])
    s.typed("\x15zzz\t# ga\t", ["In [3]: zzz# ga"])
    s.typed("\x15def f(first_one) do\rfir\t", ["In [3]: def f(first_one) do", "   ...:   first_one"])
    s.line("\x03", "")
    s.typed("\t1", ["In [3]:   1"])


@session
def tab_in_modules_and_long_texts(s):
    s.line("defmodule Money do def total(x) do: x * 2 end")
    s.typed("Mon\t", ["In [2]: Money.total"])                 # a module's function, with its name in front
    s.typed("\x15Money.t\t", ["In [2]: Money.total"])
    s.typed("\x15source(:Money.t\t", ["In [2]: source(:Money.total"])
    s.press("\x15")
    s.line("Money.total(4)"); same("=> 8" in s.output or "8" in s.output, True)
    s.typed('x = """\ra "b"\r', ['In [3]: x = """', '   ...: a "b"', '   ...:'])
    same(s.line('"""').endswith('"a \\"b\\"\\n"'), True)


def tab_and_files():
    with tempfile.TemporaryDirectory() as folder:
        os.makedirs(folder + "/inside/deeper")
        for name in ("one.edit", "one.txt", ".hidden", "bad\x1b[31m", "日本.edit"):
            with open(f"{folder}/{name}", "w") as file: file.write("def from_one() do: 11\n")
        s = Session(200)
        try:
            s.ready()
            s.typed(f":load {folder}/o\t", [f"In [1]: :load {folder}/one.edit"])
            same(s.line("").endswith("(1 new function: :history functions lists them)"), True)
            s.typed(f'read_file("{folder}/one\t\t', [f'In [1]: read_file("{folder}/one.', f"{folder}/one.edit  {folder}/one.txt"])
            s.typed(f'\x15"{folder}/in\td\t', [f'In [1]: "{folder}/inside/deeper/'])
            s.typed(f'\x15"{folder}/.\t', [f'In [1]: "{folder}/.hidden'])
            s.typed(f'\x15"{folder}/b\t', [f'In [1]: "{folder}/b'])
            s.typed(f'\x15"{folder}/日\t', [f'In [1]: "{folder}/日本.edit'])
            s.typed('\x15"/nowhere/\t', ['In [1]: "/nowhere/'])
        finally: s.close()


def history_is_kept():
    with tempfile.TemporaryDirectory() as folder:
        path = folder + "/new/folder/history"
        def session(function):
            s = Session(environment={"EDIT_HISTORY": path})
            try: s.ready(); function(s); s.press("\x03\x04"); same(s.ended(), 0)
            finally: s.close()
        def first(s):
            s.line('def f(x) do\r"a\\nb"\rend')
            s.line("1 + 1"); s.line("1 + 1"); s.line("  2"); s.line(" 3")     # one space: a secret
        session(first)
        with open(path) as file: same(file.read(), 'def f(x) do\\n  "a\\\\nb"\\nend\n1 + 1\n  2\n')
        same(os.stat(path).st_mode & 0o777, 0o600)
        def second(s):
            s.typed(UP, ["In [1]:   2"])
            s.typed(UP + UP, ["In [1]: def f(x) do", '   ...:   "a\\nb"', "   ...: end"])
        session(second)
        with open(path, "w") as file: file.write("".join(f"{n}\n" for n in range(10001)) + "half a li")
        session(lambda s: s.typed(UP + UP, ["In [1]: 10000"]))
        with open(path) as file: lines = file.read().split("\n")
        same((len(lines), lines[0], lines[-2:]), (5001, "5002", ["half a li", ""]))
        os.remove(path); os.mkdir(path)                                        # can't be written: no trouble
        session(lambda s: same(s.line("1"), "=> 1"))


def colors():
    s = Session()
    try:
        s.ready()
        s.press('x = "a#{1}" # c')
        s.wait(lambda: '\x1b[32m"a\x1b[0m\x1b[92m#{\x1b[0m\x1b[33m1\x1b[0m\x1b[92m}\x1b[0m\x1b[32m"\x1b[0m \x1b[90m# c\x1b[0m' in s.output, "the colors")
        s.line("")
        s.line("y"); same("\x1b[31merror: line 1: undefined" in s.output, True)
        s.line(":colors light"); s.line("5")
        same("\x1b[38;5;166m5" in s.output, True)
        s.line(":colors off")
        before = len(s.output)
        s.line("5"); s.line(":help"); s.line("def f(x) do: x"); s.line(":all f")
        same(re.findall(r"\x1b\[[0-9;]*m", s.output[before:]), [])
        same(s.line(":colors pink"), "error: which colors? :colors dark, :colors light or :colors off")
    finally: s.close()
    for environment, shown in (({"NO_COLOR": "1"}, ""), ({"EDIT_COLORS": "off"}, ""), ({"EDIT_COLORS": "light"}, "\x1b[38;5;28m")):
        s = Session(environment=environment)
        try: s.ready(); s.line("5"); same(re.findall(r"\x1b\[[0-9;]*m", s.output)[2:3], [shown] if shown else [])
        finally: s.close()


def another_window_size():
    """The terminal puts what doesn't fit on more rows; edit_lang has to find its first row again."""
    s = Session(60)
    try:
        s.ready()
        s.line("1")
        s.typed("a" * 40 + ALT_ENTER + "b" * 20, ["In [2]: " + "a" * 40, "   ...: " + "b" * 20])
        for columns in (30, 22, 70):
            text = s.screen.text()
            rows = [{}]                                   # what a terminal like GNOME's makes of it
            for line in text:
                for start in range(0, max(len(line), 1), columns): rows.append(dict(enumerate(line[start:start + columns])))
            s.screen = Screen(columns)
            s.screen.rows, s.screen.row, s.screen.column = rows, len(rows) - 1, len(rows[-1])
            drawn = s.output.count("\x1b[J")
            fcntl.ioctl(s.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, columns, 0, 0))
            s.wait(lambda: s.output.count("\x1b[J") > drawn and not s.rest, "a new picture")
            whole = "In [2]: " + "a" * 40, "   ...: " + "b" * 20
            s.shows(["In [1]: 1", "Out[1]: 1"] + [line[at:at + columns] for line in whole for at in range(0, len(line), columns)], f"{columns} columns")
    finally: s.close()


@session
def the_program_gets_a_normal_terminal(s):
    s.line("b = allocate(10)")
    s.press("read(0, b, 9)\r")
    s.wait(lambda: s.output.count("\x1b[?2004l") >= 2, "the program to start")
    time.sleep(0.2)
    s.press("hallo\x7f\n")          # the terminal itself handles the backspace
    s.ready()
    same(s.line("b |> string_length()"), "=> 5")
    same(s.line("string_equal(b, \"hall\\n\")"), "=> 1")


@session
def ctrl_c_while_it_waits(s):
    for code in ("read(0, allocate(10), 9)", 'tcp_accept(tcp_listen("127.0.0.1", 0))', "while true do 1 end"):
        s.press(code + "\r")
        time.sleep(0.3)
        s.press("\x03")
        s.ready()
        same("interrupted (Ctrl+C) in top level, line 1" in s.output[-300:], True)
    same(s.line("6"), "=> 6")


@session
def ctrl_c_gets_past_a_rescue(s):
    """An error stops at the rescue, but Ctrl+C is for the person: it stops the program."""
    for code, wait in (("while true do: try do: load_word(8) rescue: 1", 0.3), ("try do: sleep(60000) rescue: 1", 0.3)):
        s.press(code + "\r")
        time.sleep(wait)
        before = len(s.output)
        s.press("\x03")
        s.ready()
        same("interrupted (Ctrl+C) in top level, line 1" in s.output[before:], True)
    same(s.line("try do: load_word(8) rescue: 7"), "=> 7")


@session
def a_try_while_typing(s):
    s.typed("try do\r1\rrescue problem\r2\rend", ["In [1]: try do", "   ...:   1", "   ...: rescue problem", "   ...:   2", "   ...: end"])
    s.line("\x03", "")


@session
def ctrl_c_right_after_enter(s):
    """It has to stop the program, however early it comes."""
    r = random.Random(SEED)
    for number in range(150):
        s.press("while true do 1 end\r")
        time.sleep(r.random() * 0.004)
        s.press("\x03")
        s.ready()
        same(s.line(str(number)), f"=> {number}")


@session
def output_without_a_new_line(s):
    same(s.line('write_string("abc")'), "abc")
    same(s.line('write_string("abc")\x1b[H1 + '), "abc\n=> 4")
    same(s.line('write(1, "xy", 2)'), "xy\n=> 2")


@session
def a_paste_of_many_lines(s):
    """It's one input, and nothing of it runs before Enter."""
    s.press("\x1b[200~def two(x) do\r\n\tx * 2\nend\nx = two(4)\nx + 1\x1b[31m\n\x1b[201~")
    s.shows(["In [1]: def two(x) do", "   ...:   x * 2", "   ...: end", "   ...: x = two(4)", "   ...: x + 1[31m"])
    s.press("\x7f" * 4)
    same(s.line("0"), "two(x) is defined\n=> 18")


@session
def a_long_paste(s):
    lines = [f"v{i} = {i} * 3" for i in range(400)]
    s.press("\x1b[200~" + "\n".join(lines) + "\n\x1b[201~")
    s.wait(lambda: s.screen.text()[-1] == "   ...: v399 = 399 * 3", "the paste")
    same(len(s.screen.text()) <= 25, True)                # no more than the window has
    same(s.line(""), "=> 1197")
    same(s.screen.text().count("   ...: v7 = 7 * 3"), 1)   # all of it, once
    same(s.line("v0 + v399"), "=> 1197")


@session
def stopped_from_outside(s):
    os.kill(s.process, signal.SIGINT)
    s.ready()
    same(s.line("3"), "=> 3")
    os.kill(s.process, signal.SIGTERM)
    same(s.ended(), -signal.SIGTERM)
    same(s.output.endswith("\x1b[?2004l"), True)    # the terminal is as it was


def a_terminal_without_cursor_keys():
    s = Session(terminal="dumb")
    try:
        s.wait(lambda: s.output.endswith("edit> "), "the prompt")
        s.press("1 + 1\n")
        s.wait(lambda: s.output.endswith("=> 2\r\nedit> "), "the answer")
        s.press("3\x03")
        s.wait(lambda: s.output.endswith("edit> ") and "^C" in s.output, "a new line")
        s.press("4\n")
        s.wait(lambda: s.output.endswith("=> 4\r\nedit> "), "the answer")
        s.press("\x04")
        same(s.ended(), 0)
    finally: s.close()


def typing(columns, height, seed, count=250):
    """Random keys: after each one the screen has to show the model's text, with the cursor in the right place."""
    r = random.Random(seed)
    letters = "abc (),+*\"_019 é漢日ñ\t\n#{:" + "e\u0301"
    s = Session(columns, height=height)
    try:
        s.ready()
        while s.read(0.1): pass
        top = s.screen.row
        s.screen.strict = True
        text, cursor = [], 0                          # letters with the marks on top of them
        def words(at, step):
            word = lambda letter: letter[0] == "_" or letter[0].isalnum()
            here = lambda: at - 1 if step < 0 else at
            while 0 <= here() < len(text) and not word(text[here()]): at += step
            while 0 <= here() < len(text) and word(text[here()]): at += step
            return at
        def line(at):
            start = end = at
            while start > 0 and text[start - 1] != "\n": start -= 1
            while end < len(text) and text[end] != "\n": end += 1
            return start, end
        for number in range(count):
            key = r.choice("iiiiiiiiiiiinnllrrbbdheuvwfWUK" if len(text) < 90 else "llrrbbbbdheuvwfWWUK")
            start, end = line(cursor)
            if key == "i":
                new = [r.choice(letters) for _ in range(r.choice((1, 1, 1, 5, 30)))]
                new = ["e\u0301" if letter == "\u0301" else letter for letter in new]
                while len(new) > 1 and new[-1] == "\n": new.pop()
                if new == ["\n"]: new = ["a"]
                sent = "".join(new)
                keys = "\x1b[200~" + sent + "\x1b[201~" if "\t" in sent or "\n" in sent else sent
                text[cursor:cursor] = new; cursor += len(new)
            elif key == "n":
                keys = ALT_ENTER
                before = "".join(text[start:cursor])
                new = ["\n"] + [" "] * (len(before) - len(before.lstrip(" ")) + 2 * before.rstrip(" \t").endswith(("(", "[", "{")))
                text[cursor:cursor] = new; cursor += len(new)
            elif key == "l": keys = LEFT; cursor = max(0, cursor - 1)
            elif key == "r": keys = RIGHT; cursor = min(len(text), cursor + 1)
            elif key == "h": keys = HOME; cursor = start
            elif key == "e": keys = END; cursor = end
            elif key == "u":
                keys = UP
                if start: above = line(start - 1)[0]; cursor = min(above + cursor - start, start - 1)
            elif key == "v":
                keys = DOWN
                if end < len(text): cursor = min(end + 1 + cursor - start, line(end + 1)[1])
            elif key == "b":
                keys = "\x7f"
                if cursor: del text[cursor - 1]; cursor -= 1
            elif key == "d": keys = DELETE; del text[cursor:cursor + 1]
            elif key == "w": keys = "\x1b[1;5D"; cursor = words(cursor, -1)
            elif key == "f": keys = "\x1b[1;5C"; cursor = words(cursor, 1)
            elif key == "W": keys = "\x17"; at = words(cursor, -1); del text[at:cursor]; cursor = at
            elif key == "U": keys = "\x15"; del text[start:cursor]; cursor = start
            else: keys = "\x0b"; del text[cursor:end if end > cursor else end + 1]

            rows, column = [""], 0
            for index, letter in enumerate([*"In [1]: ", *text, ""], -8):      # "" is the place after the last letter
                wide = 1 if letter == "\n" else sum(map(width, letter)) or 1
                if column + wide > columns: rows.append(""); column = 0
                if index == cursor: place = (len(rows) - 1, column)
                if letter == "\n": rows.append("   ...: "); column = 8; continue
                rows[-1] += "  " if letter == "\t" else letter
                column += wide
            rows = [row.rstrip() for row in rows]
            def right():
                """All rows, or as many as fit, with the cursor in one of them."""
                shown = s.screen.text()[top:]
                first = place[0] - (s.screen.row - top)
                return first >= 0 and len(shown) == min(len(rows), height) and shown == rows[first:first + height] and s.screen.column == place[1]
            s.press(keys)
            limit = time.time() + PATIENCE
            while not right():
                if time.time() > limit: raise AssertionError(f"\n    key {number}: {keys!r}, {columns} columns, {height} rows\n    expected {rows}, {place}\n    got      {s.screen.text()[top:]}, {(s.screen.row - top, s.screen.column)}")
                s.read(0.05)
    finally: s.close()


LOOPS = ['string_concat("ab", "cd")', "print(1)", "free(allocate(100))", "x = x + 1", 'rewrite("def g(a) do: a + 1")',
         'load_file("FILE")', "alter h(a) do a + bake(x) end", 'free(source(:h))',
         'try do: load_word(8) rescue: 1', 'try do: raise("a" <> "b") rescue: 1', 'free_all([1, "a" <> "b", %{"a" => [2]}])', 'command_output("true")',
         'for i in range(0, 9) do: string_concat("a", "b")', 'for i in [1, 2] do: i']


def ctrl_c_at_random_moments(body, seed, count=60):
    r = random.Random(seed)
    s = Session()
    try:
        with tempfile.TemporaryDirectory() as folder:
            with open(os.path.join(folder, "one.edit"), "w") as file: file.write("def k(a) do: a\n")
            s.ready()
            s.line("def h(a) do: a")
            s.line("x = 0")
            for number in range(count):
                s.press(f"while true do {body.replace('FILE', folder + '/one.edit')} end\r")
                time.sleep(0.01 + r.random() * 0.02)
                s.press("\x03")
                s.ready()
                same(s.line(f'string_length("{number}" <> "abc")'), f"=> {len(str(number)) + 3}")
                s.output = s.output[-100:]; s.started = s.output.count(READY); s.screen = Screen(80)
    finally: s.close()


def main():
    tests = [(f.__name__, f, ()) for f in (arrow_keys, clear_empties_the_window, tables_fit_the_window, files_for_elf, leaving_an_unfinished_block, the_program_gets_a_normal_terminal, ctrl_c_while_it_waits, ctrl_c_gets_past_a_rescue, a_try_while_typing, ctrl_c_right_after_enter,
             output_without_a_new_line, blocks, numbers, undo_and_yank, finding_earlier_ones, tab, tab_in_modules_and_long_texts, tab_and_files, history_is_kept, colors,
             funcs_and_long_lines, another_window_size, a_paste_of_many_lines, a_long_paste, stopped_from_outside, a_terminal_without_cursor_keys)]
    tests += [(f"typing at random, {columns} columns, {height} rows", typing, (columns, height, SEED + columns + height)) for columns, height in ((11, 24), (20, 24), (80, 24), (20, 4), (11, 2), (60, 5))]
    tests += [(f"Ctrl+C at random in {body}", ctrl_c_at_random_moments, (body, SEED + number)) for number, body in enumerate(LOOPS)]
    tests = [test for test in tests if ONLY in test[0]]
    failed = 0
    with concurrent.futures.ProcessPoolExecutor(4) as pool:
        for (name, _, _), result in [(test, pool.submit(run, test[0], test[2])) for test in tests]:
            problem = result.result()
            if problem: failed += 1; print(f"FAIL {name}: {problem}")
    print(f"prompt at a terminal: {len(tests) - failed} passed, {failed} failed")
    return 1 if failed else 0


def run(name, arguments):
    function = typing if name.startswith("typing") else ctrl_c_at_random_moments if name.startswith("Ctrl+C at random") else globals()[name]
    try: function(*arguments)
    except EOFError: return "edit_lang ended"
    except AssertionError as error: return str(error)
    return None


if __name__ == "__main__": sys.exit(main())
