// SPDX-License-Identifier: MIT
// mkixps OUT.wcz: writes the fixture of helper check 21 (check.sh runs it), a file with INDEX page checksums whose
// signal index spans five 64 KiB pages, with one byte damaged in the index entry of signal 3000, on page 3 (a page
// that holds no block entries). The INDEX's seg_xxh64 is left as written, so a reader that checks the INDEX whole
// refuses the file at open; a reader that checks it page by page opens it and fails the requests that need page 3.
// Build: g++ -std=c++17 -I include -o mkixps helper/tests/fixtures/mkixps.cpp -lzstd
// top has 4000 1-bit vars v0..v3999, one per signal; signal i changes once, at t = 0, to i & 1.
#include "wcz_swrite.h"
#include <cstdio>
#include <fstream>
#include <iterator>
using namespace wcz;
int main(int argc, char **argv) {
  if (argc != 2) { printf("usage: mkixps OUT.wcz\n"); return 2; }
  const char *out = argv[1]; const uint32_t N = 4000, D = 3000;
  std::string e; SegWriter w; SegWriter::Options o; o.writer = WRITER_CONVERTER; o.tsExp = -9; o.indexPageSums = true;
  if (!w.begin(out, o, e)) { printf("begin: %s\n", e.c_str()); return 1; }
  SigSpec c1; c1.bits = 1; c1.fourState = false; c1.vlen = SigSpec::vlenFor(VT_BITS, 1, false);
  uint32_t T = w.addScope("top", NONE32, 0);
  for (uint32_t i = 0; i < N; i++) { uint32_t g = w.addSignal(c1); w.addVar(SegWriter::VarIn{"v" + std::to_string(i), T, g, 0, 0, VS_STORED, 0, 0, 0, 0}); }
  if (!w.commitMeta(e)) { printf("meta: %s\n", e.c_str()); return 1; }
  for (uint32_t i = 0; i < N; i++) { uint8_t v = (uint8_t)(i & 1); if (!w.change(i, 0, &v, 1, e)) { printf("change: %s\n", e.c_str()); return 1; } }
  if (!w.close(100, e)) { printf("close: %s\n", e.c_str()); return 1; }
  std::vector<uint8_t> f; { std::ifstream i(out, std::ios::binary); f.assign(std::istreambuf_iterator<char>(i), {}); }
  const uint64_t io = ld64(f.data() + f.size() - TRL + 8), b = io + SEGH; const uint32_t ns = ld32(f.data() + b), nsig = ld32(f.data() + b + 4);
  const uint64_t from = 24 + (uint64_t)SEGX * ns, ent = (uint64_t)SIGX * D, bx = (uint64_t)SIGX * nsig;
  if (nsig != N || (ent >> 16) != 3 || ((ent + SIGX - 1) >> 16) != 3 || (bx >> 16) <= 3) { printf("layout: the INDEX does not span the pages this fixture needs\n"); return 1; }
  f[b + from + ent + 32] ^= 1;  // a byte of signal 3000's stream hash: only the page sum and seg_xxh64 tell
  { std::ofstream os(out, std::ios::binary | std::ios::trunc); os.write((const char *)f.data(), (std::streamsize)f.size()); }
  printf("damaged the index entry of signal %u on INDEX page 3; %zu bytes\n", D, f.size());
  return 0;
}
