// SPDX-License-Identifier: MIT
// mkmsum OUT.wcz: writes the fixture of helper check 19 (check.sh runs it), a file with META page checksums and child
// ranges whose META spans three 64 KiB pages, with one byte damaged in a VARS entry on page 1 (a page that holds no
// section table, STRS, SCOP or SIGD bytes). seg_xxh64 is left as written, so a reader that checks META whole refuses
// the file at open; a reader that checks it page by page opens it and fails the requests that need page 1.
// Build: g++ -std=c++17 -I include -o mkmsum helper/tests/fixtures/mkmsum.cpp -lzstd
// top has 16 child scopes s0..s15 with 270 vars each (v0..v269), every var a 1-bit alias of one of 4 signals.
// Prints the damaged var's scope and index.
// mkmsum --absent OUT.wcz: writes the fixture of helper check 20, the same layout with no
// damage, where every 9th var is absent (no signal) and no var has a reason, so the open reply's counts come from the
// page checks' stored count under page checks and from the variable table under the whole check.
#include "wcz_swrite.h"
#include <cstdio>
#include <fstream>
#include <iterator>
using namespace wcz;
int main(int argc, char **argv) {
  const bool absent = argc == 3 && std::string(argv[1]) == "--absent";
  if (argc != 2 && !absent) { printf("usage: mkmsum [--absent] OUT.wcz\n"); return 2; }
  const char *out = argv[argc - 1];
  std::string e; SegWriter w; SegWriter::Options o; o.writer = WRITER_CONVERTER; o.tsExp = -9; o.childRanges = true; o.metaPageSums = true;
  if (!w.begin(out, o, e)) { printf("begin: %s\n", e.c_str()); return 1; }
  SigSpec c1; c1.bits = 1; c1.fourState = false; c1.vlen = SigSpec::vlenFor(VT_BITS, 1, false);
  for (int i = 0; i < 4; i++) w.addSignal(c1);
  uint32_t T = w.addScope("top", NONE32, 0);
  for (int s = 0; s < 16; s++) { uint32_t S = w.addScope("s" + std::to_string(s), T, 0);
    for (int v = 0; v < 270; v++) {
      const bool gone = absent && v % 9 == 4;
      w.addVar(SegWriter::VarIn{"v" + std::to_string(v), S, gone ? NONE32 : (uint32_t)(v % 4), 0, 0, gone ? VS_ABSENT : VS_STORED, 0, 0, 0, 0}); } }
  if (!w.commitMeta(e)) { printf("meta: %s\n", e.c_str()); return 1; }
  for (uint64_t t = 0; t < 10; t++) for (uint32_t s = 0; s < 4; s++) { uint8_t v = (uint8_t)((t + s) & 1); if (!w.change(s, t * 10, &v, 1, e)) { printf("change: %s\n", e.c_str()); return 1; } }
  if (!w.close(100, e)) { printf("close: %s\n", e.c_str()); return 1; }
  if (absent) { printf("absent: %d vars of %d have no signal and no reason\n", 16 * 30, 16 * 270); return 0; }
  std::vector<uint8_t> f; { std::ifstream i(out, std::ios::binary); f.assign(std::istreambuf_iterator<char>(i), {}); }
  const uint8_t *b = f.data() + FHDR + SEGH; const uint32_t ns = ld32(b); uint64_t vars = 0, sigd = 0, scop = 0, msum = 0; uint32_t nv = 0;
  for (uint32_t k = 0; k < ns; k++) { const uint8_t *q = b + 8 + (uint64_t)SECT * k; const uint32_t t = ld32(q); const uint64_t off = ld64(q + 8);
    if (t == TAG_VARS) { vars = off; nv = ld32(q + 4); } if (t == TAG_SIGD) sigd = off; if (t == TAG_SCOP) scop = off; if (t == TAG_MSUM) msum = off; }
  if (!vars || !sigd || !msum || (scop >> 16) != 0 || (sigd >> 16) < 2) { printf("layout: META does not span the pages this fixture needs\n"); return 1; }
  uint32_t v = 0; while (v < nv && (((vars + 32ull * v) >> 16) != 1 || ((vars + 32ull * v + 31) >> 16) != 1)) v++;
  if (v == nv) { printf("layout: no var wholly on page 1\n"); return 1; }
  f[FHDR + SEGH + vars + 32ull * v + 22] ^= 1;  // the var's dir byte (0 -> 1, a valid value): only the page sum and seg_xxh64 tell
  { std::ofstream os(out, std::ios::binary | std::ios::trunc); os.write((const char *)f.data(), (std::streamsize)f.size()); }
  printf("damaged var %u (scope s%u) on META page 1; %zu bytes\n", v, v / 270, f.size());
  return 0;
}
