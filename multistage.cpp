/*
 * MultiStage masking generator
 * ============================
 *
 * Automated generation of first-order secure, two-share hardware maskings that need no fresh
 * randomness, for arbitrary functions with n input bits and k <= n output bits. Implements
 *
 *   A. Ovchinnikov, A. Rezaei Shahmirzadi, S. Dhooghe:
 *   "Uniform Sharing in Multiple Stages: NullFresh for Arbitrary Functions",
 *   IACR TCHES 2026(2), https://doi.org/10.46586/tches.v2026.i2.893-927
 *
 * For an S-box named XXX, the tool writes three Verilog files:
 *
 *   XXX_NF_CF.v     stage 0: the 2^n non-complete component functions of every output bit
 *   XXX_SBOX.v      top level: instantiates the component functions, registers them and
 *                   compresses them pairwise, one input bit per register stage
 *   XXX_Sbox_tb.v   testbench: checks all 2^(2n) shared inputs against the unmasked S-box
 *
 * How the masking is built
 * ------------------------
 *   1. The look-up table is converted to its algebraic normal form (ANF).
 *   2. Every monomial of every output bit is shared directly: x = x0 ^ x1 is substituted for each
 *      of its variables and the product is expanded. Each of the resulting terms uses exactly one
 *      share per variable and goes to the component function selected by those share indices
 *      (the index bits of input bits that do not occur in the monomial are 0).
 *   3. Correction terms are added so that every compression step is glitch-extended probing
 *      secure: each intermediate value is masked with the first share of the input bit that was
 *      compressed last, and the final value with the first share of the last input bit.
 *   4. The 2^n component functions are registered and added pairwise in n register stages.
 *
 * The result is the uniform output sharing
 *
 *      out1[coord_idx] = S(in1 ^ in2)[coord_idx] ^ in1[(n - coord_idx) mod n],
 *      out2[coord_idx] = in1[(n - coord_idx) mod n],
 *
 * where in1 and in2 are the first and second input shares (x = in1 ^ in2 is the unmasked input)
 * and coord_idx is the output bit. The latency is n + 1 clock cycles;
 * the design is fully pipelined.
 *
 * Conventions
 * -----------
 *   - Input bits are called a, b, c, ... (a = bit 0 = LSB of the table index), at most 8 of them.
 *   - In Verilog every input bit is a 2-bit bus {x1, x0}: x[0] is its first and x[1] its second share.
 *   - Output bit coord_idx ("coordinate function" coord_idx) is bit coord_idx of the table entries.
 *   - Each coordinate function is split into 2^n component functions, identified by an n-bit
 *     index comp_i. Bit comp_ord of comp_i is the share index of the input bit with compression
 *     order comp_ord: comp_ord = 0 is compressed first, comp_ord = n-1 last. The assignment of
 *     input bits to compression orders is rotated per coordinate function; see var_position().
 *
 * Variable names: coord_idx (output bit), var_idx (input bit), mono_mask (monomial as a bit mask
 * over the input bits), comp_i (component function), comp_ord (compression order).
 *
 * Build:  g++ -O2 -std=c++11 -o multistage multistage.cpp
 * Usage:  multistage --help
 */

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#define make_directory(path) _mkdir(path)
#else
#define make_directory(path) mkdir(path, 0777)
#endif

#include "sbox_library.h"

static const int  MIN_N = 2;                // smallest supported number of input bits
static const int  MAX_N = 8;                // largest supported number of input bits
static const char INPUT_NAME[] = "abcdefgh"; // names of the input bits
static const char DEFAULT_DIR[] = "./auto_generation";

/* ------------------------------------------------------------------------------------------ */
/*  Data                                                                                      */
/* ------------------------------------------------------------------------------------------ */

struct Sbox {
	std::string name;           // prefix of the generated files and modules
	int n;                      // number of input bits
	int k;                      // number of output bits, k <= n
	std::vector<unsigned> lut;  // 2^n entries
};

struct Design {
	Sbox sbox;
	std::vector<unsigned> anf;               // anf[mono_mask]: bit coord_idx is set <=> the monomial occurs in
	                                         // coordinate function coord_idx (bit var_idx of mono_mask is set <=>
	                                         // input bit var_idx is in the monomial; mono_mask = 0 is the constant 1)
	std::vector<std::vector<unsigned> > cf;  // cf[comp_i][mono_mask]: bit coord_idx is set <=> component function comp_i
	                                         // of coordinate function coord_idx contains the monomial, taken on the
	                                         // shares selected by comp_i
	std::vector<int> degree_of;              // algebraic degree of every output bit
	int degree;                              // algebraic degree of the S-box
	bool bijective;
};

/* ------------------------------------------------------------------------------------------ */
/*  Small helpers                                                                             */
/* ------------------------------------------------------------------------------------------ */

static int popcount(unsigned x) {
	int c = 0;
	for (; x; x >>= 1) c += (int)(x & 1u);
	return c;
}

// Set by interactive(). In interactive mode the program waits for Enter before it exits, also
// after an error, so that a console window opened by double-clicking the program stays open.
// Command-line use never waits.
static bool interactive_mode = false;

static void wait_for_enter() {
	printf("\nPress Enter to exit");
	fflush(stdout);
	int ch;
	while ((ch = getchar()) != '\n' && ch != EOF) {}
	if (ch == EOF) printf("\n");
}

static void fail(const std::string& msg) {
	fprintf(stderr, "Error: %s\n", msg.c_str());
	if (interactive_mode) wait_for_enter();
	exit(1);
}

static std::string to_str(long v) {
	char buf[32];
	snprintf(buf, sizeof(buf), "%ld", v);
	return buf;
}

// Compression order of an input bit within one coordinate function.
//
// Every component function of coordinate function coord_idx is identified by an n-bit index
// comp_i. Bit comp_ord of comp_i is the share index of the input bit with compression order
// comp_ord; that input bit is compressed in stage comp_ord + 1. The input bits are assigned to
// the bits of comp_i in reversed order (a at the MSB) and rotated right by coord_idx. For n = 4:
//
//      coord_idx | comp_i bits 3, 2, 1, 0 | compressed first .. last | output mask
//      ----------+------------------------+--------------------------+------------
//          0     |  a, b, c, d            |  d, c, b, a              |  a0
//          1     |  d, a, b, c            |  c, b, a, d              |  d0
//          2     |  c, d, a, b            |  b, a, d, c              |  c0
//          3     |  b, c, d, a            |  a, d, c, b              |  b0
//
// var_position:    input bit var_idx          -> its compression order comp_ord
// var_at_position: compression order comp_ord -> the input bit var_idx at that order
static int var_position(int var_idx, int coord_idx, int n) {
	return ((n - 1 - var_idx - coord_idx) % n + n) % n;
}

