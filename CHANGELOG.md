# Changelog

All notable changes to this project are documented in this file.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [2.0.0] — 2026-11-30

### Added

- `multistage.cpp`: one generator for any function with n = 2 … 8 input bits and k ≤ n output bits (replaces the two size-specific v1 programs).
- Built-in library of 90 S-boxes (3 to 8 bits), including AES, PRINCE and its inverse, Midori, Skinny (4- and 8-bit), GIFT, PRESENT, Keccak χ, Ascon, the DES S-boxes (6 → 4 bits) and MISTY1 S7; alternative names accepted (e.g. `CRAFT` → Midori). `--list` shows them.
- S-boxes given as a look-up table: `--lut`, `--lut-file`, decimal input with `--dec`; the number of input and output bits is derived from the table and can be checked with `-n` and `-k`. Entries are separated by spaces, commas or line breaks; a table with one hex digit per entry must be a single unbroken string, and a wrapped table of this form is rejected. The tool prints n → k and the parsed table, which should be checked.
- Automatic analysis: algebraic normal form, algebraic degree (per output bit and overall), monomial counts, register stages, flip-flop and gate counts as written; `-v` also prints all component functions.
- Generated top level and testbench for every S-box size (in v1 only the 4-bit generator wrote them).
- Generated testbench: tests all 2^(2n) input sharings with one input per clock cycle, checks the output value and the output mask share, compares the ANF with the look-up table, prints one PASS/FAIL summary; `+first=` and `+count=` select a range of inputs.
- Interactive mode when the program is started without arguments: a built-in S-box (by name or number) or a typed look-up table, then the module name and the output directory. In this mode only, the program waits for Enter before it exits, also after an error.
- `examples/v2/`: generated designs for PRINCE, PRINCE⁻¹ (the S-box masked in the paper), Midori, Skinny (4-bit S-box of Skinny-64), Keccak χ and AES.
- `tools/check_design.py`: independent check of a generated design (correctness, non-completeness, probing security of every compression XOR, output form) over all inputs.
- `tools/check_library.py` and `make test`: regression over all built-in S-boxes, with Icarus Verilog simulation of the S-boxes with up to 6 input bits. Without Icarus Verilog, a warning is printed, only the checker runs, and the summary says that the simulation was skipped.
- `tools/make_library.py` and `make library`: rebuilds `sbox_library.h` from public sources (SageMath, RFC 2994).
- `.gitattributes`: the repository stores text files with LF line endings.
- `CITATION.cff`: citation metadata for GitHub's "Cite this repository" button; the preferred citation is the paper.

### Changed

- **Breaking:** the component-function file and module are named `<name>_NF_CF.v` / `<name>_NF_CF` (v1: `<name>_NF_CF_stage0.v` / `<name>_NF_CF_stage0`).
- **Breaking:** the last compression stage is registered inside `<name>_SBOX.v`, so every generated design has a latency of n + 1 clock cycles (the v1 AES top level had 8 cycles and needed an external register).
- Generated top level: the generate variables are named `coord_idx` (coordinate function) and `comp_i` (component function) instead of `k` and `i`, and the hierarchical path of the component-function instances is `Coordinate[k].Component[i].CF_stage0_Inst` (v1: `<unnamed>[k].Inst[i].CF_State0_Inst`; the outer generate block has no name, so each tool chooses one, e.g. `genblk1`). Synthesis or verification scripts that refer to v1 instance paths must be updated.
- The output directory (`./auto_generation` by default, `-o` to change) is created automatically.
- Portable C++11 with directory creation for both Windows and POSIX systems; no `conio.h` or `stdafx.h` needed (tested with g++ 13 on Linux and MinGW.org GCC 6.3.0 on Windows).
- The v1 example Verilog moved to `examples/v1/`; `auto_generation/` is now only the default output folder and is ignored by git.

### Removed

- The v1 generators (`Automated_First-Order_Masked_Generation_of_4-bit_S-boxes.cpp`, `Automated_First-Order_Masked_Generation_of_AES_S-box.c`, `stdafx.h`); they remain available under tag `v1.0`.

### Fixed

Bugs in the v1 generators (the v1.0 example Verilog files were corrected by hand before publication):

- 4-bit generator: `get_ANF` allocated n instead of 2ⁿ entries (heap corruption; crash on Linux).
- 4-bit generator: the component-function file was written before the output folder was created (crash on the first run in a fresh checkout).
- 4-bit generator: file-name buffers were sized with `sizeof` of a pointer, overflowing for S-box names longer than 8 characters.
- Both generators: the generated module was named `NF_CF_stage0`, while the top level instantiates `<name>_NF_CF_stage0`.
- 4-bit generator: the testbench reference model used `+` instead of `^`; in Verilog `+` binds tighter than `&`, so the reference was wrong.
- AES generator: `#include "conio.h"` prevented building outside Windows.

Bug in the v1.0 example Verilog:

- `examples/v1/AESSbox_tb.v`: the inputs were held for 70 ns (7 clock cycles), shorter than the 8-cycle latency of `AES_SBOX.v`, and the reference slice was `Sbox[S_in*4 +: 4]` instead of `Sbox[S_in*8 +: 8]`. The inputs are now held for 80 ns. This is the only file in `examples/v1/` that differs from `v1.0`.

## [1.0] — 2026-11-19

### Added

- Original generator for 4-bit S-boxes (C++) and for the AES S-box (C).
- Generated example Verilog for Midori, PRINCE, Skinny and the AES S-box.

[2.0.0]: https://github.com/KULeuven-COSIC/MultiStage_Uniformity/compare/v1.0...v2.0.0
[1.0]: https://github.com/KULeuven-COSIC/MultiStage_Uniformity/releases/tag/v1.0
