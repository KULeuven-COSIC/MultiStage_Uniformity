#!/usr/bin/env python3
"""
Independent check of a design written by the MultiStage generator.

It does not share code with the generator: it parses the generated Verilog (XXX_NF_CF.v and
XXX_SBOX.v) and verifies exhaustively, over all 2^(2n) pairs of input shares,

  1. correctness and output form:  XOR of all component functions of output bit c equals
     S(in1 ^ in2)[c] ^ mask_c, and out2 takes k distinct bits of in1 (=> uniform output sharing);
  2. non-completeness of stage 0:  every component function reads at most one share per input bit;
  3. first-order glitch-extended probing security of the compression:  a probe on any XOR gate of
     any compression stage sees both of its (registered) operands. Their joint distribution over
     the input masks must not depend on the unmasked input x.

Together with (2), (3) covers every first-order glitch-extended probe position in the S-box,
assuming a uniform input sharing that comes from registers.

Usage:  check_design.py <directory> <name> <table as comma-separated hex values>
"""
import re
import sys
import numpy as np


def parse_design(directory, name):
    nf = open('%s/%s_NF_CF.v' % (directory, name)).read()
    top = open('%s/%s_SBOX.v' % (directory, name)).read()

    n = int(re.search(r'input\s+\[(\d+):0\]\s+in1', top).group(1)) + 1
    k = int(re.search(r'output\s+\[(\d+):0\]\s+out1', top).group(1)) + 1
    mask = [int(v) for v in re.findall(r'in1\[(\d+)\]', re.search(r'Mask_In\s*=\s*\{([^}]*)\}', top).group(1))]
    mask.reverse()                                   # mask[c] = index of the in1 bit that is out2[c]
    assert len(mask) == k

    # the compression must add the pairs (2j, 2j+1) of the previous stage, stage after stage
    for s in range(1, n):
        assert re.search(r'CF_stage%d_Reg\[r\]\[j\] <= CF_stage%d_Reg\[r\]\[2\*j\] \^ CF_stage%d_Reg\[r\]\[2\*j\+1\];' % (s, s - 1, s - 1), top), s
    assert re.search(r'CF_stage%d_Reg\[r\] <= CF_stage%d_Reg\[r\]\[0\] \^ CF_stage%d_Reg\[r\]\[1\];' % (n, n - 1, n - 1), top)
    assert re.search(r'assign out1 = CF_stage%d_Reg;' % n, top) and re.search(r'assign out2 = Mask_Reg\[%d\];' % n, top)

    # component functions: funcs[c][i] = (constant, list of terms), a term = list of (variable, share)
    funcs = [dict() for _ in range(k)]
    c = i = None
    for line in nf.splitlines():
        m = re.search(r'CoordinateFunction == (\d+)', line)
        if m: c = int(m.group(1))
        m = re.search(r'ComponentFunction == (\d+)', line)
        if m: i = int(m.group(1))
        m = re.search(r'assign q = (.*);', line)
        if m:
            const, terms = 0, []
            for t in m.group(1).split('^'):
                t = t.strip()
                if t == "1'b1": const ^= 1
                elif t == "1'b0": pass
                else:
                    lits = [re.fullmatch(r'([a-h])\[([01])\]', l.strip()) for l in t.split('&')]
                    assert all(lits), t
                    terms.append([(ord(l.group(1)) - ord('a'), int(l.group(2))) for l in lits])
            assert i not in funcs[c]
            funcs[c][i] = (const, terms)
    assert all(sorted(f) == list(range(1 << n)) for f in funcs), 'missing component functions'
    return n, k, mask, funcs


def check(directory, name, lut):
    n, k, mask, funcs = parse_design(directory, name)
    assert len(lut) == 1 << n and max(lut) < (1 << k)
    size = 1 << (2 * n)
    full = (1 << size) - 1

    # All share assignments, ordered so that the 2^n maskings of one unmasked input x are adjacent:
    # position x * 2^n + m  <->  in1 = m, in2 = x ^ m.  A signal is one big integer (bit = position).
    pos = np.arange(size, dtype=np.int64)
    x, m = pos >> n, pos & ((1 << n) - 1)
    def pack(bits):
        return int.from_bytes(np.packbits(bits.astype(np.uint8), bitorder='little').tobytes(), 'little')
    share = [[pack((m >> v) & 1), pack(((x ^ m) >> v) & 1)] for v in range(n)]
    lut = np.array(lut, dtype=np.int64)

    def counts_per_secret(sig):                      # number of maskings with sig = 1, for every x
        bits = np.unpackbits(np.frombuffer(sig.to_bytes(size // 8, 'little'), dtype=np.uint8), bitorder='little')
        return bits.reshape(1 << n, 1 << n).sum(axis=1)

    assert len(set(mask)) == k, 'output mask bits are not distinct'
    probes = 0
    for c in range(k):
        stage = []
        for i in range(1 << n):
            const, terms = funcs[c][i]
            used = {}
            value = full if const else 0
            for term in terms:
                t = full
                for v, s in term:
                    assert used.setdefault(v, s) == s, 'out[%d], component %d reads both shares of %s' % (c, i, 'abcdefgh'[v])
                    t &= share[v][s]
                value ^= t
            stage.append(value)

        while len(stage) > 1:                        # one compression stage
            nxt = []
            for j in range(0, len(stage), 2):
                y, z = stage[j], stage[j + 1]
                for sig in (y & z, y & ~z & full, ~y & z & full):
                    cnt = counts_per_secret(sig)
                    assert (cnt == cnt[0]).all(), 'out[%d]: operands of a compression XOR leak (stage size %d, pair %d)' % (c, len(stage), j)
                probes += 1
                nxt.append(y ^ z)
            stage = nxt

        expected = pack(((lut[x] >> c) & 1) ^ ((m >> mask[c]) & 1))
        assert stage[0] == expected, 'out[%d] is functionally wrong' % c
    return n, k, probes


if __name__ == '__main__':
    directory, name = sys.argv[1], sys.argv[2]
    table = [int(v, 16) for v in sys.argv[3].split(',')]
    n, k, probes = check(directory, name, table)
    print('%-14s n=%d k=%d  function OK, non-complete, uniform output form, %d XOR probes secure' % (name, n, k, probes))
