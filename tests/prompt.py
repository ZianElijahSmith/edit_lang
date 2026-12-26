#!/usr/bin/env python3
"""Uses the prompt the way a person does: at a terminal, key by key.

    python3 tests/prompt.py [EDIT_LANG] [SEED]

A small screen emulator reads what edit_lang draws. Random typing is compared with a model of the line, and Ctrl+C
comes at random moments. The first word of EDIT_LANG may be a runner (qemu)."""
import concurrent.futures, fcntl, os, pty, random, re, select, shlex, signal, struct, sys, tempfile, termios, time, unicodedata

COMMAND = shlex.split(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "edit_lang"))
SEED = int(sys.argv[2]) if len(sys.argv) > 2 else 1
PATIENCE = 20            # seconds until something counts as stuck
READY = "\x1b[?2004h"    # sent when a line can be typed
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
    def __init__(self, columns=80, arguments=(), terminal="xterm"):
        self.columns, self.output, self.screen, self.rest, self.raw = columns, "", Screen(columns), "", b""
        self.process, self.fd = pty.fork()
        if self.process == 0:
            os.environ["TERM"] = terminal
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 24, columns, 0, 0))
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
        """Types a line; gives what was shown until the next one can be typed."""
        before = len(self.output)
        self.press(text + end)
        self.ready()
        answer = self.output[before:].rsplit(READY, 1)[0]
        return re.sub(r"\x1b\[[?0-9;]*[A-Za-z]", "", answer.split("\x1b[?2004l", 1)[-1]).replace("\r", "").strip("\n")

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
def leaving_an_unfinished_block(s):
    same(s.line("def f(x) do"), "")
    same(s.line(":quit"), "(that's now a line of the unfinished code above. Ctrl+C drops all of it)")
    s.line("\x03", "")
    same(s.line("4"), "=> 4")
    s.line("def f(x) do")
    s.line("\x04", "")
    same(s.line("5"), "=> 5")
    s.line("half a line\x03", "")
    same(s.line(":functions").split(":")[0], "(no functions of yours yet")
    s.press("\x04")
    same(s.ended(), 0)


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
    before = len(s.output)
    s.press("\x1b[200~def two(x) do\n\tx * 2\nend\nx = two(4)\nx + 1\x1b[201~")
    for _ in range(4): s.ready()
    s.press("0\r")
    s.ready()
    same("two(x) is defined" in s.output[before:] and "=> 8" in s.output[before:] and "=> 18" in s.output[before:], True)


@session
def a_long_paste(s):
    lines = [f"v{i} = {i} * 3" for i in range(400)]
    s.press("\x1b[200~" + "\n".join(lines) + "\n\x1b[201~")
    for _ in lines: s.ready()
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


def typing(columns, seed, count=250):
    """Random keys: after each one the screen has to show the model's line, with the cursor in the right place."""
    r = random.Random(seed)
    letters = "abc (),+*\"_019 é漢日ñ\t" + "e\u0301"
    s = Session(columns)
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
        for number in range(count):
            key = r.choice("iiiiiiiiiiiillrrbbdhewfWUK" if len(text) < 90 else "llrrbbbbdhewfWWUK")
            if key == "i":
                new = [r.choice(letters) for _ in range(r.choice((1, 1, 1, 5, 30)))]
                new = ["e\u0301" if letter == "\u0301" else letter for letter in new]
                sent = "".join(new)
                keys = "\x1b[200~" + sent + "\x1b[201~" if "\t" in sent else sent
                text[cursor:cursor] = new; cursor += len(new)
            elif key == "l": keys = LEFT; cursor = max(0, cursor - 1)
            elif key == "r": keys = RIGHT; cursor = min(len(text), cursor + 1)
            elif key == "h": keys = HOME; cursor = 0
            elif key == "e": keys = END; cursor = len(text)
            elif key == "b":
                keys = "\x7f"
                if cursor: del text[cursor - 1]; cursor -= 1
            elif key == "d": keys = DELETE; del text[cursor:cursor + 1]
            elif key == "w": keys = "\x1b[1;5D"; cursor = words(cursor, -1)
            elif key == "f": keys = "\x1b[1;5C"; cursor = words(cursor, 1)
            elif key == "W": keys = "\x17"; at = words(cursor, -1); del text[at:cursor]; cursor = at
            elif key == "U": keys = "\x15"; del text[:cursor]; cursor = 0
            else: keys = "\x0b"; del text[cursor:]

            rows, column = [""], 0
            for index, letter in enumerate([*"edit> ", *text, ""]):      # "" is the place after the last letter
                wide = sum(map(width, letter)) or 1
                if column + wide > columns: rows.append(""); column = 0
                if index == cursor + 6: place = (len(rows) - 1, column)
                rows[-1] += "  " if letter == "\t" else letter
                column += wide
            expected = ([row.rstrip() for row in rows], place)
            shown = lambda: (s.screen.text()[top:], (s.screen.row - top, s.screen.column))
            s.press(keys)
            end = time.time() + PATIENCE
            while shown() != expected:
                if time.time() > end: raise AssertionError(f"\n    key {number}: {keys!r}, {columns} columns\n    expected {expected}\n    got      {shown()}")
                s.read(0.05)
    finally: s.close()


LOOPS = ['string_concat("ab", "cd")', "print(1)", "free(allocate(100))", "x = x + 1", 'rewrite("def g(a) do: a + 1")',
         'load_file("FILE")', "alter h(a) do a + unquote(x) end", 'free(source(:h))']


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
    tests = [(f.__name__, f, ()) for f in (arrow_keys, leaving_an_unfinished_block, the_program_gets_a_normal_terminal, ctrl_c_while_it_waits, ctrl_c_right_after_enter,
             output_without_a_new_line, a_paste_of_many_lines, a_long_paste, stopped_from_outside, a_terminal_without_cursor_keys)]
    tests += [(f"typing at random, {columns} columns", typing, (columns, SEED + columns)) for columns in (11, 20, 80)]
    tests += [(f"Ctrl+C at random in {body}", ctrl_c_at_random_moments, (body, SEED + number)) for number, body in enumerate(LOOPS)]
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
