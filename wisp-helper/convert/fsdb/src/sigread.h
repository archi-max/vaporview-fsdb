// SPDX-License-Identifier: MIT
// sigread: read one dump file's stored signals directly, without converting it (header-only; build with the planner
// fplan/fplan.cpp and -I fplan -I src). It uses the converter's own planner and value decoder, with the converter's rules:
//   - open() plans the file exactly as the converter does (port links and the full-scope declaration ON by default, as the
//     wrapper fsdb2wcz.sh; LinkOptions turns them off; no derived prefix, allow-partial) and decodes no value;
//   - a name the converter refuses is never readable here, with the converter's reason text: the planner's refusals at open,
//     and the per-stream rules (stream header check, late start) on first use of a stream (or for every stream: scan());
//   - only stored records are delivered; nothing is synthesised at the dump start or anywhere else.
// Bit (logic) signals: vars() + changes() (codes) or changes_planes() (the decoder's planes, as the converter stores them).
// Real and string signals: typed() + typed_changes(), decoded at open by the planner's typed path (the converter's
// rows). Event names stay refused, as in the converter.
//
// Values: changes() hands one code per bit, MSB first (declared left bit first), codes 0,1,2,3 = '0','1','x','z'
// (the same order and letters `wcz-dump values` prints for the converter's WCZ of the same file). Example: a 4-bit
// [3:0] value 4'b10xz is {1,0,2,3}. The raw decoder planes (value plane, then unknown plane, declared MSB at bit 0 of
// byte 0) are converted by codes_from_planes(); tests/test_sigread.sh checks the order against the converter's rows.
#pragma once
#include "fplan.h"
#include "fsdb_codecs.h"
#include "fsdb_values.h"
#include "fsdb_stream.h"
#include "fsdb_stream_check.h"
#include "fsdb_plan_check.h"
#include "plan_cap.h"
#include "plan_names.h"
#include <set>
#include <array>
#include <chrono>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <atomic>
#include <tuple>
#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <vector>