static int var_at_position(int comp_ord, int coord_idx, int n) {
	return ((n - 1 - comp_ord - coord_idx) % n + n) % n;
}

// Input bit whose first share masks coordinate function coord_idx: the input bit compressed
// last (comp_ord = n - 1).
static int mask_var(int coord_idx, int n) {
	return (n - coord_idx) % n;
}

/* ------------------------------------------------------------------------------------------ */
/*  Algebra                                                                                   */
/* ------------------------------------------------------------------------------------------ */

// Look-up table -> ANF of all output bits at once (binary Moebius transform).
static std::vector<unsigned> compute_anf(const Sbox& s) {
	std::vector<unsigned> anf(s.lut);
	for (int i = 0; i < s.n; i++)
		for (unsigned x = 0; x < anf.size(); x++)
			if (x & (1u << i))
				anf[x] ^= anf[x ^ (1u << i)];
	return anf;
}

// Direct sharing of the ANF into 2^n component functions per output bit, plus correction terms.
static std::vector<std::vector<unsigned> > build_component_functions(const std::vector<unsigned>& anf, int n, int k) {
	const unsigned size = 1u << n;
	std::vector<std::vector<unsigned> > cf(size, std::vector<unsigned>(size, 0u));

	for (int coord_idx = 0; coord_idx < k; coord_idx++) {
		const unsigned bit = 1u << coord_idx;

		// Direct sharing: the product of (x0 ^ x1) over the variables of mono_mask expands into one term
		// per subset j of mono_mask: the variables in j take their second share, the others their first.
		for (unsigned mono_mask = 0; mono_mask < size; mono_mask++) {
			if (!(anf[mono_mask] & bit)) continue;
			unsigned j = mono_mask;
			for (;;) {
				unsigned comp_i = 0;
				for (int var_idx = 0; var_idx < n; var_idx++)
					if ((j >> var_idx) & 1u)
						comp_i |= 1u << var_position(var_idx, coord_idx, n);
				cf[comp_i][mono_mask] ^= bit;
				if (j == 0) break;
				j = (j - 1) & mono_mask;    // next subset of mono_mask
			}
		}

		// Correction terms: the first share of the input bit with compression order comp_ord is added
		// to every component function whose index is a multiple of 2^(comp_ord+1). After comp_ord+1
		// compression stages each remaining value carries this share exactly once, and it cancels in
		// the next stage. For comp_ord = n-1 this is component function 0 only: the output mask.
		for (int comp_ord = 0; comp_ord < n; comp_ord++) {
			const int var_idx = var_at_position(comp_ord, coord_idx, n);
			for (unsigned comp_i = 0; comp_i < size; comp_i += (2u << comp_ord))
				cf[comp_i][1u << var_idx] ^= bit;
		}
	}
	return cf;
}

static Design make_design(const Sbox& s) {
	Design d;
	d.sbox = s;
	d.anf = compute_anf(s);
	d.cf = build_component_functions(d.anf, s.n, s.k);

	d.degree = 0;
	d.degree_of.assign(s.k, 0);
	for (unsigned mono_mask = 0; mono_mask < d.anf.size(); mono_mask++)
		for (int coord_idx = 0; coord_idx < s.k; coord_idx++)
			if ((d.anf[mono_mask] >> coord_idx) & 1u) {
				if (popcount(mono_mask) > d.degree_of[coord_idx]) d.degree_of[coord_idx] = popcount(mono_mask);
				if (popcount(mono_mask) > d.degree) d.degree = popcount(mono_mask);
			}

	std::vector<int> seen(1u << s.n, 0);
	d.bijective = (s.k == s.n);
	for (unsigned x = 0; x < s.lut.size() && d.bijective; x++) {
		if (seen[s.lut[x]]) d.bijective = false;
		seen[s.lut[x]] = 1;
	}
	return d;
}

/* ------------------------------------------------------------------------------------------ */
/*  Text representations                                                                      */
/* ------------------------------------------------------------------------------------------ */

// Unmasked monomial, e.g. "a & c & d" (use_and) or "a c d".
static std::string monomial_str(unsigned mono_mask, int n, bool use_and) {
	std::string s;
	for (int var_idx = 0; var_idx < n; var_idx++)
		if ((mono_mask >> var_idx) & 1u) {
			if (!s.empty()) s += use_and ? " & " : " ";
			s += INPUT_NAME[var_idx];
		}
	return s;
}

// Monomial mono_mask on the shares selected by component function comp_i of coordinate function coord_idx.
// Verilog style: "a[0] & c[1]";  plain style: "a0 c1".
static std::string shared_monomial_str(unsigned mono_mask, unsigned comp_i, int coord_idx, int n, bool verilog) {
	std::string s;
	for (int var_idx = 0; var_idx < n; var_idx++)
		if ((mono_mask >> var_idx) & 1u) {
			const char share = (char)('0' + ((comp_i >> var_position(var_idx, coord_idx, n)) & 1u));
			if (!s.empty()) s += verilog ? " & " : " ";
			s += INPUT_NAME[var_idx];
			if (verilog) { s += '['; s += share; s += ']'; }
			else s += share;
		}
	return s;
}

// Right-hand side of the ANF of coordinate function coord_idx as a Verilog expression.
static std::string anf_expr(const Design& d, int coord_idx) {
	std::string s;
	for (unsigned mono_mask = 0; mono_mask < d.anf.size(); mono_mask++)
		if ((d.anf[mono_mask] >> coord_idx) & 1u) {
			if (!s.empty()) s += " ^ ";
			s += (mono_mask == 0) ? std::string("1'b1") : monomial_str(mono_mask, d.sbox.n, true);
		}
	return s.empty() ? std::string("1'b0") : s;
}

// Component function comp_i of coordinate function coord_idx as a Verilog expression (verilog) or as plain text.
static std::string component_expr(const Design& d, unsigned comp_i, int coord_idx, bool verilog) {
	std::string s;
	const std::vector<unsigned>& row = d.cf[comp_i];
	for (unsigned mono_mask = 0; mono_mask < row.size(); mono_mask++)
		if ((row[mono_mask] >> coord_idx) & 1u) {
			if (!s.empty()) s += verilog ? " ^ " : " + ";
			if (mono_mask == 0) s += verilog ? "1'b1" : "1";
			else s += shared_monomial_str(mono_mask, comp_i, coord_idx, d.sbox.n, verilog);
		}
	if (s.empty()) s = verilog ? "1'b0" : "0";
	return s;
}

