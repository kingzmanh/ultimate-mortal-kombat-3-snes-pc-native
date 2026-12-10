#!/usr/bin/env python3
"""65816 static recompiler for Ultimate Mortal Kombat 3 (USA, HiROM).

Traces code from the interrupt vectors plus runtime coverage files, then
emits one C function per 1 KiB chunk of ROM address space. Each emitted
instruction is the LakeSnes opcode body specialised for its address and
operand bytes, so bus timing stays identical to the interpreter.

usage: recomp.py ROM OUTDIR [coverage files...]
"""
import os
import re
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
CPU_C = os.path.join(HERE, '..', 'third_party', 'LakeSnes', 'snes', 'cpu.c')
CHUNK_BITS = 10
ROM_SHA256 = 'cb2fdfce61858063bf4c9da4228381c3ec3abe423f4d378cddd174ae4adb261e'

# ---------------------------------------------------------------- opcode table

def parse_cpu_c():
    src = open(CPU_C, encoding='utf-8').read()
    start = src.index('static void cpu_doOpcode(Cpu* cpu, uint8_t opcode) {')
    body = src[start:]
    ops = {}
    for m in re.finditer(r'case 0x([0-9a-f]{2}): \{ // (\w+) ([\w()]+)\n(.*?)\n    \}\n', body, re.S):
        code = m.group(4)
        code = re.sub(r'\n\s*break;\s*$', '', code)
        ops[int(m.group(1), 16)] = (m.group(2), m.group(3), code)
    assert len(ops) == 256, len(ops)
    # helper section: everything between the forward declarations and cpu_doOpcode
    hstart = src.index('static uint8_t cpu_read(Cpu* cpu, uint32_t adr) {')
    helpers = src[hstart:start]
    return ops, helpers


def operand_len(mode, m, x):
    base = mode.replace('(r)', '')
    if base == 'imp':
        return 0
    if base == 'imm(m)':
        return 1 if m else 2
    if base == 'imm(x)':
        return 1 if x else 2
    if base in ('imm(s)', 'rel', 'dp', 'dpx', 'dpy', 'idp', 'idx', 'idy', 'idl', 'ily', 'sr', 'isy'):
        return 1
    if base in ('imm(l)', 'rll', 'abs', 'abx', 'aby', 'iax', 'ind', 'ial', 'bm'):
        return 2
    if base in ('abl', 'alx'):
        return 3
    raise ValueError(mode)

# ---------------------------------------------------------------- rom mapping

class Rom:
    def __init__(self, path):
        self.data = open(path, 'rb').read()
        assert len(self.data) == 4 * 1024 * 1024, "expected the 4 MiB headerless ROM"

    def offset(self, a24):
        # HiROM, the same as LakeSnes cart_readHirom (4 MiB, no mirroring needed)
        bank, adr = a24 >> 16, a24 & 0xffff
        if bank in (0x7e, 0x7f):
            return None
        if bank >= 0xc0 or 0x40 <= bank < 0x7e or adr >= 0x8000:
            return ((bank & 0x3f) << 16) | adr
        return None

    def byte(self, a24):
        o = self.offset(a24)
        return None if o is None else self.data[o]

# ---------------------------------------------------------------- tracer

BRANCHES = {0x10, 0x30, 0x50, 0x70, 0x90, 0xb0, 0xd0, 0xf0}
STOPS = {0x00, 0x02, 0x40, 0x60, 0x6b, 0x6c, 0x7c, 0xdc, 0xdb, 0x42}  # no fallthrough


class Insn:
    __slots__ = ('a24', 'm', 'x', 'op', 'bytes', 'nm', 'nx', 'flagchk', 'succ')


