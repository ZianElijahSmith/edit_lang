#!/usr/bin/env python3
"""The line near the top of each source file that says which other files use it:

  This file, table.c, is used by hardware.c and processes.c. Its functions are declared in table.h.

  python3 tests/used_by.py            checks these lines (the tests do that too)
  python3 tests/used_by.py --write    writes them again: "make used-by" does it, after building

A .c file is used by the files that call its functions or read its tables. That comes from the compiled files, so it's exact.
A .h file is used by the files that have an #include of it."""
import glob, os, re, subprocess, sys, textwrap

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
WIDTH = 132
START = re.compile(r' \*\n \* This file, [\w.]+, (?:is used by|isn\'t used by)(?:.|\n)*?(?= \*/| \*\n)')

# On x86-64 own_code.c calls the first, on ARM64 the second. The line names it in both, so that it's the same on every computer.
FOR_THIS_PROCESSOR = {'src/disassemble_x86.c': 'src/own_code.c', 'src/disassemble_arm64.c': 'src/own_code.c'}

def symbols(object_file):
    """What a compiled file has for others, and what it needs from others."""
    has, needs = set(), set()
    for line in subprocess.run(['nm', object_file], capture_output=True, text=True, check=True).stdout.splitlines():
        kind, name = line.split()[-2:]
        if kind == 'U': needs.add(name)
        elif kind.isupper(): has.add(name)
    return has, needs

def include_names(path):
    folder = os.path.dirname(path)
    return {os.path.normpath(os.path.join(folder, name)) for name in re.findall(r'^#include "([^"]+)"', open(path).read(), re.M)}

def listed(names):
    names = sorted(names)
    return names[0] if len(names) == 1 else ', '.join(names[:-1]) + ' and ' + names[-1]

def shown(path, near):
    """A file in the same folder goes by its name, another one by its path from the main folder."""
    return os.path.basename(path) if os.path.dirname(path) == os.path.dirname(near) else path

def find_users():
    sources = sorted(glob.glob('src/*.c') + glob.glob('sandbox/src/*.c'))
    headers = sorted(glob.glob('src/*.h') + glob.glob('sandbox/src/*.h'))
    has, needs = {}, {}
    for path in sources:
        if path.startswith('src/'):
            has[path], needs[path] = symbols(path[:-2] + '.o')
        else:      # the sandbox is compiled in one go and leaves no .o files: its names are looked up in the text
            text = re.sub(r'/\*.*?\*/|"(?:\\.|[^"\\\n])*"', '', open(path).read(), flags=re.S)
            has[path] = set(re.findall(r'^(?!static\b)[a-z][\w ]*[ *](\w+)(?=\(.*\{$|\[.*\] = | = )', text, re.M))
            needs[path] = set(re.findall(r'\b[A-Za-z_]\w*\b', text)) - has[path]
    # sandbox/src has its own main(), so only names from its own folder and from the parser count there
    parser = {'src/syntax_elixir.c', 'src/ast.c', 'src/locations.c'}
    def reaches(user, path):
        if user.startswith('src/'): return path.startswith('src/')
        return path.startswith('sandbox/') or path in parser
    text = {path: open(path).read() for path in sources + headers}
    lines = {}
    for path in sources:
        users = [u for u in sources if u != path and reaches(u, path) and (has[path] & needs[u] or FOR_THIS_PROCESSOR.get(path) == u)]
        wanted = {name for u in users for name in has[path] & needs[u]}
        declared = [h for h in headers if any(re.search(rf'\b{name}\b *[(\[;,)]', text[h]) for name in wanted)]
        said = f'is used by {listed(shown(u, path) for u in users)}.' if users else "isn't used by other files: the program starts in it."
        if declared: said += f' What they use is declared in {listed(shown(h, path) for h in declared)}.'
        lines[path] = said
    for path in headers:
        users = [u for u in sources + headers if path in include_names(u)]
        lines[path] = f'is used by {listed(shown(u, path) for u in users)}.'
    return lines, text

lines, text = find_users()
wrong = []
for path, said in lines.items():
    block = ' *\n' + '\n'.join(textwrap.wrap(f'This file, {os.path.basename(path)}, {said}', WIDTH, initial_indent=' * ', subsequent_indent=' * '))
    old = text[path]
    end = old.index('*/')                      # the first comment of the file is the one that says what it's for
    if not old.startswith('/*'): sys.exit(f'{path} has to begin with a comment')
    comment = START.sub('', old[:end] + '*/')[:-2].rstrip(' ').rstrip('\n')
    rest = old[end:]
    new = comment.rstrip() + '\n' + block + ' ' + rest
    if new == old: continue
    wrong.append(path)
    if '--write' in sys.argv:
        with open(path, 'w') as file: file.write(new)
if '--write' in sys.argv: print('changed:', ', '.join(wrong) or 'nothing')
elif wrong: print('"used by" is not right any more in', ', '.join(wrong) + ': make used-by'); sys.exit(1)