// Input bits of coordinate function coord_idx from the last compressed (comp_ord = n-1) to the
// first (comp_ord = 0), e.g. "d, a, b, c". With comp_i >= 0 the share indices are appended: "d0, a1, b0, c1".
static std::string order_str(int coord_idx, int n, long comp_i) {
	std::string s;
	for (int comp_ord = n - 1; comp_ord >= 0; comp_ord--) {
		s += INPUT_NAME[var_at_position(comp_ord, coord_idx, n)];
		if (comp_i >= 0) s += (char)('0' + ((comp_i >> comp_ord) & 1));
		if (comp_ord) s += ", ";
	}
	return s;
}

// The second output share as a Verilog concatenation of bits of `sig`, e.g. "{in1[1], in1[2], in1[3], in1[0]}".
static std::string mask_concat(const char* sig, int n, int k) {
	std::string s = "{";
	for (int coord_idx = k - 1; coord_idx >= 0; coord_idx--) {
		s += sig;
		s += "[" + to_str(mask_var(coord_idx, n)) + "]";
		if (coord_idx) s += ", ";
	}
	return s + "}";
}

static std::string hex_literal(unsigned value, int bits) {
	char buf[32];
	snprintf(buf, sizeof(buf), "%d'h%0*x", bits, (bits + 3) / 4, value);
	return buf;
}

/* ------------------------------------------------------------------------------------------ */
/*  Files                                                                                     */
/* ------------------------------------------------------------------------------------------ */

static bool dir_exists(const std::string& path) {
	struct stat info;
	if (stat(path.c_str(), &info) != 0) return false;
	return (info.st_mode & S_IFDIR) != 0;
}

// Creates the directory including missing parents.
static void ensure_dir(const std::string& path) {
	if (path.empty() || dir_exists(path)) return;
	for (size_t i = 1; i <= path.size(); i++)
		if (i == path.size() || path[i] == '/' || path[i] == '\\') {
			const std::string part = path.substr(0, i);
			if (!dir_exists(part)) make_directory(part.c_str());
		}
	if (!dir_exists(path)) fail("cannot create the output directory '" + path + "'");
}

static FILE* open_output(const std::string& path) {
	FILE* f = fopen(path.c_str(), "w");
	if (!f) fail("cannot write '" + path + "'");
	return f;
}

static void write_file_header(FILE* f, const Design& d, const char* file_suffix, const char* what) {
	const Sbox& s = d.sbox;
	fprintf(f, "// -----------------------------------------------------------------------------------------\n");
	fprintf(f, "// %s%s -- %s\n", s.name.c_str(), file_suffix, what);
	fprintf(f, "//\n");
	fprintf(f, "// S-box \"%s\": %d input bits, %d output bits, algebraic degree %d.\n", s.name.c_str(), s.n, s.k, d.degree);
	fprintf(f, "// First-order MultiStage masking: 2 shares, no fresh randomness, latency %d clock cycles.\n", s.n + 1);
	fprintf(f, "// Generated by the MultiStage masking generator (\"Uniform Sharing in Multiple Stages:\n");
	fprintf(f, "// NullFresh for Arbitrary Functions\", IACR TCHES 2026(2)).\n");
	fprintf(f, "// -----------------------------------------------------------------------------------------\n\n");
}

/* --- XXX_NF_CF.v : the component functions of stage 0 ------------------------------------- */

static void write_component_functions(const Design& d, const std::string& path) {
	const int n = d.sbox.n, k = d.sbox.k;
	FILE* f = open_output(path);

	write_file_header(f, d, "_NF_CF.v", "stage 0: non-complete component functions");
	fprintf(f, "// Component function comp_i of coordinate function coord_idx uses one share of every input bit;\n");
	fprintf(f, "// the shares are selected by the bits of comp_i. x[0] is the first, x[1] the second share of x.\n\n");

	fprintf(f, "module %s_NF_CF #(parameter CoordinateFunction = 0, ComponentFunction = 0) (\n", d.sbox.name.c_str());
	for (int var_idx = 0; var_idx < n; var_idx++)
		fprintf(f, "\tinput [1:0] %c,\n", INPUT_NAME[var_idx]);
	fprintf(f, "\toutput q\n);\n\n");

	fprintf(f, "\tgenerate\n");
	for (int coord_idx = 0; coord_idx < k; coord_idx++) {
		fprintf(f, "\t\t// out[%d]: index bits (MSB..LSB) select the shares of (%s); masked with %c0\n",
			coord_idx, order_str(coord_idx, n, -1).c_str(), INPUT_NAME[mask_var(coord_idx, n)]);
		fprintf(f, "\t\tif (CoordinateFunction == %d) begin\n", coord_idx);
		for (unsigned comp_i = 0; comp_i < (1u << n); comp_i++) {
			fprintf(f, "\t\t\tif (ComponentFunction == %u) begin\n", comp_i);
			fprintf(f, "\t\t\t\tassign q = %s;\n", component_expr(d, comp_i, coord_idx, true).c_str());
			fprintf(f, "\t\t\tend\n");
		}
		fprintf(f, "\t\tend\n\n");
	}
	fprintf(f, "\tendgenerate\n\n");
	fprintf(f, "endmodule\n");
	fclose(f);
}

/* --- XXX_SBOX.v : top level ---------------------------------------------------------------- */