def trace(rom, ops, seeds, out=None):
    """seeds: iterable of (a24, m, x, e, phpstack). Returns {(a24, key): Insn}."""
    out = {} if out is None else out
    work = list(seeds)
    while work:
        a24, m, x, e, php = work.pop()
        while True:
            key = (a24, m | (x << 1))
            if key in out:
                break
            op = rom.byte(a24)
            if op is None:
                break
            mnem, mode, _ = ops[op]
            n = operand_len(mode, m, x)
            bank = a24 & 0xff0000
            raw = [op]
            ok = True
            for i in range(1, n + 1):
                b = rom.byte(bank | ((a24 + i) & 0xffff))
                if b is None:
                    ok = False
                    break
                raw.append(b)
            if not ok:
                break
            ins = Insn()
            ins.a24, ins.m, ins.x, ins.op, ins.bytes = a24, m, x, op, raw
            nxt = bank | ((a24 + 1 + n) & 0xffff)
            nm, nx, ne, nphp = m, x, e, php
            ins.flagchk = False
            ins.succ = []
            if op == 0xc2:  # rep
                if not e:
                    nm = m & (0 if raw[1] & 0x20 else 1)
                    nx = x & (0 if raw[1] & 0x10 else 1)
                ins.flagchk = True
            elif op == 0xe2:  # sep
                nm = 1 if raw[1] & 0x20 else m
                nx = 1 if raw[1] & 0x10 else x
                ins.flagchk = True
            elif op == 0x08:  # php
                nphp = (php + ((m, x),))[-8:]
            elif op == 0x28:  # plp: guess the flags saved by the matching php
                ins.flagchk = True
                if php:
                    nm, nx = php[-1]
                    nphp = php[:-1]
                else:
                    nm = nx = None
            elif op == 0xfb:  # xce: guessed from the usual clc/sec; xce idiom
                ins.flagchk = True
                prev = out.get((bank | ((a24 - 1) & 0xffff), m | (x << 1)))
                if prev is not None and prev.op == 0x18:
                    ne, nm, nx = 0, m, x
                elif prev is not None and prev.op == 0x38:
                    ne, nm, nx = 1, 1, 1
                else:
                    nm = nx = None
            ins.nm, ins.nx = nm, nx
            out[key] = ins
            if nm is None:
                break
            # successors
            if op in BRANCHES or op == 0x80:
                off = raw[1] - 256 if raw[1] & 0x80 else raw[1]
                tgt = bank | ((a24 + 2 + off) & 0xffff)
                work.append((tgt, nm, nx, ne, nphp))
                ins.succ.append(tgt)
                if op == 0x80:
                    break
            elif op == 0x82:  # brl
                off = raw[1] | (raw[2] << 8)
                off = off - 65536 if off & 0x8000 else off
                tgt = bank | ((a24 + 3 + off) & 0xffff)
                work.append((tgt, nm, nx, ne, nphp))
                ins.succ.append(tgt)
                break
            elif op == 0x4c:  # jmp abs
                tgt = bank | raw[1] | (raw[2] << 8)
                work.append((tgt, nm, nx, ne, nphp))
                ins.succ.append(tgt)
                break
            elif op == 0x5c:  # jml abl
                tgt = raw[1] | (raw[2] << 8) | (raw[3] << 16)
                work.append((tgt, nm, nx, ne, ()))
                break
            elif op == 0x20:  # jsr abs
                work.append((bank | raw[1] | (raw[2] << 8), nm, nx, ne, ()))
            elif op == 0x22:  # jsl abl
                work.append((raw[1] | (raw[2] << 8) | (raw[3] << 16), nm, nx, ne, ()))
            elif op in STOPS:
                break
            a24, m, x, e, php = nxt, nm, nx, ne, nphp
    return out

# ---------------------------------------------------------------- emitter

ADR_RE = re.compile(r'cpu_adr(Dp|Dpx|Dpy|Idp|Idx|Idy|Idl|Ily|Sr|Isy|Abs|Abx|Aby|Abl|Alx|Imm)\(cpu, ')


