#!/usr/bin/env python3
"""Stage 1.2 (ENGINE_REWRITE_ROADMAP): opcode-table draft generator.

Parses the opcode handlers of the engine — src/sdl/engine/vm_ops*.cpp and
vm_collision.cpp, the semantic source of truth for all 216 VM opcodes (the
table itself is in vm_ops.cpp) — and emits tools/data/optable_draft.json:
  op -> { handler, comment, pc_adds (fixed operand widths seen),
          pc_sets (jump-class writes to pc), exits (vm.running=false),
          operand_reads (fetches of a word at the script's cursor: vm.es.word(vm.pc)) }

This is a DRAFT for the disassembler: simple fixed-length ops are fully
described by pc_adds; jump/variable ops get hand-written entries in the
disassembler itself, validated by walking all real scripts (chunks
0x1C1..0x1C6) — any width mismatch derails the walk into garbage opcodes
immediately, so the table is self-validating against the real data.

The table is a derived file that is committed: `gen_optable.py --check` writes
nothing and ends with status 1 when the file is not what the handlers give
(the CI's scans run it), `gen_optable.py` writes it anew.
"""
import re, json, sys, glob


# Operand-fetch helpers and how many bytecode bytes each consumes.
# (They advance pc inside methods/nested helpers, invisible to pc+=N.)
FETCH_BYTES = {
    r'read_u16\(\)': 2,
    r'read_u8\(\)': 1,
    r'v2_vm_read_literal\(vm\)': 2,
    r'v2_vm_read_indirect\(vm\)': 2,
    r'v2_vm_read_indexed_field\(vm\)': 1,
    r'v2_vm_read_indexed_field_1995\(vm\)': 1,
    r'v2_vm_read_indexed_field_15403\(vm\)': 2,
    r'v2_vm_read_indexed_field_15445\(vm\)': 2,
    r'v2_vm_bittest_153ea\(vm\)': 3,
    r'v2_vm_bittest_15403\(vm\)': 2,
    r'v2_vm_bittest_1542a\(vm\)': 3,
    r'v2_vm_bittest_15445\(vm\)': 2,
    r'v2_vm_read_random\(vm\)': 0,
}

def _op_bytes(body):
    n = 0
    for pat, w in FETCH_BYTES.items():
        n += w * len(re.findall(pat, body))
    return n

def main():
    src = '\n'.join(open(p).read() for p in sorted(glob.glob('src/sdl/engine/vm_ops*.cpp')) + ['src/sdl/engine/vm_collision.cpp'])
    assigns = {}
    for m in re.finditer(r'v2_vm_optable\[0x([0-9A-Fa-f]{2})\]\s*=\s*'
                         r'([a-zA-Z_0-9]+);(?:\s*//\s*(.*))?', src):
        assigns[int(m.group(1), 16)] = (m.group(2), (m.group(3) or '').strip())
    bodies = {}
    # the handlers the generated executors call have external linkage since the
    # executors moved into their own translation units (engine/vm_gen.h): static is optional
    for m in re.finditer(r'(?:static )?void (v2_vm_op_[A-Za-z_0-9]+)\(V2VM& vm\)\s*\{', src):
        name = m.group(1); i = m.end(); depth = 1
        while depth and i < len(src):
            c = src[i]
            if c == '{': depth += 1
            elif c == '}': depth -= 1
            i += 1
        bodies[name] = src[m.end():i-1]
    out = {}
    for op, (h, comment) in sorted(assigns.items()):
        b = bodies.get(h, '')
        out[f'{op:02X}'] = {
            'handler': h,
            'comment': comment,
            'pc_adds': sorted(set(int(x) for x in re.findall(r'vm\.pc\s*\+=\s*(\d+)', b))),
            'pc_sets': len(re.findall(r'vm\.pc\s*=\s*[^+=]', b)),
            'exits': ('vm.running = false' in b),
            'operand_reads': len(re.findall(r'vm\.es\.word\((?:\(uint16_t\)\()?vm\.pc', b)),
            'do_jump': len(re.findall(r'v2_vm_do_jump\(vm\)', b)),
            'do_call_jump': len(re.findall(r'v2_vm_do_call_jump\(vm\)', b)),
            # operand fetches advance pc INSIDE these helpers/methods —
            # invisible to pc_adds, must be counted separately:
            'op_bytes': _op_bytes(b),
            'body_found': h in bodies,
        }
    path = 'tools/data/optable_draft.json'
    text = json.dumps(out, indent=1)
    n_missing = sum(1 for v in out.values() if not v['body_found'])
    if '--check' in sys.argv:
        if open(path).read() != text:
            print(f"{path} is not what the handlers give: write it anew with `python3 tools/data/gen_optable.py`")
            sys.exit(1)
        print(f"ops={len(out)} missing_bodies={n_missing}: {path} is current")
        return
    open(path, 'w').write(text)
    print(f"ops={len(out)} missing_bodies={n_missing}")
    return 0 if n_missing == 0 else 1

if __name__ == '__main__':
    sys.exit(main())
