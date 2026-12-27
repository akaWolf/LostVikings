#!/usr/bin/env python3
"""Every function of the port has a caller.

A function that nothing calls is still read, renamed and kept compiling, and what it promises is lost in silence: the
co-op's switch away from a dead viking had stood uncalled since the frame's loop was rewritten, the recorder's last line
since the exits were. The compiler sees the static ones; one with external linkage it takes for somebody else's.

The check reads the sources as text. A definition is a line at the margin that opens a function's body; a use is the
function's name anywhere else in the sources — a call, an address taken, a macro — outside comments and strings, beside
its definitions and declarations. The violations are

  1. a function of src/sdl (the generated files and the third parties' aside) with no use in src or tests/unit;
  2. a function marked [[maybe_unused]] that has a use after all — one of a single configuration stands under the same #if as
     its use —, or that has none and is not a replica: the engine keeps the replicas of code the port has nothing to call for
     (an interrupt's vector, a busy wait, a procedure the game itself never calls), and the comment above such a function, or
     above the group it stands in, names the procedure: sub_1237F, loc_10E35, $87E8 of the console's driver.

    python3 tests/unused_functions_check.py        # prints the violations, exit status 1 if there are any

No compiler and no game data are needed.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFINED_IN = 'src/sdl'
ASIDE = ('/third_party/', '/gen/')
USED_IN = ('src/sdl', 'src/runtime', 'tests/unit')
ORIGINAL = 'src/vikings.exe*.cpp'
MARK = '[[maybe_unused]]'

# where a replica may stand uncalled: the engine's files and the console's sound driver
REPLICAS = re.compile(r'src/sdl/engine/[^/]+\.cpp|src/sdl/v2_snes_sound\.cpp')
PROCEDURE = re.compile(r'\b(?:sub|loc|seg000)_[0-9A-Fa-f]{4,5}|\$[0-9A-F]{4}\b')

# the entry points: called by the system or the C runtime, not by the sources
ENTRIES = {'main', 'SDL_main', 'WinMain'}

COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)
IDENT = re.compile(r'[A-Za-z_]\w*')
# a definition or a declaration at the margin (the engine indents nothing that stands at file scope)
HEAD = re.compile(r'^(?P<mark>\[\[[^\]]*\]\][ \t]*)?(?:extern[ \t]+"C"[ \t]+)?(?P<type>[A-Za-z_](?:[\w<>,*& \t]|::)*?[ \t*&])(?P<name>[A-Za-z_]\w*(?:::[A-Za-z_~]\w*)*)[ \t]*\(', re.M)
NOT_TYPES = {'return', 'else', 'case', 'goto', 'new', 'delete', 'throw', 'using', 'typedef', 'if', 'while', 'for', 'switch', 'do', 'co_return'}


def blank(src):
    """the source with comments and strings blanked, the lines kept"""
    def sub(m):
        t = m.group(0)
        return ''.join(c if c == '\n' else ' ' for c in t)
    return COMMENT.sub(sub, src)


def heads(text):
    """(name, line, marked, is_definition) of every function head at the margin"""
    for m in HEAD.finditer(text):
        words = m.group('type').split()
        if not words or words[0] in NOT_TYPES:
            continue
        depth, i = 0, m.end() - 1
        while i < len(text):
            if text[i] == '(':
                depth += 1
            elif text[i] == ')':
                depth -= 1
                if depth == 0:
                    break
            i += 1
        rest = re.match(r'\s*(?:const\s*)?(?:noexcept\s*)?(?:__attribute__\s*\(\(.*?\)\)\s*)?(?:->[^{;]*)?(?::[^{;]*)?([{;=])', text[i + 1:i + 600], re.S)
        if not rest or rest.group(1) == '=':
            continue
        yield m.group('name'), text.count('\n', 0, m.start('name')) + 1, bool(m.group('mark')) and 'maybe_unused' in m.group('mark'), rest.group(1) == '{'


def comment_above(src, line):
    """the comment above the definition at `line` — above the group, when marked one-line definitions stand together"""
    lines = src.split('\n')[:line - 1]
    k = len(lines)
    while k and (lines[k - 1].startswith('//') or lines[k - 1].startswith(MARK) and lines[k - 1].rstrip().split('//')[0].rstrip().endswith('}')):
        k -= 1
    return '\n'.join(lines[k:])


def check(sources, defined_in):
    """sources: path -> text; defined_in: the paths whose functions are asked for. The violations, as texts."""
    blanked = {p: blank(s) for p, s in sources.items()}
    total, own = {}, {}
    defs = {}
    for p, t in blanked.items():
        for w in IDENT.findall(t):
            total[w] = total.get(w, 0) + 1
        for name, line, marked, is_def in heads(t):
            last = name.split('::')[-1]
            own[last] = own.get(last, 0) + 1
            if is_def and p in defined_in:
                defs.setdefault(name, []).append((p, line, marked))
    errors = []
    for name, places in sorted(defs.items(), key=lambda kv: kv[1][0]):
        last = name.split('::')[-1]
        if last in ENTRIES or last.startswith('~') or '::' in name:
            continue
        used = total[last] - own[last]
        p, line, marked = places[0]
        if marked:
            if used:
                errors.append('%s:%d: %s is marked %s and has %d uses' % (p, line, name, MARK, used))
            elif not REPLICAS.fullmatch(p) or not PROCEDURE.search(comment_above(sources[p], line)):
                errors.append("%s:%d: %s has no use, and is no replica of a procedure of the original's" % (p, line, name))
        elif not used:
            errors.append('%s:%d: nothing calls %s' % (p, line, name))
    return errors


def main():
    os.chdir(ROOT)
    paths = []
    for d in USED_IN:
        for root, _, files in os.walk(d):
            paths += [os.path.join(root, f).replace(os.sep, '/') for f in files if f.endswith(('.cpp', '.h', '.inc'))]
    paths = [p for p in paths if '/third_party/' not in p]
    paths += [p.replace(os.sep, '/') for p in glob.glob(ORIGINAL)]
    sources = {}
    for p in sorted(paths):
        with open(p, encoding='utf-8', errors='replace') as f:
            sources[p] = f.read()
    defined_in = {p for p in sources if p.startswith(DEFINED_IN + '/') and not any(a in p for a in ASIDE)}
    errors = check(sources, defined_in)
    for e in errors:
        print(e)
    print('unused_functions_check: %d sources, %d violations' % (len(sources), len(errors)))
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