def specialise(ins, body):
    """Rewrite one LakeSnes opcode body for a fixed address and operand bytes."""
    a24 = ins.a24
    bank = a24 & 0xff0000
    fa = [bank | ((a24 + i) & 0xffff) for i in range(len(ins.bytes) + 1)]
    ops = ins.bytes
    if ins.op == 0xfc:  # jsr iax pushes pc between its two operand fetches
        return ('rc_f8(cpu, 0x%06x, 0x%02x);\n'
                'cpu_pushWord(cpu, 0x%04x, false);\n'
                'rc_f8(cpu, 0x%06x, 0x%02x);\n'
                'cpu_idle(cpu);\n'
                'cpu->pc = cpu_readWord(cpu, 0x%06x | ((0x%04x + cpu->x) & 0xffff), 0x%06x | ((0x%04x + cpu->x + 1) & 0xffff), true);'
                % (fa[1], ops[1], (a24 + 2) & 0xffff, fa[2], ops[2], bank, ops[1] | (ops[2] << 8), bank, ops[1] | (ops[2] << 8)))
    if ins.op == 0x89:  # bit imm switches on m inside the body; m is known here
        if ins.m:
            return ('cpu_checkInt(cpu);\nuint8_t result = (cpu->a & 0xff) & rc_f8(cpu, 0x%06x, 0x%02x);\n'
                    'cpu->z = result == 0;' % (fa[1], ops[1]))
        return ('uint16_t result = cpu->a & rc_f16(cpu, 0x%06x, 0x%04x, true);\ncpu->z = result == 0;'
                % (fa[1], ops[1] | (ops[2] << 8)))
    if ins.op in BRANCHES or ins.op == 0x80:
        cond = re.search(r'cpu_doBranch\(cpu, (.*)\);', body).group(1)
        return 'rc_branch(cpu, %s, 0x%06x, %d);' % (cond, fa[1], ops[1] - 256 if ops[1] & 0x80 else ops[1])

    val = 0
    for i, b in enumerate(ops[1:]):
        val |= b << (8 * i)
    body = ADR_RE.sub(lambda m: 'rc_adr%s(cpu, 0x%06x, 0x%x, ' % (m.group(1), fa[1], val), body)
    pos = [1]

    def word(m):
        i = pos[0]
        pos[0] += 2
        return 'rc_f16(cpu, 0x%06x, 0x%04x, %s)' % (fa[i], ops[i] | (ops[i + 1] << 8), m.group(1))

    def byte(m):
        i = pos[0]
        pos[0] += 1
        return 'rc_f8(cpu, 0x%06x, 0x%02x)' % (fa[i], ops[i])

    body = re.sub(r'cpu_readOpcodeWord\(cpu, (true|false)\)|cpu_readOpcode\(cpu\)',
                  lambda m: word(m) if m.group(1) else byte(m), body)
    return body


def label(a24, key):
    return 'L_%04x_%d' % (a24 & 0xffff, key)