static void write_top(const Design& d, const std::string& path) {
	const int n = d.sbox.n, k = d.sbox.k;
	const char* name = d.sbox.name.c_str();
	FILE* f = open_output(path);

	write_file_header(f, d, "_SBOX.v", "top level: component functions, registers and compression");
	fprintf(f, "// Sharing:  S(in1 ^ in2) = out1 ^ out2  with  out2 = %s,\n", mask_concat("in1", n, k).c_str());
	fprintf(f, "// i.e. coordinate function coord_idx is masked with the first share of input bit\n");
	fprintf(f, "// (%d - coord_idx) mod %d. The outputs are valid %d clock cycles after the inputs; a new input can\n", n, n, n + 1);
	fprintf(f, "// be applied in every cycle.\n\n");

	fprintf(f, "module %s_SBOX (\n", name);
	fprintf(f, "\tinput  clk,\n");
	fprintf(f, "\tinput  [%d:0] in1,\t\t// 1st share\n", n - 1);
	fprintf(f, "\tinput  [%d:0] in2,\t\t// 2nd share\n", n - 1);
	fprintf(f, "\toutput [%d:0] out1,\n", k - 1);
	fprintf(f, "\toutput [%d:0] out2\n", k - 1);
	fprintf(f, ");\n\n");

	fprintf(f, "\tinteger j, r, s;\n\n");

	fprintf(f, "\t// in1 = {");
	for (int var_idx = n - 1; var_idx >= 0; var_idx--) fprintf(f, "%c0%s", INPUT_NAME[var_idx], var_idx ? "," : "}\n");
	fprintf(f, "\t// in2 = {");
	for (int var_idx = n - 1; var_idx >= 0; var_idx--) fprintf(f, "%c1%s", INPUT_NAME[var_idx], var_idx ? "," : "}\n");
	for (int var_idx = 0; var_idx < n; var_idx++)
		fprintf(f, "\twire [1:0] %c = {in2[%d], in1[%d]};\t// {%c1, %c0}\n", INPUT_NAME[var_idx], var_idx, var_idx, INPUT_NAME[var_idx], INPUT_NAME[var_idx]);
	fprintf(f, "\n");

	fprintf(f, "\t/*\n");
	fprintf(f, "\tOrder of the input bits in the index of the component functions (MSB..LSB). The bit on\n");
	fprintf(f, "\tthe right is compressed first; the first share of the bit on the left masks the output.\n\n");
	for (int coord_idx = 0; coord_idx < k; coord_idx++)
		fprintf(f, "\tout[%d] = f%d(%s)\n", coord_idx, coord_idx, order_str(coord_idx, n, -1).c_str());
	fprintf(f, "\t*/\n\n");

	fprintf(f, "\t// Stage 0: %u component functions for each of the %d coordinate functions\n", 1u << n, k);
	fprintf(f, "\twire [%u:0] CF_stage0_Out [%d:0];\n", (1u << n) - 1, k - 1);
	fprintf(f, "\treg  [%u:0] CF_stage0_Reg [%d:0];\n\n", (1u << n) - 1, k - 1);

	fprintf(f, "\t// Stages 1..%d: pairwise compression, one input bit per stage\n", n);
	for (int st = 1; st < n; st++)
		fprintf(f, "\treg  [%u:0] CF_stage%d_Reg [%d:0];\n", (1u << (n - st)) - 1, st, k - 1);
	fprintf(f, "\treg  [%d:0] CF_stage%d_Reg;\n\n", k - 1, n);

	fprintf(f, "\t// 2nd output share: first shares of the masking input bits, delayed by %d cycles\n", n + 1);
	fprintf(f, "\twire [%d:0] Mask_In = %s;\n", k - 1, mask_concat("in1", n, k).c_str());
	fprintf(f, "\treg  [%d:0] Mask_Reg [%d:0];\n\n", k - 1, n);

	fprintf(f, "\tgenvar coord_idx, comp_i;\n\n");
	fprintf(f, "\tgenerate\n");
	fprintf(f, "\t// Non-linear layer\n");
	fprintf(f, "\tfor (coord_idx = 0; coord_idx < %d; coord_idx = coord_idx + 1) begin: Coordinate\n", k);
	fprintf(f, "\t\tfor (comp_i = 0; comp_i < %u; comp_i = comp_i + 1) begin: Component\n", 1u << n);
	fprintf(f, "\t\t\t%s_NF_CF #(.CoordinateFunction(coord_idx), .ComponentFunction(comp_i)) CF_stage0_Inst (\n", name);
	for (int var_idx = 0; var_idx < n; var_idx++)
		fprintf(f, "\t\t\t\t.%c(%c),\n", INPUT_NAME[var_idx], INPUT_NAME[var_idx]);
	fprintf(f, "\t\t\t\t.q(CF_stage0_Out[coord_idx][comp_i])\n");
	fprintf(f, "\t\t\t);\n");
	fprintf(f, "\t\tend\n");
	fprintf(f, "\tend\n");
	fprintf(f, "\tendgenerate\n\n");

	fprintf(f, "\talways @(posedge clk) begin\n");
	fprintf(f, "\t\tfor (r = 0; r < %d; r = r + 1) begin\n", k);
	fprintf(f, "\t\t\tCF_stage0_Reg[r] <= CF_stage0_Out[r];\n");
	for (int st = 1; st < n; st++) {
		fprintf(f, "\t\t\tfor (j = 0; j < %u; j = j + 1) begin\n", 1u << (n - st));
		fprintf(f, "\t\t\t\tCF_stage%d_Reg[r][j] <= CF_stage%d_Reg[r][2*j] ^ CF_stage%d_Reg[r][2*j+1];\n", st, st - 1, st - 1);
		fprintf(f, "\t\t\tend\n");
	}
	fprintf(f, "\t\t\tCF_stage%d_Reg[r] <= CF_stage%d_Reg[r][0] ^ CF_stage%d_Reg[r][1];\n", n, n - 1, n - 1);
	fprintf(f, "\t\tend\n\n");
	fprintf(f, "\t\tMask_Reg[0] <= Mask_In;\n");
	fprintf(f, "\t\tfor (s = 1; s < %d; s = s + 1) begin\n", n + 1);
	fprintf(f, "\t\t\tMask_Reg[s] <= Mask_Reg[s-1];\n");
	fprintf(f, "\t\tend\n");
	fprintf(f, "\tend\n\n");

	fprintf(f, "\tassign out1 = CF_stage%d_Reg;\n", n);
	fprintf(f, "\tassign out2 = Mask_Reg[%d];\n\n", n);
	fprintf(f, "endmodule\n");
	fclose(f);
}

/* --- XXX_Sbox_tb.v : testbench ------------------------------------------------------------- */