namespace sigread {

struct Alias { int64_t left = 0, right = 0; std::vector<std::string> scope; std::string name; };
// id -> var index (one table, no per-id node); at() throws std::out_of_range on an unknown id, as a map's at()
struct IdIndex {
  static constexpr size_t none = SIZE_MAX;
  void set(uint64_t id, size_t k) { if (id == UINT64_MAX) { max_ = k; return; } *m_.find_or_add(id, 0) = uint32_t(k); }
  size_t find(uint64_t id) const { if (id == UINT64_MAX) return max_; const uint32_t* v = m_.get(id); return v ? *v : none; }
  size_t at(uint64_t id) const { const size_t k = find(id); if (k == none) throw std::out_of_range("IdIndex::at"); return k; }
  void reserve(size_t n) { m_.reserve(n); }
  void clear() { m_ = plannames::Map64(); max_ = none; }
 private: plannames::Map64 m_; size_t max_ = none;
};
struct Var { uint64_t id = 0; uint32_t bits = 0; int64_t left = 0, right = 0; std::vector<std::string> scope; std::string name; std::vector<Alias> aliases; };
// A refused declaration. Planner refusals carry the planner's full declaration record (scope path components, leaf name,
// bits, declared range, value kind), in planner order, as the converter's --undeclared rows use them. A per-stream refusal
// found later (scan() / first use) carries the var's own declaration fields. stream = true for a per-stream refusal, also
// when it became a planner refusal through the converter_refusals re-plan.
struct Refusal { uint64_t id = 0; std::string full_name; std::string reason;
  std::vector<std::string> scope; std::string name; int64_t bits = 0, left = 0, right = 0;
  bool is_string = false; int nonbit = 0;  // nonbit: 1 real, 2 event (planner kinds)
  bool stream = false;
  uint32_t node = UINT32_MAX;  // compact open: the scope as a node of File::names() (scope then empty; UINT32_MAX = none / not compact)
};
// One stored record of a var's stream, as planned (read only; no decode). exact (bus record 'B'): begin/end = times of its
// first/last change. Inline records: begin = the period start, end = 0. count = changes in the record.
struct Record { uint64_t begin = 0, end = 0; uint64_t count = 0; char kind = 0; bool exact = false; };
// Typed::kind: 5 = real, value = 8 bytes, binary64 little endian (WCZ VT_REAL layout); 6 = string, value = the text bytes
struct Typed { int kind = 0; std::vector<std::pair<std::vector<std::string>, std::string>> names;  // (scope, leaf) of every declaration
  std::vector<std::pair<uint64_t, std::string>> rows; };

// one code per bit, MSB first, from the decoder's planes (len = 2 * ceil(bits/8): value plane, then unknown plane)
inline void codes_from_planes(const uint8_t* planes, size_t len, uint32_t bits, std::vector<uint8_t>& out) {
  const size_t bytes = (size_t(bits) + 7) / 8; out.resize(bits);
  if (len < 2 * bytes) { out.assign(bits, 2); return; }
  for (uint32_t j = 0; j < bits; j++) {
    const unsigned v = (planes[j / 8] >> (j % 8)) & 1u, u = (planes[bytes + j / 8] >> (j % 8)) & 1u;
    out[j] = uint8_t(u ? (v ? 3 : 2) : v);  // (v,u): (0,0) '0', (1,0) '1', (0,1) 'x', (1,1) 'z'
  }
}

namespace detail {
inline std::string unhex(const std::string& h) { std::string o; for (size_t i = 0; i + 1 < h.size(); i += 2) o.push_back(char(std::stoul(h.substr(i, 2), nullptr, 16))); return o; }
inline std::vector<std::string> words(const std::string& s) { std::vector<std::string> w; size_t a = 0; while (a < s.size()) { size_t b = s.find(' ', a); if (b == std::string::npos) b = s.size(); if (b > a) w.push_back(s.substr(a, b - a)); a = b + 1; } return w; }
// "bits left right nparts <scope hex...> <name hex>"
// the converter reads a head's width as a uint32 and its range as two int32 (run_plan_threaded: "invalid plan integer")
inline bool conv_ints(uint64_t bits, int64_t l, int64_t r) { return bits <= UINT32_MAX && l >= INT32_MIN && l <= INT32_MAX && r >= INT32_MIN && r <= INT32_MAX; }
// wide (optional): set when the width or range is outside what the converter reads (the width is then truncated here)
inline bool head(const std::string& h, uint32_t& bits, int64_t& l, int64_t& r, std::vector<std::string>& scope, std::string& name, bool* wide = nullptr) {
  auto w = words(h); if (w.size() < 5) return false; const unsigned long long b = std::stoull(w[0]); bits = uint32_t(b); l = std::stoll(w[1]); r = std::stoll(w[2]);
  if (wide) *wide = w[0][0] == '-' || !conv_ints(b, l, r);
  size_t n = std::stoul(w[3]); if (w.size() != 4 + n + 1) return false; scope.clear(); for (size_t i = 0; i < n; i++) scope.push_back(unhex(w[4 + i])); name = unhex(w.back()); return true; }
struct Stop {};
// planners without the unreferenced-ID list (older release lines) have none: the same header builds on both
template <class R> auto unref_of(const R& r, int) -> decltype(r.unref_ids, std::vector<uint64_t>()) { return r.unref_ids; }
template <class R> std::vector<uint64_t> unref_of(const R&, long) { return {}; }
}  // namespace detail

namespace detail {
// The converter's plan byte cap (run_plan_threaded's set_plan_limit, plan_cap.h): max(1 GiB, input size / 2,
// RUN_PLAN_BUDGET_MB in its range), or RUN_PLAN_MAX_PLAN_BYTES when set (a malformed value is refused with the
// converter's message). The same verdict and text as the converter for the same environment.
inline bool plan_bytes_ok(uint64_t text_bytes, uint64_t file_size, std::string& err, uint64_t& cap) {  // cap: also the name byte limit, as in the converter
  plancap::Src src = plancap::Src::DEFAULT; std::string e;
  cap = plancap::cap(file_size, getenv("RUN_PLAN_MAX_PLAN_BYTES"), "RUN_PLAN_MAX_PLAN_BYTES", getenv("RUN_PLAN_BUDGET_MB"), e, &src);
  if (!cap) { err = e; return false; }
  if (text_bytes > cap) { err = plancap::refusal("plan byte limit", 0, cap, src, "RUN_PLAN_MAX_PLAN_BYTES"); return false; }
  return true; }
}  // namespace detail

// The converter's plan consistency checks (src/fsdb_plan_check.h, the same functions run_plan_threaded applies to the
// plan it reads), in its order, over a plan built in process for a file of file_size bytes. false + err = the
// converter's message: the converter refuses the whole file on it, so open() does too. The plan byte cap is the
// converter's (detail::plan_bytes_ok: the default, RUN_PLAN_BUDGET_MB and RUN_PLAN_MAX_PLAN_BYTES as run_plan_threaded reads them).
inline bool check_plan_sets(const fplan::StructPlan& sp, uint64_t file_size, std::string& err);
// The same checks, verdicts and messages as check_plan_sets (the converter's order), with flat
// containers: hash sets for ids and names, a hash set + one sort for the windows, one sort of the bus-record starts.
// SIGREAD_PLAN_CHECK=sets runs the original form.
using plannames::Map64;
using plannames::Names;
namespace detail {
// A declaration head ("bits left right nparts <scope hex...> <name hex>") read into Names: the same fields head() gives,
// with the scope path as a trie node and the leaf as an interned string. A head of the plain form (decimal fields, every
// hex token of even length) is read in place; any other is read by head() itself, so its result or exception is head()'s.
// prev = the previous head's scope text and node (consecutive declarations mostly share their scope).
struct HeadCache { std::vector<std::string> tok; std::vector<uint32_t> node; };  // the previous head's scope tokens (hex) and the node after each
inline bool num_tok(const char* a, const char* b, bool sign, int64_t& out) {
  bool neg = false; if (sign && a < b && *a == '-') { neg = true; a++; } if (a == b || b - a > 18) return false;
  int64_t v = 0; for (; a < b; a++) { if (*a < '0' || *a > '9') return false; v = v * 10 + (*a - '0'); } out = neg ? -v : v; return true; }
inline int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
inline bool unhex_into(const char* a, const char* b, std::string& o) {
  if ((b - a) % 2) return false; o.clear();
  for (; a < b; a += 2) { const int x = hexv(a[0]), y = hexv(a[1]); if (x < 0 || y < 0) return false; o.push_back(char(x * 16 + y)); } return true; }
inline bool head_names(const std::string& h, Names& N, HeadCache& hc, uint32_t& bits, int64_t& l, int64_t& r, uint32_t& node, uint32_t& leaf, bool& wide) {
  wide = false;
  const char* p = h.data(); const char* e = p + h.size(); const char* t[4][2]; int nt = 0; const char* q = p;
  auto next = [&](const char*& a, const char*& b) { while (q < e && *q == ' ') q++; if (q == e) return false; a = q; while (q < e && *q != ' ') q++; b = q; return true; };
  bool plain = true; int64_t nb = 0, np = 0;
  for (; nt < 4 && plain; nt++) if (!next(t[nt][0], t[nt][1])) plain = false;
  if (plain) plain = num_tok(t[0][0], t[0][1], false, nb) && num_tok(t[1][0], t[1][1], true, l) && num_tok(t[2][0], t[2][1], true, r) && num_tok(t[3][0], t[3][1], false, np);
  if (plain) {  // the scope tokens, then exactly one leaf token
    while (q < e && *q == ' ') q++;
    const char* s0 = q; const char* last_a = nullptr; const char* last_b = nullptr; int64_t cnt = 0; const char* a; const char* b;
    while (next(a, b)) { cnt++; last_a = a; last_b = b; }
    if (cnt != np + 1) {  // head() refuses this count (false), unless its numbers would differ from these: then let it decide
      std::vector<std::string> sc; std::string nm; return head(h, bits, l, r, sc, nm, &wide) && ((node = N.node_of(sc)), (leaf = N.intern(nm)), true); }
    bits = uint32_t(nb); wide = !conv_ints(uint64_t(nb), l, r); std::string buf;
    {  // the scope tokens: the previous head's nodes while its tokens repeat, then one child step per new component
      uint32_t n = 0; size_t j = 0; q = s0; const char* end = last_a; bool same = true, good = true;
      while (q < end) {
        if (!next(a, b) || b > end) break;
        const std::string_view tk(a, size_t(b - a));
        if (same && j < hc.tok.size() && tk == hc.tok[j]) { n = hc.node[j]; j++; continue; }
        same = false; if (!unhex_into(a, b, buf)) { good = false; break; }
        n = N.child(n, N.intern(buf));
        if (j < hc.tok.size()) { hc.tok[j].assign(tk); hc.node[j] = n; } else { hc.tok.emplace_back(tk); hc.node.push_back(n); }
        j++;
      }
      if (!good) { hc.tok.clear(); hc.node.clear(); std::vector<std::string> sc; std::string nm; if (!head(h, bits, l, r, sc, nm, &wide)) return false; node = N.node_of(sc); leaf = N.intern(nm); return true; }
      hc.tok.resize(j); hc.node.resize(j); node = n;
    }
    if (!unhex_into(last_a, last_b, buf)) { std::vector<std::string> sc; std::string nm; if (!head(h, bits, l, r, sc, nm, &wide)) return false; node = N.node_of(sc); leaf = N.intern(nm); return true; }
    leaf = N.intern(buf); return true;
  }
  std::vector<std::string> sc; std::string nm; if (!head(h, bits, l, r, sc, nm, &wide)) return false; node = N.node_of(sc); leaf = N.intern(nm); return true;
}
}  // namespace detail

struct WinTab {  // the explicit stream windows, sorted by (period, start): built once by check_plan, looked up by decode
  struct W { uint32_t p; uint64_t s, e; bool operator<(const W& o) const { return p != o.p ? p < o.p : s < o.s; } };
  std::vector<W> v;
  const W* find(uint32_t p, uint64_t s) const { W k{p, s, 0}; auto it = std::lower_bound(v.begin(), v.end(), k); return it != v.end() && it->p == p && it->s == s ? &*it : nullptr; }
  void clear() { v.clear(); v.shrink_to_fit(); }
};
struct PairHash { size_t operator()(const std::pair<uint32_t, uint64_t>& k) const { return std::hash<uint64_t>()(k.second * 0x9E3779B97F4A7C15ull ^ k.first); } };
// names != nullptr (or SIGREAD_PLAN_CHECK=names, for the tests): the declarations are read into a Names table (each head
// once; the duplicate check on (scope node, leaf) keys) and the table is kept for the caller. Same checks, same order,
// same messages as without it.
// empty_ok (named open): a plan with no stream (only computed names asked) passes the count check
inline bool check_plan(const fplan::StructPlan& sp, uint64_t file_size, std::string& err, WinTab* out = nullptr, Names* names_out = nullptr, bool empty_ok = false) {
  Names names_local; Names* NT = names_out;
  if (!NT) if (const char* e = getenv("SIGREAD_PLAN_CHECK")) if (!strcmp(e, "names")) NT = &names_local;
  if (const char* e = getenv("SIGREAD_PLAN_CHECK")) if (!strcmp(e, "sets")) {
    if (!check_plan_sets(sp, file_size, err)) return false;
    if (out) { out->v.clear(); for (auto& w : sp.windows) out->v.push_back({w.period, w.start, w.end}); std::sort(out->v.begin(), out->v.end()); }
    return true; }
  const char* m = nullptr; auto fail = [&](const char* x) { if (x) { err = x; return true; } return false; };
  uint64_t cap = 0; if (!detail::plan_bytes_ok(sp.text_bytes, file_size, err, cap)) return false;
  if (sp.size != file_size) { err = "source size changed"; return false; }
  const uint64_t nt = sp.periods.size();
  if (fail(fsdbplan::window_count(sp.windows.size())) || fail(fsdbplan::file_times(sp.scale, sp.tmin, sp.tmax)) ||
      fail(fsdbplan::counts(sp.bus.size(), sp.index_blk.size(), nt, sp.vars.empty() && empty_ok ? 1 : sp.vars.size()))) return false;
  for (auto& b : sp.bus) if (fail(fsdbplan::block(b, nt, file_size))) return false;
  for (auto& b : sp.index_blk) if (fail(fsdbplan::block(b, nt, file_size))) return false;
  uint64_t deltas = 0; for (auto& p : sp.periods) { deltas += p.delta.size(); if (fail(fsdbplan::period(p, sp.tmin, sp.tmax, p.delta.size(), deltas))) return false; }
  if (fail(fsdbplan::file_bounds(sp.tmin, sp.tmax, sp.periods))) return false;  // (the converter's order: after the periods)
  // The window half runs on its own thread while this thread checks the declarations and
  // records. Verdict order is kept: the converter checks every window before any declaration, so a window verdict
  // wins over a declaration verdict; windows_present (last) needs both halves.
  WinTab tab; std::string werr; bool wok = true;
  std::thread wth([&] { wok = [&]() -> bool {
  auto wfail = [&](const char* x) { if (x) { werr = x; return true; } return false; };
  // windows, in the converter's order of verdicts: at index j it checks window(j), then "duplicate" if (period, start)
  // was seen before j. So: fw = the first failing window(); fd = the smallest j that repeats an earlier key; the
  // first of the two is the verdict. One sort of (period, start, j) gives both fd and the overlap order.
  const size_t NW = sp.windows.size(); size_t fw = NW;
  for (size_t j = 0; j < NW; j++) { auto& w = sp.windows[j]; if (fsdbplan::window(w.period, w.start, w.end, sp.bus, nt)) { fw = j; break; } }
  struct WI { uint32_t p; uint64_t s; uint64_t j; };
  std::vector<WI> wi(NW); for (size_t j = 0; j < NW; j++) wi[j] = {sp.windows[j].period, sp.windows[j].start, j};
  std::sort(wi.begin(), wi.end(), [](const WI& a, const WI& b) { return a.p != b.p ? a.p < b.p : a.s != b.s ? a.s < b.s : a.j < b.j; });
  size_t fd = NW; for (size_t k = 1; k < NW; k++) if (wi[k].p == wi[k - 1].p && wi[k].s == wi[k - 1].s && wi[k].j < fd) fd = wi[k].j;
  if (fd < fw) { werr = fsdbplan::duplicate_window(); return false; }
  if (fw < NW) { auto& w = sp.windows[fw]; wfail(fsdbplan::window(w.period, w.start, w.end, sp.bus, nt)); return false; }
  { uint32_t prior = UINT32_MAX; uint64_t prior_end = 0;  // fsdbplan::windows_overlap over the (period, start) order
    for (auto& e : wi) { if (e.p == prior && !(e.s >= prior_end)) { werr = "overlapping stream windows"; return false; } prior = e.p; prior_end = sp.windows[e.j].end; } }
  tab.v.resize(NW); for (size_t k = 0; k < NW; k++) tab.v[k] = {wi[k].p, wi[k].s, sp.windows[wi[k].j].end};
  { std::vector<WI>().swap(wi); }
  return true; }(); });
  std::vector<std::pair<uint32_t, uint64_t>> starts;
  const bool vok = NT ? [&]() -> bool {
  // the names: given by the planner (Options::emit_names: one slot per declaration, the heads not rendered) or read here
  // from the heads into the same table
  Names& N = *NT; const bool given = N.off.size() == sp.vars.size() + 1 && N.slots() == N.off.back();
  if (!given) N = Names();
  Map64 ids; ids.reserve(sp.vars.size()); bool idMax = false;  // (UINT64_MAX is Map64's empty mark: kept aside)
  auto freshId = [&](uint64_t id) { if (id == UINT64_MAX) { const bool f = !idMax; idMax = true; return f; } ids.find_or_add(id, 0); return !ids.last_found(); };
  N.reserve_keys(given ? N.slots() : sp.vars.size() * 2);
  uint64_t nr = 0, scopes = 0, aliases = 0, name_bytes = 0; detail::HeadCache hc;
  std::vector<const char*> bad(1, nullptr);  // per trie node: the first name_part verdict on its path (nullptr = none)
  auto parts = [&](uint32_t node, uint32_t leaf) {  // the per-component checks of the form below, from the node's path totals
    for (size_t x = bad.size(); x < N.par.size(); x++) bad.push_back(bad[N.par[x]] ? bad[N.par[x]] : fsdbplan::name_part(N.str[N.cs[x]].size()));
    const size_t nl = N.str[leaf].size();
    if (!bad[node] && name_bytes + N.bytes[node] <= cap) { name_bytes += N.bytes[node]; }
    else for (auto& c : N.path(node)) { if ((m = fsdbplan::name_part(c.size()))) return false; if ((name_bytes += c.size()) > cap) { m = "aggregate name byte limit"; return false; } }
    if ((m = fsdbplan::name_part(nl))) return false; if ((name_bytes += nl) > cap) { m = "aggregate name byte limit"; return false; }
    return true; };
  if (!given) N.off.reserve(sp.vars.size() + 1);
  for (size_t k = 0; k < sp.vars.size(); k++) {
    const auto& v = sp.vars[k];
    uint32_t bits = 0, node = 0, leaf = 0; int64_t l = 0, r = 0; uint64_t s0 = 0;
    bool wide = false;
    if (given) { s0 = N.off[k]; bits = N.bits[s0]; l = N.left[s0]; r = N.right[s0]; node = N.node[s0]; leaf = N.leaf[s0]; wide = s0 == N.first_wide; }
    else if (!detail::head_names(v.head, N, hc, bits, l, r, node, leaf, wide)) { err = "plan: bad declaration head"; return false; }
    if (wide) { err = "invalid plan integer"; return false; }  // (the converter's reading of this head)
    const bool fresh = v.id && freshId(v.id);
    if (fail(fsdbplan::variable(v.id, fresh, bits, l, r, N.depth[node])) || fail(fsdbplan::scope_total(scopes += N.depth[node]))) return false;
    if (!parts(node, leaf)) { err = m; return false; }
    if (!N.add_key(node, leaf, uint32_t(given ? s0 : N.slots()))) { err = fsdbplan::duplicate_declaration(); return false; }
    if (!given) N.slot(node, leaf, l, r, bits);
    nr += v.recs.size(); if (fail(fsdbplan::record_total(nr))) return false;
    for (auto& rc : v.recs) { if (fail(fsdbplan::record_kind(rc.kind)) || fail(fsdbplan::record(rc, bits, sp.bus, sp.index_blk, sp.periods))) return false;
      if (rc.kind == 'B') starts.emplace_back(rc.period, uint64_t(rc.block) * 65536 + rc.offset); }
    const uint64_t na = given ? N.off[k + 1] - s0 - 1 : v.aliases.size();
    if (fail(fsdbplan::alias_total(aliases += na))) return false;
    for (uint64_t q = 0; q < na; q++) {
      uint32_t ab = 0, an = 0, al_leaf = 0; int64_t al = 0, ar = 0;
      bool awide = false;
      if (given) { const uint64_t sq = s0 + 1 + q; ab = N.bits[sq]; al = N.left[sq]; ar = N.right[sq]; an = N.node[sq]; al_leaf = N.leaf[sq]; awide = sq == N.first_wide; }
      else if (!detail::head_names(v.aliases[q], N, hc, ab, al, ar, an, al_leaf, awide)) { err = "plan: bad alias head"; return false; }
      if (awide) { err = "invalid plan integer"; return false; }
      if (fail(fsdbplan::alias(ab, bits, al, ar, N.depth[an])) || fail(fsdbplan::scope_total(scopes += N.depth[an]))) return false;
      if (!parts(an, al_leaf)) { err = m; return false; }
      if (!N.add_key(an, al_leaf, uint32_t(given ? s0 + 1 + q : N.slots()))) { err = fsdbplan::duplicate_declaration(); return false; }
      if (!given) N.slot(an, al_leaf, al, ar, ab);
    }
    if (!given) N.off.push_back(N.slots());
  }
  return true; }() : [&]() -> bool {
  std::unordered_set<uint64_t> ids; ids.reserve(sp.vars.size() * 2);
  std::unordered_set<std::string> names; names.reserve(sp.vars.size() * 4);
  uint64_t nr = 0, scopes = 0, aliases = 0, name_bytes = 0;
  auto parts = [&](const std::vector<std::string>& sc, const std::string& nm) {
    for (auto& c : sc) { if ((m = fsdbplan::name_part(c.size()))) return false; if ((name_bytes += c.size()) > cap) { m = "aggregate name byte limit"; return false; } }
    if ((m = fsdbplan::name_part(nm.size()))) return false; if ((name_bytes += nm.size()) > cap) { m = "aggregate name byte limit"; return false; }
    return true; };
  auto key = [](const std::vector<std::string>& sc, const std::string& nm) {  // length-prefixed parts: equal iff the vectors are equal
    std::string k; for (auto& c : sc) { k += std::to_string(c.size()); k += ':'; k += c; } k += std::to_string(nm.size()); k += ':'; k += nm; return k; };
  for (auto& v : sp.vars) {
    uint32_t bits = 0; int64_t l = 0, r = 0; std::vector<std::string> sc; std::string nm;
    bool wide = false; if (!detail::head(v.head, bits, l, r, sc, nm, &wide)) { err = "plan: bad declaration head"; return false; }
    if (wide) { err = "invalid plan integer"; return false; }
    const bool fresh = v.id && ids.insert(v.id).second;
    if (fail(fsdbplan::variable(v.id, fresh, bits, l, r, sc.size())) || fail(fsdbplan::scope_total(scopes += sc.size()))) return false;
    if (!parts(sc, nm)) { err = m; return false; }
    if (!names.insert(key(sc, nm)).second) { err = fsdbplan::duplicate_declaration(); return false; }
    nr += v.recs.size(); if (fail(fsdbplan::record_total(nr))) return false;
    for (auto& rc : v.recs) { if (fail(fsdbplan::record_kind(rc.kind)) || fail(fsdbplan::record(rc, bits, sp.bus, sp.index_blk, sp.periods))) return false;
      if (rc.kind == 'B') starts.emplace_back(rc.period, uint64_t(rc.block) * 65536 + rc.offset); }
    if (fail(fsdbplan::alias_total(aliases += v.aliases.size()))) return false;
    for (auto& a : v.aliases) {
      uint32_t ab = 0; int64_t al = 0, ar = 0; std::vector<std::string> asc; std::string an;
      bool awide = false; if (!detail::head(a, ab, al, ar, asc, an, &awide)) { err = "plan: bad alias head"; return false; }
      if (awide) { err = "invalid plan integer"; return false; }
      if (fail(fsdbplan::alias(ab, bits, al, ar, asc.size())) || fail(fsdbplan::scope_total(scopes += asc.size()))) return false;
      if (!parts(asc, an)) { err = m; return false; }
      if (!names.insert(key(asc, an)).second) { err = fsdbplan::duplicate_declaration(); return false; }
    }
  }
  return true; }();
  wth.join();
  if (!wok) { err = werr; return false; }
  if (!vok) return false;
  if (fail(fsdbplan::bus_adjacency(sp.bus, nt))) return false;
  {  // fsdbplan::windows_present, the lookups split over threads (one message for any miss)
    const size_t T = std::min<size_t>(8, std::max<unsigned>(1, std::thread::hardware_concurrency())), N = starts.size(); std::atomic<bool> miss{false};
    std::vector<std::thread> th; for (size_t t = 0; t < T; t++) th.emplace_back([&, t] { for (size_t k = N * t / T; k < N * (t + 1) / T && !miss.load(std::memory_order_relaxed); k++) if (!tab.find(starts[k].first, starts[k].second)) miss = true; });
    for (auto& x : th) x.join();
    if (miss) { err = "selected stream missing explicit window"; return false; } }
  if (out) *out = std::move(tab);
  return true;
}
inline bool check_plan_sets(const fplan::StructPlan& sp, uint64_t file_size, std::string& err) {
  const char* m = nullptr; auto fail = [&](const char* x) { if (x) { err = x; return true; } return false; };
  uint64_t cap = 0; if (!detail::plan_bytes_ok(sp.text_bytes, file_size, err, cap)) return false;
  if (sp.size != file_size) { err = "source size changed"; return false; }
  const uint64_t nt = sp.periods.size();
  if (fail(fsdbplan::window_count(sp.windows.size())) || fail(fsdbplan::file_times(sp.scale, sp.tmin, sp.tmax)) ||
      fail(fsdbplan::counts(sp.bus.size(), sp.index_blk.size(), nt, sp.vars.size()))) return false;
  for (auto& b : sp.bus) if (fail(fsdbplan::block(b, nt, file_size))) return false;
  for (auto& b : sp.index_blk) if (fail(fsdbplan::block(b, nt, file_size))) return false;
  uint64_t deltas = 0; for (auto& p : sp.periods) { deltas += p.delta.size(); if (fail(fsdbplan::period(p, sp.tmin, sp.tmax, p.delta.size(), deltas))) return false; }
  if (fail(fsdbplan::file_bounds(sp.tmin, sp.tmax, sp.periods))) return false;
  std::map<std::pair<uint32_t, uint64_t>, uint64_t> ends;
  for (auto& w : sp.windows) { if (fail(fsdbplan::window(w.period, w.start, w.end, sp.bus, nt))) return false;
    if (!ends.emplace(std::make_pair(w.period, w.start), w.end).second) { err = fsdbplan::duplicate_window(); return false; } }
  if (fail(fsdbplan::windows_overlap(ends))) return false;
  std::set<uint64_t> ids; std::set<std::vector<std::string>> names; std::map<uint32_t, std::set<uint64_t>> starts;
  uint64_t nr = 0, scopes = 0, aliases = 0, name_bytes = 0;
  auto parts = [&](const std::vector<std::string>& sc, const std::string& nm) {
    for (auto& c : sc) { if ((m = fsdbplan::name_part(c.size()))) return false; if ((name_bytes += c.size()) > cap) { m = "aggregate name byte limit"; return false; } }
    if ((m = fsdbplan::name_part(nm.size()))) return false; if ((name_bytes += nm.size()) > cap) { m = "aggregate name byte limit"; return false; }
    return true; };
  for (auto& v : sp.vars) {
    uint32_t bits = 0; int64_t l = 0, r = 0; std::vector<std::string> sc; std::string nm;
    bool wide = false; if (!detail::head(v.head, bits, l, r, sc, nm, &wide)) { err = "plan: bad declaration head"; return false; }
    if (wide) { err = "invalid plan integer"; return false; }
    const bool fresh = v.id && ids.insert(v.id).second;
    if (fail(fsdbplan::variable(v.id, fresh, bits, l, r, sc.size())) || fail(fsdbplan::scope_total(scopes += sc.size()))) return false;
    if (!parts(sc, nm)) { err = m; return false; }
    { auto key = sc; key.push_back(nm); if (!names.insert(key).second) { err = fsdbplan::duplicate_declaration(); return false; } }
    nr += v.recs.size(); if (fail(fsdbplan::record_total(nr))) return false;
    for (auto& rc : v.recs) { if (fail(fsdbplan::record_kind(rc.kind)) || fail(fsdbplan::record(rc, bits, sp.bus, sp.index_blk, sp.periods))) return false;
      if (rc.kind == 'B') starts[rc.period].insert(uint64_t(rc.block) * 65536 + rc.offset); }
    if (fail(fsdbplan::alias_total(aliases += v.aliases.size()))) return false;
    for (auto& a : v.aliases) {
      uint32_t ab = 0; int64_t al = 0, ar = 0; std::vector<std::string> asc; std::string an;
      bool awide = false; if (!detail::head(a, ab, al, ar, asc, an, &awide)) { err = "plan: bad alias head"; return false; }
      if (awide) { err = "invalid plan integer"; return false; }
      if (fail(fsdbplan::alias(ab, bits, al, ar, asc.size())) || fail(fsdbplan::scope_total(scopes += asc.size()))) return false;
      if (!parts(asc, an)) { err = m; return false; }
      auto key = asc; key.push_back(an); if (!names.insert(key).second) { err = fsdbplan::duplicate_declaration(); return false; }
    }
  }
  if (fail(fsdbplan::bus_adjacency(sp.bus, nt)) || fail(fsdbplan::windows_present(starts, ends))) return false;
  return true;
}

// Port-link options for open(), the same switches as the wrapper's: FSDB2WCZ_PORT_LINKS (port_links),
// FSDB2WCZ_FULL_SCOPE (full_scope) and FSDB2WCZ_FORCE_LOG (force_log). The defaults are the wrapper's defaults (links ON
// with the full-scope declaration, no force log). full_scope and force_log apply only with port_links.
// keep_late: streams that start after the dump start are planned (vars()); the late-start rule still refuses each one on its first
// use (check / changes_planes checked), so only a reader that asks for the unchecked rows of such a stream gets them
// keep_derived: the stored prefix of each reader-computed stream is planned (fplan Options::derived_prefix)
struct LinkOptions { bool port_links = true; bool full_scope = true; std::string force_log; bool keep_late = false; bool carrier_streams = false; bool keep_derived = false; bool own_streams = false; };   // carrier_streams, own_streams: fplan Options::carrier_streams, own_streams (File::own_streams)

class File {
 public:
  using Change = std::function<void(uint64_t t, const uint8_t* codes, uint32_t bits)>;
  using Planes = std::function<void(uint64_t t, const uint8_t* planes, size_t len)>;  // value plane, then unknown plane
  using TypedChange = std::function<void(uint64_t t, const std::string& value)>;
  File(const File&) = delete; File& operator=(const File&) = delete;
  ~File() { list_stop_ = true; if (list_thr_.joinable()) list_thr_.join(); if (links_thr_.joinable()) links_thr_.join(); if (map_ && map_ != MAP_FAILED) munmap(map_, n_); }

