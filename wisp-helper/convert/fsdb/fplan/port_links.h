// SPDX-License-Identifier: MIT
// port_links.h: FSDB port-copy links from the file alone, fail closed.
// Port copies are declared ids with no value index. The writer keeps how each one is driven in two places:
//   section+0xf0 : two-stage lz0 tables. t0: port-copy id -> (x, val); t1: stored-owner id -> (x, val).
//   header 0x538 : magic "!Ce\x87", version string, the derivation block. Its second outer block's directory gives the
//                  global records <dst val> <op> <args...> in the same (x=0) val space (type-1 sentinel-key entry) and
//                  the op descriptor table with the bcid text (type-2 key-0 entry). Both are read by side/derive_block.h.
// Layout notes: the 0x538 derivation-record layout. Only the x=0 IDENTITY form is emitted: a whole-value path of
// 1-arg ops whose descriptor code is exactly c0 or 95c0, ending at exactly one stored owner. Everything else stays refused.
// Any structural surprise (bounds, decode size, a span that does not parse to its entry's end, unknown op) means NO links
// for the whole file plus a reason; the converter then refuses the port copies as before.
#pragma once
#include "fsdb_codecs.h"
#include "../side/derive_block.h"  // the one reader of the block's tables and streams (dblk::read_tables, dblk::read_streams)

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include <zlib.h>