static void write_testbench(const Design& d, const std::string& path) {
	const int n = d.sbox.n, k = d.sbox.k;
	const char* name = d.sbox.name.c_str();
	FILE* f = open_output(path);

	write_file_header(f, d, "_Sbox_tb.v", "testbench");
	fprintf(f, "// Applies all 2^(2n) = %lu pairs of input shares, one per clock cycle, and checks that\n", 1ul << (2 * n));
	fprintf(f, "//   1. the unmasked output out1 ^ out2 equals the look-up table of the S-box,\n");
	fprintf(f, "//   2. the second output share is the expected mask (first shares of the input), i.e. the\n");
	fprintf(f, "//      output sharing has the uniform form (S(x) ^ mask, mask).\n");
	fprintf(f, "// Before that, the ANF from which the masking was derived is compared with the table.\n");
	fprintf(f, "//\n");
	fprintf(f, "// Plusargs to test a part of the inputs (e.g. to split long runs): +first=<v> +count=<c>\n");
	fprintf(f, "// apply the shared inputs v = first .. first+count-1 with in1 = v[N-1:0], in2 = v[2N-1:N].\n\n");

	fprintf(f, "`timescale 1ns / 1ps\n\n");
	fprintf(f, "module %s_Sbox_tb;\n\n", name);
	fprintf(f, "\tlocalparam N = %d;\t\t\t// input bits\n", n);
	fprintf(f, "\tlocalparam K = %d;\t\t\t// output bits\n", k);
	fprintf(f, "\tlocalparam LATENCY = %d;\t// clock cycles from input to output\n\n", n + 1);

	fprintf(f, "\t// Inputs\n\treg clk;\n\treg [N-1:0] in1;\n\treg [N-1:0] in2;\n\n");
	fprintf(f, "\t// Outputs\n\twire [K-1:0] out1;\n\twire [K-1:0] out2;\n\n");
	fprintf(f, "\tinteger i, t, v, errors, first, count;\n\n");

	fprintf(f, "\t// Instantiate the Unit Under Test (UUT)\n");
	fprintf(f, "\t%s_SBOX uut (\n\t\t.clk(clk),\n\t\t.in1(in1),\n\t\t.in2(in2),\n\t\t.out1(out1),\n\t\t.out2(out2)\n\t);\n\n", name);

	fprintf(f, "\t// Unmasked S-box: look-up table (the reference)\n");
	fprintf(f, "\tfunction [K-1:0] sbox_lut;\n\t\tinput [N-1:0] x;\n\t\tbegin\n\t\t\tcase (x)\n");
	for (unsigned x = 0; x < d.sbox.lut.size(); x++)
		fprintf(f, "\t\t\t\t%s: sbox_lut = %s;\n", hex_literal(x, n).c_str(), hex_literal(d.sbox.lut[x], k).c_str());
	fprintf(f, "\t\t\t\tdefault: sbox_lut = {K{1'bx}};\n");
	fprintf(f, "\t\t\tendcase\n\t\tend\n\tendfunction\n\n");

	fprintf(f, "\t// Unmasked S-box: algebraic normal form\n");
	fprintf(f, "\tfunction [K-1:0] sbox_anf;\n\t\tinput [N-1:0] x;\n\t\treg ");
	for (int var_idx = 0; var_idx < n; var_idx++) fprintf(f, "%c%s", INPUT_NAME[var_idx], var_idx + 1 < n ? ", " : ";\n");
	fprintf(f, "\t\treg [K-1:0] y;\n\t\tbegin\n");
	for (int var_idx = 0; var_idx < n; var_idx++) fprintf(f, "\t\t\t%c = x[%d];\n", INPUT_NAME[var_idx], var_idx);
	fprintf(f, "\n");
	for (int coord_idx = 0; coord_idx < k; coord_idx++)
		fprintf(f, "\t\t\ty[%d] = %s;\n", coord_idx, anf_expr(d, coord_idx).c_str());
	fprintf(f, "\n\t\t\tsbox_anf = y;\n\t\tend\n\tendfunction\n\n");

	fprintf(f, "\t// Expected second output share for a given first input share\n");
	fprintf(f, "\tfunction [K-1:0] mask_of;\n\t\tinput [N-1:0] x1;\n\t\tbegin\n");
	fprintf(f, "\t\t\tmask_of = %s;\n", mask_concat("x1", n, k).c_str());
	fprintf(f, "\t\tend\n\tendfunction\n\n");

	fprintf(f, "\t// The inputs, delayed by the latency of the design\n");
	fprintf(f, "\treg [N-1:0] in1_dly [0:LATENCY-1];\n");
	fprintf(f, "\treg [N-1:0] in2_dly [0:LATENCY-1];\n\n");
	fprintf(f, "\talways @(posedge clk) begin\n");
	fprintf(f, "\t\tin1_dly[0] <= in1;\n\t\tin2_dly[0] <= in2;\n");
	fprintf(f, "\t\tfor (t = 1; t < LATENCY; t = t + 1) begin\n");
	fprintf(f, "\t\t\tin1_dly[t] <= in1_dly[t-1];\n\t\t\tin2_dly[t] <= in2_dly[t-1];\n\t\tend\n\tend\n\n");

	fprintf(f, "\twire [N-1:0] S_in1 = in1_dly[LATENCY-1];\n");
	fprintf(f, "\twire [N-1:0] S_in  = in1_dly[LATENCY-1] ^ in2_dly[LATENCY-1];\n");
	fprintf(f, "\twire [K-1:0] S_out = out1 ^ out2;\n");
	fprintf(f, "\twire [K-1:0] S_ref = sbox_lut(S_in);\n");
	fprintf(f, "\twire [K-1:0] M_ref = mask_of(S_in1);\n\n");

	fprintf(f, "\tinitial begin\n");
	fprintf(f, "\t\t// Initialize Inputs\n\t\tclk = 0;\n\t\tin1 = 0;\n\t\tin2 = 0;\n\t\terrors = 0;\n\n");
	fprintf(f, "\t\t// ANF versus look-up table\n");
	fprintf(f, "\t\tfor (i = 0; i < (1 << N); i = i + 1) begin\n");
	fprintf(f, "\t\t\tif (sbox_anf(i[N-1:0]) !== sbox_lut(i[N-1:0])) begin\n");
	fprintf(f, "\t\t\t\terrors = errors + 1;\n");
	fprintf(f, "\t\t\t\t$display(\"ANF MISMATCH: x = %%h, ANF = %%h, table = %%h\", i[N-1:0], sbox_anf(i[N-1:0]), sbox_lut(i[N-1:0]));\n");
	fprintf(f, "\t\t\tend\n\t\tend\n\n");
	fprintf(f, "\t\t// Range of shared inputs to apply\n");
	fprintf(f, "\t\tif (!$value$plusargs(\"first=%%d\", first)) first = 0;\n");
	fprintf(f, "\t\tif (!$value$plusargs(\"count=%%d\", count)) count = 1 << (2*N);\n");
	fprintf(f, "\t\tif (first < 0) first = 0;\n");
	fprintf(f, "\t\tif (first > (1 << (2*N))) first = 1 << (2*N);\n");
	fprintf(f, "\t\tif (count > (1 << (2*N)) - first) count = (1 << (2*N)) - first;\n\n");
	fprintf(f, "\t\t// Masked design: a new pair of shares on every falling clock edge. The outputs seen in\n");
	fprintf(f, "\t\t// iteration i belong to the input applied in iteration i - LATENCY.\n");
	fprintf(f, "\t\tfor (i = 0; i < count + LATENCY; i = i + 1) begin\n");
	fprintf(f, "\t\t\t@(negedge clk);\n");
	fprintf(f, "\t\t\tif (i >= LATENCY) begin\n");
	fprintf(f, "\t\t\t\tif ((S_out !== S_ref) || (out2 !== M_ref)) begin\n");
	fprintf(f, "\t\t\t\t\terrors = errors + 1;\n");
	fprintf(f, "\t\t\t\t\tif (errors <= 10)\n");
	fprintf(f, "\t\t\t\t\t\t$display(\"MISMATCH: in1 = %%h, in2 = %%h, S_in = %%h: S_out = %%h (expected %%h), out2 = %%h (expected %%h)\",\n");
	fprintf(f, "\t\t\t\t\t\t\tS_in1, S_in ^ S_in1, S_in, S_out, S_ref, out2, M_ref);\n");
	fprintf(f, "\t\t\t\tend\n\t\t\tend\n");
	fprintf(f, "\t\t\tv = first + i;\n");
	fprintf(f, "\t\t\tin1 = v[N-1:0];\n");
	fprintf(f, "\t\t\tin2 = v[2*N-1:N];\n");
	fprintf(f, "\t\tend\n\n");
	fprintf(f, "\t\tif (errors == 0)\n");
	fprintf(f, "\t\t\t$display(\"------------------PASS--------------- %s: %%0d of %%0d shared inputs tested (from %%0d), all correct\", count, 1 << (2*N), first);\n", name);
	fprintf(f, "\t\telse\n");
	fprintf(f, "\t\t\t$display(\"------------------FAIL--------------- %s: %%0d mismatches\", errors);\n", name);
	fprintf(f, "\t\t$finish;\n");
	fprintf(f, "\tend\n\n");
	fprintf(f, "\talways #5 clk = ~clk;\n\n");
	fprintf(f, "endmodule\n");
	fclose(f);
}