  // cache_bytes: decoded-block cache shared by all threads of this File (0 = 64 MiB). nullptr + err on rejection.
  // converter_refusals = true: open as the converter's two attempts do. Plan, apply the per-stream rules to every stream
  // (scan()), and if any stream is refused, plan again with those streams excluded (Options::exclude_streams, id ->
  // reason, the converter's re-plan). vars() and refusals() then equal the converted file's declarations and refused rows,
  // in the same order, and every refusal is a planner refusal with its full record. Costs one scan at open.
  static std::unique_ptr<File> open(const std::string& path, std::string& err, size_t cache_bytes = 0, int threads = 0,
                                    bool converter_refusals = false, const LinkOptions& lo = {}) {
    std::unique_ptr<File> f(new File()); f->cap_ = cache_bytes ? cache_bytes : (size_t(64) << 20); f->threads_ = threads; f->lo_ = lo;
    int fd = ::open(path.c_str(), O_RDONLY); if (fd < 0) { err = "cannot open " + path; return nullptr; }
    struct stat st{}; if (fstat(fd, &st) || st.st_size <= 0) { ::close(fd); err = "cannot stat " + path; return nullptr; }
    f->n_ = size_t(st.st_size); f->map_ = mmap(nullptr, f->n_, PROT_READ, MAP_PRIVATE, fd, 0); ::close(fd);
    if (f->map_ == MAP_FAILED) { err = "cannot map " + path; return nullptr; }
    // the plan step reads the file front to back: readahead for it, then normal (random) access for block reads
    madvise(f->map_, f->n_, MADV_SEQUENTIAL); madvise(f->map_, f->n_, MADV_WILLNEED);
    if (!f->plan({}, err)) return nullptr;
    madvise(f->map_, f->n_, MADV_NORMAL);
    if (converter_refusals) {
      err.clear(); f->scan(err); if (!err.empty()) return nullptr;  // a damaged stream: no file
      std::map<uint64_t, std::string> ex; std::unordered_map<uint64_t, std::string> keep;
      { std::lock_guard<std::mutex> g(f->mu_); for (auto& kv : f->late_) { if (kv.second.empty()) keep.emplace(kv.first, ""); else ex.emplace(kv.first, kv.second); } }
      if (!ex.empty()) {
        if (!f->plan(ex, err)) return nullptr;
        std::lock_guard<std::mutex> g(f->mu_); f->late_.clear();
        for (auto& kv : keep) if (f->index_.find(kv.first) != IdIndex::none) f->late_.emplace(kv.first, "");  // streams already checked and accepted
      }
    }
    return f;
  }

  // The lazy open for in-place readers: the plan only (no whole-file CRC, no whole-file read-ahead), no
  // refusal scan. Per-stream rules apply on each stream's first use (record_planes / stream_refusal: "refused: <reason>",
  // the converter's text); file-level refusals the planner finds (header, index, dump-off, plan checks) still refuse at open.
  // compact = true: the declarations are kept as a Names table only (names()); vars() then carry id, bits and range with
  // empty scope, name and aliases, and the plan's declaration heads are released after the checks.
  static std::unique_ptr<File> open_lazy(const std::string& path, std::string& err, size_t cache_bytes = 0, int threads = 0,
                                         const LinkOptions& lo = {}, bool compact = false) {
    std::unique_ptr<File> f(new File()); f->cap_ = cache_bytes ? cache_bytes : (size_t(64) << 20); f->threads_ = threads; f->crc_ = false; f->lo_ = lo; f->compact_ = compact;
    int fd = ::open(path.c_str(), O_RDONLY); if (fd < 0) { err = "cannot open " + path; return nullptr; }
    struct stat st{}; if (fstat(fd, &st) || st.st_size <= 0) { ::close(fd); err = "cannot stat " + path; return nullptr; }
    f->n_ = size_t(st.st_size); f->map_ = mmap(nullptr, f->n_, PROT_READ, MAP_PRIVATE, fd, 0); ::close(fd);
    if (f->map_ == MAP_FAILED) { err = "cannot map " + path; return nullptr; }
    if (!f->plan({}, err)) return nullptr;
    return f;
  }

  // Named open: the lazy open planned for the asked names only (their scopes' declarations, their
  // streams' index chains; no port links, no whole-file names table). Every asked name that this open cannot serve is in
  // fallback (name -> reason: not declared in its scope here, refused by the planner, or not a stored stream); the caller
  // reads those through a full open. Names are full names as full() prints them, with or without the [l:r] suffix.
  static std::unique_ptr<File> open_named(const std::string& path, const std::vector<std::string>& names, std::string& err,
                                          std::vector<std::pair<std::string, std::string>>& fallback, size_t cache_bytes = 0,
                                          int threads = 0, const LinkOptions& lo = {}, const std::vector<uint64_t>& ids = {}) {
    std::unique_ptr<File> f(new File()); f->cap_ = cache_bytes ? cache_bytes : (size_t(64) << 20); f->threads_ = threads; f->crc_ = false; f->lo_ = lo;
    f->compact_ = true;  // the names as the planner's table (as the helper's lazy open)
    f->named_names_ = names;
    f->named_ids_ = ids;  // also plan every scope holding a declaration with one of these IDs (ids_text(): their FSIDS1 rows)
    std::set<std::string> sc;
    for (auto& nm : names) { int depth = 0; for (size_t i = 0; i < nm.size(); i++) { if (nm[i] == '[') depth++; else if (nm[i] == ']') depth--; else if (nm[i] == '.' && !depth) sc.insert(nm.substr(0, i)); } }
    if (sc.empty() && ids.empty()) { err = "named open: no scope in the asked names"; return nullptr; }
    f->named_.assign(sc.begin(), sc.end());
    int fd = ::open(path.c_str(), O_RDONLY); if (fd < 0) { err = "cannot open " + path; return nullptr; }
    struct stat st{}; if (fstat(fd, &st) || st.st_size <= 0) { ::close(fd); err = "cannot stat " + path; return nullptr; }
    f->n_ = size_t(st.st_size); f->map_ = mmap(nullptr, f->n_, PROT_READ, MAP_PRIVATE, fd, 0); ::close(fd);
    if (f->map_ == MAP_FAILED) { err = "cannot map " + path; return nullptr; }
    // (port links: the planner decodes them only when an asked name or ID has no stream of its own, and then plans the
    // members of the asked nets too, so the link rules see the whole net)
    if (!f->plan({}, err)) return nullptr;
    f->serve_names(names, fallback);
    if (!f->add_off_carriers(err)) return nullptr;
    return f;
  }