def emit(rom, ops, insns, outdir):
    os.makedirs(outdir, exist_ok=True)
    chunks = defaultdict(list)
    for (a24, key), ins in insns.items():
        chunks[a24 >> CHUNK_BITS].append(ins)
    banks = defaultdict(list)
    for c in chunks:
        banks[c >> (16 - CHUNK_BITS)].append(c)

    for bank, clist in sorted(banks.items()):
        lines = ['// generated by tools/recomp.py - do not edit', '#include "rc_rt.h"', '']
        for c in sorted(clist):
            members = sorted(chunks[c], key=lambda i: (i.a24, i.m | (i.x << 1)))
            have = {(i.a24, i.m | (i.x << 1)) for i in members}
            lines.append('bool rc_chunk_%04x(Cpu* cpu) {' % c)
            lines.append('  RC_ENTER();')
            lines.append('  switch(cpu->pc | (RC_KEY(cpu) << 16)) {')
            for i in members:
                k = i.m | (i.x << 1)
                lines.append('    case 0x%05x: goto %s;' % ((i.a24 & 0xffff) | (k << 16), label(i.a24, k)))
            lines.append('    default: return false;')
            lines.append('  }')
            for i in members:
                k = i.m | (i.x << 1)
                mnem, mode, body = ops[i.op]
                n = len(i.bytes) - 1
                bank24 = i.a24 & 0xff0000
                nxt = bank24 | ((i.a24 + 1 + n) & 0xffff)
                lines.append('%s: // %06x %-11s %s %s' % (label(i.a24, k), i.a24,
                             ' '.join('%02x' % b for b in i.bytes), mnem, mode))
                lines.append('  cpu->pc = 0x%04x;' % (nxt & 0xffff))
                lines.append('  rc_f8(cpu, 0x%06x, 0x%02x);' % (i.a24, i.op))
                lines.append('  {')
                for ln in specialise(i, body).split('\n'):
                    ln = ln.strip()
                    if ln:
                        lines.append('    ' + ln)
                lines.append('  }')
                lines.append('  RC_CHECK();')
                nk = None if i.nm is None else (i.nm | (i.nx << 1))
                if i.flagchk and nk is not None:
                    lines.append('  if(RC_KEY(cpu) != %d) return true;' % nk)

                def go(tgt):
                    if nk is not None and (tgt, nk) in have:
                        return 'goto %s;' % label(tgt, nk)
                    return 'return true;'
                op = i.op
                if op in BRANCHES or op in (0x80, 0x82, 0x4c):
                    for t in i.succ:
                        lines.append('  if(cpu->pc == 0x%04x) %s' % (t & 0xffff, go(t)))
                    if op in BRANCHES:
                        lines.append('  ' + go(nxt))
                    else:
                        lines.append('  return true;')
                elif op in (0x44, 0x54):  # block moves repeat in place
                    lines.append('  if(cpu->pc == 0x%04x) goto %s;' % (i.a24 & 0xffff, label(i.a24, k)))
                    lines.append('  ' + go(nxt))
                elif op in STOPS or op in (0x20, 0x22, 0x5c, 0xfc, 0xcb):
                    lines.append('  return true;')
                elif nk is None:
                    lines.append('  return true;')
                else:
                    lines.append('  ' + go(nxt))
            lines.append('}')
            lines.append('')
        with open(os.path.join(outdir, 'bank_%02x.c' % bank), 'w') as f:
            f.write('\n'.join(lines))

    # dispatch table
    t = ['// generated by tools/recomp.py - do not edit', '#include "rc_rt.h"', '']
    for c in sorted(chunks):
        t.append('bool rc_chunk_%04x(Cpu* cpu);' % c)
    t.append('')
    for bank, clist in sorted(banks.items()):
        t.append('static const RcChunkFn rc_bank_%02x[%d] = {' % (bank, 1 << (16 - CHUNK_BITS)))
        for c in sorted(clist):
            t.append('  [0x%02x] = rc_chunk_%04x,' % (c & ((1 << (16 - CHUNK_BITS)) - 1), c))
        t.append('};')
    t.append('')
    t.append('const RcChunkFn* const rc_banks[256] = {')
    for bank in sorted(banks):
        t.append('  [0x%02x] = rc_bank_%02x,' % (bank, bank))
    t.append('};')
    t.append('const int rc_insn_count = %d;' % len(insns))
    with open(os.path.join(outdir, 'table.c'), 'w') as f:
        f.write('\n'.join(t) + '\n')
    return chunks, banks


RC_FETCH = '''
// ---- recompiler fetch helpers: same bus cycles as cpu_readOpcode, known values
static inline uint32_t rc_fa(uint32_t fa, int i) { return (fa & 0xff0000) | ((fa + i) & 0xffff); }
static inline uint8_t rc_f8(Cpu* cpu, uint32_t fa, uint8_t v) { cpu_read(cpu, fa); return v; }
static inline uint16_t rc_f16(Cpu* cpu, uint32_t fa, uint16_t v, bool intCheck) {
  cpu_read(cpu, fa);
  if(intCheck) cpu_checkInt(cpu);
  cpu_read(cpu, rc_fa(fa, 1));
  return v;
}
static inline void rc_branch(Cpu* cpu, bool check, uint32_t fa, int8_t off) {
  if(!check) cpu_checkInt(cpu);
  cpu_read(cpu, fa);
  if(check) {
    cpu_checkInt(cpu);
    cpu_idle(cpu); // taken branch: 1 extra cycle
    cpu->pc += off;
  }
}
static inline uint32_t rc_adrImm(Cpu* cpu, uint32_t fa, uint32_t v, uint32_t* low, bool xFlag) {
  (void) v;
  *low = fa;
  if((xFlag && cpu->xf) || (!xFlag && cpu->mf)) return 0;
  return rc_fa(fa, 1);
}
'''