/* ------------------------------------------------------------------------------------------ */
/*  Console output                                                                            */
/* ------------------------------------------------------------------------------------------ */

static void print_lut(const Sbox& s) {
	const int digits = (s.k + 3) / 4;
	for (unsigned x = 0; x < s.lut.size(); x++) {
		if (x % 16 == 0) printf("%s", x ? "\n                    " : "");
		printf("%0*x ", digits, s.lut[x]);
	}
	printf("\n");
}

static void print_summary(const Design& d) {
	const Sbox& s = d.sbox;
	const int n = s.n, k = s.k;

	// Monomials of the unmasked function per degree (the constant term is not counted), and
	// gate counts of the masked design if every component function is implemented as written.
	std::vector<unsigned long> monomials(n + 1, 0);
	for (unsigned mono_mask = 1; mono_mask < d.anf.size(); mono_mask++)
		monomials[popcount(mono_mask)] += (unsigned long)popcount(d.anf[mono_mask] & ((1u << k) - 1));

	unsigned long and2 = 0, xor2 = 0, total = 0;
	for (int coord_idx = 0; coord_idx < k; coord_idx++)
		for (unsigned comp_i = 0; comp_i < d.cf.size(); comp_i++) {
			unsigned long terms = 0;
			for (unsigned mono_mask = 0; mono_mask < d.cf[comp_i].size(); mono_mask++)
				if ((d.cf[comp_i][mono_mask] >> coord_idx) & 1u) {
					terms++;
					if (popcount(mono_mask) > 1) and2 += (unsigned long)(popcount(mono_mask) - 1);
				}
			if (terms > 1) xor2 += terms - 1;
		}
	const unsigned long xor2_compression = (unsigned long)k * ((1ul << n) - 1);
	const unsigned long registers = (unsigned long)k * ((2ul << n) - 1) + (unsigned long)k * (unsigned long)(n + 1);

	printf("S-box             : %s (%d -> %d bits, %s)\n", s.name.c_str(), n, k,
		d.bijective ? "bijective" : (k == n ? "not bijective" : "compressing"));
	printf("Look-up table     : ");
	print_lut(s);
	printf("Algebraic degree  : %d   (per output bit, out[0]..out[%d]:", d.degree, k - 1);
	for (int coord_idx = 0; coord_idx < k; coord_idx++) printf(" %d", d.degree_of[coord_idx]);
	printf(")\n");
	printf("Monomials         :");
	for (int i = 1; i <= n; i++) {
		total += monomials[i];
		if (monomials[i]) printf(" %lu of degree %d,", monomials[i], i);
	}
	printf(" %lu in total\n", total);
	printf("Masked design     : 2 shares, no fresh randomness, %u component functions per output bit\n", 1u << n);
	printf("Register stages   : %d (latency %d clock cycles, fully pipelined), %lu flip-flops as written\n", n + 1, n + 1, registers);
	printf("Gates as written  : %lu AND2, %lu XOR2 (%lu in stage 0, %lu in the compression)\n",
		and2, xor2 + xor2_compression, xor2, xor2_compression);
	printf("Output sharing    : out1 = S(in1 ^ in2) ^ out2,  out2 = %s\n", mask_concat("in1", n, k).c_str());
}

static void print_details(const Design& d) {
	const int n = d.sbox.n, k = d.sbox.k;

	printf("\nAlgebraic normal form:\n");
	for (int coord_idx = 0; coord_idx < k; coord_idx++) {
		printf("  out[%d] = ", coord_idx);
		bool first = true;
		for (unsigned mono_mask = 0; mono_mask < d.anf.size(); mono_mask++)
			if ((d.anf[mono_mask] >> coord_idx) & 1u) {
				printf("%s%s", first ? "" : " + ", mono_mask ? monomial_str(mono_mask, n, false).c_str() : "1");
				first = false;
			}
		printf("%s\n", first ? "0" : "");
	}

	printf("\nComponent functions (stage 0):\n");
	for (int coord_idx = 0; coord_idx < k; coord_idx++) {
		for (unsigned comp_i = 0; comp_i < d.cf.size(); comp_i++)
			printf("  out[%d]: f%u(%s) = %s\n", coord_idx, comp_i, order_str(coord_idx, n, (long)comp_i).c_str(), component_expr(d, comp_i, coord_idx, false).c_str());
		printf("\n");
	}
}

/* ------------------------------------------------------------------------------------------ */
/*  S-box input                                                                               */
/* ------------------------------------------------------------------------------------------ */

// Comparison key for S-box names: letters and digits only, lower case.
static std::string name_key(const std::string& s) {
	std::string k;
	for (size_t i = 0; i < s.size(); i++)
		if (isalnum((unsigned char)s[i])) k += (char)tolower((unsigned char)s[i]);
	return k;
}

static const BuiltinSbox* find_builtin(const std::string& name) {
	std::string key = name_key(name);
	for (size_t i = 0; i < NUM_SBOX_ALIASES; i++)
		if (name_key(SBOX_ALIASES[i].alias) == key) key = name_key(SBOX_ALIASES[i].name);
	for (size_t i = 0; i < NUM_BUILTIN_SBOXES; i++)
		if (name_key(BUILTIN_SBOXES[i].name) == key) return &BUILTIN_SBOXES[i];
	return NULL;
}

static Sbox from_builtin(const BuiltinSbox& b) {
	Sbox s;
	s.name = b.name;
	s.n = b.n;
	s.k = b.k;
	s.lut.assign(b.lut, b.lut + ((size_t)1 << b.n));
	return s;
}