  // ---- The default open (API first; the bodies follow in the next commits and return false with err until then) ----
  // open_tree: the scope tree, the counts and the time header; no stream is planned and no declaration is listed. Every
  // later call below works on this File; values come through plan_ords() (or plan_more()) on first request.
  // Ids: a declared name's id is its declaration's file-order ordinal (Decl::ord): the k-th variable record of the file
  // (later tree directories continue the count), so it is the same in every open of the same file and needs no listing.
  // A record that declares several names (struct and package fields) gives each name the same ord and its own sub. A name
  // a scope record declares takes ord = tree_counts().records + the index of that scope record.
  struct TreeScope { uint32_t scope = 0; uint32_t parent = UINT32_MAX; std::string name; uint32_t kind = 0; };  // scope: the interned scope name id; name: last component
  struct TreeDecl { uint64_t ord = 0; uint32_t sub = 0; std::string name; uint64_t native_id = 0; int64_t bits = 0, left = 0, right = 0; uint8_t kind = 0; };  // name: last component; kind: 0 bit vector, 1 real, 2 string, 3 event, 4 declared with no values
  struct TreeCounts { uint64_t scopes = 0; uint64_t records = 0; uint64_t names = 0; bool names_exact = false; };  // names exact once the listing has run
  static std::unique_ptr<File> open_tree(const std::string& path, std::string& err, size_t cache_bytes = 0, int threads = 0, const LinkOptions& lo = {}) {
    std::unique_ptr<File> f(new File()); f->cap_ = cache_bytes ? cache_bytes : (size_t(64) << 20); f->threads_ = threads; f->crc_ = false; f->lo_ = lo;
    f->compact_ = true; f->tree_mode_ = true; f->path_ = path;
    int fd = ::open(path.c_str(), O_RDONLY); if (fd < 0) { err = "cannot open " + path; return nullptr; }
    struct stat st{}; if (fstat(fd, &st) || st.st_size <= 0) { ::close(fd); err = "cannot stat " + path; return nullptr; }
    f->n_ = size_t(st.st_size); f->map_ = mmap(nullptr, f->n_, PROT_READ, MAP_PRIVATE, fd, 0); ::close(fd);
    if (f->map_ == MAP_FAILED) { err = "cannot map " + path; return nullptr; }
    f->ncache_ = std::make_shared<fplan::NamedCache>();
    if (f->lo_.port_links) { File* g = f.get(); f->links_thr_ = std::thread([g] { fplan::prefetch_links((const uint8_t*)g->map_, g->n_, g->ncache_.get()); }); }  // beside the tree read: ready by the first value request
    if (!fplan::tree_info((const uint8_t*)f->map_, f->n_, f->ncache_.get(), f->tree_, err)) return nullptr;
    // ids travel as JSON numbers (exact below 2^53): (ord + 1) | (sub << 32), so ord + 1 < 2^32 and sub < 2^21
    if (f->tree_.records + f->tree_.parent.size() >= (uint64_t(1) << 32) - 1) { err = "this FSDB file has too many variable and scope records for the open's ids (2^32)"; return nullptr; }
    f->sp_.scale = f->tree_.scale; f->sp_.tmin = f->tree_.tmin; f->sp_.tmax = f->tree_.tmax;
    f->kids_.assign(f->tree_.parent.size(), {});
    for (size_t i = 0; i < f->tree_.parent.size(); i++) { const uint32_t p = f->tree_.parent[i]; if (p == UINT32_MAX) f->tops_.push_back(uint32_t(i)); else if (p < f->kids_.size()) f->kids_[p].push_back(uint32_t(i)); }
    f->tree_counts_.scopes = f->tree_.parent.size(); f->tree_counts_.records = f->tree_.records; f->tree_counts_.names = f->tree_.records;
    return f; }
  TreeCounts tree_counts() const { std::lock_guard<std::mutex> g(list_mu_); return tree_counts_; }
  // the top scopes, and one scope's sub-scopes and every name declared in it (complete; cached after the first call)
  bool top_scopes(std::vector<TreeScope>& out, std::string& err) { out.clear();
    if (!tree_mode_) { err = "top_scopes: not an open_tree File"; return false; }
    for (uint32_t t : tops_) out.push_back(tree_scope(t)); return true; }
  bool children(uint32_t scope, std::vector<TreeScope>& subs, std::vector<TreeDecl>& decls, std::string& err) {
    subs.clear(); decls.clear();
    if (!tree_mode_) { err = "children: not an open_tree File"; return false; }
    if (scope >= kids_.size()) { err = "children: no such scope"; return false; }
    for (uint32_t k : kids_[scope]) subs.push_back(tree_scope(k));
    const std::vector<TreeDecl>* d = scope_decls_of(scope_full(scope), err); if (!d) return false;
    decls = *d; return true; }
  // the full name of a declaration (seeks to its record through the scope links; no children call needed first)
  bool name_of(uint64_t ord, uint32_t sub, std::string& full, std::string& err) { full.clear();
    std::string sc; if (!fplan::ord_scope(ncache_.get(), ord, sc, err)) return false;
    const std::vector<TreeDecl>* d = scope_decls_of(sc, err); if (!d) return false;
    for (auto& x : *d) if (x.ord == ord && x.sub == sub) { full = sc + "." + x.name; return true; }
    err = "name_of: no declaration at this position"; return false; }
  // the signal id of a declaration, a JSON-safe number: (ord + 1) | (sub << 32). Unique by construction (ord and sub
  // give one declaration); open_tree refuses a file whose ord + 1 would reach 2^32 and children() one whose sub would
  // reach 2^21, so every id is below 2^53, and every sub-0 declaration's id is below 2^32. 0 is never an id.
  static uint64_t id_of(uint64_t ord, uint32_t sub) { return (ord + 1) | (uint64_t(sub) << 32); }
  // the (ord, sub) of a signal id; false: not an id this open gives (0 in the low 32 bits, or sub at or above 2^21)
  static bool ord_of(uint64_t id, uint64_t& ord, uint32_t& sub) {
    const uint64_t lo = id & 0xffffffffu, hi = id >> 32; if (!lo || hi >= (uint64_t(1) << 21)) return false;
    ord = lo - 1; sub = uint32_t(hi); return true; }
  // the declaration with this signal id and its scope's full name (nullptr with err: not an id, or no such declaration)
  const TreeDecl* decl_of(uint64_t id, std::string& scope, std::string& err) {
    uint64_t ord; uint32_t sub; if (!ord_of(id, ord, sub)) { err = "decl_of: not a signal id"; return nullptr; }
    return decl_of(ord, sub, scope, err); }
  // the declaration at (ord, sub) and its scope's full name (nullptr with err: no such declaration)
  const TreeDecl* decl_of(uint64_t ord, uint32_t sub, std::string& scope, std::string& err) {
    if (!fplan::ord_scope(ncache_.get(), ord, scope, err)) return nullptr;
    const std::vector<TreeDecl>* d = scope_decls_of(scope, err); if (!d) return nullptr;
    for (auto& x : *d) if (x.ord == ord && x.sub == sub) return &x;
    err = "name_of: no declaration at this position"; return nullptr; }
  // plan_ords with the unserved declarations as Refusal records: each (position in ords, index into refusals()). A name
  // the plan already refused keeps its record; any other gets one appended (scope, name, bits, left, right, is_string,
  // nonbit from the declaration; id = its value ID, 0 if none). The indexes stay valid: refusals() only grows at its front
  // part (the per-stream refusals follow it).
  bool plan_ords(const std::vector<std::pair<uint64_t, uint32_t>>& ords, std::vector<std::pair<size_t, size_t>>& unserved, std::string& err) {
    unserved.clear(); std::vector<std::pair<std::string, std::string>> un; if (!plan_ords(ords, un, err)) return false;
    if (un.empty()) return true;
    std::unordered_map<std::string, size_t> why; for (auto& u : un) why.emplace(u.first, why.size());
    std::lock_guard<std::mutex> g(mu_);
    std::unordered_map<std::string, size_t> have; for (size_t i = 0; i < refused_.size(); i++) have.emplace(refused_[i].full_name, i);
    for (size_t i = 0; i < ords.size(); i++) {
      std::string sc, e, full; const TreeDecl* d = decl_of(ords[i].first, ords[i].second, sc, e);
      full = d ? sc + "." + d->name : std::to_string(ords[i].first) + ":" + std::to_string(ords[i].second);
      auto w = why.find(full); if (w == why.end()) continue;
      auto h = have.find(full); if (h != have.end()) { unserved.push_back({i, h->second}); continue; }
      Refusal x; x.full_name = full; x.reason = un[w->second].second;
      if (d) { x.id = d->native_id; x.bits = d->bits; x.left = d->left; x.right = d->right; x.is_string = d->kind == 2; x.nonbit = d->kind == 1 ? 1 : d->kind == 3 ? 2 : 0;
        x.name = d->name; x.scope = split_scope(sc); }
      have.emplace(full, refused_.size()); unserved.push_back({i, refused_.size()}); refused_.push_back(std::move(x)); }
    return true; }
  // the typed() index of a real or string declaration after plan_ords (SIZE_MAX: none planned, or not real or string)
  size_t typed_of_ord(uint64_t ord, uint32_t sub) {
    auto it = ord_name_.find({ord, sub}); if (it == ord_name_.end()) return SIZE_MAX;
    if (typed_ix_n_ != typed_.size()) { typed_ix_.clear(); for (size_t k = 0; k < typed_.size(); k++) for (auto& n : typed_[k].names) { std::string f; for (auto& c : n.first) { f += c; f += '.'; } typed_ix_.emplace(f + n.second, k); } typed_ix_n_ = typed_.size(); }
    auto t = typed_ix_.find(it->second); return t == typed_ix_.end() ? SIZE_MAX : t->second; }
  // a full scope name split at the dots outside brackets and outside escaped names (a component starting with '\' runs to its space)
  static std::vector<std::string> split_scope(const std::string& s) {
    std::vector<std::string> out; size_t a = 0, i = 0; int depth = 0; bool esc = false;
    for (; i < s.size(); i++) { const char c = s[i]; if (i == a && c == '\\') esc = true; if (esc) { if (c == ' ') esc = false; continue; }
      if (c == '[') depth++; else if (c == ']') depth--; else if (c == '.' && !depth) { out.push_back(s.substr(a, i - a)); a = i + 1; } }
    out.push_back(s.substr(a)); return out; }
  // plan the streams of these declarations (any ord of the file); unserved: one reason per (ord, sub) that has no values
  bool plan_ords(const std::vector<std::pair<uint64_t, uint32_t>>& ords, std::vector<std::pair<std::string, std::string>>& unserved, std::string& err) {
    unserved.clear(); err.clear(); std::vector<std::string> names; std::vector<std::pair<uint64_t, uint32_t>> keys;
    for (auto& o : ords) { std::string nm, e; if (!name_of(o.first, o.second, nm, e)) { unserved.push_back({std::to_string(o.first) + ":" + std::to_string(o.second), e}); continue; }
      ord_name_[o] = nm; names.push_back(nm); }
    if (names.empty()) return true;
    std::vector<std::pair<std::string, std::string>> un;
    if (links_thr_.joinable()) links_thr_.join();  // the port links decoded since the open
    if (!tree_planned_) {  // the first plan: as open_named of these names
      named_names_ = names; std::set<std::string> sc;
      for (auto& nm : names) { int depth = 0; for (size_t i = 0; i < nm.size(); i++) { if (nm[i] == '[') depth++; else if (nm[i] == ']') depth--; else if (nm[i] == '.' && !depth) sc.insert(nm.substr(0, i)); } }
      named_.assign(sc.begin(), sc.end());
      if (!plan({}, err)) return false; tree_planned_ = true; serve_names(names, un);
    } else if (!plan_more({}, names, err, un)) return false;
    unserved.insert(unserved.end(), un.begin(), un.end()); return true; }
  // the vars() index serving a declaration after plan_ords (SIZE_MAX: not planned or no stream of its own)
  size_t var_of_ord(uint64_t ord, uint32_t sub) const {
    auto it = ord_name_.find({ord, sub}); if (it == ord_name_.end()) return SIZE_MAX;
    auto v = named_ix_.find(it->second); if (v != named_ix_.end()) return v->second;
    auto x = extra_ix_.find(it->second); return x != extra_ix_.end() ? x->second : SIZE_MAX; }
  // the background listing: a whole lazy open of the same file on its own thread (every name, for name search and the
  // exact counts), then the whole-file stream check over every stream of the file (check(), as the whole open's
  // background check). state 0 not started, 1 listing, 2 checking, 3 done, 4 refused (err: the open's refusal, or the
  // first stream check that failed on a damaged file). names: the listed names (with aliases); refused, typed: the
  // whole open's refusal and typed-row counts; bad_streams: streams the per-stream rules refuse (which ones: bad_streams()).
  struct ListingState { int state = 0; uint64_t names = 0, refused = 0, typed = 0, streams = 0, streams_checked = 0, bad_streams = 0; std::string err; double list_s = 0, check_s = 0; };
  ListingState listing_state() const { std::lock_guard<std::mutex> g(list_mu_); return listing_; }
  void start_listing() {
    if (list_thr_.joinable() || !tree_mode_) return;
    { std::lock_guard<std::mutex> g(list_mu_); listing_.state = 1; }
    list_thr_ = std::thread([this] {
      auto clk = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
      const double t0 = clk(); std::string e;
      std::shared_ptr<File> w(open_lazy(path_, e, cap_, threads_, lo_, /*compact=*/true).release());
      if (!w) { std::lock_guard<std::mutex> g(list_mu_); listing_.state = 4; listing_.err = e; return; }
      const double t1 = clk();
      { std::lock_guard<std::mutex> g(list_mu_); listing_.state = 2; listing_.names = w->names() ? w->names()->slots() : 0; listing_.refused = w->refusals().size();
        listing_.typed = w->typed().size(); listing_.streams = w->vars().size(); listing_.list_s = t1 - t0; list_file_ = w; tree_counts_.names = listing_.names; tree_counts_.names_exact = true; }
      std::atomic<uint64_t> bad{0}, done{0}; std::atomic<size_t> next{0}; std::atomic<bool> failed{false}; std::string ferr; std::mutex fm;
      const size_t NV = w->vars().size(); const unsigned T = threads_ > 0 ? unsigned(threads_) : std::max(1u, std::thread::hardware_concurrency());
      auto work = [&] { std::string why, e2;
        for (size_t i; !list_stop_ && !failed && (i = next.fetch_add(1)) < NV;) {
          if (!w->check(w->vars()[i].id, why, e2)) { std::lock_guard<std::mutex> g(fm); if (!failed.exchange(true)) ferr = e2; return; }
#ifdef SIGREAD_TEST_HOOKS
          if (const char* tb = getenv("SIGREAD_TEST_BAD_EVERY")) if (why.empty() && atoi(tb) > 0 && i % size_t(atoi(tb)) == 0) why = "test-only bad stream";  // TEST-ONLY: every Nth stream refused
#endif
          if (!why.empty()) { bad++; std::lock_guard<std::mutex> g(list_mu_); bad_.push_back({i, why}); }
          if ((++done & 1023) == 0) { std::lock_guard<std::mutex> g(list_mu_); listing_.streams_checked = done; listing_.bad_streams = bad; } } };
      { std::vector<std::thread> th; for (unsigned k = 1; k < T; k++) th.emplace_back(work); work(); for (auto& t : th) t.join(); }
      if (failed) { std::lock_guard<std::mutex> g(list_mu_); listing_.state = 4; listing_.err = ferr; return; }
      std::lock_guard<std::mutex> g(list_mu_); listing_.streams_checked = done; listing_.bad_streams = bad; listing_.check_s = clk() - t1;
      if (!list_stop_) listing_.state = 3; });
  }
  // the streams the background check refused so far (all of them once state is 3), each with its value ID, the reason and
  // every name that reads it (the var and its aliases): full name and signal id (id_of; 0 if the tree has no declaration
  // of that name), so a reader withdraws exactly those signals. In check order (threads: not file order).
  struct BadStream { uint64_t native_id = 0; std::string why; std::vector<std::pair<std::string, uint64_t>> names; };
  bool bad_streams(std::vector<BadStream>& out, std::string& err) {
    out.clear(); std::vector<std::pair<size_t, std::string>> b; std::shared_ptr<File> w;
    { std::lock_guard<std::mutex> g(list_mu_); b = bad_; w = list_file_; }
    if (b.empty()) return true;
    if (!w) { err = "bad_streams: no listing"; return false; }
    auto sid = [&](const std::vector<std::string>& sc, const std::string& nm) -> uint64_t {
      std::string s, e; for (auto& c : sc) { if (!s.empty()) s += "."; s += c; }
      const std::vector<TreeDecl>* d = scope_decls_of(s, e); if (!d) return 0;
      for (auto& x : *d) if (x.name == nm) return id_of(x.ord, x.sub);
      return 0; };
    auto full = [](const std::vector<std::string>& sc, const std::string& nm) { std::string s; for (auto& c : sc) s += c + "."; return s + nm; };
    const Names* N = w->names(); const bool slots = N && N->off.size() == w->vars().size() + 1;  // (the compact listing: names as slots)
    for (auto& x : b) { const Var& v = w->vars()[x.first]; BadStream r; r.native_id = v.id; r.why = x.second;
      if (slots) for (uint64_t k = N->off[x.first]; k < N->off[x.first + 1]; k++) { const auto sc = N->path(N->node[k]); r.names.push_back({N->full(k), sid(sc, N->str[N->leaf[k]])}); }
      else { r.names.push_back({full(v.scope, v.name), sid(v.scope, v.name)});
        for (auto& al : v.aliases) r.names.push_back({full(al.scope, al.name), sid(al.scope, al.name)}); }
      out.push_back(std::move(r)); }
    return true; }
  // the listing's File (every name: names(), refusals(), typed()) once state is 2 or later, else nullptr
  const File* listing_file() const { std::lock_guard<std::mutex> g(list_mu_); return list_file_.get(); }

  // plan_more: plan more names and value IDs into this open, with the same map and LinkOptions. The new part is planned
  // alone (the scopes of the new names, the declarations of the new IDs), starting from this open's declaration skim,
  // scope tree and decoded port links (ncache_), and appended to the open: earlier vars() indexes and decoded blocks
  // stay valid. When the new part cannot be appended (its file tables, records, names or stream windows clash with the
  // open's), the union of every ask is planned again, as open_named of the union plans it; last_plan_more() says which.
  // unserved: one reason per asked name that this open cannot serve, and per asked ID with no planned declaration. It
  // must not run while another thread reads this File.
  bool plan_more(const std::vector<uint64_t>& ids, const std::vector<std::string>& names, std::string& err,
                 std::vector<std::pair<std::string, std::string>>& unserved) {
    unserved.clear(); err.clear(); last_more_.clear();
    std::vector<std::string> new_names; std::vector<uint64_t> new_ids;
    { std::unordered_set<std::string> seen(named_names_.begin(), named_names_.end());  // sets: a std::find per name was quadratic
      for (auto& nm : names) if (seen.insert(nm).second) { named_names_.push_back(nm); new_names.push_back(nm); } }
    { std::unordered_set<uint64_t> seen(named_ids_.begin(), named_ids_.end());
      for (uint64_t id : ids) if (seen.insert(id).second) { named_ids_.push_back(id); new_ids.push_back(id); } }
    std::set<std::string> sc(named_.begin(), named_.end()), add;  // add: the scopes of the new names (a planned scope plans only the asked streams)
    for (auto& nm : new_names) { int depth = 0; for (size_t i = 0; i < nm.size(); i++) { if (nm[i] == '[') depth++; else if (nm[i] == ']') depth--; else if (nm[i] == '.' && !depth) add.insert(nm.substr(0, i)); } }
    sc.insert(add.begin(), add.end()); named_.assign(sc.begin(), sc.end());
    bool full = !compact_ || getenv("SIGREAD_PLAN_MORE_FULL");  // (tests: the union re-plan)
    if (!full && (!add.empty() || !new_ids.empty())) {
      std::string why; const int r = plan_append(std::vector<std::string>(add.begin(), add.end()), new_ids, new_names, err, why);
      if (r < 0) return false;
      if (r == 0) { full = true; last_more_ = "union: " + why; } else last_more_ = "appended";
    } else if (!full) last_more_ = "nothing new";
    if (full) { if (last_more_.empty() || last_more_ == "nothing new") last_more_ = "union"; if (!plan({}, err)) return false; named_ix_.clear(); extra_ix_.clear(); }
    std::vector<std::pair<std::string, std::string>> fb; serve_names(full ? named_names_ : names, fb);
    if (!add_off_carriers(err)) return false;
    std::set<std::string> asked(names.begin(), names.end()); for (auto& x : fb) if (asked.count(x.first)) unserved.push_back(x);
    std::unordered_map<uint64_t, size_t> rf;  // the first refusal of each ID (a scan of refused_ per ID was quadratic)
    for (uint64_t id : ids) if (index_.find(id) == IdIndex::none) {
      if (rf.empty()) for (size_t i = refused_.size(); i-- > 0;) rf[refused_[i].id] = i;
      std::string why = "no planned declaration with this ID";
      auto it = rf.find(id); if (it != rf.end()) why = "refused in the named open: " + refused_[it->second].reason;
      unserved.push_back({std::to_string(id), why}); }
    return true;
  }
  // the declared width and range of each asked value ID (each distinct ID once, in asked order), from the declaration
  // records only: no stream is planned and vars() does not change. A named open reuses its declaration skim.
  bool widths(const std::vector<uint64_t>& ids, std::vector<fplan::IdWidth>& out, std::string& err) {
    if (!ncache_) ncache_ = std::make_shared<fplan::NamedCache>();
    return fplan::id_widths((const uint8_t*)map_, n_, ids, ncache_.get(), out, err); }
  // open_named with port links on: each asked value ID as this open reads it (on: the ID its values come from and whether
  // it has values) and as an open with port links off would (off), from the same plan. declared = false: no planned
  // declaration has the ID. ids_text_off(): the FSIDS1 rows as resolved with port links off (open_named with IDs).
  struct LinkView { uint64_t id = 0; bool declared = false; uint64_t on = 0, off = 0; bool on_values = false, off_values = false; };
  bool link_views(const std::vector<uint64_t>& ids, std::vector<LinkView>& out, std::string& err) const {
    out.clear(); err.clear();
    if (!lo_.port_links || (named_.empty() && named_ids_.empty())) { err = "link views need a named open with port links on"; return false; }
    for (uint64_t id : ids) { LinkView v; v.id = id; auto it = lview_.find(id);
      if (it != lview_.end()) { v.declared = true; v.on = it->second.on; v.off = it->second.off; v.on_values = it->second.on_values; v.off_values = it->second.off_values; }
      out.push_back(v); }
    return true; }
  const std::string& ids_text_off() const { return ids_off_; }
  // how the last plan_more planned: "appended" (vars() kept, new vars after them), "nothing new", or "union..." (re-planned)
  const std::string& last_plan_more() const { return last_more_; }
  const std::string& last_plan_more_stats() const { return more_stats_; }  // (DEV) the appended plan's planner phase marks and the merge times