namespace portlinks {

struct TRec { uint64_t k; uint32_t x; uint64_t v; };
struct Result {
  std::unordered_map<uint64_t, uint64_t> link;     // port-copy id -> stored-owner id (x=0 IDENTITY only)
  std::string why;                                  // empty = decoded; else the reason no link was emitted
  bool present = false;                             // file has the 0xf0 / 0x538 structures at all
  std::string vkey;                                 // 0x538 version key (the writer's version text), reported as a structural feature
  uint64_t t0 = 0, t1 = 0, nrec = 0, nT = 0, nB = 0;
  uint64_t identity = 0, held_unproven = 0, refused_multi = 0, refused_nopath = 0, x_nonzero = 0;
  // refused_nopath split: no record on the chain (every chain end has no record) | handed to the evaluator (a chain end
  // has records the planner does not link: a node with several records, a record with several operands, or an op that
  // is not identity and not Q1). nopath_norecord + nopath_evaluator = refused_nopath.
  uint64_t nopath_norecord = 0, nopath_evaluator = 0;
  // DIAGNOSTIC: one entry per port copy not linked at decode: {port-copy id, status, candidate owner id or 0, why}.
  // status: no_path | multi_owner | held_unproven | x_nonzero_refused. why (no_path only, else "-"): "no record on the
  // chain" or "evaluator: ..." (the first such chain end). Read only by the planner's link dump.
  struct Refused { uint64_t pc; const char* status; uint64_t cand; std::string why = "-"; };
  std::vector<Refused> refused;
};

inline uint64_t rd(const uint8_t* p, unsigned k) { uint64_t v = 0; for (unsigned i = k; i-- > 0;) v = (v << 8) | p[i]; return v; }

// The walk from each port copy (t0, x = 0) along whole-value edges to a stored owner (t1), on the block's global records
// and op table. Fills R's links, counters and refused list. Separate from decode so that a test can give it records.
inline void walk(const std::vector<dblk::Rec>& recs, const std::vector<dblk::Entry>& T, const std::vector<TRec>& T0,
                 const std::vector<TRec>& T1, Result& R) {
  // edges: whole-value 1-arg records from single-piece dsts; IDENTITY = code exactly c0 or 95c0 (accepted only
  // under the planner's own-stream guard); Q1 held (unproven)
  std::unordered_map<uint32_t, uint32_t> dcount; for (auto& r : recs) dcount[r.dst]++;
  std::unordered_map<uint32_t, const dblk::Rec*> rec1; for (auto& r : recs) if (dcount[r.dst] == 1) rec1[r.dst] = &r;
  // a chain end u (no edge from it): "" = no record at u; else why the records at u are left to the evaluator
  auto dead_end = [&](uint32_t u) -> std::string {
#ifdef PORTLINKS_TEST_NOSPLIT
    (void)u; return "";   // TEST-ONLY red (tests/test_port_links_walk.sh): every chain end counts as "no record", the unsplit view
#endif
    auto c = dcount.find(u); if (c == dcount.end()) return "";
    if (c->second > 1) return "evaluator: " + std::to_string(c->second) + " records at val " + std::to_string(u);
    const dblk::Rec& r = *rec1.at(u);
    if (r.args.size() != 1) return "evaluator: a record with " + std::to_string(r.args.size()) + " operands at val " + std::to_string(u);
    return std::string("evaluator: op ") + char(r.key.k) + std::to_string(r.key.id) + " at val " + std::to_string(u);
  };
  struct Edge { uint32_t to; bool identity; };
  std::unordered_map<uint32_t, std::vector<Edge>> E;
  for (auto& r : recs) {
    if (r.args.size() != 1 || dcount[r.dst] > 1) continue;
    const bool pt = (r.key.k == 'P' || r.key.k == 'T') && r.key.id < T.size();
    const dblk::Bytes none, &code = pt ? T[r.key.id].body : none;
    if (code == dblk::Bytes{0xc0} || code == dblk::Bytes{0x95, 0xc0}) E[r.dst].push_back({r.args[0], true});
    else if (r.key.k == 'Q' && r.key.id == 1) E[r.dst].push_back({r.args[0], false});
  }
  std::unordered_map<uint64_t, std::set<uint64_t>> v2own; for (auto& t : T1) if (t.x == 0) v2own[t.v].insert(t.k);
  std::map<uint64_t, std::set<uint64_t>> d0; for (auto& t : T0) { if (t.x == 0) d0[t.k].insert(t.v); else { R.x_nonzero++; R.refused.push_back({t.k, "x_nonzero_refused", t.v}); } }
  for (auto& pc : d0) {
    std::set<uint64_t> owners; bool all_id = true; std::string ev;   // ev: the first chain end left to the evaluator
    for (uint64_t v0 : pc.second) {
      std::set<uint64_t> seen{v0}; std::vector<std::pair<uint64_t, bool>> st{{v0, true}};
      while (!st.empty()) {
        auto [u, cls] = st.back(); st.pop_back();
        auto it = E.find(uint32_t(u)); if (it == E.end()) { if (ev.empty()) ev = dead_end(uint32_t(u)); continue; }
        for (auto& e : it->second) {
          if (seen.count(e.to)) continue; seen.insert(e.to); bool c2 = cls && e.identity;
          auto o = v2own.find(e.to);
          if (o != v2own.end()) { owners.insert(o->second.begin(), o->second.end()); if (!c2) all_id = false; }
          else st.push_back({e.to, c2});
        }
      }
    }
    if (owners.size() != 1) { (owners.empty() ? R.refused_nopath : R.refused_multi)++;
      if (owners.empty()) (ev.empty() ? R.nopath_norecord : R.nopath_evaluator)++;
      R.refused.push_back({pc.first, owners.empty() ? "no_path" : "multi_owner", owners.empty() ? 0 : *owners.begin(),
                           !owners.empty() ? std::string("-") : ev.empty() ? std::string("no record on the chain") : ev}); continue; }
    if (!all_id) { R.held_unproven++; R.refused.push_back({pc.first, "held_unproven", *owners.begin()}); continue; }
    R.link[pc.first] = *owners.begin(); R.identity++;
  }
}

// z0_frame: the writer's z0 frame size (a test passes a smaller one). red_one_frame / red_one_chunk (honoured only in a build
// with -DPORTLINKS_TEST_REDS): z0 is its first frame only / each 0xf0 chunk is a table, the decoder before it took the block
// from the shared reader (tests/test_port_links_block.sh).
inline Result decode(const uint8_t* b, size_t n, uint64_t section, size_t z0_frame = 262144, bool red_one_frame = false, bool red_one_chunk = false) {
#ifdef PORTLINKS_TEST_REDS
  const bool one_frame = red_one_frame, one_chunk = red_one_chunk;
#else
  (void)red_one_frame; (void)red_one_chunk; const bool one_frame = false, one_chunk = false;
#endif
  Result R; std::vector<TRec> T0, T1; (void)section;   // the section size is the shared reader's (header byte 0x3c)
  if (n < 0x540) { R.why = "file too short"; return R; }
  uint64_t p538 = rd(b + 0x538, 8);
  if (!p538) { R.why = "no 0x538 derivation block (no port-copy links in this file)"; return R; }  // pointer 0 = empty result, not an error
  R.present = true;
  // the whole block through the shared reader (side/derive_block.h read): the 0xf0 tables, the streams, and from block 1's
  // directory the global records (type-1 sentinel-key entry) and the op table (type-2 key-0 entry). No search of its own.
  dblk::Block B;
  try { B = dblk::read(b, n, z0_frame, one_frame, one_chunk); } catch (const std::exception& e) { R.why = std::string("0x538: ") + e.what(); return R; }
  for (auto& t : B.t0) T0.push_back({t.k, uint32_t(t.x), t.v});
  for (auto& t : B.t1) T1.push_back({t.k, uint32_t(t.x), t.v});
  R.t0 = T0.size(); R.t1 = T1.size();
  R.vkey = B.ver.substr(0, B.ver.find('-', 2));  // no version gate: the strict structure checks decide
  R.nT = B.T.size(); R.nB = B.B.size(); R.nrec = B.recs.size();
  walk(B.recs, B.T, T0, T1, R);
  return R;
}

}  // namespace portlinks
