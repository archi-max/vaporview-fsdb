// SPDX-License-Identifier: MIT
// mkorph OUT.wcz: writes the fixture of helper check 18 (check.sh runs it). 15.12 format.
// Build: g++ -std=c++17 -I include -o mkorph helper/tests/fixtures/mkorph.cpp -lzstd
// signal 0: var top.a; signal 1: var top.b; signal 2: stored, no var anywhere (orphan);
// signal 3: only var is $unreferenced_value_ids.id_3 (a reserved scope the helper hides).
#include "wcz_swrite.h"
#include <cstdio>
using namespace wcz;
int main(int argc, char **argv) {
  std::string e; SegWriter w; SegWriter::Options o; o.writer = WRITER_CONVERTER; o.tsExp = -9;
  if (!w.begin(argv[1], o, e)) { printf("begin: %s\n", e.c_str()); return 1; }
  SigSpec c8; c8.bits = 8; c8.fourState = false; c8.vlen = SigSpec::vlenFor(VT_BITS, 8, false);
  uint32_t T = w.addScope("top", NONE32, 0), U = w.addScope("$unreferenced_value_ids", NONE32, 0);
  for (int i = 0; i < 4; i++) w.addSignal(c8);
  w.addVar(SegWriter::VarIn{"a", T, 0, 7, 0, VS_STORED, 0, 0, 0, 0});
  w.addVar(SegWriter::VarIn{"b", T, 1, 7, 0, VS_STORED, 0, 0, 0, 0});
  w.addVar(SegWriter::VarIn{"id_3", U, 3, 7, 0, VS_STORED, 0, 0, 0, 0});
  if (!w.commitMeta(e)) { printf("meta: %s\n", e.c_str()); return 1; }
  for (uint64_t t = 0; t < 10; t++) for (uint32_t s = 0; s < 4; s++) { uint8_t v = (uint8_t)(16 * s + t); if (!w.change(s, t * 10, &v, 1, e)) { printf("change: %s\n", e.c_str()); return 1; } }
  if (!w.close(100, e)) { printf("close: %s\n", e.c_str()); return 1; }
  printf("ok\n"); return 0;
}