 private:
  // open_named / plan_more: map each asked name to its var (named_ix_); the others go to fallback with the reason
  void serve_names(const std::vector<std::string>& names, std::vector<std::pair<std::string, std::string>>& fallback) {
    File* f = this; const LinkOptions& lo = lo_;
    const char* NOIX = "extended ID has no qualified value index";
    std::unordered_map<std::string, size_t> by; std::unordered_map<std::string, std::string> refd;
    auto bare = [](const std::string& x) { if (!x.empty() && x.back() == ']') { size_t b = x.rfind('['); if (b != std::string::npos) return x.substr(0, b); } return x; };
    for (size_t k = 0; k < f->vars_.size(); k++) {
      size_t kk = k;
#ifdef SIGREAD_TEST_HOOKS
      if (getenv("SIGREAD_TEST_NAMED_RED") && f->vars_.size() > 1) kk = (k + 1) % f->vars_.size();  // TEST-ONLY red: each name served from its neighbour's stream
#endif
      for (uint64_t sl = f->names_.off[k]; sl < f->names_.off[k + 1]; sl++) { const std::string a = f->names_.full(sl); by.emplace(a, kk); by.emplace(bare(a), kk); } }
    for (auto& e : f->extra_ix_) { by.emplace(e.first, e.second); by.emplace(bare(e.first), e.second); }
    for (auto& r : f->refused_) { refd.emplace(r.full_name, r.reason); refd.emplace(bare(r.full_name), r.reason); }
    for (auto& nm : names) {
      if (by.count(nm)) { f->named_ix_[nm] = by[nm]; continue; }
      auto it = refd.find(nm);
      std::string why = it == refd.end() ? "not served by the named open (not declared as a stored stream in its scope here)" : "refused in the named open: " + it->second;
      if (it != refd.end() && it->second == NOIX) why += lo.port_links ? " (no stream of its own: a port copy the port-link rules did not link)" : " (no stream of its own: a port copy; port links are off)";
      fallback.push_back({nm, why});
    }
  }
 public:

  // the converter's plan consistency checks on this file's plan (open() already ran them and refuses on failure)
  bool plan_check(std::string& err) const { return check_plan(sp_, n_, err); }
  const std::vector<Var>& vars() const { return vars_; }
  // open_named with IDs: the planned declarations as FSIDS1 rows (the planner's --ids text; every declaration of an asked ID)
  const std::string& ids_text() const { return ids_text_; }
  // empties the decoded-block cache (blocks decode again on their next use); -> the bytes it held
  size_t drop_cache() { std::lock_guard<std::mutex> g(mu_); const size_t b = cached_; cache_.clear(); cached_ = 0; return b; }
  // the file's resident pages given back (a read-only private map: a later read faults them in again from the file)
  void drop_pages() const { if (map_ && map_ != MAP_FAILED && n_) madvise(map_, n_, MADV_DONTNEED); }
  // the compact open's name table (nullptr otherwise) and var k's full name in either form
  const Names* names() const { return compact_ ? &names_ : nullptr; }
  Names* names_mut() { return compact_ ? &names_ : nullptr; }  // (a reader may add its own paths and strings; the slots stay)
  std::string var_full(size_t k) const { return compact_ ? names_.full(names_.off[k]) : full(vars_[k]); }
  // value-carrying native IDs that no declaration references (+fsdbfile layout); the converter declares each one as
  // $unreferenced_value_ids.id_<ID> without values
  const std::vector<uint64_t>& unreferenced_ids() const { return unref_; }
  // with LinkOptions::own_streams: the planner's own-stream list from this open's plan (fplan Result::own_streams)
  const std::vector<uint64_t>& own_streams() const { return own_; }
  uint64_t stored_streams() const { return stored_; }  // native IDs with a stream in the value index (0 before a plan)
  // the IDs of the reader-computed streams (the planner's derived rows: a stored prefix, then computed); with keep_derived
  // their prefix is planned as the stream, without it they are refused
  const std::vector<uint64_t>& derived_ids() const { return derived_; }
  // the planned records of id's stream, in order (empty for an unknown or refused id). No decode, no per-stream check:
  // a stream refused on first use still lists its records here.
  std::vector<Record> records(uint64_t id) const {
    std::vector<Record> out; const size_t ix = index_.find(id); if (ix == IdIndex::none) return out;
    for (auto& r : sp_.vars[ix].recs) out.push_back({rec_begin(r), r.kind == 'B' ? r.end : 0, r.count, r.kind, r.kind == 'B'});
    return out; }
  // the same records appended to out (one table for many ids)
  void records_into(uint64_t id, std::vector<Record>& out) const {
    const size_t ix = index_.find(id); if (ix == IdIndex::none) return;
    for (auto& r : sp_.vars[ix].recs) out.push_back({rec_begin(r), r.kind == 'B' ? r.end : 0, r.count, r.kind, r.kind == 'B'}); }
  // every stored change of record k of id (records() order) with t <= upto, as planes (see changes_planes). Applies the
  // per-stream rules first: a refused id fails with "refused: <reason>".
  bool record_planes(uint64_t id, size_t k, uint64_t upto, const Planes& cb, std::string& err) {
    std::string why; if (!check(id, why, err)) return false; if (!why.empty()) { err = "refused: " + why; return false; }
    const size_t ix = index_.at(id); const auto& recs = sp_.vars[ix].recs; if (k >= recs.size()) { err = "record index out of range"; return false; }
    try { decode(vars_[ix], recs[k], [&](uint64_t t, const uint8_t* p, size_t len) { if (t > upto) throw detail::Stop{}; cb(t, p, len); }); }
    catch (const detail::Stop&) {} catch (const std::exception& e) { err = e.what(); return false; }
    return true; }
  // record_planes with record k's own stream-header rule only (an in-place reader that reads part of a stream): the other
  // records' headers and the late-start rule are left to stream_refusal / check (the reader runs them later over the whole
  // stream). A stream already checked keeps its result; a refusing header of record k runs the whole per-stream check,
  // so the reason is the converter's (its precedence over every record).
  bool record_planes_own(uint64_t id, size_t k, uint64_t upto, const Planes& cb, std::string& err) {
    const size_t ix = index_.find(id); if (ix == IdIndex::none) { err = "unknown or refused id " + std::to_string(id); return false; }
    bool known = false;
    { std::lock_guard<std::mutex> g(mu_); auto it = late_.find(id); if (it != late_.end()) { if (!it->second.empty()) { err = "refused: " + it->second; return false; } known = true; } }
    const auto& recs = sp_.vars[ix].recs; if (k >= recs.size()) { err = "record index out of range"; return false; }
    try {
      if (!known) {
        const auto& r = recs[k]; std::string w;
        if (r.kind == 'B') w = fsdbraw::stream_header_refusal(*block(false, r.block), r.offset, vars_[ix].bits);
        else if (r.kind == 'I') w = fsdbraw::stream_header_refusal(*block(true, r.index_blk), r.vc, vars_[ix].bits);
        if (!w.empty()) { std::string why; if (!check(id, why, err)) return false; if (!why.empty()) { err = "refused: " + why; return false; } }
      }
      decode(vars_[ix], recs[k], [&](uint64_t t, const uint8_t* p, size_t len) { if (t > upto) throw detail::Stop{}; cb(t, p, len); });
    }
    catch (const detail::Stop&) {} catch (const std::exception& e) { err = e.what(); return false; }
    return true; }
  // the stream's per-stream result is known (check / stream_refusal / scan ran on it)
  bool stream_checked(uint64_t id) const { std::lock_guard<std::mutex> g(mu_); return late_.count(id) > 0; }
  // planner refusals (at open) + per-stream refusals found so far (first use, or scan())
  std::vector<Refusal> refusals() const {
    std::lock_guard<std::mutex> g(mu_); auto r = refused_; std::map<uint64_t, std::string> lt(late_.begin(), late_.end());
    for (auto& kv : lt) if (!kv.second.empty()) { const size_t k = index_.at(kv.first); const Var& v = vars_[k]; Refusal x; x.id = kv.first; x.full_name = var_full(k); x.reason = kv.second;
      if (compact_) { x.node = names_.node[names_.off[k]]; x.name = names_.str[names_.leaf[names_.off[k]]]; } else { x.scope = v.scope; x.name = v.name; }
      x.bits = v.bits; x.left = v.left; x.right = v.right; x.stream = true; r.push_back(std::move(x)); }
    return r; }
  // open_named with port links on: the refusals an open with port links off gives (planner refusals of that plan, plus
  // the per-stream refusals found so far for the streams that plan has). ids_only = false: an open of the same names and
  // IDs; true: an open of the asked IDs alone (no names: the scopes of the asked names are not planned whole). Same
  // fields as refusals(); node is a names() node. Each links-off plan is built on its first call, from the open's cached
  // skim and scope tree (NVDLA cones: about 0.15 s); a later plan_more adds the new names and IDs to it.
  bool refusals_off(std::vector<Refusal>& out, std::string& err, bool ids_only = false) {
    OffView& S = off_[ids_only ? 1 : 0];
    if (!S.done && S.err.empty()) {
      if (!lo_.port_links || !compact_ || (named_.empty() && named_ids_.empty())) S.err = "the links-off refusals need a named open with port links on";
      else if (ids_only && named_ids_.empty()) S.err = "the links-off refusals by ID need asked IDs";
      else { std::string e2; if (!plan_off(S, ids_only ? std::vector<std::string>() : named_, named_ids_, ids_only ? std::vector<std::string>() : named_names_, e2)) S.err = e2; } }
    out.clear(); if (!S.done) { err = S.err; return false; }
    std::lock_guard<std::mutex> g(mu_); out = S.ref; std::map<uint64_t, std::string> lt(late_.begin(), late_.end());
    for (auto& kv : lt) if (!kv.second.empty() && S.ids.count(kv.first)) { const size_t k = index_.at(kv.first); const Var& v = vars_[k]; Refusal x; x.id = kv.first; x.full_name = var_full(k); x.reason = kv.second;
      if (compact_) { x.node = names_.node[names_.off[k]]; x.name = names_.str[names_.leaf[names_.off[k]]]; } else { x.scope = v.scope; x.name = v.name; }
      x.bits = v.bits; x.left = v.left; x.right = v.right; x.stream = true; out.push_back(std::move(x)); }
    return true; }
  const std::string& label() const { return label_; }
  // Per asked ID, what this open knows about it (open_named callers: one row per ID, in the asked order).
  // declared: a planned declaration has this ID (bits/left/right: its declared range); refused: the planner refused it
  // (reason in verdict, range from the refusal). records: its planned records (records() gives the chains).
  // own_known/own_stream: with LinkOptions::own_streams, whether the ID is on a net where a port copy has its own stream.
  // derived/derived_end: a reader-computed stream whose stored prefix ends at T (file units).
  // check: the per-stream rules are run (stream header, late start; the same as the first read) and verdict is their
  // reason, "" when accepted; first_t is the first stored change, late = first_t after the dump start (tBegin()).
  struct IdStatus { uint64_t id = 0; bool declared = false, refused = false; int64_t bits = 0, left = 0, right = 0; size_t records = 0;
    bool own_known = false, own_stream = false, derived = false; uint64_t derived_end = 0;
    bool checked = false, late = false, has_first = false; uint64_t first_t = 0; std::string verdict;
    uint64_t serving = 0; size_t serving_records = 0; };  // the stream that serves the ID's values (its FSIDS1 "resolved" ID; 0: none) and its record count
  bool id_status(const std::vector<uint64_t>& ids, std::vector<IdStatus>& out, std::string& err, bool check_streams = true) {
    out.clear(); err.clear(); std::unordered_map<uint64_t, size_t> rf;
    // the serving stream of an ID: the planned var that serves the full name of its first FSIDS1 row (as a read by name
    // does: the planner may file a name's values under another ID's stream), else the ID's own var
    std::unordered_map<uint64_t, uint64_t> res;
    if (!ids_text_.empty() && compact_) {
      std::unordered_map<std::string, size_t> by;
      for (size_t k = 0; k < vars_.size(); k++) for (uint64_t sl = names_.off[k]; sl < names_.off[k + 1]; sl++) by.emplace(names_.full(sl), k);
      for (auto& e : extra_ix_) by.emplace(e.first, e.second);
      size_t a = 0; while (a < ids_text_.size()) { size_t b = ids_text_.find('\n', a); if (b == std::string::npos) b = ids_text_.size();
        if (ids_text_[a] != '#') { const char* p = ids_text_.c_str() + a; char* e = nullptr; std::strtoull(p, &e, 10); const uint64_t idc = std::strtoull(e, &e, 10);
          if (!res.count(idc)) { size_t tabs = 0, q = a; while (q < b && tabs < 7) { if (ids_text_[q] == '\t') tabs++; q++; }
            auto it = tabs == 7 ? by.find(ids_text_.substr(q, b - q)) : by.end(); if (it != by.end()) res.emplace(idc, vars_[it->second].id); } }
        a = b + 1; } }
    for (size_t k = 0; k < refused_.size(); k++) rf.emplace(refused_[k].id, k);
    for (uint64_t id : ids) {
      IdStatus s; s.id = id; const size_t ix = index_.find(id);
      if (ix != IdIndex::none) { s.declared = true; s.bits = vars_[ix].bits; s.left = vars_[ix].left; s.right = vars_[ix].right; s.records = sp_.vars[ix].recs.size(); }
      else { auto it = rf.find(id); if (it != rf.end()) { const Refusal& r = refused_[it->second]; s.refused = true; s.verdict = r.reason; s.bits = r.bits; s.left = r.left; s.right = r.right; } }
      s.own_known = lo_.own_streams; s.own_stream = lo_.own_streams && std::binary_search(own_.begin(), own_.end(), id);
      auto d = dpre_.find(id); if (d != dpre_.end()) { s.derived = true; s.derived_end = d->second; }
      { auto it = res.find(id); const uint64_t sv = it != res.end() ? it->second : (s.declared ? id : 0); const size_t si = sv ? index_.find(sv) : IdIndex::none;
        if (si != IdIndex::none && !sp_.vars[si].recs.empty()) { s.serving = sv; s.serving_records = sp_.vars[si].recs.size(); } }
      if (check_streams && s.declared) {
        std::string why; if (!check(id, why, err)) return false; s.checked = true; s.verdict = why;
        const auto& recs = sp_.vars[ix].recs;
        if (why.empty() && !recs.empty()) {
          try { decode(vars_[ix], recs[0], [&](uint64_t t, const uint8_t*, size_t) { s.first_t = t; s.has_first = true; throw detail::Stop{}; }); }
          catch (const detail::Stop&) {} catch (const std::exception& e) { err = e.what(); return false; }
          s.late = s.has_first && s.first_t > sp_.tmin; }
      }
      out.push_back(std::move(s));
    }
    return true; }
  // open_named: the port-link decision for each asked ID that is a port copy (one row per decoded link pair or decode
  // refusal of that copy). source: the stored ID it reads when rule is "linked", else its owner or candidate (0: none);
  // refusal: the text the converter gives the copy ("" when it has values: linked, or a stream of its own). false with
  // err when this open did not decode the port links (every asked name and ID had a stream of its own, or links off).
  // ids empty: every decision of this open (the whole decoded table).
  struct PortLink { uint64_t copy = 0, source = 0; std::string rule, refusal; };
  bool port_links(const std::vector<uint64_t>& ids, std::vector<PortLink>& out, std::string& err) const {
    out.clear(); if (!links_decoded_) { err = "port links were not decoded in this open"; return false; }
    std::unordered_set<uint64_t> want(ids.begin(), ids.end()); std::unordered_set<uint64_t> nix;
    const bool all = ids.empty();
    for (auto& r : refused_) if ((all || want.count(r.id)) && r.reason == "extended ID has no qualified value index") nix.insert(r.id);
    for (auto& d : links_) if (all || want.count(d.copy)) {
      PortLink p; p.copy = d.copy; p.source = d.source; p.rule = d.rule;
      if (nix.count(d.copy)) { auto w = link_why_.find(d.copy); p.refusal = w != link_why_.end() ? w->second : "port copy: values not linked yet"; }
      out.push_back(std::move(p)); }
    return true; }
  const std::vector<Typed>& typed() const { return typed_; }
  // rows of typed()[k] with t in [t0, t1], preceded by the last row before t0 when there is no row at t0
  bool typed_changes(size_t k, uint64_t t0, uint64_t t1, const TypedChange& cb, std::string& err) const {
    if (k >= typed_.size()) { err = "typed index out of range"; return false; }
    const auto& r = typed_[k].rows; size_t a = 0; while (a < r.size() && r[a].first < t0) a++;
    if (a > 0 && (a == r.size() || r[a].first > t0)) cb(r[a - 1].first, r[a - 1].second);
    for (size_t i = a; i < r.size() && r[i].first <= t1; i++) cb(r[i].first, r[i].second);
    return true; }
  uint64_t tBegin() const { return sp_.tmin; }
  uint64_t tEnd() const { return sp_.tmax; }
  int timescaleExp() const { return sp_.scale; }

