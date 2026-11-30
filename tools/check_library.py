#!/usr/bin/env python3
"""
Regression test of the MultiStage generator over the built-in S-boxes.

For every S-box in sbox_library.h (or the ones named with --only) it
  1. runs the generator,
  2. runs the independent checker tools/check_design.py on the generated Verilog
     (function, non-completeness, probing security of every compression XOR, output form),
  3. optionally (--sim N) simulates the generated testbench with Icarus Verilog for all S-boxes
     with at most N input bits; --count C limits the simulation to the first C shared inputs.

Usage:  python3 tools/check_library.py [--generator ./multistage] [--only AES,Midori] [--sim 6] [--count 256]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from check_design import check   # noqa: E402


def library(path):
    text = open(path).read()
    tables = {m.group(1): [int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]+', m.group(2))]
              for m in re.finditer(r'static const uint8_t SBOX_(\w+)\[\d+\] = \{([^}]*)\};', text)}
    entries = re.findall(r'\{\s*"(\w+)",\s*(\d+),\s*(\d+),\s*"[^"]*",\s*SBOX_(\w+)\s*\}', text)
    return [(name, int(n), int(k), tables[var]) for name, n, k, var in entries]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--generator', default=os.path.join(HERE, '..', 'multistage'))
    ap.add_argument('--library', default=os.path.join(HERE, '..', 'sbox_library.h'))
    ap.add_argument('--only', help='comma-separated S-box names')
    ap.add_argument('--sim', type=int, default=0, help='simulate S-boxes with at most this many input bits')
    ap.add_argument('--count', type=int, help='number of shared inputs per simulation (default: all)')
    ap.add_argument('--keep', help='keep the generated designs in this directory')
    a = ap.parse_args()

    sboxes = library(a.library)
    if a.only:
        wanted = a.only.split(',')
        sboxes = [s for s in sboxes if s[0] in wanted]
        missing = set(wanted) - {s[0] for s in sboxes}
        if missing:
            sys.exit('unknown S-box(es): %s' % ', '.join(sorted(missing)))
    sim_skipped = bool(a.sim) and not (shutil.which('iverilog') and shutil.which('vvp'))
    if sim_skipped:
        print('Warning - Simulation Skipped: --sim needs Icarus Verilog', flush=True)
        a.sim = 0

    work = a.keep or tempfile.mkdtemp(prefix='multistage_')
    failures, t0 = [], time.time()
    for name, n, k, lut in sboxes:
        d = os.path.join(work, name)
        status = []
        try:
            subprocess.run([a.generator, '--sbox', name, '-o', d], check=True, stdout=subprocess.DEVNULL)
            _, _, probes = check(d, name, lut)
            status.append('check OK (%d XOR probes)' % probes)
            if n <= a.sim:
                files = ['%s_Sbox_tb.v' % name, '%s_SBOX.v' % name, '%s_NF_CF.v' % name]
                subprocess.run(['iverilog', '-g2001', '-o', 'sim'] + files, cwd=d, check=True)
                out = subprocess.run(['vvp', '-n', 'sim'] + (['+count=%d' % a.count] if a.count else []),
                                     cwd=d, capture_output=True, text=True).stdout
                line = next((l for l in out.splitlines() if 'PASS' in l or 'FAIL' in l), 'no result')
                if 'PASS' not in line:
                    raise AssertionError('simulation: ' + line)
                status.append('simulation PASS (%s)' % re.search(r'(\d+ of \d+)', line).group(1))
        except (AssertionError, subprocess.CalledProcessError) as e:
            failures.append(name)
            status.append('FAIL: %s' % e)
        print('%-14s n=%d k=%d  %s' % (name, n, k, ', '.join(status)), flush=True)

    if not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    print('\n%d S-boxes in %.0f s: %s%s' % (len(sboxes), time.time() - t0,
                                           'all passed' if not failures else 'FAILED: ' + ', '.join(failures),
                                           ' (checker only; simulation skipped)' if sim_skipped else ''))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
