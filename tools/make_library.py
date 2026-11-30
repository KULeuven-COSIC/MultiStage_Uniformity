#!/usr/bin/env python3
"""
Regenerates sbox_library.h, the built-in S-boxes of the MultiStage generator.

The tables are not typed by hand. They are taken from
  - the SageMath S-box collection (src/sage/crypto/sboxes.py), downloaded and parsed (not executed),
  - RFC 2994 for MISTY1 S7,
and some are computed: Keccak/Xoodoo chi, the inverse S-boxes and the 6-to-4-bit DES S-boxes.
The AES table is checked against a direct computation.

Usage:  python3 tools/make_library.py [output file, default: sbox_library.h]
"""
import ast
import re
import sys
import urllib.request

SAGE_URL = 'https://raw.githubusercontent.com/sagemath/sage/develop/src/sage/crypto/sboxes.py'
RFC_URL = 'https://www.rfc-editor.org/rfc/rfc2994.txt'


def fetch(url):
    with urllib.request.urlopen(url) as r:
        return r.read().decode('utf-8')


def sage_tables(src):
    tables, aliases = {}, {}
    for node in ast.parse(src).body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name, v = node.targets[0].id, node.value
            if isinstance(v, ast.Call) and getattr(v.func, 'id', None) == 'SBox':
                try:
                    args = [ast.literal_eval(a) for a in v.args]
                except ValueError:
                    continue
                tables[name] = list(args[0]) if len(args) == 1 and isinstance(args[0], (list, tuple)) else list(args)
            elif isinstance(v, ast.Name):
                aliases[name] = v.id
    for a, b in aliases.items():
        if b in tables:
            tables[a] = tables[b]
    return tables


def misty_s7(rfc):
    blk = rfc[rfc.index('S7TABLE:\n'):rfc.index('S9TABLE:\n')]
    s7 = [int(h, 16) for line in blk.splitlines() if re.match(r'\s+[0-7]0:', line) for h in line.split(':')[1].split()]
    assert sorted(s7) == list(range(128))
    return s7


def aes_reference():
    def gmul(a, b):
        r = 0
        for _ in range(8):
            if b & 1: r ^= a
            a <<= 1
            if a & 0x100: a ^= 0x11b
            b >>= 1
        return r
    def inv(a):
        return 0 if a == 0 else next(b for b in range(1, 256) if gmul(a, b) == 1)
    out = []
    for x in range(256):
        y, r = inv(x), 0
        for i in range(8):
            r |= (((y >> i) ^ (y >> ((i + 4) % 8)) ^ (y >> ((i + 5) % 8)) ^ (y >> ((i + 6) % 8))
                   ^ (y >> ((i + 7) % 8)) ^ (0x63 >> i)) & 1) << i
        out.append(r)
    return out


def inverse(t):
    r = [0] * len(t)
    for i, v in enumerate(t):
        r[v] = i
    return r


def chi(n):   # y_i = x_i ^ (~x_{i+1} & x_{i+2}); bit i of the index is x_i
    out = []
    for x in range(1 << n):
        b = [(x >> i) & 1 for i in range(n)]
        out.append(sum((b[i] ^ ((1 ^ b[(i + 1) % n]) & b[(i + 2) % n])) << i for i in range(n)))
    return out