  // apply the per-stream rules to every stream now (the converter's refusal scan); returns the number refused
  // The converter's refusal scan order (run_plan_threaded, RUN_PLAN_REFUSALS path), on `threads` threads (0 = the open()
  // value, then the hardware count): (1) every bus record's stream header, in (bus block, var, record) order, each block
  // decompressed once per thread; a var's refusal = its refusing bus record with the lowest (block, record); (2) for
  // vars with none, the first refusing inline bus record in record order; (3) for vars with neither, late start (first
  // stored change after the dump start). Same rows, precedence and texts as the per-stream check (stream_refusal());
  // tests/test_sigread_api.sh SCANORDER compares the two. Streams already checked keep their result.
  // only != nullptr: the same scan over those ids only (the others are left as they are: checked on first use)
  size_t scan(std::string& err, int threads = 0, const std::unordered_set<uint64_t>* only = nullptr) {
    err.clear();
    const unsigned T = threads > 0 ? unsigned(threads) : threads_ > 0 ? unsigned(threads_) : std::max(1u, std::thread::hardware_concurrency());
    const size_t NV = vars_.size(); std::vector<char> done(NV, 0); std::vector<std::string> why(NV);
    { std::lock_guard<std::mutex> g(mu_); for (size_t k = 0; k < NV; k++) if (late_.count(vars_[k].id) || (only && !only->count(vars_[k].id))) done[k] = 1; }
    auto run = [&](size_t n, auto&& body) {  // body(t, lo, hi) on T threads over [0, n); first error wins (thread order)
      std::vector<std::string> terr(T); std::vector<std::thread> th; const unsigned U = unsigned(std::min<size_t>(T, std::max<size_t>(n, 1)));
      for (unsigned t = 0; t < U; t++) th.emplace_back([&, t] { try { body(t, n * t / U, n * (t + 1) / U); } catch (const std::exception& e) { terr[t] = e.what(); } });
      for (auto& x : th) x.join(); for (auto& e : terr) if (!e.empty()) { err = e; return false; } return true; };
    // (1) bus record headers, block-ordered
    struct Hit { uint32_t block, k, rec; uint32_t off; };
    std::vector<Hit> all;
    for (size_t k = 0; k < NV; k++) if (!done[k]) { const auto& rs = sp_.vars[k].recs; for (size_t j = 0; j < rs.size(); j++) if (rs[j].kind == 'B') all.push_back({rs[j].block, uint32_t(k), uint32_t(j), rs[j].offset}); }
    std::sort(all.begin(), all.end(), [](const Hit& a, const Hit& b) { return std::tie(a.block, a.k, a.rec) < std::tie(b.block, b.k, b.rec); });
    std::vector<std::map<uint32_t, std::tuple<uint32_t, uint32_t, std::string>>> part(T);
    if (!run(all.size(), [&](unsigned t, size_t lo, size_t hi) {
          uint32_t cur = UINT32_MAX; std::shared_ptr<const std::vector<uint8_t>> b;
          for (size_t i = lo; i < hi; i++) { const Hit& h = all[i]; if (part[t].count(h.k)) continue;
            if (h.block != cur) { b = raw_block(false, h.block); cur = h.block; }
            std::string w = fsdbraw::stream_header_refusal(*b, h.off, vars_[h.k].bits);
            if (!w.empty()) part[t].emplace(h.k, std::make_tuple(h.block, h.rec, std::move(w))); } })) return 0;
    std::map<uint32_t, std::tuple<uint32_t, uint32_t, std::string>> best;
    for (auto& pt : part) for (auto& e : pt) { auto it = best.find(e.first);
      if (it == best.end() || std::make_pair(std::get<0>(e.second), std::get<1>(e.second)) < std::make_pair(std::get<0>(it->second), std::get<1>(it->second))) best[e.first] = e.second; }
    for (auto& e : best) why[e.first] = std::get<2>(e.second);
    // (2) inline bus records for vars with no bus refusal, ordered like (1) by (index block, var, record) so each index
    // block is decompressed once per thread (no shared cache); a var's refusal = its refusing inline record with the lowest
    // record number, as in record order. A block that fails to decode counts at each of its records: it is reported only
    // when no refusing record of that var comes before it.
    std::vector<uint32_t> rest; for (size_t k = 0; k < NV; k++) if (!done[k] && !best.count(uint32_t(k))) rest.push_back(uint32_t(k));
    {
      std::vector<Hit> ih;
      for (auto k : rest) { const auto& rs = sp_.vars[k].recs; for (size_t j = 0; j < rs.size(); j++) if (rs[j].kind == 'I') ih.push_back({rs[j].index_blk, k, uint32_t(j), rs[j].vc}); }
      std::sort(ih.begin(), ih.end(), [](const Hit& a, const Hit& b) { return std::tie(a.block, a.k, a.rec) < std::tie(b.block, b.k, b.rec); });
      struct First { uint32_t rec; bool error; std::string text; };
      std::vector<std::map<uint32_t, First>> ip(T);
      if (!run(ih.size(), [&](unsigned t, size_t lo, size_t hi) {
            uint32_t cur = UINT32_MAX; std::shared_ptr<const std::vector<uint8_t>> b; std::string berr;
            for (size_t i = lo; i < hi; i++) { const Hit& h = ih[i]; auto it = ip[t].find(h.k); if (it != ip[t].end() && it->second.rec < h.rec) continue;
              if (h.block != cur) { cur = h.block; b.reset(); berr.clear(); try { b = raw_block(true, h.block); } catch (const std::exception& e) { berr = e.what(); } }
              if (!b) { ip[t][h.k] = {h.rec, true, berr}; continue; }
              std::string w = fsdbraw::stream_header_refusal(*b, h.off, vars_[h.k].bits);
              if (!w.empty()) ip[t][h.k] = {h.rec, false, std::move(w)}; } })) return 0;
      std::map<uint32_t, First> first;
      for (auto& pt : ip) for (auto& e : pt) { auto it = first.find(e.first); if (it == first.end() || e.second.rec < it->second.rec) first[e.first] = std::move(e.second); }
      for (auto& e : first) { if (e.second.error) { err = e.second.text; return 0; } why[e.first] = std::move(e.second.text); }
    }
    // (3) late start for vars with neither; ordered by the block of their first record so a thread reuses blocks
    std::vector<uint32_t> late; for (auto k : rest) if (why[k].empty() && !sp_.vars[k].recs.empty()) late.push_back(k);
    auto key = [&](uint32_t k) { const auto& r = sp_.vars[k].recs[0]; return std::make_tuple(r.kind == 'B' ? 0 : 1, r.kind == 'B' ? r.block : r.index_blk, k); };
    std::sort(late.begin(), late.end(), [&](uint32_t a, uint32_t b) { return key(a) < key(b); });
    if (!run(late.size(), [&](unsigned, size_t lo, size_t hi) {
          std::map<std::pair<bool, uint32_t>, std::shared_ptr<const std::vector<uint8_t>>> mine;  // this thread's blocks (small, recent)
          auto get = [&](bool idx, uint32_t i) { auto it = mine.find({idx, i}); if (it != mine.end()) return it->second;
            if (mine.size() >= 8) mine.erase(mine.begin()); auto d = raw_block(idx, i); mine.emplace(std::make_pair(idx, i), d); return d; };
          for (size_t i = lo; i < hi; i++) { const uint32_t k = late[i]; uint64_t first = UINT64_MAX;
            try { decode_with(get, vars_[k], sp_.vars[k].recs[0], [&](uint64_t t, const uint8_t*, size_t) { first = t; throw detail::Stop{}; }); } catch (const detail::Stop&) {}
            if (first != UINT64_MAX && first > sp_.tmin) why[k] = "stored history starts after the dump start (first stored change after the dump start)"; } })) return 0;
    size_t n = 0; std::lock_guard<std::mutex> g(mu_);
    for (size_t k = 0; k < NV; k++) if (!done[k]) { late_[vars_[k].id] = why[k]; if (!why[k].empty()) n++; }
    return n; }
  // the per-stream rules for one stream, as on its first use (one stream at a time); why = "" when accepted
  bool stream_refusal(uint64_t id, std::string& why, std::string& err) { return check(id, why, err); }

  // Every stored change of id with t in [t0, t1], preceded by the last stored change before t0 when there is no change at
  // t0. Whole records are decoded. false + err when the stream is refused (reason text) or the file is damaged.
  bool changes(uint64_t id, uint64_t t0, uint64_t t1, const Change& cb, std::string& err) {
    const size_t ix = index_.find(id); if (ix == IdIndex::none) { err = "unknown or refused id " + std::to_string(id); return false; }
    const uint32_t bits = vars_[ix].bits; std::vector<uint8_t> codes;
    return changes_planes(id, t0, t1, [&](uint64_t t, const uint8_t* p, size_t len) { codes_from_planes(p, len, bits, codes); cb(t, codes.data(), bits); }, err); }
  // the same rows as changes(), as the decoder's planes (2 * ceil(bits/8) bytes: value plane, then unknown plane; declared
  // MSB at bit 0 of byte 0). The pointer is valid only during the call.
  // checked = false: without the per-stream rules (the caller applies them later, e.g. scan() over the ids it read, and
  // drops the rows of a refused stream); each record is still decoded with the converter's checks.
  bool changes_planes(uint64_t id, uint64_t t0, uint64_t t1, const Planes& cb, std::string& err, bool checked = true) {
    if (checked) { std::string why; if (!check(id, why, err)) return false; if (!why.empty()) { err = "refused: " + why; return false; } }
    else if (index_.find(id) == IdIndex::none) { err = "unknown or refused id " + std::to_string(id); return false; }
    const Var& v = vars_[index_.at(id)]; const auto& recs = sp_.vars[index_.at(id)].recs;
    size_t k0 = 0; for (size_t k = 0; k < recs.size(); k++) if (rec_begin(recs[k]) <= t0) k0 = k;
    if (k0 > 0 && recs[k0].kind != 'B') k0--;  // an inline record knows only its period start: the change before t0 may be in the previous record
    bool have_prev = false, at_t0 = false; uint64_t tp = 0; std::vector<uint8_t> prev;
    try {
      for (size_t k = k0; k < recs.size(); k++) {
        if (rec_begin(recs[k]) > t1) break;
        decode(v, recs[k], [&](uint64_t t, const uint8_t* p, size_t len) {
          if (t < t0) { prev.assign(p, p + len); tp = t; have_prev = true; return; }
          if (t > t1) throw detail::Stop{};
          if (!at_t0) { at_t0 = true; if (t > t0 && have_prev) cb(tp, prev.data(), prev.size()); }
          cb(t, p, len); });
      }
    } catch (const detail::Stop&) {
    } catch (const std::exception& e) { err = e.what(); return false; }
    if (!at_t0 && have_prev) cb(tp, prev.data(), prev.size());
    return true;
  }