static void list_builtins(bool numbered) {
	int last_n = 0;
	for (size_t i = 0; i < NUM_BUILTIN_SBOXES; i++) {
		const BuiltinSbox& b = BUILTIN_SBOXES[i];
		if (b.n != last_n) printf("\n%d-bit S-boxes\n", b.n);
		last_n = b.n;
		if (numbered) printf("  %3d  ", (int)i + 1); else printf("  ");
		printf("%-14s %d -> %d   %s\n", b.name, b.n, b.k, b.info);
	}
	printf("\n");
}

// Reads a look-up table from text.
//   - Entries are separated by spaces, commas, semicolons, brackets or line breaks.
//   - Entries are hexadecimal (with or without 0x) unless `decimal` is set.
//   - A single unbroken string of hex digits is read as one entry per digit ("CAD3EBF789150246").
//   - '#' and '//' start a comment that runs to the end of the line.
static bool parse_lut(const std::string& text, bool decimal, std::vector<unsigned>& lut, std::string& error) {
	std::string clean;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] == '#' || (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/')) {
			while (i < text.size() && text[i] != '\n') i++;
			clean += ' ';
		} else {
			clean += text[i];
		}
	}

	std::vector<std::string> tokens;
	std::string token;
	for (size_t i = 0; i <= clean.size(); i++) {
		const char ch = (i < clean.size()) ? clean[i] : ' ';
		if (isalnum((unsigned char)ch)) {
			token += ch;
		} else if (isspace((unsigned char)ch) || strchr(",;{}[]()", ch)) {
			if (!token.empty()) tokens.push_back(token);
			token.clear();
		} else {
			error = std::string("unexpected character '") + ch + "' in the look-up table";
			return false;
		}
	}

	lut.clear();
	const bool compact = !decimal && tokens.size() == 1 && tokens[0].size() > 2
		&& !(tokens[0][0] == '0' && (tokens[0][1] == 'x' || tokens[0][1] == 'X'));
	if (compact) {
		for (size_t i = 0; i < tokens[0].size(); i++) {
			if (!isxdigit((unsigned char)tokens[0][i])) {
				error = std::string("'") + tokens[0][i] + "' is not a hexadecimal digit";
				return false;
			}
			const char digit[2] = { tokens[0][i], 0 };
			lut.push_back((unsigned)strtoul(digit, NULL, 16));
		}
		return true;
	}
	for (size_t i = 0; i < tokens.size(); i++) {
		char* end = NULL;
		const unsigned long value = strtoul(tokens[i].c_str(), &end, decimal ? 10 : 16);
		if (end == tokens[i].c_str() || *end != 0) {
			error = "'" + tokens[i] + "' is not a " + (decimal ? "decimal" : "hexadecimal") + " number";
			return false;
		}
		if (value > 0xffffu) {
			error = "table entry '" + tokens[i] + "' is too large";
			if (!decimal) error += "; a table with one hex digit per entry must be on a single line";
			return false;
		}
		lut.push_back((unsigned)value);
	}
	return true;
}

// Builds an S-box from a table. n and k are derived from the table unless given (> 0).
static Sbox from_lut(const std::vector<unsigned>& lut, const std::string& name, int n_given, int k_given) {
	Sbox s;
	s.name = name;
	s.lut = lut;

	int n = 0;
	while (n <= MAX_N && ((size_t)1 << n) != lut.size()) n++;
	if (n < MIN_N || n > MAX_N)
		fail("the look-up table has " + to_str((long)lut.size()) + " entries; expected 2^n entries with n = "
			+ to_str(MIN_N) + ".." + to_str(MAX_N));
	if (n_given > 0 && n_given != n)
		fail("-n " + to_str(n_given) + " does not match the table size (" + to_str((long)lut.size()) + " entries, n = " + to_str(n) + ")");
	s.n = n;

	unsigned max_value = 0;
	for (size_t i = 0; i < lut.size(); i++)
		if (lut[i] > max_value) max_value = lut[i];
	int k = 1;
	while ((max_value >> k) != 0) k++;
	if (k > n)
		fail("the table has entries with " + to_str(k) + " bits, but the method needs k <= n (here n = " + to_str(n)
			+ "): the number of output bits must not exceed the number of input bits");
	if (k_given > 0) {
		if (k_given < k) fail("-k " + to_str(k_given) + " is too small: the table has entries with " + to_str(k) + " bits");
		if (k_given > n) fail("-k " + to_str(k_given) + " exceeds the number of input bits (n = " + to_str(n) + ")");
		k = k_given;
	}
	s.k = k;
	return s;
}

static bool valid_identifier(const std::string& s) {
	if (s.empty() || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
	for (size_t i = 0; i < s.size(); i++)
		if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return false;
	return true;
}

static std::string read_text_file(const std::string& path) {
	FILE* f = fopen(path.c_str(), "r");
	if (!f) fail("cannot read '" + path + "'");
	std::string text;
	char buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, got);
	fclose(f);
	return text;
}

/* ------------------------------------------------------------------------------------------ */
/*  Generation                                                                                */
/* ------------------------------------------------------------------------------------------ */

static void generate(const Sbox& sbox, const std::string& out_dir, bool verbose) {
	if (!valid_identifier(sbox.name))
		fail("'" + sbox.name + "' cannot be used as a Verilog module name; choose another one with --name "
			"(letters, digits and '_', not starting with a digit)");

	const Design d = make_design(sbox);
	print_summary(d);
	if (verbose) print_details(d);

	ensure_dir(out_dir);
	const std::string base = out_dir + "/" + sbox.name;
	write_component_functions(d, base + "_NF_CF.v");
	write_top(d, base + "_SBOX.v");
	write_testbench(d, base + "_Sbox_tb.v");

	printf("Files written     : %s_SBOX.v, %s_NF_CF.v, %s_Sbox_tb.v  (in %s)\n",
		sbox.name.c_str(), sbox.name.c_str(), sbox.name.c_str(), out_dir.c_str());
}

/* ------------------------------------------------------------------------------------------ */
/*  User interface                                                                            */
/* ------------------------------------------------------------------------------------------ */