def main():
    out_file = sys.argv[1] if len(sys.argv) > 1 else 'sbox_library.h'
    T = sage_tables(fetch(SAGE_URL))
    S7 = misty_s7(fetch(RFC_URL))
    assert T['AES'] == aes_reference(), 'AES table differs from the computed one'

    def des(i):   # 6 -> 4 bits: row = (b5 b0), column = (b4 b3 b2 b1)
        rows = [T['DES_S%d_%d' % (i, r)] for r in (1, 2, 3, 4)]
        return [rows[((x >> 5) & 1) << 1 | (x & 1)][(x >> 1) & 0xf] for x in range(64)]
    assert des(1)[0b011011] == 0b0101

    L = []
    def add(name, n, k, info, t):
        t = list(t)
        assert len(t) == 1 << n and max(t) < (1 << k) and name not in [e[0] for e in L], name
        L.append((name, n, k, info, t))

    add('PRINTcipher', 3, 3, 'PRINTcipher', T['PRINTcipher'])
    add('SEA', 3, 3, 'SEA', T['SEA'])
    add('Pyjamask3', 3, 3, 'Pyjamask-96', T['Pyjamask_3'])
    add('Xoodoo', 3, 3, 'Xoodoo chi (3-bit)', chi(3))
    add('Midori', 4, 4, 'Midori Sb0 (also MANTIS, CRAFT, WARP)', T['Midori_Sb0'])
    add('Midori_Sb1', 4, 4, 'Midori Sb1', T['Midori_Sb1'])
    add('PRINCE', 4, 4, 'PRINCE', T['PRINCE'])
    add('PRINCE_inv', 4, 4, 'PRINCE, inverse S-box', inverse(T['PRINCE']))
    add('Skinny', 4, 4, 'SKINNY 4-bit S-box (SKINNY-64)', T['SKINNY_4'])
    add('GIFT', 4, 4, 'GIFT', T['GIFT'])
    add('PRESENT', 4, 4, 'PRESENT (also PHOTON, LED)', T['PRESENT'])
    add('PRIDE', 4, 4, 'PRIDE', T['Pride'])
    add('Rectangle', 4, 4, 'RECTANGLE', T['Rectangle'])
    add('Piccolo', 4, 4, 'Piccolo', T['Piccolo'])
    add('TWINE', 4, 4, 'TWINE', T['TWINE'])
    add('KLEIN', 4, 4, 'KLEIN', T['KLEIN'])
    add('Noekeon', 4, 4, 'Noekeon', T['Noekeon'])
    add('Pyjamask4', 4, 4, 'Pyjamask-128', T['Pyjamask_4'])
    add('KNOT', 4, 4, 'KNOT', T['KNOT'])
    add('Spongent', 4, 4, 'SPONGENT (also Elephant)', T['Elephant'])
    add('Spook', 4, 4, 'Spook (Clyde / Shadow)', T['Spook'])
    add('LBlock_S0', 4, 4, 'LBlock s0', T['LBlock_0'])
    add('MIBS', 4, 4, 'MIBS', T['MIBS'])
    for i in range(8):
        add('Serpent_S%d' % i, 4, 4, 'Serpent S%d' % i, T['SERPENT_S%d' % i])
    for i in range(3):
        add('QARMA_sigma%d' % i, 4, 4, 'QARMA sigma%d' % i, T['Qarma_sigma%d' % i])
    add('Saturnin_S0', 4, 4, 'Saturnin sigma0', T['SATURNIN_0'])
    add('Saturnin_S1', 4, 4, 'Saturnin sigma1', T['SATURNIN_1'])
    add('Class301', 4, 4, 'Class 301 representative (table from the original 4-bit tool)',
        [0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x8, 0x9, 0x6, 0x7, 0xC, 0xD, 0xE, 0xF, 0xB, 0xA])
    add('Identity', 4, 4, 'Identity on 4 bits (linear; debugging aid)', range(16))
    add('Keccak', 5, 5, 'Keccak / SHA-3 chi (5-bit)', chi(5))
    add('Ascon', 5, 5, 'Ascon (also ISAP)', T['Ascon'])
    add('Fides5', 5, 5, 'FIDES-80 (5-bit, APN)', T['Fides_5'])
    add('SC2000_5', 5, 5, 'SC2000 S5', T['SC2000_5'])
    add('Shamash', 5, 5, 'Shamash', T['Shamash'])
    add('SYCON', 5, 5, 'SYCON', T['SYCON'])
    add('DryGASCON128', 5, 5, 'DryGASCON128', T['DryGASCON128'])
    add('Fides6', 6, 6, 'FIDES-96 (6-bit, APN)', T['Fides_6'])
    add('APN6', 6, 6, 'Dillon APN permutation on 6 bits', T['APN_6'])
    add('SC2000_6', 6, 6, 'SC2000 S6', T['SC2000_6'])
    for i in range(1, 9):
        add('DES_S%d' % i, 6, 4, 'DES S%d (6 -> 4 bits; row = bits 5 and 0, column = bits 4..1)' % i, des(i))
    add('MISTY1_S7', 7, 7, 'MISTY1 S7 (RFC 2994)', S7)
    add('WAGE', 7, 7, 'WAGE', T['WAGE'])
    add('AES', 8, 8, 'AES / Rijndael', T['AES'])
    add('AES_inv', 8, 8, 'AES, inverse S-box', inverse(T['AES']))
    for name, key, info in [
            ('SM4', 'SMS4', 'SM4 (SMS4)'), ('Camellia', 'Camellia', 'Camellia s1'), ('ARIA_S2', 'ARIA_s2', 'ARIA S2'),
            ('CLEFIA_S0', 'CLEFIA_S0', 'CLEFIA S0'), ('CLEFIA_S1', 'CLEFIA_S1', 'CLEFIA S1'),
            ('Kuznyechik', 'Kuznyechik', 'Kuznyechik / Streebog pi'),
            ('Skinny8', 'SKINNY_8', 'SKINNY 8-bit S-box (SKINNY-128, Romulus)'), ('Skipjack', 'Skipjack', 'Skipjack F-table'),
            ('Whirlpool', 'Whirlpool', 'Whirlpool'), ('Anubis', 'Anubis', 'Anubis'), ('Khazad', 'Khazad', 'Khazad'),
            ('Zorro', 'Zorro', 'Zorro'), ('Fantomas', 'Fantomas', 'Fantomas'), ('Scream', 'Scream', 'Scream'),
            ('iScream', 'iScream', 'iScream'), ('BelT', 'BelT', 'BelT'), ('Kalyna_pi0', 'Kalyna_pi0', 'Kalyna pi0'),
            ('Twofish_q0', 'Twofish_p0', 'Twofish q0'), ('Twofish_q1', 'Twofish_p1', 'Twofish q1'),
            ('SEED_S0', 'SEED_S0', 'SEED S0'), ('SEED_S1', 'SEED_S1', 'SEED S1'), ('ZUC_S0', 'ZUC_S0', 'ZUC S0'),
            ('ZUC_S1', 'ZUC_S1', 'ZUC S1'), ('SNOW3G_SQ', 'SNOW_3G_sq', 'SNOW 3G S_Q'), ('Iceberg', 'Iceberg', 'ICEBERG'),
            ('Picaro', 'Picaro', 'PICARO (non-bijective)'), ('FLY', 'FLY', 'FLY (Littlun)'),
            ('Lilliput', 'Lilliput_AE', 'Lilliput-AE'), ('E2', 'E2', 'E2'), ('SAFER', 'Safer', 'SAFER exponentiation table')]:
        add(name, 8, 8, info, T[key])

    ALIASES = [('Midori64', 'Midori'), ('Midori_Sb0', 'Midori'), ('MANTIS', 'Midori'), ('CRAFT', 'Midori'), ('WARP', 'Midori'),
               ('Skinny4', 'Skinny'), ('Skinny64', 'Skinny'), ('Skinny128', 'Skinny8'), ('Romulus', 'Skinny8'),
               ('PHOTON', 'PRESENT'), ('LED', 'PRESENT'), ('Elephant', 'Spongent'), ('Chi5', 'Keccak'), ('SHA3', 'Keccak'),
               ('Chi3', 'Xoodoo'), ('ISAP', 'Ascon'), ('Rijndael', 'AES'), ('SMS4', 'SM4'), ('Streebog', 'Kuznyechik'),
               ('Identity4', 'Identity'), ('Dillon', 'APN6'), ('MISTY_S7', 'MISTY1_S7'), ('PRINCE_inverse', 'PRINCE_inv'),
               ('AES_inverse', 'AES_inv')]
    names = [e[0] for e in L]
    for a, b in ALIASES:
        assert b in names and a not in names, (a, b)

    o = ['''/*
 * sbox_library.h -- built-in S-box look-up tables for the MultiStage masking generator.
 *
 * Convention: entry x of a table is S(x); bit 0 (LSB) of x is input bit 'a', bit 1 is 'b', ...;
 * bit 0 of S(x) is output coordinate 0.  A table has 2^n entries, each below 2^k (k <= n).
 *
 * This file is generated by tools/make_library.py; to add an S-box, add it there (or, for a
 * quick local change, define its table below and add one line to BUILTIN_SBOXES).
 * The tables were not typed by hand: they were extracted from the SageMath S-box collection
 * (sage.crypto.sboxes), except for
 *   - MISTY1_S7, parsed from RFC 2994,
 *   - Keccak and Xoodoo (chi), the inverse S-boxes and the 6-to-4-bit DES S-boxes, which are computed,
 *   - Class301 and Identity, taken from the original 4-bit version of this tool.
 * The AES table was additionally checked against a direct computation (inversion in GF(2^8) + affine map).
 */

#ifndef SBOX_LIBRARY_H
#define SBOX_LIBRARY_H

#include <stdint.h>
#include <stddef.h>

struct BuiltinSbox {
\tconst char*    name;\t// also the default prefix of the generated files and modules
\tint            n;\t\t// number of input bits
\tint            k;\t\t// number of output bits (k <= n)
\tconst char*    info;\t// short description shown by --list
\tconst uint8_t* lut;\t// 2^n entries
};

struct SboxAlias {
\tconst char* alias;
\tconst char* name;
};
''']
    for name, n, k, info, t in L:
        w = 1 if k <= 4 else 2
        o.append('static const uint8_t SBOX_%s[%d] = {' % (name, len(t)))
        for i in range(0, len(t), 16):
            o.append('\t' + ' '.join('0x%0*x,' % (w, v) for v in t[i:i + 16]))
        o[-1] = o[-1].rstrip(',')
        o.append('};')
    o.append('')
    o.append('static const BuiltinSbox BUILTIN_SBOXES[] = {')
    for name, n, k, info, t in L:
        o.append('\t{ %-16s %d, %d, %-70s SBOX_%s },' % ('"%s",' % name, n, k, '"%s",' % info, name))
    o.append('};')
    o.append('static const size_t NUM_BUILTIN_SBOXES = sizeof(BUILTIN_SBOXES) / sizeof(BUILTIN_SBOXES[0]);')
    o.append('')
    o.append('/* Alternative names accepted by --sbox (the comparison ignores case, \'_\' and \'-\'). */')
    o.append('static const SboxAlias SBOX_ALIASES[] = {')
    for a, b in ALIASES:
        o.append('\t{ %-18s "%s" },' % ('"%s",' % a, b))
    o.append('};')
    o.append('static const size_t NUM_SBOX_ALIASES = sizeof(SBOX_ALIASES) / sizeof(SBOX_ALIASES[0]);')
    o.append('')
    o.append('#endif /* SBOX_LIBRARY_H */')
    open(out_file, 'w').write('\n'.join(o) + '\n')
    print('%s: %d S-boxes' % (out_file, len(L)))


if __name__ == '__main__':
    main()