 private:
  File() = default;
  int threads_ = 0; bool crc_ = true; LinkOptions lo_; std::vector<uint64_t> unref_, own_, derived_;
  std::vector<std::string> named_;  // open_named: the asked names' scopes
  std::vector<std::string> named_names_;  // open_named: the asked full names
  std::vector<uint64_t> named_ids_;  // open_named: the asked value IDs (their scopes are planned too)
  std::string ids_text_;  // open_named with IDs: FSIDS1 rows of every planned declaration (fplan --ids format)
 public:
  // open_named: asked name -> index into vars() (served names only)
  std::unordered_map<std::string, size_t> named_ix_;
 private:
  // (re)plan with the converter's options; ex = streams to exclude (id -> reason), as the converter's second attempt
  // the links-off plan of the same asked scopes / IDs / names (as an open with LinkOptions::port_links = false plans them):
  // its refusals go to S.ref (once per full name) and its stream IDs to S.ids
  struct OffView { std::vector<Refusal> ref; std::unordered_set<uint64_t> ids; bool done = false; std::string err; };
  bool plan_off(OffView& S, const std::vector<std::string>& scopes, const std::vector<uint64_t>& ids, const std::vector<std::string>& names, std::string& err) {
    fplan::Options o = plan_opts({});
    o.port_links = false; o.full_scope = false; o.force_log.clear(); o.links_off_view = false;
    o.named_scopes = scopes; o.named_ids = ids; o.ids = false; o.named_names = names;
    fplan::Result res; if (!fplan::build((const uint8_t*)map_, n_, o, res, err)) { err = "links-off plan: " + err; return false; }
    Names& nt = res.names;
    std::unordered_set<std::string> have; for (auto& r : S.ref) have.insert(r.full_name);
    for (auto& r : res.refusals) { if (!have.insert(r.full_name).second) continue;
      Refusal x; x.id = r.ident; x.full_name = r.full_name; x.reason = r.reason; x.scope = r.scope; x.name = r.name;
      x.node = compact_ && r.names_node < nt.par.size() ? names_.node_of(nt.path(r.names_node)) : r.names_node;
      x.bits = r.bits; x.left = r.left; x.right = r.right; x.is_string = r.is_string; x.nonbit = r.nonbit; x.stream = r.excluded; S.ref.push_back(std::move(x)); }
    for (auto& v : res.sp.vars) S.ids.insert(v.id);
    S.done = true; return true; }
  fplan::Options plan_opts(const std::map<uint64_t, std::string>& ex) {
    fplan::Options o; o.allow_partial = true; o.threads = threads_; o.emit_text = false; o.emit_struct = true; o.typed = true;  // the converter's settings
    o.port_links = lo_.port_links; o.full_scope = lo_.port_links && lo_.full_scope; if (lo_.port_links) o.force_log = lo_.force_log;  // the wrapper's link switches (fsdb2wcz.sh plarg)
    o.decl = false; o.assertions = false;  // (Result::decl and Result::assertions: no File call reads them)
    o.keep_late = lo_.keep_late; o.carrier_streams = lo_.carrier_streams; o.derived_prefix = lo_.keep_derived; o.own_streams = lo_.own_streams;
    o.crc = crc_; o.index_willneed = !crc_;  // (the lazy open: no whole-file CRC; ask for the index blocks only)
    o.link_decisions = !named_.empty() || !named_ids_.empty();  // open_named: port_links() answers per copy
    o.links_off_view = o.link_decisions && lo_.port_links;  // open_named: link_views() and ids_text_off(), the links-off view from the same plan
    o.named_empty_ok = o.link_decisions;  // open_named: asked names with no stream of their own give an empty plan, not a refusal
    if (o.link_decisions) { if (!ncache_) ncache_ = std::make_shared<fplan::NamedCache>(); o.named_cache = ncache_; }  // (kept for plan_more)
    o.exclude_streams = ex;
    o.named_scopes = named_;  // empty unless open_named
    o.named_ids = named_ids_; o.ids = !named_ids_.empty(); o.named_names = named_names_;  // open_named with IDs: the planned declarations' id rows too
    if (compact_) { o.emit_names = true; o.refusal_scope_ids = true; }  // the names as the planner's table; refusal scopes as its nodes
    return o;
  }
  bool plan(const std::map<uint64_t, std::string>& ex, std::string& err) {
    fplan::Options o = plan_opts(ex);
    fplan::Result res; if (!fplan::build((const uint8_t*)map_, n_, o, res, err)) return false;
    WinTab tab; Names& nt = res.names; if (!check_plan(res.sp, n_, err, &tab, compact_ ? &nt : nullptr, o.named_empty_ok)) return false;  // the converter refuses the whole file on these
    sp_ = std::move(res.sp); label_ = res.summary_json; unref_ = detail::unref_of(res, 0); own_ = std::move(res.own_streams); ids_text_ = std::move(res.ids); if (res.stored_streams) stored_ = res.stored_streams;
    derived_.clear(); for (auto& d : res.derived) derived_.push_back(d.ident);
    refused_.clear(); vars_.clear(); index_.clear(); ends_.clear(); typed_.clear();
    { std::lock_guard<std::mutex> g(mu_); cache_.clear(); cached_ = 0; }
    for (auto& r : res.refusals) { Refusal x; x.id = r.ident; x.full_name = r.full_name; x.reason = r.reason; x.scope = r.scope; x.name = r.name; x.node = r.names_node;
      x.bits = r.bits; x.left = r.left; x.right = r.right; x.is_string = r.is_string; x.nonbit = r.nonbit; x.stream = r.excluded; refused_.push_back(std::move(x)); }
    links_decoded_ = res.port_links.rfind("PORTLINKS decoded", 0) == 0; links_ = std::move(res.link_decisions); link_why_ = std::move(res.link_reason);
    dpre_.clear(); for (auto& d : res.derived) dpre_[d.ident] = d.t;
    lview_.clear(); for (auto& v : res.link_views) lview_.emplace(v.id, v); ids_off_ = std::move(res.ids_off);
    if (compact_) {  // the names are in the table check_plan built: one fixed-size Var per var, the heads released
      names_ = std::move(nt); vars_.reserve(sp_.vars.size()); index_.reserve(sp_.vars.size());
      for (size_t k = 0; k < sp_.vars.size(); k++) {
        auto& pv = sp_.vars[k]; const uint64_t s0 = names_.off[k]; Var v; v.id = pv.id; v.bits = names_.bits[s0]; v.left = names_.left[s0]; v.right = names_.right[s0];
        index_.set(v.id, k); vars_.push_back(std::move(v)); std::string().swap(pv.head); std::vector<std::string>().swap(pv.aliases);
      }
    } else
    for (size_t k = 0; k < sp_.vars.size(); k++) {
      const auto& pv = sp_.vars[k]; Var v; v.id = pv.id;
      if (!detail::head(pv.head, v.bits, v.left, v.right, v.scope, v.name)) { err = "plan: bad declaration head"; return false; }
      for (auto& a : pv.aliases) { Alias x; uint32_t b = 0; if (!detail::head(a, b, x.left, x.right, x.scope, x.name)) { err = "plan: bad alias head"; return false; } v.aliases.push_back(std::move(x)); }
      index_.set(v.id, k); vars_.push_back(std::move(v));
    }
    ends_ = std::move(tab);  // (the sorted table check_plan built)
    const bool ok = parse_typed(res.typed, err);
    off_[0] = OffView(); off_[1] = OffView(); carrier_tried_.clear();  // (a re-plan: the links-off carriers are planned again)
    return ok;
  }
  void* map_ = nullptr; size_t n_ = 0, cap_ = 0, cached_ = 0; bool compact_ = false; Names names_;
  fplan::StructPlan sp_; std::string label_;
  std::vector<Var> vars_; IdIndex index_; std::vector<Refusal> refused_;  // index_: id -> vars_ index (a repeated id: the last var)
  WinTab ends_;
  mutable std::mutex mu_; std::map<std::pair<bool, uint32_t>, std::shared_ptr<const std::vector<uint8_t>>> cache_;
  std::unordered_map<uint64_t, std::string> late_;  // id -> "" (checked, accepted) or the refusal reason
  TreeCounts tree_counts_; ListingState listing_; std::vector<std::pair<size_t, std::string>> bad_;  // the default open (open_tree); bad_: (listing var, reason)
  mutable std::mutex list_mu_; std::thread list_thr_, links_thr_; std::atomic<bool> list_stop_{false}; std::shared_ptr<File> list_file_; std::string path_;
  uint64_t stored_ = 0;  // native IDs with a stream in the value index (every plan reads the index)
  bool tree_mode_ = false, tree_planned_ = false; fplan::TreeInfo tree_; std::vector<std::vector<uint32_t>> kids_; std::vector<uint32_t> tops_;
  std::unordered_map<std::string, std::vector<TreeDecl>> tree_decls_;  // full scope name -> its declarations (children, name_of)
  std::unordered_map<std::string, size_t> typed_ix_; size_t typed_ix_n_ = SIZE_MAX;  // typed_of_ord: full name -> typed() index
  std::map<std::pair<uint64_t, uint32_t>, std::string> ord_name_;     // plan_ords: (ord, sub) -> full name
  TreeScope tree_scope(uint32_t i) const { TreeScope t; t.scope = i; t.parent = tree_.parent[i]; t.name = tree_.comp[i]; return t; }
  std::string scope_full(uint32_t i) const { std::string s = tree_.comp[i]; while (tree_.parent[i] != UINT32_MAX) { i = tree_.parent[i]; s = tree_.comp[i] + "." + s; } return s; }
  const std::vector<TreeDecl>* scope_decls_of(const std::string& sc, std::string& err) {
    auto it = tree_decls_.find(sc); if (it != tree_decls_.end()) return &it->second;
    std::vector<std::vector<fplan::ScopeDecl>> out;
    if (!fplan::scope_decls((const uint8_t*)map_, n_, ncache_.get(), {sc}, out, err)) return nullptr;
    std::vector<TreeDecl> v; v.reserve(out[0].size()); std::map<uint64_t, uint32_t> subs;
    for (auto& x : out[0]) { TreeDecl t; t.ord = x.ord; t.sub = subs[x.ord]++; if (t.sub >= (1u << 21)) { err = "a record of this scope declares more names than the open's ids can address (2^21)"; return nullptr; } t.name = x.name; t.native_id = x.id; t.bits = x.bits; t.left = x.left; t.right = x.right; t.kind = x.kind; v.push_back(std::move(t)); }
    return &tree_decls_.emplace(sc, std::move(v)).first->second; }
  bool links_decoded_ = false; std::vector<fplan::Result::LinkDecision> links_; std::unordered_map<uint64_t, std::string> link_why_;  // port_links()
  std::unordered_map<uint64_t, uint64_t> dpre_;  // id_status(): reader-computed stream id -> end T of its stored prefix
  std::shared_ptr<fplan::NamedCache> ncache_;  // named open: the declaration skim and scope tree, reused by plan_more
  std::vector<Typed> typed_;
  std::unordered_map<std::string, size_t> extra_ix_;  // plan_more append: a new name of an already planned ID -> its var
  std::string last_more_, more_stats_;
  std::unordered_map<uint64_t, fplan::Result::LinkView> lview_; std::string ids_off_;  // link_views(), ids_text_off()
  OffView off_[2];  // refusals_off(): [0] the same names and IDs, [1] the IDs alone
  // FSTYPED1: "V kind nd nr", nd x "D depth <scope hex...> <leaf hex>", nr x "r t <hex>" (real: 16 hex digits, big-endian
  // binary64; string: text hex or "-"); the side file adds "E"
  // plan_more's append: plan only the new scopes / IDs (the File's cached skim, scope tree and links), check that plan
  // alone, then add its vars after the existing ones. Existing vars() indexes, names() slots and decoded blocks stay.
  // -> 1 appended; 0 the plans do not merge (why: the caller re-plans the union); -1 a refusal of the file (err).
  // Not safe beside reads on other threads (the tables grow).
  // a named open with the links-off view: each asked ID that the links-off view reads from a stream this open has not
  // planned (link_views(): off_values, the off stream not in vars()) gets that stream planned here as a by-ID carrier var,
  // "$carrier_id_<ID>" in the scope of its declaration, so records(id) / changes(id) read it as an open with port links off
  // of the IDs alone would. -> false with err only on a refusal of the file; a plan that does not merge leaves the IDs out.
  bool add_off_carriers(std::string& err) {
    if (!compact_ || !lo_.port_links || (getenv("SIGREAD_TEST_NO_OFF_CARRIERS") && *getenv("SIGREAD_TEST_NO_OFF_CARRIERS"))) return true;  // (tests: the red, the open before this rule)
    std::vector<uint64_t> miss, ask; std::unordered_set<uint64_t> seen;  // miss: the streams to add; ask: the asked IDs reading them
    for (uint64_t id : named_ids_) { uint64_t s = id; auto it = lview_.find(id);
      if (it != lview_.end()) { if (!it->second.off_values) continue; s = it->second.off; } else continue;
      if (index_.find(s) != IdIndex::none || !carrier_tried_.insert(id).second) continue;
      ask.push_back(id); if (seen.insert(s).second) miss.push_back(s); }

    carriers_last_ = 0; if (miss.empty()) return true;
    fplan::Options o = plan_opts({});
    o.port_links = false; o.full_scope = false; o.force_log.clear(); o.links_off_view = false; o.link_decisions = false;
    o.named_scopes.clear(); o.named_names.clear(); o.named_ids = ask; o.ids = false; o.named_empty_ok = true;
    if (!ncache_) ncache_ = std::make_shared<fplan::NamedCache>(); o.named_cache = ncache_;  // (the open's skim and scope tree)
    fplan::Result res; if (!fplan::build((const uint8_t*)map_, n_, o, res, err)) { err = "links-off carriers: " + err; return false; }
    WinTab tab; Names& nt = res.names; if (!check_plan(res.sp, n_, err, &tab, &nt, true)) { err = "links-off carriers: " + err; return false; }
    const fplan::StructPlan& np = res.sp;
    if (np.bus.size() != sp_.bus.size() || np.index_blk.size() != sp_.index_blk.size() || np.periods.size() != sp_.periods.size() || np.tmin != sp_.tmin || np.tmax != sp_.tmax) return true;
    for (size_t i = 0; i < np.bus.size(); i++) if (np.bus[i].off != sp_.bus[i].off) return true;
    for (size_t i = 0; i < np.periods.size(); i++) if (np.periods[i].begin != sp_.periods[i].begin) return true;
    std::unordered_set<uint64_t> want(miss.begin(), miss.end()); std::vector<size_t> fresh;
    for (size_t k = 0; k < np.vars.size(); k++) if (want.count(np.vars[k].id) && index_.find(np.vars[k].id) == IdIndex::none) { fresh.push_back(k); want.erase(np.vars[k].id); }
    if (fresh.empty()) return true;
    // a carrier name this open already holds (its var planned under another ID of the same stream): that var serves the ID
    // when its records are the same; a new name is added for every other
    std::vector<std::array<uint32_t, 2>> keys; std::vector<size_t> add; std::vector<std::pair<uint64_t, size_t>> alias;
    auto var_of_slot = [&](uint32_t sl) { return size_t(std::upper_bound(names_.off.begin(), names_.off.end(), uint64_t(sl)) - names_.off.begin() - 1); };
    for (size_t k : fresh) { const uint64_t sl = nt.off[k]; const uint32_t node = names_.node_of(nt.path(nt.node[sl])), leaf = names_.intern("$carrier_id_" + std::to_string(np.vars[k].id));
      const uint32_t ks = names_.key_slot(node, leaf);
      if (ks == UINT32_MAX) { keys.push_back({node, leaf}); add.push_back(k); continue; }
      const size_t ix = var_of_slot(ks); const auto& a = sp_.vars[ix].recs; const auto& b = np.vars[k].recs; bool same = a.size() == b.size();
      for (size_t j = 0; same && j < a.size(); j++) same = a[j].kind == b[j].kind && a[j].period == b[j].period && a[j].block == b[j].block && a[j].offset == b[j].offset && a[j].count == b[j].count;
      if (same) alias.push_back({np.vars[k].id, ix}); }
    fresh = add; for (auto& e : alias) index_.set(e.first, e.second);
    if (fresh.empty()) { carriers_ += alias.size(); carriers_last_ = alias.size(); return true; }
    std::vector<WinTab::W> wn = ends_.v; std::vector<fplan::PlanWindow> wadd;
    for (auto& w : tab.v) { const WinTab::W* o0 = ends_.find(w.p, w.s); if (o0) { if (o0->e != w.e) return true; continue; } wn.push_back(w); wadd.push_back({w.p, w.s, w.e}); }
    std::sort(wn.begin(), wn.end());
    for (size_t i = 1; i < wn.size(); i++) if (wn[i].p == wn[i - 1].p && wn[i].s < wn[i - 1].e) return true;
    ends_.v = std::move(wn); for (auto& w : wadd) sp_.windows.push_back(w);
    for (size_t q = 0; q < fresh.size(); q++) {
      auto& pv = res.sp.vars[fresh[q]]; const uint64_t s0 = nt.off[fresh[q]]; const size_t ix = vars_.size();
      names_.add_key(keys[q][0], keys[q][1], uint32_t(names_.slots())); names_.slot(keys[q][0], keys[q][1], nt.left[s0], nt.right[s0], nt.bits[s0]);
      names_.off.push_back(names_.slots());
      Var v; v.id = pv.id; v.bits = nt.bits[s0]; v.left = nt.left[s0]; v.right = nt.right[s0];
      index_.set(v.id, ix); vars_.push_back(std::move(v)); std::string().swap(pv.head); std::vector<std::string>().swap(pv.aliases);
      sp_.vars.push_back(std::move(pv)); }
    for (auto& d : res.derived) if (dpre_.emplace(d.ident, d.t).second) derived_.push_back(d.ident);
    carriers_ += fresh.size() + alias.size(); carriers_last_ = fresh.size() + alias.size(); return true; }
 public:
  // add_off_carriers: carrier vars planned so far / by the last plan
  size_t off_carriers() const { return carriers_; }
 private:
  size_t carriers_ = 0, carriers_last_ = 0; std::unordered_set<uint64_t> carrier_tried_;  // carrier_tried_: asked IDs whose links-off stream was planned once
  int plan_append(const std::vector<std::string>& scopes, const std::vector<uint64_t>& ids, const std::vector<std::string>& names,
                  std::string& err, std::string& why) {
    fplan::Options o = plan_opts({});
    o.named_scopes = scopes; o.named_ids = ids; o.ids = !named_ids_.empty(); o.named_names = names;
    auto clk = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const double c0 = clk(); fplan::Result res; if (!fplan::build((const uint8_t*)map_, n_, o, res, err)) return -1;
    const double c1 = clk(); WinTab tab; Names& nt = res.names; if (!check_plan(res.sp, n_, err, &tab, &nt, true)) return -1;
    const double c2 = clk(); char sb[160];
    const fplan::StructPlan& np = res.sp;
    // the file tables the records point into are the same in every plan of this file
    if (np.bus.size() != sp_.bus.size() || np.index_blk.size() != sp_.index_blk.size() || np.periods.size() != sp_.periods.size() ||
        np.tmin != sp_.tmin || np.tmax != sp_.tmax) { why = "file tables differ"; return 0; }
    for (size_t i = 0; i < np.bus.size(); i++) if (np.bus[i].off != sp_.bus[i].off) { why = "file tables differ"; return 0; }
    for (size_t i = 0; i < np.periods.size(); i++) if (np.periods[i].begin != sp_.periods[i].begin) { why = "file tables differ"; return 0; }
    // vars: a new ID is appended; an ID already planned must have the same records (its new names map to the old var)
    std::vector<size_t> fresh; std::vector<std::pair<std::string, size_t>> extra; std::vector<std::pair<uint64_t, size_t>> more_ids;
    auto var_of_slot = [&](uint32_t sl) { return size_t(std::upper_bound(names_.off.begin(), names_.off.end(), uint64_t(sl)) - names_.off.begin() - 1); };
    for (size_t k = 0; k < np.vars.size(); k++) {
      const auto& v = np.vars[k]; size_t ix = index_.find(v.id);
      if (ix == IdIndex::none) {  // a stream already planned under another of its IDs: one of its names is a planned slot
        for (uint64_t sl = nt.off[k]; sl < nt.off[k + 1] && ix == IdIndex::none; sl++) {
          const uint32_t node = names_.node_of(nt.path(nt.node[sl])), leaf = names_.intern(nt.str[nt.leaf[sl]]), ks = names_.key_slot(node, leaf);
          if (ks != UINT32_MAX) ix = var_of_slot(ks); }
        if (ix == IdIndex::none) { fresh.push_back(k); continue; }
        more_ids.push_back({v.id, ix}); }
      const auto& a = sp_.vars[ix].recs; const auto& b = v.recs; bool same = a.size() == b.size();
      for (size_t j = 0; same && j < a.size(); j++) same = a[j].kind == b[j].kind && a[j].period == b[j].period && a[j].block == b[j].block && a[j].offset == b[j].offset && a[j].count == b[j].count;
      if (!same) { why = "an ID already planned has other records"; return 0; }
      for (uint64_t sl = nt.off[k]; sl < nt.off[k + 1]; sl++) extra.push_back({nt.full(sl), ix});
    }
    // new names must not repeat a planned (scope, leaf); trie nodes and strings may be added here (unused ones are harmless)
    std::vector<std::array<uint32_t, 2>> keys;
    for (size_t k : fresh) for (uint64_t sl = nt.off[k]; sl < nt.off[k + 1]; sl++) {
      const uint32_t node = names_.node_of(nt.path(nt.node[sl])), leaf = names_.intern(nt.str[nt.leaf[sl]]);
      if (names_.has_key(node, leaf)) { why = "a new declaration repeats a planned name"; return 0; }
      keys.push_back({node, leaf}); }
    { std::set<std::pair<uint32_t, uint32_t>> u; for (auto& x : keys) if (!u.insert({x[0], x[1]}).second) { why = "a new declaration repeats a planned name"; return 0; } }
    // windows: the union sorted, a repeated (period, start) must have the same end, and no overlap
    std::vector<WinTab::W> wn = ends_.v; std::vector<fplan::PlanWindow> wadd;
    for (auto& w : tab.v) { const WinTab::W* o0 = ends_.find(w.p, w.s); if (o0) { if (o0->e != w.e) { why = "a window end differs"; return 0; } continue; }
      wn.push_back(w); wadd.push_back({w.p, w.s, w.e}); }
    std::sort(wn.begin(), wn.end());
    for (size_t i = 1; i < wn.size(); i++) if (wn[i].p == wn[i - 1].p && wn[i].s < wn[i - 1].e) { why = "windows overlap"; return 0; }
    // commit
    ends_.v = std::move(wn); for (auto& w : wadd) sp_.windows.push_back(w);
    size_t q = 0;
    for (size_t k : fresh) {
      auto& pv = res.sp.vars[k]; const uint64_t s0 = nt.off[k]; const size_t ix = vars_.size();
      for (uint64_t sl = s0; sl < nt.off[k + 1]; sl++, q++) { names_.add_key(keys[q][0], keys[q][1], uint32_t(names_.slots())); names_.slot(keys[q][0], keys[q][1], nt.left[sl], nt.right[sl], nt.bits[sl]); }
      names_.off.push_back(names_.slots());
      Var v; v.id = pv.id; v.bits = nt.bits[s0]; v.left = nt.left[s0]; v.right = nt.right[s0];
      index_.set(v.id, ix); vars_.push_back(std::move(v)); std::string().swap(pv.head); std::vector<std::string>().swap(pv.aliases);
      sp_.vars.push_back(std::move(pv));
    }
    for (auto& e : extra) extra_ix_.emplace(e.first, e.second);
    for (auto& e : more_ids) index_.set(e.first, e.second);
    { std::unordered_set<std::string> have; for (auto& r : refused_) have.insert(r.full_name);
      for (auto& r : res.refusals) { if (have.count(r.full_name)) continue;
        Refusal x; x.id = r.ident; x.full_name = r.full_name; x.reason = r.reason; x.scope = r.scope; x.name = r.name;
        x.node = r.names_node < nt.par.size() ? names_.node_of(nt.path(r.names_node)) : r.names_node;
        x.bits = r.bits; x.left = r.left; x.right = r.right; x.is_string = r.is_string; x.nonbit = r.nonbit; x.stream = r.excluded; refused_.push_back(std::move(x)); } }
    { std::unordered_set<uint64_t> have; for (auto& d : links_) have.insert(d.copy);
      for (auto& d : res.link_decisions) if (have.insert(d.copy).second) links_.push_back(d); }
    for (auto& e : res.link_reason) link_why_.emplace(e.first, e.second);
    links_decoded_ = links_decoded_ || res.port_links.rfind("PORTLINKS decoded", 0) == 0;
    for (auto& d : res.derived) if (dpre_.emplace(d.ident, d.t).second) derived_.push_back(d.ident);
    for (auto& v : res.link_views) lview_.emplace(v.id, v);
    merge_rows(ids_off_, res.ids_off);
    const double c3 = clk();
    if (o.links_off_view) for (int q = 0; q < 2; q++) if (off_[q].done && (!q || !ids.empty())) {
      std::string e2; if (!plan_off(off_[q], q ? std::vector<std::string>() : scopes, ids, q ? std::vector<std::string>() : names, e2)) { off_[q].err = e2; off_[q].done = false; } }
    { std::vector<uint64_t> u; std::set_union(own_.begin(), own_.end(), res.own_streams.begin(), res.own_streams.end(), std::back_inserter(u)); own_ = std::move(u); }
    { std::unordered_set<uint64_t> have(unref_.begin(), unref_.end()); for (auto id : detail::unref_of(res, 0)) if (have.insert(id).second) unref_.push_back(id); }
    merge_rows(ids_text_, res.ids);
    { std::set<std::pair<std::vector<std::string>, std::string>> have; for (auto& t : typed_) for (auto& n : t.names) have.insert(n);
      const size_t t0 = typed_.size(); if (!parse_typed(res.typed, err)) return -1;
      std::vector<Typed> keep(typed_.begin(), typed_.begin() + t0);
      for (size_t i = t0; i < typed_.size(); i++) if (typed_[i].names.empty() || !have.count(typed_[i].names[0])) keep.push_back(std::move(typed_[i]));
      typed_ = std::move(keep); }
    snprintf(sb, sizeof sb, " | build %.3f check %.3f merge %.3f off %.3f", c1 - c0, c2 - c1, c3 - c2, clk() - c3); more_stats_ = res.stats + sb;
    return 1;
  }
  // plan_more: FSIDS1 rows of an added plan, once per declaration (decl_index aside: each plan numbers its own)
  static void merge_rows(std::string& to, std::string& add) {
    if (add.empty()) return; if (to.empty()) { to = std::move(add); return; }
    auto key = [](const std::string& ln) { const size_t c = ln.find('\t'); return ln.empty() || ln[0] == '#' || c == std::string::npos ? ln : ln.substr(c); };
    std::unordered_set<std::string> have; size_t a = 0;
    while (a < to.size()) { size_t b = to.find('\n', a); if (b == std::string::npos) b = to.size(); have.insert(key(to.substr(a, b - a))); a = b + 1; }
    a = 0; while (a < add.size()) { size_t b = add.find('\n', a); if (b == std::string::npos) b = add.size();
      std::string ln = add.substr(a, b - a); if (!ln.empty() && have.insert(key(ln)).second) { if (to.back() != '\n') to += '\n'; to += ln; to += '\n'; } a = b + 1; } }
  bool parse_typed(const std::string& tx, std::string& err) {
    if (tx.empty()) return true;
    std::vector<std::string> L; { size_t a = 0; while (a < tx.size()) { size_t b = tx.find('\n', a); if (b == std::string::npos) b = tx.size(); L.push_back(tx.substr(a, b - a)); a = b + 1; } }
    size_t i = 0; if (L.empty() || L[i++] != "FSTYPED1") { err = "typed: bad header"; return false; }
    try {
      while (i < L.size() && L[i] != "E") {
        auto f = detail::words(L[i++]); if (f.size() != 4 || f[0] != "V") { err = "typed: expected V line"; return false; }
        Typed T; T.kind = std::stoi(f[1]); size_t nd = std::stoul(f[2]), nr = std::stoul(f[3]);
        if ((T.kind != 5 && T.kind != 6) || i + nd + nr > L.size()) { err = "typed: bad V line"; return false; }
        for (size_t k = 0; k < nd; k++) { auto g = detail::words(L[i++]); if (g.size() < 4 || g[0] != "D") { err = "typed: expected D line"; return false; }
          size_t depth = std::stoul(g[1]); if (g.size() != depth + 3) { err = "typed: D line depth"; return false; }
          std::vector<std::string> sc; for (size_t c = 0; c < depth; c++) sc.push_back(detail::unhex(g[2 + c])); T.names.push_back({sc, detail::unhex(g[2 + depth])}); }
        for (size_t k = 0; k < nr; k++) { auto g = detail::words(L[i++]); if (g.size() != 3 || g[0] != "r") { err = "typed: expected r line"; return false; }
          std::string v = g[2] == "-" ? std::string() : detail::unhex(g[2]);
          if (T.kind == 5) { if (v.size() != 8) { err = "typed: real value width"; return false; } std::reverse(v.begin(), v.end()); }  // to little endian
          T.rows.push_back({std::stoull(g[1]), v}); }
        typed_.push_back(std::move(T));
      }
    } catch (const std::exception& e) { err = std::string("typed: ") + e.what(); return false; }
    // the planner's in-memory text has no "E" line (fplan_main adds it when writing the side file)
    return true; }