def make_rc_adr(helpers):
    """Constant-operand copies of the LakeSnes addressing-mode helpers."""
    out = []
    for m in re.finditer(r'static uint32_t cpu_adr(\w+)\(Cpu\* cpu, uint32_t\* low(, bool write)?\) \{\n(.*?)\n\}\n', helpers, re.S):
        name, extra, body = m.group(1), m.group(2) or '', m.group(3)
        if name == 'Imm':
            continue
        had_word = 'cpu_readOpcodeWord' in body
        body = body.replace('cpu_readOpcodeWord(cpu, false)', 'rc_f16(cpu, fa, v & 0xffff, false)')
        body = body.replace('cpu_readOpcode(cpu)', 'rc_f8(cpu, rc_fa(fa, 2), v >> 16)' if had_word else 'rc_f8(cpu, fa, v)')
        assert 'cpu_readOpcode' not in body and 'cpu->pc' not in body, name
        out.append('static inline uint32_t rc_adr%s(Cpu* cpu, uint32_t fa, uint32_t v, uint32_t* low%s) {\n%s\n}\n'
                   % (name, extra, body))
    assert len(out) == 15, len(out)
    return '\n'.join(out)


def write_helpers(helpers, outdir):
    h = helpers.replace('\nstatic ', '\nstatic inline ')
    h = 'static inline ' + h[len('static '):]
    with open(os.path.join(outdir, 'rc_helpers.h'), 'w') as f:
        f.write('// generated from third_party/LakeSnes/snes/cpu.c (MIT) by tools/recomp.py\n')
        f.write('#pragma once\n#include <stdint.h>\n#include <stdbool.h>\n#include "cpu.h"\n\n')
        f.write(h)
        f.write(RC_FETCH)
        f.write('\n' + make_rc_adr(helpers))


def load_coverage(paths):
    seeds = set()
    for p in paths:
        for ln in open(p):
            parts = ln.split()
            if len(parts) >= 2:
                seeds.add((int(parts[0], 16), int(parts[1])))  # mxe = m | x << 1 | e << 2
    return seeds


def main():
    rom = Rom(sys.argv[1])
    import hashlib
    if hashlib.sha256(rom.data).hexdigest() != ROM_SHA256:
        sys.exit('ROM is not Ultimate Mortal Kombat 3 (USA) (headerless)')
    outdir = sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    ops, helpers = parse_cpu_c()
    write_helpers(helpers, outdir)

    seeds = []
    # reset starts in emulation mode; interrupts keep whatever m/x were active
    seeds.append((0x00 << 16 | rom.data[0xfffc] | rom.data[0xfffd] << 8, 1, 1, 1, ()))
    for vec in (0xffea, 0xffee, 0xffe6, 0xffe4, 0xfffa, 0xfffe):
        a = rom.data[vec] | (rom.data[vec + 1] << 8)
        for m in (0, 1):
            for x in (0, 1):
                seeds.append((a, m, x, 0, ()))
    cov = load_coverage(sys.argv[3:])
    for a24, mxe in cov:
        seeds.append((a24, mxe & 1, (mxe >> 1) & 1, mxe >> 2, ()))
    insns = trace(rom, ops, seeds)
    n_direct = len(insns)
    # follow jmp/jsr (abs,x) tables until nothing new turns up
    done = set()
    while True:
        new = jump_table_seeds(rom, insns, done)
        if not new:
            break
        trace(rom, ops, new, insns)
    chunks, banks = emit(rom, ops, insns, outdir)
    print('instructions: %d (%d from vectors+coverage, %d via jump tables)  chunks: %d  banks: %d  coverage seeds: %d'
          % (len(insns), n_direct, len(insns) - n_direct, len(chunks), len(banks), len(cov)))


def jump_table_seeds(rom, insns, done):
    """Targets of jmp (abs,x) / jsr (abs,x) tables, read while entries look like code."""
    seeds = []
    for (a24, key), ins in list(insns.items()):
        if ins.op not in (0x7c, 0xfc) or (a24, key) in done:
            continue
        done.add((a24, key))
        bank = a24 & 0xff0000
        base = ins.bytes[1] | (ins.bytes[2] << 8)
        for i in range(128):
            lo = rom.byte(bank | ((base + 2 * i) & 0xffff))
            hi = rom.byte(bank | ((base + 2 * i + 1) & 0xffff))
            if lo is None or hi is None:
                break
            tgt = bank | lo | (hi << 8)
            if (hi << 8 | lo) < 0x8000 or rom.byte(tgt) is None:
                break
            if (tgt, key) not in insns:
                seeds.append((tgt, ins.m, ins.x, 0, ()))
    return seeds


if __name__ == '__main__':
    main()
