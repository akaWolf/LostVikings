#!/usr/bin/env python3
"""The table of the engine's replicas by the original's procedures: docs2/ref/V2_FUNCTION_NAMES.md.

A replica carries the address of its original at the end of its name (v2_<meaning>_<address>[_<variant>]); the table is made
from the definitions in src/sdl, and the label in front of the address — sub_, loc_ — from the original's translation.

    python3 tools/dev/replica_names.py          # writes the table
    python3 tools/dev/replica_names.py --check  # exit status 1 when the table is not what the sources give

No compiler and no game data are needed.
"""
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DOC = os.path.join(ROOT, 'docs2/ref/V2_FUNCTION_NAMES.md')
HEAD = '''# The replicas by the original's procedures

A function of the engine that replicates one of the original's carries its address: `v2_<meaning>_<address>[_<variant>]`,
so that a search for the address finds both. The meaning is taken from the body and the original's code, not from old
comments. The function tests' wrappers, `v2_fntest_call_sub_*`, keep the original's name and are not listed.

Written by `tools/dev/replica_names.py` from the sources; `--check` (CI) says when it is out of date.

| original | the engine's | in |
|----------|--------------|----|
'''
DEFINITION = re.compile(r'^(?:\[\[[^\]]*\]\]\s*)?(?!return\b|else\b)[A-Za-z_][\w:<>*&, ]*?[ *&](v2_(?!fntest)\w*?_(1[0-9a-f]{4})(?:_[a-z]\w*)?)\s*\([^;{}]*\)\s*(?:const\s*)?\{', re.M)


def text_of(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return re.sub(r'//[^\n]*', '', f.read())


def table():
    labels = {}
    for p in glob.glob(os.path.join(ROOT, 'src/vikings.exe_seg00*.cpp')):
        for kind, addr in re.findall(r'^(sub|loc)_(1[0-9a-f]{4}):', text_of(p), re.M):
            if kind == 'sub' or addr not in labels:
                labels[addr] = kind
    rows = set()
    for p in sorted(glob.glob(os.path.join(ROOT, 'src/sdl/**/*.cpp'), recursive=True) + glob.glob(os.path.join(ROOT, 'src/sdl/**/*.h'), recursive=True)):
        rel = os.path.relpath(p, os.path.join(ROOT, 'src/sdl')).replace(os.sep, '/')
        if rel.startswith(('gen/', 'third_party/', 'debug/', 'verify/')):
            continue
        for name, addr in DEFINITION.findall(text_of(p)):
            rows.add((addr, name, rel))
    return HEAD + ''.join('| %s_%s | `%s` | %s |\n' % (labels.get(a, 'sub'), a, n, r) for a, n, r in sorted(rows)), len(rows)


def main():
    want, n = table()
    if '--check' in sys.argv[1:]:
        with open(DOC, encoding='utf-8') as f:
            have = f.read()
        if have != want:
            gone = sorted(set(have.split('\n')) - set(want.split('\n')))
            new = sorted(set(want.split('\n')) - set(have.split('\n')))
            for l in gone[:20]:
                print('- ' + l)
            for l in new[:20]:
                print('+ ' + l)
            print('replica_names: docs2/ref/V2_FUNCTION_NAMES.md is out of date: python3 tools/dev/replica_names.py')
            return 1
        print('replica_names: %d replicas, the table is current' % n)
        return 0
    with open(DOC, 'w', encoding='utf-8') as f:
        f.write(want)
    print('replica_names: %d replicas' % n)
    return 0


if __name__ == '__main__':
    sys.exit(main())