  static std::string full(const Var& v) { std::string s; for (auto& c : v.scope) { s += c; s += '.'; } return s + v.name; }
  uint64_t rec_begin(const fplan::PlanRec& r) const { return r.kind == 'B' ? r.begin : sp_.periods[r.period].begin; }
  // one block decompressed and checked, not cached (the scan's threads keep their own)
  std::shared_ptr<const std::vector<uint8_t>> raw_block(bool idx, uint32_t i) const {
    const auto& v = idx ? sp_.index_blk : sp_.bus; if (i >= v.size()) throw std::runtime_error("block index outside plan");
    const auto& b = v[i]; if (b.off < 4096 || !b.size || b.off + b.size > n_) throw std::runtime_error("invalid physical block");
    std::vector<uint8_t> raw = fsdbraw::decode_stages((const uint8_t*)map_ + b.off, b.size, idx ? std::vector<unsigned>{1, 1} : std::vector<unsigned>{2, 0}, true, 2 * 1024 * 1024);
    raw.shrink_to_fit();  // exactly its bytes: the cache counts size(), and the decoder's vector had spare capacity
    auto d = std::make_shared<const std::vector<uint8_t>>(std::move(raw));
    if (d->empty() || d->size() > 65536) throw std::runtime_error("decoded block length");
    return d; }
  std::shared_ptr<const std::vector<uint8_t>> block(bool idx, uint32_t i) {
    { std::lock_guard<std::mutex> g(mu_); auto it = cache_.find({idx, i}); if (it != cache_.end()) return it->second; }
    auto d = raw_block(idx, i);
    std::lock_guard<std::mutex> g(mu_);
    while (cached_ + d->size() > cap_ && !cache_.empty()) { cached_ -= cache_.begin()->second->size(); cache_.erase(cache_.begin()); }
    cached_ += d->size(); cache_.emplace(std::make_pair(idx, i), d); return d;
  }
  // one record, decoded and checked as the converter does (time range, order, counts)
  template <class Fn> void decode(const Var& v, const fplan::PlanRec& r, Fn&& fn) { decode_with([&](bool idx, uint32_t i) { return block(idx, i); }, v, r, fn); }
  // the same, with blocks from get(idx, i)
  template <class Get, class Fn> void decode_with(Get&& get, const Var& v, const fplan::PlanRec& r, Fn&& fn) {
    const auto& per = sp_.periods.at(r.period); bool have = false; uint64_t previous = 0;
    auto cbk = [&](uint64_t t, const uint8_t* p, size_t len) {
      if (!(t >= sp_.tmin && t <= sp_.tmax && t >= per.begin && t <= per.end && (!have || t >= previous))) throw std::runtime_error("value timestamp outside range");
      have = true; previous = t; fn(t, p, len); };
    fsdbraw::ValueStats st;
    if (r.kind == 'B') {
      uint64_t start = uint64_t(r.block) * 65536 + r.offset; const WinTab::W* e = ends_.find(r.period, start); if (!e) throw std::runtime_error("stream window missing from plan");
      fsdbraw::BlockStream s([&](uint32_t bi) { return get(false, bi); }, [&](uint32_t bi) { if (bi >= sp_.bus.size()) throw std::runtime_error("stream block outside plan"); return sp_.bus[bi].period; },
                             r.block, r.offset, uint32_t(e->e / 65536), size_t(e->e % 65536), r.period);
      st = fsdbraw::decode_values_reader(s, v.bits, per.delta, cbk, r.count, per.direct);
      if (st.count == r.count && !(st.first == r.begin && st.last == r.end)) throw std::runtime_error("native record range mismatch");
    } else {
      auto b = get(true, r.index_blk); if (r.vc >= b->size()) throw std::runtime_error("inline stream offset");
      st = fsdbraw::decode_values(b->data() + r.vc, b->size() - r.vc, v.bits, per.delta, cbk, r.count, per.direct);
    }
    if (st.count != r.count) throw std::runtime_error("native record count mismatch");
  }
  // per-stream rules of the converter: stream header check on bus/inline-bus records, then late start (first stored
  // change after the header's stored dump start). why = "" when accepted. false only on a damaged file (err).
  bool check(uint64_t id, std::string& why, std::string& err) {
    const size_t ix = index_.find(id); if (ix == IdIndex::none) { err = "unknown or refused id " + std::to_string(id); return false; }
    { std::lock_guard<std::mutex> g(mu_); auto it = late_.find(id); if (it != late_.end()) { why = it->second; return true; } }
    const Var& v = vars_[ix]; const auto& recs = sp_.vars[ix].recs; why.clear();
    try {
      // the converter's precedence: a refusing bus record ('B') wins, the one with the lowest (bus block, record index);
      // only with none, the first refusing inline bus record ('I') in record order
      bool have = false; std::pair<uint64_t, size_t> at{0, 0};
      for (size_t j = 0; j < recs.size(); j++) if (recs[j].kind == 'B') {
        std::string w = fsdbraw::stream_header_refusal(*block(false, recs[j].block), recs[j].offset, v.bits);
        if (!w.empty() && (!have || std::make_pair(uint64_t(recs[j].block), j) < at)) { have = true; at = {recs[j].block, j}; why = w; } }
      if (!have) for (auto& r : recs) if (r.kind == 'I') {
        std::string w = fsdbraw::stream_header_refusal(*block(true, r.index_blk), r.vc, v.bits);
        if (!w.empty()) { why = w; break; } }
      if (why.empty() && !recs.empty()) {
        uint64_t first = UINT64_MAX;
        try { decode(v, recs[0], [&](uint64_t t, const uint8_t*, size_t) { first = t; throw detail::Stop{}; }); } catch (const detail::Stop&) {}
        if (first != UINT64_MAX && first > sp_.tmin) why = "stored history starts after the dump start (first stored change after the dump start)";
      }
    } catch (const std::exception& e) { err = e.what(); return false; }
    std::lock_guard<std::mutex> g(mu_); late_[id] = why; return true;
  }
};

}  // namespace sigread