static void print_usage(const char* prog) {
	printf(
		"MultiStage masking generator: first-order, two-share, randomness-free masked Verilog\n"
		"for any S-box with n = %d..%d input bits and k <= n output bits.\n\n"
		"Usage:\n"
		"  %s --sbox <name> [options]              built-in S-box (see --list)\n"
		"  %s --lut <table> --name <name> [...]    S-box given as a look-up table\n"
		"  %s --lut-file <file> --name <name> [...]\n"
		"  %s                                      interactive mode\n\n"
		"Options:\n"
		"  -s, --sbox <name>      built-in S-box, e.g. Midori, PRINCE_inv, Keccak, DES_S1, AES\n"
		"  -l, --lut <table>      look-up table S(0), S(1), ..., S(2^n - 1) in hexadecimal, e.g.\n"
		"                           --lut CAD3EBF789150246           (one hex digit per entry)\n"
		"                           --lut \"0x63, 0x7c, 0x77, ...\"    (separated entries)\n"
		"  -f, --lut-file <file>  read the look-up table from a text file\n"
		"      --dec              the table entries are decimal instead of hexadecimal\n"
		"  -N, --name <name>      prefix of the generated modules and files (default: S-box name)\n"
		"  -n <bits>              number of input bits  (default: log2 of the table size)\n"
		"  -k <bits>              number of output bits (default: width of the largest entry)\n"
		"  -o, --out <dir>        output directory (default: %s)\n"
		"  -v, --verbose          also print the ANF and all component functions\n"
		"  -L, --list             list the built-in S-boxes\n"
		"  -h, --help             this text\n\n"
		"Bit 0 (LSB) of the table index is input bit 'a'. Output files: <name>_SBOX.v (top level),\n"
		"<name>_NF_CF.v (component functions) and <name>_Sbox_tb.v (testbench).\n",
		MIN_N, MAX_N, prog, prog, prog, prog, DEFAULT_DIR);
}

static std::string trim(const std::string& s) {
	size_t a = 0, b = s.size();
	while (a < b && isspace((unsigned char)s[a])) a++;
	while (b > a && isspace((unsigned char)s[b - 1])) b--;
	return s.substr(a, b - a);
}

static bool read_line(std::string& line) {
	char buf[65536];
	if (!fgets(buf, sizeof(buf), stdin)) return false;
	line = trim(buf);
	return true;
}

static std::string ask(const char* prompt) {
	std::string line;
	printf("%s", prompt);
	fflush(stdout);
	if (!read_line(line)) fail("no input");
	return line;
}

static int interactive() {
	interactive_mode = true;
	printf("MultiStage masking generator -- interactive mode (start with --help for the options)\n\n");
	printf("  1  choose a built-in S-box\n");
	printf("  2  enter a look-up table\n\n");
	const std::string choice = ask("Selection [1]: ");

	Sbox sbox;
	if (choice == "2") {
		printf("\nEnter S(0), S(1), ... in hexadecimal: either one hex digit per entry on a single line\n");
		printf("(CAD3EBF789150246), or entries separated by spaces, commas or line breaks. Finish with an empty line.\n");
		std::string text, line;
		for (;;) {
			printf("> ");
			fflush(stdout);
			if (!read_line(line) || line.empty()) break;
			text += line + "\n";
		}
		std::vector<unsigned> lut;
		std::string error;
		if (!parse_lut(text, false, lut, error)) fail(error);
		std::string name = ask("Name of the S-box (prefix of the Verilog modules) [Custom]: ");
		if (name.empty()) name = "Custom";
		sbox = from_lut(lut, name, 0, 0);
	} else if (choice.empty() || choice == "1") {
		list_builtins(true);
		const std::string pick = ask("Name or number: ");
		const BuiltinSbox* b = NULL;
		char* end = NULL;
		const long number = strtol(pick.c_str(), &end, 10);
		if (!pick.empty() && *end == 0) {
			if (number >= 1 && number <= (long)NUM_BUILTIN_SBOXES) b = &BUILTIN_SBOXES[number - 1];
		} else {
			b = find_builtin(pick);
		}
		if (!b) fail("unknown S-box '" + pick + "'");
		sbox = from_builtin(*b);
	} else {
		fail("unknown selection '" + choice + "'");
	}

	std::string dir = ask((std::string("Output directory [") + DEFAULT_DIR + "]: ").c_str());
	if (dir.empty()) dir = DEFAULT_DIR;
	printf("\n");
	generate(sbox, dir, false);
	wait_for_enter();
	return 0;
}

static int to_int(const std::string& option, const std::string& value) {
	char* end = NULL;
	const long v = strtol(value.c_str(), &end, 10);
	if (value.empty() || *end != 0 || v < 1 || v > 64) fail("invalid value '" + value + "' for " + option);
	return (int)v;
}

int main(int argc, char* argv[]) {
	if (argc == 1) return interactive();

	std::string sbox_name, lut_text, lut_file, name, out_dir = DEFAULT_DIR;
	bool have_lut = false, decimal = false, verbose = false;
	int n_given = 0, k_given = 0;

	for (int i = 1; i < argc; i++) {
		const std::string arg = argv[i];
		// value of the current option (the next command-line argument)
		auto value = [&]() -> std::string {
			if (i + 1 >= argc) fail("option " + arg + " needs a value");
			return argv[++i];
		};

		if (arg == "-h" || arg == "--help") { print_usage(argv[0]); return 0; }
		else if (arg == "-L" || arg == "--list") { list_builtins(false); return 0; }
		else if (arg == "-s" || arg == "--sbox") sbox_name = value();
		else if (arg == "-l" || arg == "--lut") { lut_text = value(); have_lut = true; }
		else if (arg == "-f" || arg == "--lut-file") lut_file = value();
		else if (arg == "--dec") decimal = true;
		else if (arg == "-N" || arg == "--name") name = value();
		else if (arg == "-n") n_given = to_int(arg, value());
		else if (arg == "-k") k_given = to_int(arg, value());
		else if (arg == "-o" || arg == "--out") out_dir = value();
		else if (arg == "-v" || arg == "--verbose") verbose = true;
		else fail("unknown option '" + arg + "' (see --help)");
	}

	const int sources = (sbox_name.empty() ? 0 : 1) + (have_lut ? 1 : 0) + (lut_file.empty() ? 0 : 1);
	if (sources != 1) fail("give exactly one of --sbox, --lut and --lut-file (see --help)");
	while (out_dir.size() > 1 && (out_dir[out_dir.size() - 1] == '/' || out_dir[out_dir.size() - 1] == '\\'))
		out_dir.erase(out_dir.size() - 1);

	Sbox sbox;
	if (!sbox_name.empty()) {
		const BuiltinSbox* b = find_builtin(sbox_name);
		if (!b) fail("unknown S-box '" + sbox_name + "'; --list shows the built-in S-boxes, --lut takes a look-up table");
		if (decimal) fail("--dec only applies to --lut and --lut-file");
		// A built-in table goes through the same checks as a user table, so -n and -k behave the same.
		sbox = from_lut(from_builtin(*b).lut, name.empty() ? std::string(b->name) : name, n_given ? n_given : b->n, k_given ? k_given : b->k);
	} else {
		if (name.empty()) fail("--name is required with --lut and --lut-file");
		if (!lut_file.empty()) lut_text = read_text_file(lut_file);
		std::vector<unsigned> lut;
		std::string error;
		if (!parse_lut(lut_text, decimal, lut, error)) fail(error);
		sbox = from_lut(lut, name, n_given, k_given);
	}

	generate(sbox, out_dir, verbose);
	return 0;
}
