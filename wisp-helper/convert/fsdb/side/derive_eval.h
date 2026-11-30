// SPDX-License-Identifier: MIT
// derive_eval.h (file-only route): the value graph (main values, handles, per-instance locals, template choice)
// and the evaluator of stored recipes on settled 4-state values. Same method and the same refusal texts as the
// reference evaluator it was ported from (checked against it by canon hash per name; not shipped). Values are strings MSB first over 0 1 x z; histories keep them
// packed (2 bits per bit, class Hist) and give them back as text.
#pragma once
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <new>
#include "derive_parse.h"
#include "derive_pval.h"
#ifdef RUN_PLAN_TEST_HOOKS
#define WCZ_TRACE_STEP() (++trSteps)   // (test build) merge steps per node for Eval::trace
#else
#define WCZ_TRACE_STEP() ((void)0)
#endif
#include <algorithm>
#include <functional>
#include <set>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <condition_variable>

namespace dblk {

struct Refuse : std::runtime_error { using std::runtime_error::runtime_error; };
// a large computed history met by an evaluator that does not take them (Eval::bigCap): the name is evaluated later, not refused
struct Defer : std::runtime_error { using std::runtime_error::runtime_error; };
using Val = std::string;
// A settled history: times with packed 4-state values. A value of width w takes two bit planes of (w + 7) / 8 bytes, the
// side file's own layout: text position p (MSB first) is bit p & 7 of byte p >> 3; the first plane holds 1 for '1' or 'z',
// the second plane 1 for 'x' or 'z'. That is 2 bits per value bit instead of one byte per bit, with no per-value header.
// All values of a history normally have one width; a history whose values differ in width keeps a width and an offset per
// value. Values are packed when stored and read back as text, so every operation on values sees the same text as before.
class Hist {
  struct Buf {   // a growable byte buffer on malloc / realloc (large buffers grow in place where the system allows)
    uint8_t *p = nullptr; size_t n = 0, cap = 0;
    Buf() = default; Buf(const Buf &o) { if (o.n) { reserve(o.n); memcpy(p, o.p, o.n); n = o.n; } }
    Buf(Buf &&o) noexcept : p(o.p), n(o.n), cap(o.cap) { o.p = nullptr; o.n = o.cap = 0; }
    Buf &operator=(Buf o) noexcept { std::swap(p, o.p); std::swap(n, o.n); std::swap(cap, o.cap); return *this; }
    ~Buf() { std::free(p); }
    void reserve(size_t c) { if (c <= cap) return; size_t g = std::max(c, cap + cap / 2 + 64); void *q = std::realloc(p, g); if (!q) throw std::bad_alloc(); p = (uint8_t *)q; cap = g; }
    uint8_t *grow(size_t k) { reserve(n + k); uint8_t *r = p + n; n += k; return r; }
    void shrink() { if (cap == n) return; if (!n) { std::free(p); p = nullptr; cap = 0; return; } void *q = std::realloc(p, n); if (q) { p = (uint8_t *)q; cap = n; } }
  };
  Buf t_, d_, w_, o_;   // times (uint64 each), planes; per-value widths (uint32) and offsets (uint64) only when widths differ
  size_t n_ = 0; uint32_t w0_ = 0; bool sorted_ = true, strict_ = true;   // times never decrease / always increase
  static size_t nb(size_t w) { return 2 * ((w + 7) / 8); }
  bool uni() const { return w_.n == 0; }
  size_t off(size_t i) const { if (uni()) return i * nb(w0_); uint64_t o; memcpy(&o, o_.p + 8 * i, 8); return (size_t)o; }
  void prepare(size_t w) {   // every allocation a new value of width w needs, made before anything changes (a failed one leaves the history as it was)
    d_.reserve(d_.n + nb(w)); t_.reserve(t_.n + 8);
    if (n_ && (!uni() || w != w0_)) { w_.reserve(4 * (n_ + 1)); o_.reserve(8 * (n_ + 1)); }
  }
  void place(uint64_t t, size_t w) {   // a new last value of width w at time t (its planes already written past the end of d_)
    if (n_ && t < time(n_ - 1)) sorted_ = false;
    if (n_ && t <= time(n_ - 1)) strict_ = false;
    if (!n_) { w_.n = o_.n = 0; w0_ = (uint32_t)w; }
    else if (uni() && w != w0_) { const size_t s = nb(w0_); for (size_t i = 0; i < n_; i++) { uint32_t x = w0_; uint64_t o = i * s; memcpy(w_.grow(4), &x, 4); memcpy(o_.grow(8), &o, 8); } }
    if (!uni()) { uint32_t x = (uint32_t)w; uint64_t o = d_.n; memcpy(w_.grow(4), &x, 4); memcpy(o_.grow(8), &o, 8); }
    memcpy(t_.grow(8), &t, 8); n_++;
  }
public:
  static uint64_t rowBytes(size_t w) { return 8 + nb(w); }   // one row of width w as stored (time + both planes)
  static void pack(const Val &v, uint8_t *p) {   // p: nb(v.size()) bytes
    const size_t w = v.size(), pl = (w + 7) / 8; memset(p, 0, 2 * pl);
    for (size_t q = 0; q < w; q++) {
      const char c = v[q]; const uint8_t m = (uint8_t)(1u << (q & 7));
      if (c == '1' || c == 'z') p[q >> 3] |= m;
      if (c == 'x' || c == 'z') p[pl + (q >> 3)] |= m; else if (c != '0' && c != '1') throw Refuse("value not 0 1 x z (a real or string variable)");
    }
  }
  static void checkText(const Val &v) { std::vector<uint8_t> b(2 * ((v.size() + 7) / 8)); pack(v, b.data()); }   // the text refusal of a value not 0 1 x z
  size_t size() const { return n_; }
  bool empty() const { return n_ == 0; }
  bool sorted() const { return sorted_; }
  bool strictlyIncreasing() const { return strict_; }
  bool allOfWidth(size_t w) const { return uni() && (n_ == 0 || w0_ == w); }
  uint64_t time(size_t i) const { uint64_t t; memcpy(&t, t_.p + 8 * i, 8); return t; }
  size_t width(size_t i) const { if (uni()) return w0_; uint32_t w; memcpy(&w, w_.p + 4 * i, 4); return w; }
  const uint8_t *planes(size_t i) const { return d_.p + off(i); }
  void get(size_t i, Val &v) const {
    const size_t w = width(i), pl = (w + 7) / 8; const uint8_t *p = planes(i); v.resize(w);
    for (size_t q = 0; q < w; q++) { const int a = (p[q >> 3] >> (q & 7)) & 1, b = (p[pl + (q >> 3)] >> (q & 7)) & 1; v[q] = b ? (a ? 'z' : 'x') : (a ? '1' : '0'); }
  }
  Val val(size_t i) const { Val v; get(i, v); return v; }
  // the packed value (class PV, derive_pval.h) of row i, and a new last row from one: the same planes as the text path
  void getP(size_t i, PV &v) const { pvFromPlanes(v, width(i), planes(i)); }
  void pushP(uint64_t t, const PV &v) { const size_t w = v.width(); prepare(w); pvToPlanes(v, d_.p + d_.n); place(t, w); d_.n += nb(w); }
  // as pushP, but a value equal to the last row's (same width, same planes) at a later time adds no row: the history
  // then has the same value at every time (an evaluated history is read only as the value at or before a time)
  // a new last row of w <= 64 bits from its value plane as one word (plane byte k = bits 8k..8k+7; no x/z plane), unless it
  // equals the last row (as pushChange); a must have no bit set at or past w
  void pushChangeWord(uint64_t t, size_t w, uint64_t a) {
    prepare(w); const size_t pl = (w + 7) / 8; uint8_t *p = d_.p + d_.n; memcpy(p, &a, pl); memset(p + pl, 0, pl);
    if (n_ && time(n_ - 1) < t && width(n_ - 1) == w && memcmp(planes(n_ - 1), p, 2 * pl) == 0) return;
    place(t, w); d_.n += nb(w);
  }
  // as pushChangeWord when the history is not empty, all of width w, has room for one more row and t is after its last time
  // (the row loops: reserved, strictly increasing); else pushChangeWord itself
  void pushChangeWordFast(uint64_t t, size_t w, uint64_t a) {
    const size_t pl = (w + 7) / 8;
    if (!n_ || !uni() || w0_ != w || d_.n + 2 * pl > d_.cap || t_.n + 8 > t_.cap) { pushChangeWord(t, w, a); return; }
    const uint8_t *lp = d_.p + d_.n - 2 * pl; uint8_t *p = d_.p + d_.n;
    if (pl == 1) { if (lp[0] == (uint8_t)a && lp[1] == 0) return; p[0] = (uint8_t)a; p[1] = 0; }   // one byte per plane: no library calls
    else { uint64_t la = 0, lb = 0; memcpy(&la, lp, pl); memcpy(&lb, lp + pl, pl); if (la == a && lb == 0) return; memcpy(p, &a, pl); memset(p + pl, 0, pl); }
    d_.n += 2 * pl; memcpy(t_.p + t_.n, &t, 8); t_.n += 8; n_++;
  }
  // value plane of row i (rows of w <= 64 bits; uniform width: base + i * stride)
  const uint8_t *planeBase() const { return d_.p; }
  void reserveRows(size_t n, size_t w) { d_.reserve(d_.n + n * nb(w)); t_.reserve(t_.n + 8 * n); }
  void pushChange(uint64_t t, const PV &v) {
    const size_t w = v.width(); prepare(w); uint8_t *p = d_.p + d_.n; pvToPlanes(v, p);
    if (n_ && time(n_ - 1) < t && width(n_ - 1) == w && memcmp(planes(n_ - 1), p, nb(w)) == 0) return;
    place(t, w); d_.n += nb(w);
  }
  // a new last row of width w from planes in this layout (pb == nullptr: no x/z plane); bits past w in the last byte are cleared
  void pushPlanes(uint64_t t, size_t w, const uint8_t *pa, const uint8_t *pb) { prepare(w); putPlanes(d_.p + d_.n, w, pa, pb); place(t, w); d_.n += nb(w); }
  // replace the last row by one given as planes (as setLast)
  void setLastPlanes(size_t w, const uint8_t *pa, const uint8_t *pb) {
    const uint64_t t = time(n_ - 1); prepare(w); uint8_t *tail = d_.p + d_.n; putPlanes(tail, w, pa, pb);
    popLast(); memmove(d_.p + d_.n, tail, nb(w)); place(t, w); d_.n += nb(w);
  }
  static void putPlanes(uint8_t *d, size_t w, const uint8_t *pa, const uint8_t *pb) {
    const size_t pl = (w + 7) / 8; if (!pl) return; memcpy(d, pa, pl); if (pb) memcpy(d + pl, pb, pl); else memset(d + pl, 0, pl);
    if (w & 7) { const uint8_t m = (uint8_t)((1u << (w & 7)) - 1); d[pl - 1] &= m; d[2 * pl - 1] &= m; }
  }
  // row j of o at time t (its planes copied)
  void pushAt(uint64_t t, const Hist &o, size_t j) { const size_t w = o.width(j); prepare(w); memcpy(d_.p + d_.n, o.planes(j), nb(w)); place(t, w); d_.n += nb(w); }
  bool same(size_t i, const Hist &o, size_t j) const { const size_t w = width(i); return w == o.width(j) && memcmp(planes(i), o.planes(j), nb(w)) == 0; }
  void push(uint64_t t, const Val &v) { const size_t w = v.size(); prepare(w); pack(v, d_.p + d_.n); place(t, w); d_.n += nb(w); }
  void push(const Hist &o, size_t j) { const size_t w = o.width(j); prepare(w); memcpy(d_.p + d_.n, o.planes(j), nb(w)); place(o.time(j), w); d_.n += nb(w); }
  void prepend(uint64_t t, const Val &v) {   // a new first value (in place when it has the width of the others; else rebuilt)
    if (!n_ || !uni() || v.size() != w0_) { Hist c; c.push(t, v); c.append(*this); swap(c); return; }
    const size_t k = nb(w0_); d_.reserve(d_.n + k); t_.reserve(t_.n + 8);
    memmove(d_.p + k, d_.p, d_.n); pack(v, d_.p); d_.n += k; memmove(t_.p + 8, t_.p, t_.n); memcpy(t_.p, &t, 8); t_.n += 8; n_++;
    if (n_ > 1 && time(1) < t) sorted_ = false;
    if (n_ > 1 && time(1) <= t) strict_ = false;
  }
  void append(const Hist &o) { if (&o == this) { Hist c(o); append(c); return; } for (size_t j = 0; j < o.size(); j++) push(o, j); }
  void popLast() { const size_t i = n_ - 1; d_.n = off(i); t_.n -= 8; if (!uni()) { w_.n -= 4; o_.n -= 8; } n_--; if (!n_) { w_.n = o_.n = 0; sorted_ = strict_ = true; } }
  void setLast(const Val &v) {   // replace the last value: everything that can fail (memory, a value not 0 1 x z) happens before the pop
    const uint64_t t = time(n_ - 1); const size_t w = v.size(); prepare(w); uint8_t *tail = d_.p + d_.n; pack(v, tail);
    popLast(); memmove(d_.p + d_.n, tail, nb(w)); place(t, w); d_.n += nb(w);
  }
  uint64_t bytes() const { return sizeof(Hist) + t_.cap + d_.cap + w_.cap + o_.cap; }
  void shrink() { t_.shrink(); d_.shrink(); w_.shrink(); o_.shrink(); }   // gives back the growth reserve of a finished history
  void swap(Hist &o) noexcept { std::swap(t_, o.t_); std::swap(d_, o.d_); std::swap(w_, o.w_); std::swap(o_, o.o_); std::swap(n_, o.n_); std::swap(w0_, o.w0_); std::swap(sorted_, o.sorted_); std::swap(strict_, o.strict_); }
};
using Words = std::set<std::string>;
struct NodeId { uint64_t x, v; bool operator<(const NodeId &o) const { return x != o.x ? x < o.x : v < o.v; } bool operator==(const NodeId &o) const { return x == o.x && v == o.v; } };
struct NodeHash { size_t operator()(const NodeId &n) const { return std::hash<uint64_t>()(n.x * 1000003u ^ n.v); } };
static inline std::string nstr(const NodeId &n) { return "(" + std::to_string(n.x) + ", " + std::to_string(n.v) + ")"; }

// Node histories shared by the evaluators of one open file (the window run's workers, across its requests): an entry is a
// node's answer (its history and rule words, or its refusal) for one window. The evaluators that share it must have the
// same inputs, rules and per-history cap (the window run's caller drops or keeps it as the cap changes). Bounded by bytes:
// over the budget, the entries used longest ago go (a history still held by an evaluator stays alive until it lets go).
// A node one evaluator is computing is waited for by the others, unless that wait would close a loop of waits (a logic loop
// split over two workers): then the waiting one computes it itself, as one worker alone does.
struct SharedMemo {
  struct Key { NodeId n; uint64_t t0, t1; bool operator==(const Key &o) const { return n == o.n && t0 == o.t0 && t1 == o.t1; } };
  struct KeyHash { size_t operator()(const Key &k) const { return NodeHash()(k.n) ^ std::hash<uint64_t>()(k.t0 * 31 + k.t1); } };
  struct Ent { bool ok = false, busy = false, gap = false; std::shared_ptr<const Hist> h; std::string why; Words used; uint64_t last = 0; int owner = -1; };
  std::mutex mu; std::condition_variable cv;
  std::unordered_map<Key, Ent, KeyHash> m; std::unordered_map<const Hist *, std::pair<size_t, uint64_t>> refs;   // history -> (entries, bytes)
  std::unordered_map<int, Key> waiting;   // worker -> the entry it waits for
  uint64_t bytes = 0, budget = 0, tick = 0, hits = 0, misses = 0, evicted = 0, waits = 0;
  // 1: found (e filled); 0: not found, now claimed by worker w (put or drop must follow); 2: not found, compute without a claim
  int get(const Key &k, int w, Ent &e) {
    std::unique_lock<std::mutex> l(mu);
    for (;;) {
      auto it = m.find(k);
      if (it == m.end()) { Ent &c = m[k]; c.busy = true; c.owner = w; misses++; return 0; }
      if (!it->second.busy) { it->second.last = ++tick; e = it->second; hits++; return 1; }
      if (it->second.owner == w) return 2;   // (its own claim: a re-entry, the logic-loop refusal is the evaluator's)
      for (int o = it->second.owner, k2 = 0; k2 < 64; k2++) { auto wt = waiting.find(o); if (wt == waiting.end()) break;
        auto e2 = m.find(wt->second); if (e2 == m.end() || !e2->second.busy) break; if (e2->second.owner == w) return 2; o = e2->second.owner; }
      waiting[w] = k; waits++; cv.wait(l); waiting.erase(w);
    }
  }
  // gap: the answer met a gap (gapSeen), it holds for this run only (adopt does not take it)
  void put(const Key &k, bool ok, std::shared_ptr<const Hist> h, const std::string &why, const Words &used, bool gap = false) {
    std::lock_guard<std::mutex> l(mu); Ent &e = m[k]; e.busy = false; e.owner = -1; e.ok = ok; e.gap = gap; e.why = why; e.used = used; e.last = ++tick;
    if (h) { auto &r = refs[h.get()]; if (r.first++ == 0) { r.second = h->bytes(); bytes += r.second; } }
    e.h = std::move(h); if (budget && bytes > budget) evict(); cv.notify_all(); }
  void drop(const Key &k) { std::lock_guard<std::mutex> l(mu); auto it = m.find(k); if (it != m.end() && it->second.busy) m.erase(it); cv.notify_all(); }
  void unref(const Ent &e) { if (!e.h) return; auto r = refs.find(e.h.get()); if (r != refs.end() && --r->second.first == 0) { bytes -= r->second.second; refs.erase(r); } }
  void evict() {   // (mu held) the oldest-used entries until 3/4 of the budget is left
    std::vector<std::pair<uint64_t, Key>> o; for (auto &kv : m) if (!kv.second.busy) o.push_back({kv.second.last, kv.first});
    std::sort(o.begin(), o.end(), [](const std::pair<uint64_t, Key> &a, const std::pair<uint64_t, Key> &b) { return a.first < b.first; });
    for (auto &x : o) { if (bytes <= budget / 4 * 3) break; auto it = m.find(x.second); unref(it->second); m.erase(it); evicted++; } }
  void clear() { std::lock_guard<std::mutex> l(mu); for (auto it = m.begin(); it != m.end();) { if (it->second.busy) { ++it; continue; } unref(it->second); it = m.erase(it); } }
  void clearRefused() { std::lock_guard<std::mutex> l(mu); for (auto it = m.begin(); it != m.end();) { if (it->second.busy || it->second.ok) { ++it; continue; } it = m.erase(it); } }
  // gen: the generation of the tables (the dump rows behind every node id) these answers were computed on. tables(g) with
  // another generation clears them all: a node id's answer holds only on the tables it was computed on (a later round
  // may add a stored row for a node answered as computed). Planted (test build): redSameTables keeps them.
  uint64_t gen = 0;
#ifdef WCZ_DERIVE_TEST_REDS
  bool redSameTables = false;
#else
  static constexpr bool redSameTables = false;
#endif
  void tables(uint64_t g) { if (g == gen) return; if (!redSameTables) clear(); std::lock_guard<std::mutex> l(mu); gen = g; }
  // takes every finished answer of r that met no gap, a run on tables generation g (a run's answers, once its caller knows they hold for
  // the open: see WindowInputs::openMemo); nothing when g is not this memo's generation; an answer this memo already has
  // is kept as it is
  void adopt(SharedMemo &r, uint64_t g) {
    std::lock(mu, r.mu); std::lock_guard<std::mutex> a(mu, std::adopt_lock), b(r.mu, std::adopt_lock);
    if (g != gen && !redSameTables) return;
    for (auto &kv : r.m) { if (kv.second.busy || kv.second.gap || m.count(kv.first)) continue; Ent e = kv.second; e.last = ++tick;
      if (e.h) { auto &x = refs[e.h.get()]; if (x.first++ == 0) { x.second = e.h->bytes(); bytes += x.second; } } m.emplace(kv.first, std::move(e)); }
    if (budget && bytes > budget) evict(); }
  // a lookup that does not claim (get claims on a miss): false when absent or being computed
  bool peek(const Key &k, Ent &e) { std::lock_guard<std::mutex> l(mu); auto it = m.find(k); if (it == m.end() || it->second.busy) return false; it->second.last = ++tick; e = it->second; hits++; return true; }
  void setBudget(uint64_t b) { std::lock_guard<std::mutex> l(mu); budget = b; if (budget && bytes > budget) evict(); }
};

// ---- 4-state bit ops (zip semantics: the shorter operand bounds the result)
inline Val X(size_t w) { return Val(w, 'x'); }
inline Val fit(const Val &v, size_t w) { return v.size() >= w ? v.substr(v.size() - w) : Val(w - v.size(), '0') + v; }
inline bool known(const Val &v) { for (char c : v) if (c != '0' && c != '1') return false; return true; }
inline Val b_not(const Val &a) { Val r(a.size(), 'x'); for (size_t i = 0; i < a.size(); i++) r[i] = a[i] == '0' ? '1' : a[i] == '1' ? '0' : 'x'; return r; }
inline Val b_and(const Val &a, const Val &b) { size_t n = std::min(a.size(), b.size()); Val r(n, 'x'); for (size_t i = 0; i < n; i++) r[i] = (a[i] == '0' || b[i] == '0') ? '0' : (a[i] == '1' && b[i] == '1') ? '1' : 'x'; return r; }
inline Val b_or(const Val &a, const Val &b) { size_t n = std::min(a.size(), b.size()); Val r(n, 'x'); for (size_t i = 0; i < n; i++) r[i] = (a[i] == '1' || b[i] == '1') ? '1' : (a[i] == '0' && b[i] == '0') ? '0' : 'x'; return r; }
inline Val b_xor(const Val &a, const Val &b) { size_t n = std::min(a.size(), b.size()); Val r(n, 'x'); for (size_t i = 0; i < n; i++) { bool ka = a[i] == '0' || a[i] == '1', kb = b[i] == '0' || b[i] == '1'; r[i] = (ka && kb) ? (a[i] != b[i] ? '1' : '0') : 'x'; } return r; }
inline Val b_xnor(const Val &a, const Val &b) { return b_not(b_xor(a, b)); }
inline Val l_eq(const Val &a, const Val &b) {
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; i++) if ((a[i] == '0' || a[i] == '1') && (b[i] == '0' || b[i] == '1') && a[i] != b[i]) return "0";
  return known(a) && known(b) ? "1" : "x";
}
inline Val c_eq(const Val &a, const Val &b) { return a == b ? "1" : "0"; }
inline char truth(const Val &v) { bool all0 = true; for (char c : v) { if (c == '1') return '1'; if (c != '0') all0 = false; } return all0 ? '0' : 'x'; }
inline Val cond(const Val &c, const Val &a, const Val &b) {
  char t = truth(c); if (t == '1') return a; if (t == '0') return b;
  size_t n = std::min(a.size(), b.size()); Val r(n, 'x'); for (size_t i = 0; i < n; i++) if (a[i] == b[i] && (a[i] == '0' || a[i] == '1')) r[i] = a[i]; return r;
}
inline Val red_xor(const Val &v) { if (!known(v)) return "x"; size_t k = 0; for (char c : v) k += c == '1'; return (k & 1) ? "1" : "0"; }
inline Val inv1(const Val &r) { return r == "0" ? "1" : r == "1" ? "0" : "x"; }
inline Val resolve(const std::vector<const Val *> &vs, int kind) {
  size_t n = SIZE_MAX; for (auto *p : vs) n = std::min(n, p->size()); if (vs.empty()) n = 0; Val out(n, 'x');
  for (size_t i = 0; i < n; i++) {
    bool h0 = false, h1 = false, hx = false, any = false;
    for (auto *p : vs) { char c = (*p)[i]; if (c == 'z') continue; any = true; if (c == '0') h0 = true; else if (c == '1') h1 = true; else hx = true; }
    if (!any) { out[i] = 'z'; continue; }
    if (kind == 1) { out[i] = h0 ? '0' : (h1 && !hx) ? '1' : 'x'; continue; }
    if (kind == 2) { out[i] = h1 ? '1' : (h0 && !hx) ? '0' : 'x'; continue; }
    int nk = (int)h0 + (int)h1 + (int)hx; out[i] = nk == 1 ? (h0 ? '0' : h1 ? '1' : 'x') : 'x';
  }
  return out;
}
// bit j of a two's complement integer (sign-extended beyond 63)
inline int bitof(long long c, size_t j) { return j < 63 ? (int)((c >> j) & 1) : (c < 0); }
inline Val bits_of(long long c, size_t W) { Val r(W, '0'); for (size_t j = 0; j < W; j++) if (bitof(c, j)) r[W - 1 - j] = '1'; return r; }
// unsigned value of a known bit string, saturated (any 1 at or above bit 62 -> SAT)
static const uint64_t SAT = uint64_t(1) << 62;
inline uint64_t uval(const Val &v) { uint64_t r = 0; size_t n = v.size(); for (size_t i = 0; i < n; i++) if (v[i] == '1') { size_t j = n - 1 - i; if (j >= 62) return SAT; r |= uint64_t(1) << j; } return r; }
inline int ucmp(const Val &a, const Val &b) {   // unsigned compare of known bit strings of any length
  size_t i = a.find('1'), j = b.find('1'); size_t la = i == Val::npos ? 0 : a.size() - i, lb = j == Val::npos ? 0 : b.size() - j;
  if (la != lb) return la < lb ? -1 : 1; if (!la) return 0; int c = a.compare(i, la, b, j, lb); return c < 0 ? -1 : c > 0;
}
inline int scmp(const Val &a, const Val &b) {   // signed (two's complement, each at its own width)
  bool na = !a.empty() && a[0] == '1', nb = !b.empty() && b[0] == '1'; if (na != nb) return na ? -1 : 1;
  size_t n = std::max(a.size(), b.size()); char fa = na ? '1' : '0';
  Val A = Val(n - a.size(), fa) + a, B = Val(n - b.size(), fa) + b; int c = A.compare(B); return c < 0 ? -1 : c > 0;
}
inline Val addw(const Val &a, const Val &b, size_t W, bool sub) {   // (a + b) or (a - b) mod 2^W
  Val A = fit(a, W), B = fit(b, W); if (sub) { for (auto &c : B) c = c == '1' ? '0' : '1'; }
  Val r(W, '0'); int carry = sub ? 1 : 0;
  for (size_t k = 0; k < W; k++) { size_t i = W - 1 - k; int s = (A[i] == '1') + (B[i] == '1') + carry; r[i] = (s & 1) ? '1' : '0'; carry = s >> 1; }
  return r;
}

// a source of the planner id list's rows for given IDs (FSIDS1 text, as fplan --ids writes them): every row whose ID is
// one of the asked ones, and every row whose resolved-ID column is one of them. The helper passes the named open's rows
// for a request's cone; derive_side and the converter give none (the whole list is read at load).
#ifdef WCZ_DERIVE_TEST_REDS
inline int lazy_red = 0;   // planted (test builds): 1 = an instance bound without reading its locals' widths, 2 = names resolved to an asked ID dropped, 3 = a code block cached under the wrong index
#endif
// rows(ids): every planner id-list row (FSIDS1) of an asked ID and every row resolved to one. widths(ids): per asked ID the
// width of its first row (-1: no row), the column the whole-file read keeps; the open's var table has it without the rows
struct IdSource { virtual ~IdSource() {} virtual std::string rows(const std::vector<uint64_t> &ids) = 0;
  virtual std::vector<int64_t> widths(const std::vector<uint64_t> &ids) = 0; };
// node -> items, kept as one vector sorted by key (the same order and the same lookups as std::map, built by one stable
// sort: the items of a key stay in the order they were added). operator[] inserts in place (test fixtures, small edits).
template <class K, class E> struct FlatGroups {
  using value_type = std::pair<K, std::vector<E>>; std::vector<value_type> v;
  using iterator = typename std::vector<value_type>::iterator; using const_iterator = typename std::vector<value_type>::const_iterator;
  iterator begin() { return v.begin(); } iterator end() { return v.end(); }
  const_iterator begin() const { return v.begin(); } const_iterator end() const { return v.end(); }
  size_t size() const { return v.size(); } bool empty() const { return v.empty(); } void clear() { v.clear(); }
  static bool lt(const value_type &a, const K &k) { return a.first < k; }
  iterator find(const K &k) { auto it = std::lower_bound(v.begin(), v.end(), k, lt); return it != v.end() && it->first == k ? it : v.end(); }
  const_iterator find(const K &k) const { auto it = std::lower_bound(v.begin(), v.end(), k, lt); return it != v.end() && it->first == k ? it : v.end(); }
  size_t count(const K &k) const { return find(k) != end(); }
  std::vector<E> &operator[](const K &k) { auto it = std::lower_bound(v.begin(), v.end(), k, lt); if (it == v.end() || it->first != k) it = v.insert(it, value_type(k, {})); return it->second; }
  std::vector<E> &at(const K &k) { auto it = find(k); if (it == end()) throw std::out_of_range("FlatGroups::at"); return it->second; }
  const std::vector<E> &at(const K &k) const { auto it = find(k); if (it == end()) throw std::out_of_range("FlatGroups::at"); return it->second; }
  static uint64_t major(const uint64_t &k) { return k; }
  static uint64_t major(const std::pair<uint64_t, uint64_t> &k) { return k.first; }
  // the groups of these items (replacing any held), in the order a stable sort by key gives: keys whose major part (the
  // key, or the instance of an (instance, local) key) is dense are placed by one counting pass (stable), then each major
  // bucket is stable-sorted by the whole key; otherwise one stable sort. Both give the same order.
  static bool whole(const uint64_t &) { return true; }   // the major part is the whole key: a bucket needs no sort
  static bool whole(const std::pair<uint64_t, uint64_t> &) { return false; }
  static void order(std::vector<std::pair<K, E>> &items) {
    auto less = [](const std::pair<K, E> &a, const std::pair<K, E> &b) { return a.first < b.first; };
    uint64_t mx = 0; for (auto &it : items) mx = std::max(mx, major(it.first));
    if (!items.empty() && mx < 8 * (uint64_t)items.size() + 4096) {
      std::vector<uint32_t> at(mx + 2, 0); for (auto &it : items) at[major(it.first) + 1]++;
      for (size_t i = 1; i < at.size(); i++) at[i] += at[i - 1];
      std::vector<std::pair<K, E>> o(items.size()); { std::vector<uint32_t> pos(at.begin(), at.end() - 1); for (auto &it : items) o[pos[major(it.first)]++] = std::move(it); }
      if (!whole(K())) for (size_t x = 0; x + 1 < at.size(); x++) if (at[x + 1] - at[x] > 1) std::stable_sort(o.begin() + at[x], o.begin() + at[x + 1], less);
      items.swap(o);
    } else std::stable_sort(items.begin(), items.end(), less);
  }
  void build(std::vector<std::pair<K, E>> &&items) {
    order(items); v.clear(); for (auto &it : items) { if (v.empty() || v.back().first != it.first) v.emplace_back(it.first, std::vector<E>()); v.back().second.push_back(std::move(it.second)); } }
};
struct Prog;
struct FileData;
// gapSeen: the gaps met on this thread (an ID or an instance asked for after freeze, not read: FileData::gaps,
// Graph::xgaps), counted where they are named; an evaluator brackets each node's evaluation with it, so an answer knows
// whether its own reads or its inputs' answers met a gap (Eval::Memo::gap)
inline thread_local uint64_t gapSeen = 0;
inline void loadRow(FileData &F, const std::string &l, const std::unordered_set<uint64_t> *ask);

// ---- the decoded file plus the names of the stored values (planner id list)
struct FileData {
  Block B; std::vector<NodeP> codes; std::vector<std::string> codeErr; std::vector<Prog> progs; std::vector<bool> progOk;
  std::map<uint64_t, std::pair<uint64_t, uint64_t>> h2loc; std::map<std::pair<uint64_t, uint64_t>, std::pair<uint64_t, uint64_t>> ext;
  std::set<uint64_t> hdup; std::set<std::pair<uint64_t, uint64_t>> xdup;   // keys listed more than once (no tuple read for them)
  size_t tuplesBad = 0;   // keys on an instance with no stored-table entry (then no tuple is read)
  std::vector<uint64_t> idOrder; std::unordered_map<uint64_t, std::vector<std::string>> idn; std::unordered_map<uint64_t, int64_t> idw;
  std::unordered_map<uint64_t, std::vector<std::string>> resn;   // resolved id -> the names of other idcodes the planner resolves to it (ids.tsv column 3)
  FlatGroups<std::pair<uint64_t, uint64_t>, uint64_t> st_at;
  FlatGroups<uint64_t, const Rec *> byd;
  // declared range (left, right) of each ID (the id list's left/right columns; an ID listed with two ranges: not known), and of
  // each node: the ranges of the IDs the stored tables place on it (t0: a name's node, t1: a stored ID's node). A node with
  // no such ID, or with IDs that disagree, has no known range (DeclR::ok false).
  struct DeclR { bool ok = false; int64_t l = 0, r = 0; };
  std::unordered_map<uint64_t, DeclR> idlr; std::set<uint64_t> idlrBad;
  std::map<std::pair<uint64_t, uint64_t>, DeclR> nodelr;
  DeclR declOf(uint64_t x, uint64_t v) const {
    if (!src) { auto it = nodelr.find({x, v}); return it == nodelr.end() ? DeclR() : it->second; }
    // rows read per ID: the node's range from the IDs the stored tables place on it, as load() makes nodelr (read only)
    DeclR d; bool any = false; std::vector<uint64_t> ks;
    for (auto a = std::lower_bound(t0at.begin(), t0at.end(), std::make_pair(std::make_pair(x, v), uint64_t(0)), [](const std::pair<std::pair<uint64_t, uint64_t>, uint64_t> &p, const std::pair<std::pair<uint64_t, uint64_t>, uint64_t> &q) { return p.first < q.first; });
         a != t0at.end() && a->first == std::make_pair(x, v); ++a) ks.push_back(a->second);
    auto b = st_at.find({x, v}); if (b != st_at.end()) ks.insert(ks.end(), b->second.begin(), b->second.end());
    need(ks);
    for (auto k : ks) { auto i = idlr.find(k); if (i == idlr.end() || !i->second.ok) return DeclR();
      if (any && (d.l != i->second.l || d.r != i->second.r)) return DeclR();
      d = i->second; any = true; }
    return any ? d : DeclR(); }
  // rows read per ID (src set): the IDs read so far (with or without rows), and need() reads the rows of the others. After
  // freeze() (the evaluation, which may run on several threads) need() reads nothing: an ID not read is a gap, counted
  // and named (gaps), never a read on a worker. Without src every row was read at load and need() does nothing.
  IdSource *src = nullptr; std::vector<std::pair<std::pair<uint64_t, uint64_t>, uint64_t>> t0at;   // sorted by node, table order within one   // (src only) t0 IDs per node
  std::unordered_set<uint64_t> have; bool frozen = false; std::mutex gapMu; std::set<uint64_t> gaps; size_t fetched = 0, calls = 0;
  std::unordered_set<uint64_t> *touch = nullptr, *touchW = nullptr;   // (test) every ID asked for through need() / needW(), read or not
  void need(const std::vector<uint64_t> &ids) const { const_cast<FileData *>(this)->need_(ids); }
  // widths only (the instance bind): an ID's width without its rows; widthOf reads it from the rows or from this
  std::unordered_map<uint64_t, int64_t> wOnly; std::unordered_set<uint64_t> haveW; size_t fetchedW = 0, callsW = 0;
  void needW(const std::vector<uint64_t> &ids) const { const_cast<FileData *>(this)->needW_(ids); }
  bool widthOf(uint64_t k, int64_t &w) const { auto it = idw.find(k); if (it != idw.end()) { w = it->second; return true; }
    auto o = wOnly.find(k); if (o != wOnly.end()) { w = o->second; return true; } return false; }
  bool served(uint64_t k) const { return !src || have.count(k); }
  // code block i (nullptr: not parsed). Without a source every block is parsed at load (progs, progOk). With one, a block is
  // parsed on its first use, once (any thread), and kept at its own index.
  bool progLazy = false; std::unique_ptr<std::once_flag[]> progOnce; mutable std::vector<uint8_t> progLazyOk;
  const Prog *progAt(size_t i) const;
 private:
  void need_(const std::vector<uint64_t> &ids) {
    if (!src) return;
    if (touch) { std::lock_guard<std::mutex> g(gapMu); touch->insert(ids.begin(), ids.end()); }   // (workers call need at once: the hooks, atOf)
    std::vector<uint64_t> todo; for (auto k : ids) if (!have.count(k)) todo.push_back(k);
    if (todo.empty()) return;
    if (frozen) { std::lock_guard<std::mutex> g(gapMu); gaps.insert(todo.begin(), todo.end()); gapSeen++; return; }
    std::sort(todo.begin(), todo.end()); todo.erase(std::unique(todo.begin(), todo.end()), todo.end());
    const std::string text = src->rows(todo); calls++; fetched += todo.size();
    const std::unordered_set<uint64_t> ask(todo.begin(), todo.end()); size_t a = 0;
    while (a < text.size()) { size_t e = text.find('\n', a); if (e == std::string::npos) e = text.size(); loadRow(*this, text.substr(a, e - a), &ask); a = e + 1; }
    for (auto k : todo) { have.insert(k); if (idlrBad.count(k)) idlr[k].ok = false; }
  }
  void needW_(const std::vector<uint64_t> &ids) {
    if (!src) return;
    if (touchW) { std::lock_guard<std::mutex> g(gapMu); touchW->insert(ids.begin(), ids.end()); }
    std::vector<uint64_t> todo; for (auto k : ids) if (!have.count(k) && !haveW.count(k)) todo.push_back(k);
    if (todo.empty()) return;
    if (frozen) { std::lock_guard<std::mutex> g(gapMu); gaps.insert(todo.begin(), todo.end()); gapSeen++; return; }
    std::sort(todo.begin(), todo.end()); todo.erase(std::unique(todo.begin(), todo.end()), todo.end());
    const std::vector<int64_t> w = src->widths(todo); callsW++; fetchedW += todo.size();
    for (size_t i = 0; i < todo.size(); i++) { haveW.insert(todo[i]); if (i < w.size() && w[i] >= 0) wOnly[todo[i]] = w[i]; }
  }
};

// a name with its trailing declared range removed: "a.b[7:0]" -> "a.b", "x[-1:-4]" -> "x" (one range, at the end, of the
// form [N:M] with optional '-' signs; anything else is returned as it is). The same as removing the regex
// \[-?[0-9]+:-?[0-9]+\]$ once, without std::regex (it took 7 of the 13 s of derive_side's name prep on NVDLA).
inline std::string drop_range(const std::string &s) {
  const size_t n = s.size(); if (n < 5 || s[n - 1] != ']') return s;
  size_t i = n - 1;
  auto num = [&](size_t &j) { const size_t e = j; while (j > 0 && s[j - 1] >= '0' && s[j - 1] <= '9') j--;
    if (j == e) return false; if (j > 0 && s[j - 1] == '-') j--; return true; };
  if (!num(i) || i == 0 || s[i - 1] != ':') return s;
  i--; if (!num(i) || i == 0 || s[i - 1] != '[') return s;
  return s.substr(0, i - 1);
}

inline std::string strip_name(std::string n) {
  std::string o; for (char c : n) if (c != '\\' && c != ' ') o += c;
  return drop_range(o);
}

// the planner id list (FSIDS1 rows: fplan --ids, or the same text in memory)
inline void load(FileData &F, std::istream &in) {
  for (auto &t : F.B.T) {
    try { F.codes.push_back(parse_code(t.body)); F.codeErr.push_back(""); } catch (const ParseError &e) { F.codes.push_back(nullptr); F.codeErr.push_back(e.what()); }
    if (F.codes.back() && t.tag == 0xc0) {   // 0xc0 only: 0x80 = vector entry without the flag, 0x40 = another lookup path
      std::function<void(Node &)> mark = [&](Node &n) { if (n.kind == Node::CONCAT) n.num = true; for (auto &k : n.kids) mark(*k); }; mark(*F.codes.back()); }
  }
  if (F.src) { F.progLazy = true; F.progs.resize(F.B.B.size()); F.progLazyOk.assign(F.B.B.size(), 0); F.progOnce.reset(new std::once_flag[F.B.B.size()]); }
  else for (auto &b : F.B.B) { try { F.progs.push_back(parse_block(b.body)); F.progOk.push_back(true); } catch (const ParseError &) { F.progs.emplace_back(); F.progOk.push_back(false); } }
  auto &tu = F.B.tuples;
  {   // a key listed twice is not read at all (refused by name where it is needed), whatever its targets
    for (auto &q : tu) {
      std::pair<uint64_t, uint64_t> t{q[2], q[3]};
      if (q[0] == 0) { if (F.hdup.count(q[1]) || !F.h2loc.emplace(q[1], t).second) F.hdup.insert(q[1]); }
      else { std::pair<uint64_t, uint64_t> k{q[0], q[1]}; if (F.xdup.count(k) || !F.ext.emplace(k, t).second) F.xdup.insert(k); } }
    if (!(dblk::tuples_guard_red & 1)) { for (auto v : F.hdup) F.h2loc.erase(v); for (auto &k : F.xdup) F.ext.erase(k); }   // planted guard removal: keep the first
    // the table must agree with the stored tables: every instance a key names has a stored-table entry. One that does not
    // means the table was not read right (for example out of phase): no tuple is read at all (all refused by name).
    std::vector<uint64_t> xs; xs.reserve(F.B.t0.size() + F.B.t1.size()); for (auto &t : F.B.t0) xs.push_back(t.x); for (auto &t : F.B.t1) xs.push_back(t.x);
    std::sort(xs.begin(), xs.end()); xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    for (auto &q : tu) if (q[0] != 0 && !std::binary_search(xs.begin(), xs.end(), q[0])) F.tuplesBad++;
    if (F.tuplesBad && !(dblk::tuples_guard_red & 2)) { F.h2loc.clear(); F.ext.clear(); }
    else if (dblk::tuples_guard_red & 2) F.tuplesBad = 0;   // planted guard removal: the table is read as consistent (a key it lacks: "without tuple")
  }
  std::string l;
  if (!F.src) while (std::getline(in, l)) loadRow(F, l, nullptr);   // with a source the rows are read per ID (FileData::need)
  for (auto k : F.idlrBad) F.idlr[k].ok = false;
  if (F.src) { std::vector<std::pair<std::pair<uint64_t, uint64_t>, uint64_t>> a; a.reserve(F.B.t0.size()); for (auto &t : F.B.t0) a.push_back({{t.x, t.v}, t.k}); FlatGroups<std::pair<uint64_t, uint64_t>, uint64_t>::order(a); F.t0at.swap(a); }
  if (!F.src) { std::set<std::pair<uint64_t, uint64_t>> bad;
    auto put = [&](const Trip &t) { auto i = F.idlr.find(t.k); std::pair<uint64_t, uint64_t> n{t.x, t.v};
      if (i == F.idlr.end() || !i->second.ok) { bad.insert(n); return; }
      auto e = F.nodelr.emplace(n, i->second); if (!e.second && (e.first->second.l != i->second.l || e.first->second.r != i->second.r)) bad.insert(n); };
    for (auto &t : F.B.t0) put(t); for (auto &t : F.B.t1) put(t);
    for (auto &n : bad) F.nodelr[n].ok = false; }
  { std::vector<std::pair<std::pair<uint64_t, uint64_t>, uint64_t>> a; a.reserve(F.B.t1.size()); for (auto &t : F.B.t1) a.push_back({{t.x, t.v}, t.k}); F.st_at.build(std::move(a)); }
  { std::vector<std::pair<uint64_t, const Rec *>> a; a.reserve(F.B.recs.size()); for (auto &r : F.B.recs) a.push_back({r.dst, &r}); F.byd.build(std::move(a)); }
}
inline const Prog *FileData::progAt(size_t i) const {
  if (!progLazy) return i < progs.size() && progOk[i] ? &progs[i] : nullptr;
  if (i >= B.B.size()) return nullptr;
#ifdef WCZ_DERIVE_TEST_REDS
  static thread_local long lastRed = -1;   // planted (lazy_red 3): one cached block given back for every later index
  if (lazy_red == 3 && lastRed >= 0) return progLazyOk[lastRed] ? &progs[lastRed] : nullptr;
#endif
  std::call_once(progOnce[i], [&] { auto &P = const_cast<std::vector<Prog> &>(progs)[i];
    try { P = parse_block(B.B[i].body); progLazyOk[i] = 1; } catch (const ParseError &) { P = Prog(); } });
#ifdef WCZ_DERIVE_TEST_REDS
  if (lazy_red == 3) lastRed = (long)i;
#endif
  return progLazyOk[i] ? &progs[i] : nullptr;
}
inline void load(FileData &F, const std::string &idsPath) { std::ifstream in(idsPath); load(F, in); }
// one row of the planner id list (FSIDS1: ..., id, resolved id, ..., width, left, right, full name). ask (rows read per ID):
// the IDs asked for; the row gives its ID's name, width and range only if that ID was asked, and its name to the resolved
// ID's list only if the resolved ID was asked (a source returns every row of an asked ID and every row resolved to one, so
// each list is complete once, and no row is added twice). Without ask: every row, as the whole-file read.
inline void loadRow(FileData &F, const std::string &l, const std::unordered_set<uint64_t> *ask) {
  if (l.empty() || l[0] == '#') return;
  std::vector<std::string> c; { std::string cur; for (char ch : l) { if (ch == '\t') { c.push_back(cur); cur.clear(); } else cur += ch; } c.push_back(cur); }
  if (c.size() < 8) return;
  uint64_t k = std::stoull(c[1]);
  bool resOk = true;
#ifdef WCZ_DERIVE_TEST_REDS
  resOk = !(ask && lazy_red == 2);
#endif
  if (resOk && c[2] != c[1] && c[2] != "0") { uint64_t r = std::stoull(c[2]); if (!ask || ask->count(r)) F.resn[r].push_back(c[7]); }
  if (ask && !ask->count(k)) return;
  if (!F.idn.count(k)) F.idOrder.push_back(k);
  F.idn[k].push_back(c[7]); if (!F.idw.count(k)) F.idw[k] = std::stoll(c[4]);
  { FileData::DeclR d; d.ok = true; d.l = std::stoll(c[5]); d.r = std::stoll(c[6]); auto e = F.idlr.emplace(k, d);
    if (!e.second && (e.first->second.l != d.l || e.first->second.r != d.r)) F.idlrBad.insert(k); }
}

struct Graph {
  const FileData &F; std::map<uint64_t, const Tpl *> x2t; std::map<uint64_t, std::string> xwhy;   // xwhy: why an instance has no template
  std::map<const Tpl *, std::unordered_map<uint64_t, std::vector<const Rec *>>> tbyd;
  bool red_bind_share = false;   // planted (test builds): an instance-local node is looked up on the first instance bound to its template
  std::map<const Tpl *, uint64_t> firstX; std::map<uint64_t, uint32_t> x2key;   // bound instance -> its module key
  // No-index recipe rule (opt-in, --noindex-recipe): a node listed in the stored table ONLY for one ID that has no value
  // index of its own (the converter carries no stream for it) is defined by its destination record(s), as any other node.
  // A node whose stored-table owner is a different ID, or several IDs, keeps the stored definition (unchanged).
  const std::unordered_set<uint64_t> *noIndex = nullptr;
  // Third-table rule (opt-in, --third-table): a node with no record whose ONLY third-table ID has the node's width is read
  // as that ID's stored history (the ID must be carried; refused by name otherwise). Several IDs or a width difference: refused.
  std::map<std::pair<uint64_t, uint64_t>, std::vector<uint64_t>> t2at; bool useT2 = false;
  std::unordered_map<uint64_t, int64_t> carrierW;   // --carriers: widths of internal carrier IDs (not-listed items), never names
  std::unordered_set<uint64_t> redWidthShift;        // planted (test builds): declared width + 1 for these IDs
  int64_t idWidth(uint64_t k) const {   // declared width of an ID: the name list, else the carrier list; -1 unknown
    F.needW({k});
    int64_t iw = -1; const bool named = F.widthOf(k, iw);
    if (!named) { auto c = carrierW.find(k); if (c != carrierW.end()) iw = c->second; }
    return redWidthShift.count(k) && iw >= 0 ? iw + 1 : iw; }
  bool refuseTpl = false;   // --refuse-template-locals: every instance-local node (template picked by capacity) is refused, and so is every name that depends on one
  bool red_noindex_any = false, red_t2_first = false, red_t2_anywidth = false;   // planted errors (test builds only)
  // Every instance's template comes from the module map (dblk::read_bind): instance -> the one group listing it -> its module
  // key -> the type-1 directory entry with that key -> the template starting there. The template must have room for every
  // local the stored tables name (N + K above the largest) and agree with every known local width. Otherwise the instance has
  // no template, with the reason (its names are refused by name): the map not read, the instance not in it, listed in several
  // groups, in the sentinel group, no type-1 entry for its key, an entry that is not a template the scan reads, too few nodes,
  // a width that differs. Memo and carrier keys stay (instance, local), also when several instances share a template.
  explicit Graph(const FileData &f, bool redBindShare = false) : F(f), red_bind_share(redBindShare) {
    for (auto &t : F.B.tpl) byoff[t.off] = &t;
    if (F.src) {   // rows read per ID: an instance is bound when it is first used (bindX), from its own rows only
      lazy = true;
      for (auto &t : F.B.t0) if (t.x) xrows[t.x].push_back({t.v, t.k, true});
      for (auto &t : F.B.t1) if (t.x) xrows[t.x].push_back({t.v, t.k, true});
      for (auto &h : F.h2loc) xrows[h.second.first].push_back({h.second.second, 0, false});
      return; }
    std::map<uint64_t, std::set<uint64_t>> locs; std::map<uint64_t, std::map<uint64_t, int64_t>> xw;
    auto scan = [&](const std::vector<Trip> &tt) { for (auto &t : tt) if (t.x) { locs[t.x].insert(t.v); auto it = F.idw.find(t.k); if (it != F.idw.end()) xw[t.x][t.v] = it->second; } };
    scan(F.B.t0); scan(F.B.t1);
    for (auto &h : F.h2loc) locs[h.second.first].insert(h.second.second);
    for (auto &e : locs) { auto dw = xw.find(e.first); bindOne(e.first, *e.second.rbegin(), dw == xw.end() ? nullptr : &dw->second); }
    for (auto &t : F.B.tpl) { auto &d = tbyd[&t]; for (auto &r : t.recs) d[r.dst].push_back(&r); }
  }
  // one instance's template (m: its largest local; dw: its locals' known widths), the same checks for both modes
  void bindOne(uint64_t x, uint64_t m, const std::map<uint64_t, int64_t> *dw) {
    x2t[x] = nullptr; std::string why;
    if (!F.B.bind_why.empty()) why = "module map not read: " + F.B.bind_why;
    else { auto k = F.B.xkey.find(x);
      if (k == F.B.xkey.end()) why = "instance not in the module map";
      else if (k->second.size() != 1) why = "instance listed in " + std::to_string(k->second.size()) + " module groups";
      else if (k->second[0] == UINT32_MAX) why = "instance in the sentinel module group";
      else { auto sp = F.B.key1.find(k->second[0]);
        if (sp == F.B.key1.end()) why = "no type-1 directory entry for module key " + std::to_string(k->second[0]);
        else { auto t = byoff.find(sp->second);
          if (t == byoff.end()) why = "the type-1 entry of module key " + std::to_string(k->second[0]) + " is not a template the reader reads";
          else if ((uint64_t)t->second->N + t->second->K <= m) why = "the bound template has fewer nodes than the instance's locals";
          else {
            if (dw) for (auto &vw : *dw) if (vw.first < t->second->N && (int64_t)t->second->W[vw.first] != vw.second) { why = "a local's width differs from the bound template's"; break; }
            if (why.empty()) { x2t[x] = t->second; x2key[x] = k->second[0]; firstX.emplace(t->second, x); } } } } }
    if (!why.empty()) xwhy[x] = why;
  }
  // Rows read per ID: instance x is bound on first use while the evaluation is being prepared: one need() call for the
  // IDs of its locals, then bindOne with its largest local and the locals' widths in table order (as the whole-file bind
  // sees them), then its template's records are indexed. After freeze an instance not yet bound is a gap: counted,
  // named, and it gets no template.
  struct XRow { uint64_t v, k; bool hasK; };
  bool lazy = false; std::unordered_map<uint64_t, std::vector<XRow>> xrows; std::unordered_set<uint64_t> boundX;
  mutable std::mutex xgapMu; mutable std::set<uint64_t> xgaps;
  std::map<uint64_t, const Tpl *> byoff;
  void bindX(uint64_t x) const {
    if (boundX.count(x)) { if (F.touchW) { auto r = xrows.find(x); if (r != xrows.end()) for (auto &e : r->second) if (e.hasK) F.touchW->insert(e.k); } return; }
    if (F.frozen) { std::lock_guard<std::mutex> g(xgapMu); xgaps.insert(x); gapSeen++; return; }
    const_cast<Graph *>(this)->bindX_(x);
  }
  void bindX_(uint64_t x) {
    boundX.insert(x); auto r = xrows.find(x); if (r == xrows.end()) return;
    std::vector<uint64_t> ids; for (auto &e : r->second) if (e.hasK) ids.push_back(e.k);
#ifdef WCZ_DERIVE_TEST_REDS
    if (lazy_red != 1)
#endif
    F.needW(ids);   // the bind checks widths only: no rows read for the instance's other locals
    uint64_t m = 0; std::map<uint64_t, int64_t> dw;
    for (auto &e : r->second) { m = std::max(m, e.v); if (e.hasK) { int64_t iw; if (F.widthOf(e.k, iw)) dw[e.v] = iw; } }
    bindOne(x, m, &dw);
    auto t = x2t.find(x);
    if (t != x2t.end() && t->second && !tbyd.count(t->second)) { auto &d = tbyd[t->second]; for (auto &rr : t->second->recs) d[rr.dst].push_back(&rr); }
  }
  const Tpl *tplOf(uint64_t x) const { if (lazy) bindX(x); auto it = x2t.find(x); return it == x2t.end() ? nullptr : it->second; }
  int64_t width(const NodeId &n) const {
    if (n.x == 0) return n.v < F.B.NV ? (int64_t)F.B.W[n.v] : -1;
    auto *t = tplOf(n.x); return t && n.v < t->N ? (int64_t)t->W[n.v] : -1;
  }
  int typebyte(const NodeId &n) const {
    if (n.x == 0) return n.v < F.B.NV ? F.B.types[n.v] : -1;
    auto *t = tplOf(n.x); return t && n.v < t->N ? t->types[n.v] : -1;
  }
  struct Def { enum K { STORED, RECS, ALIAS, NONE, ROOT } k; std::vector<uint64_t> ids; std::vector<const Rec *> recs; NodeId alias{0, 0}; std::string why; const Root *root = nullptr; };
  Def define(const NodeId &n) const {
    uint64_t sx = n.x;
#ifdef WCZ_DERIVE_TEST_REDS
    if (red_bind_share && n.x) { auto *t = tplOf(n.x); auto f = t ? firstX.find(t) : firstX.end(); if (f != firstX.end()) sx = f->second; }
#endif
    Def d; auto st = F.st_at.find({sx, n.v});
    if (st != F.st_at.end() && !st->second.empty()) {
      bool self = noIndex && (red_noindex_any || (st->second.size() == 1 && noIndex->count(st->second[0])));
      if (!self) { d.k = Def::STORED; d.ids = st->second; return d; }
      Def r = defineRecs(n);
      if (r.k == Def::RECS) { r.why = "NOINDEX_RECIPE"; return r; }
      d.k = Def::NONE; d.why = "no-index stored node without a recipe (" + r.why + ")"; return d;
    }
    return defineRecs(n);
  }
  Def defineRecs(const NodeId &n) const {
    Def d;
    if (n.x == 0) {
      if (n.v >= F.B.NV) { auto h = F.h2loc.find(n.v); if (h != F.h2loc.end()) { d.k = Def::ALIAS; d.alias = {h->second.first, h->second.second}; } else { d.k = Def::NONE; d.why = !F.B.tuples_why.empty() ? "tuple table not located: " + F.B.tuples_why : F.tuplesBad ? "tuple table not consistent with the stored tables" : F.hdup.count(n.v) ? "handle tuple key not unique" : "handle without tuple"; } return d; }
      auto r = F.byd.find(n.v); if (r != F.byd.end() && !r->second.empty()) { d.k = Def::RECS; d.recs = r->second; } else if (!rootOf(n, d) && !third(n, d)) { d.k = Def::NONE; d.why = "no record"; } return d;
    }
    if (refuseTpl) { d.k = Def::NONE; d.why = "template choice not unique (template binding not proven: instance-local node)"; return d; }
    auto *t = tplOf(n.x);
    if (!t) { d.k = Def::NONE; auto w = xwhy.find(n.x); d.why = w != xwhy.end() ? "template binding: " + w->second : "template binding: instance with no stored-table local"; return d; }
    if (n.v >= t->N) { auto e = F.ext.find({n.x, n.v}); if (e != F.ext.end()) { d.k = Def::ALIAS; d.alias = {e->second.first, e->second.second}; } else { d.k = Def::NONE; d.why = !F.B.tuples_why.empty() ? "tuple table not located: " + F.B.tuples_why : F.tuplesBad ? "tuple table not consistent with the stored tables" : F.xdup.count({n.x, n.v}) ? "external local tuple key not unique" : "external local without tuple"; } return d; }
    auto &bd = tbyd.at(t); auto r = bd.find(n.v); if (r != bd.end() && !r->second.empty()) { d.k = Def::RECS; d.recs = r->second; } else if (!rootOf(n, d) && !third(n, d)) { d.k = Def::NONE; d.why = "no local record"; } return d;
  }
  // a node with no ordinary record: the root record of its template's type-3 span (instance 0: the sentinel key's span) whose
  // destination is the node. true with d set (ROOT, or NONE with the reason) when the span has one; false when it has none.
  bool rootOf(const NodeId &n, Def &d) const {
    uint32_t key = UINT32_MAX; if (n.x) { auto k = x2key.find(n.x); if (k == x2key.end()) return false; key = k->second; }
    auto bad = F.B.roots_why.find(key); if (bad != F.B.roots_why.end()) { d.k = Def::NONE; d.why = "root records not read: " + bad->second; return true; }
    auto rs = F.B.roots.find(key); if (rs == F.B.roots.end()) return false;
    const Root *one = nullptr; size_t nf = 0; for (auto &r : rs->second) if (r.dst == n.v) { one = &r; nf++; }
    if (!nf) return false;
    if (nf > 1) { d.k = Def::NONE; d.why = "several root records for one node"; return true; }
    d.k = Def::ROOT; d.root = one; return true;
  }
  bool third(const NodeId &n, Def &d) const {
    if (!useT2) return false;
    if (!F.B.t2_why.empty()) { d.k = Def::NONE; d.why = "third table not read: " + F.B.t2_why; return true; }   // a no-record node: refused by name with the parse error
    auto q = t2at.find({n.x, n.v}); if (q == t2at.end()) return false;
    if (q->second.size() != 1 && !red_t2_first) { d.k = Def::NONE; d.why = "third table: " + std::to_string(q->second.size()) + " ids at the node"; return true; }
    int64_t iw = idWidth(q->second[0]);
    if (!red_t2_anywidth && iw != width(n)) { d.k = Def::NONE; d.why = "third table: width differs from the node"; return true; }
    d.k = Def::STORED; d.ids = {q->second[0]}; d.why = "THIRD_TABLE"; return true; }
  std::vector<NodeId> args_of(uint64_t x, const Rec &r) const {
    std::vector<NodeId> o; for (size_t i = (r.key.k == 'B' ? 1 : 0); i < r.args.size(); i++) o.push_back({x, r.args[i]}); return o;
  }
};

// --outside-writes=ownstreams:<list>: the own-stream marks. <listed> is the planner's list (value id -> the name its refusal
// quotes): every value id on a net where a port copy has its own stream. A node marked here makes every name that reads it
// (and the name itself) refused by name; a stored own stream is never marked, so names computed from it use it.
// - the copy-table node of each listed id (the value it copies is on such a net; only its own stream is qualified);
// - a stored node shared by several ids, one of them listed: which id's stream a reader of the node gets is not qualified;
// - a stored node shared by several ids, one of them declared without values in the stored file (e.g. its own stream starts
//   after the dump start): a reader of the node would get another id's stream in place of that one's.
// With --noindex-recipe (noIdx given; t1k = each no-index id's stored-table node), before any node is defined:
// - a no-index id with a name the stored file carries keeps the stored definition (it leaves noIdx; its node stays in t1k):
//   that name's own stream is the value, and a copy computed from the records never replaces it;
// - the stored-table node of a listed no-index id is marked: the route would compute it from its records, a copy computed for
//   a member of an own-stream net that has no stored stream of its own.
// --third-table needs no mark: it reads the stored stream of the one id the third table lists at a node with no record (a
// listed id's own stream is the value; an id the file does not carry is refused by name), and a node marked above stays
// marked whichever route defines it. The tuple table needs none: an alias node takes the words of the node it names.
struct OwnStreamMarks { size_t noindexListed = 0, noindexStoredKept = 0; };
inline OwnStreamMarks ownStreamMarks(const FileData &F, const std::unordered_map<uint64_t, std::string> &listed,
    const std::unordered_map<uint64_t, NodeId> &t0k, const std::function<bool(const std::string &)> &absentName,
    const std::function<bool(const std::string &)> &storedName, std::unordered_set<uint64_t> *noIdx,
    const std::unordered_map<uint64_t, NodeId> &t1k, std::unordered_map<NodeId, std::string, NodeHash> &forcedNode) {
  OwnStreamMarks m;
  for (auto &p : listed) { auto t = t0k.find(p.first); if (t != t0k.end()) forcedNode.emplace(t->second, p.second); }
  for (auto &s : F.st_at) if (s.second.size() > 1) for (uint64_t k : s.second) { auto f = listed.find(k); if (f != listed.end()) { forcedNode.emplace(NodeId{s.first.first, s.first.second}, f->second + " [its stored node is shared by several ids]"); break; } }
  for (auto &s : F.st_at) if (s.second.size() > 1) for (uint64_t k : s.second) { auto in = F.idn.find(k); if (in == F.idn.end() || in->second.empty()) continue;
    bool abs = true; for (auto &nm : in->second) abs = abs && absentName(strip_name(nm));
    if (abs) { forcedNode.emplace(NodeId{s.first.first, s.first.second}, strip_name(in->second[0]) + " [declared without values in the stored file; its stored node is shared by several ids]"); break; } }
  if (noIdx) {
    std::vector<uint64_t> kept;
    for (uint64_t k : *noIdx) { auto in = F.idn.find(k); if (in == F.idn.end()) continue; for (auto &nm : in->second) if (storedName(strip_name(nm))) { kept.push_back(k); break; } }
    for (uint64_t k : kept) noIdx->erase(k);
    m.noindexStoredKept = kept.size();
    for (auto &p : listed) { if (!noIdx->count(p.first)) continue; auto s = t1k.find(p.first); if (s == t1k.end()) continue;
      forcedNode.emplace(s->second, p.second + " [no-index stored node: the route computes it from its records]"); m.noindexListed++; }
  }
  return m;
}

// The refusal of a name an own-stream mark reaches (reason id own-stream-dependent for both). <own> is the name's own node:
// - marked itself: the name IS a copy on such a net with no stored stream of its own (OWN_STREAM_IS);
// - not marked: the name READS one (OWN_STREAM_READS, the 15.15 text); <tg> is the first mark among the words it carries.
// A name of the second kind could be evaluated on the stored effective operand instead of being refused (the outside-writes
// rule); one of the first kind has no stored value to use.
inline constexpr const char *OWN_STREAM_IS = "a copy on a net where a port copy has its own stream: ";
inline constexpr const char *OWN_STREAM_READS = "computed from a copy on a net where a port copy has its own stream: ";
inline std::string ownStreamRefusal(const std::unordered_map<NodeId, std::string, NodeHash> &marks, const NodeId &own, const std::string &tg) {
  auto m = marks.find(own);
  if (m != marks.end()) return OWN_STREAM_IS + m->second + " (the name itself; it has no stored stream of its own in this dump, so its value route is not qualified)";
  return OWN_STREAM_READS + tg + " (it has no stored stream of its own in this dump, so its value route is not qualified)";
}

// stored histories: name -> settled history, or nullptr when the name is not carried
using StoredFn = std::function<std::shared_ptr<const Hist>(const std::string &)>;

// Leaf source: where the evaluator's stored (leaf) histories come from. The converted stored-only file (WczStored,
// wcz_stored.h) is one source; a reader serving a requested window is another. Every source gives the same thing for a
// name: its settled history, or nullptr when the name is not carried. dropCache frees the source's own cache between
// top-level names (the evaluator's memory bound); cacheBytes is what that cache holds now.
struct LeafSource {
  virtual ~LeafSource() = default;
  virtual std::shared_ptr<const Hist> hist(const std::string &name) = 0;
  virtual void dropCache() {}
  virtual uint64_t cachedBytes() const { return 0; }
};
inline StoredFn storedFn(LeafSource &s) { return [&s](const std::string &n) { return s.hist(n); }; }

// candidate meanings and planted errors (test-only); defaults = the proven meanings
struct Sem {
  bool q3_invert = true, ub9_xor = true, concat_pos = true, q2_buf = true;   // proven meanings (Q3 = invert, b9 = reduction XOR, concat literal-first)
  // argument numbering inside a concatenation with a counted constant: every input
  // reference in a value part, also one nested in a bit or part select, maps to its operand position minus the concatenation
  // constants before the part where that reference first occurs (the first-seen mapping is kept per original index and
  // reused); select parameter constants are not counted; a part write's destination selector is not part of this map.
  // 0 = off (only a direct input reference is renumbered, the reading before this rule); 1 = in entries whose leading tag is
  // 0xc0 (vector entry with the numbered-constant flag; not 0x80, a vector entry without it); 2 = in every entry.
  // --arg-numbering=off|tag|all
  int argnum = 1;
  bool strict = false;
  bool admit81 = true, admit94 = true;   // the default since the defaults pass (--admit 81,94 kept for older command lines)
  bool zops = false;                                          // opt-in --z-ops: a z input is evaluated by the ops' 4-state rules (z into logic -> x);
                                                              // a name whose result still holds a z (z through a copy, select or ?:) stays refused
  bool admit_newneg = false;                                  // negative offsets from NEWLY readable entries (corrected cut): refused unless opted in
                                                              // (not proven: refused by default; --admit-newneg)
  bool admit_negoff = true;                                   // part-select range offset < 0: admitted = our own reading (by-name corpus evidence, M8);
                                                              // --refuse-negoff = strict run; admission rules for 0x81/0x94 are opt-in (--admit 81,94; not proven: refused by default)
  bool pwrite_cw = false;                                     // producer: explicit destination width for part-write values (last one set wins); refusals: nonzero block constants, z reaching an instruction
#ifdef WCZ_DERIVE_TEST_REDS                                   // planted errors by name: test builds only (fixtures, corpus reds)
  std::map<std::string, int> red;
  int r(const char *k) const { auto it = red.find(k); return it == red.end() ? 0 : it->second; }
  int rop(const std::string &op) const { return r(("RED_" + op).c_str()); }   // the planted error named after an instruction word
  bool anyRed() const { return !red.empty(); }
  size_t redCount() const { return red.size(); }
#else                                                         // shipped build: no planted error can be switched on
  static constexpr int r(const char *) { return 0; }
  static constexpr int rop(const std::string &) { return 0; }
  static constexpr bool anyRed() { return false; }
  static constexpr size_t redCount() { return 0; }
#endif
};

struct Eval {
  const FileData &F; const Graph &G; StoredFn stored; Sem sem; const Words *allow = nullptr;
  struct Memo { bool ok; std::shared_ptr<const Hist> h; std::string why; bool gap = false; };   // gap: it met a gap (gapSeen)
  std::unordered_map<NodeId, Memo, NodeHash> memo; std::unordered_map<NodeId, Words, NodeHash> used;
  // shared (the window run): node answers kept with the open file for the window [shT0, shT1], used by every worker (shW);
  // the evaluator's own memo then holds only the current name's references
  SharedMemo *shared = nullptr; uint64_t shT0 = 0, shT1 = 0; int shW = 0;
  // openMemo (optional): answers kept with the open file across runs, read only (peek) before the run's shared answers
  SharedMemo *openMemo = nullptr;
  // fast (optional; none is set in this tree): asked first for a node this evaluator is about to compute, at nesting depth
  // fastDepth (1: a name's own node): a history, a refusal (thrown), or nullptr (not taken: evaluated here as usual)
  std::function<std::shared_ptr<const Hist>(Eval &, const NodeId &, int)> fast; int fastDepth = 0;
  // a node already answered, without claiming it: this evaluator's memo (a node being computed answers with the cycle
  // refusal, as hist would), then the shared answers of its window
  bool answer(const NodeId &n, Memo &a, Words &w) {
    auto it = memo.find(n); if (it != memo.end()) { a = it->second; auto u = used.find(n); w = u != used.end() ? u->second : Words(); return true; }
    SharedMemo::Ent e; const SharedMemo::Key k{n, shT0, shT1};
    if (!(openMemo && openMemo->peek(k, e)) && !(shared && shared->peek(k, e))) return false;
    a = Memo{e.ok, e.h, e.why, e.gap}; w = e.used; return true; }
  // force taint (--outside-writes=forcelog:<log>): the word "FORCED:<target>" starts at a computed node whose value id the force
  // log lists (its computed value cannot show the force) and, with --strict-forced, also at a stored value the log lists; it
  // travels up through used[] like any rule word, so every name computed from it carries it. Never an allow word.
  const std::unordered_map<uint64_t, std::string> *forcedStored = nullptr;   // value id -> target text (--strict-forced only)
  std::unordered_map<NodeId, std::string, NodeHash> forcedNode;               // computed node of a listed value id -> target text
  int64_t cw = -1; Words ctxw; uint64_t memoBytes = 0;
  // the one-input copy (Q1) share verdict per operand history: true when the copy gives back every row of it (below). Only
  // histories held by the memo are entered, and it is cleared with the memo, so an address is never another history's.
  std::unordered_map<const Hist *, bool> plainOf;
  // nodes whose history is another node's own object (a plain copy or Q1 share, an alias): node -> that node. The decision
  // is the data's (the same at every worker count and memory budget), so it is kept across dropMemo; root() follows it.
  std::unordered_map<NodeId, NodeId, NodeHash> sameAs; std::pair<NodeId, NodeId> sameCand{{0, 0}, {0, 0}}; bool sameSet = false;
  NodeId root(NodeId n) const { for (size_t k = 0; k < 1000000; k++) { auto it = sameAs.find(n); if (it == sameAs.end()) break; n = it->second; } return n; }
  // per-history memory cap (bytes; 0 = none): a history whose rows would pass it is refused by name while it is being built,
  // before the memory is taken. Counted per history (the packed row size, Hist::rowBytes, as histBytes), so the same names are refused
  // whatever the worker count or cache budget.
  uint64_t histCap = 0;
  std::string capWhy() const { return "history over the per-history memory cap (" + (histCap % (1u << 20) ? std::to_string(histCap >> 10) + " KiB" : std::to_string(histCap >> 20) + " MiB") + ", --max-history-mb)"; }
  // large computed histories (bytes; 0 = off; derive_side: FSDB2WCZ_LARGE_HISTORY_MB, default 256 MiB): while bigOk is false, a
  // history whose rows would pass bigCap stops with Defer (not a refusal) before the memory is taken, and derive_side evaluates
  // that name later, one name at a time on its own evaluator (bigOk true), after every other name. On CVA6 CoreMark a few
  // wide, busy struct ports (up to 6,974 bits, a million changes, 1.8 GB each) would otherwise fill the workers' memory and
  // force recomputation of finished names. Counted as histCap is, so the same names wait whatever the worker count.
  uint64_t bigCap = 0; bool bigOk = false;
  struct RowCap { const Eval &e; uint64_t b = 0; void add(size_t w) { b += Hist::rowBytes(w); if (e.histCap && b > e.histCap) throw Refuse(e.capWhy()); if (e.bigCap && !e.bigOk && b > e.bigCap) throw Defer("large computed history"); } };
  static uint64_t histBytes(const Hist &h) { return h.bytes(); }
  // between top-level names only (no reference into the memo is held then): drop every computed history
  void dropMemo() { memo.clear(); memoBytes = 0; plainOf.clear(); }
  // a kept worker's next run with a higher per-history cap: the refused entries go (a refusal may have been the old cap);
  // the answered ones stay (every history they read was under the old cap, so under the new one)
  void dropRefusedMemo() { for (auto it = memo.begin(); it != memo.end();) { if (!it->second.ok) it = memo.erase(it); else ++it; } }
  Eval(const FileData &f, const Graph &g, StoredFn s, Sem m = Sem()) : F(f), G(g), stored(std::move(s)), sem(std::move(m)) {}

  // Part-write target (review): the ONLY admitted forms are bsel(a0, #k) and psel(a0, #m, #o): base = operand slot 0 read
  // as the destination value itself (it is never evaluated), index / range = pool constants. Anything else is refused by name:
  // another base, a nested base, or a dynamic (non-constant) selector. Planted: PW_BASE_ANY accepts any base, PW_DYN_ZERO reads a
  // dynamic index as bit 0 (both must change the fixture result; tests/test_fixtures.cpp).
  std::vector<int64_t> pw_target(const Node *sel) const {
    std::vector<int64_t> bits; int off = sem.r("PWRITE_OFF");
    if (!(sel->kind == Node::BSEL || sel->kind == Node::PSEL)) throw Refuse("part write target is not a bit or part select");
    const Node *base = sel->kids[0].get();
    if (!(base->kind == Node::ARG && base->v == 0) && !sem.r("PW_BASE_ANY")) throw Refuse("part write target base is not the destination slot a0");
    auto idx = [&](const Node *k, CK ck) -> long long {
      if (k->kind == Node::CONST) return pool_c(k->v, ck);
      if (sem.r("PW_DYN_ZERO")) return 0;
      throw Refuse("part write target has a dynamic selector (not established)");
    };
    if (sel->kind == Node::BSEL) bits.push_back(idx(sel->kids[1].get(), C_IDX) + off);
    else {
      if (sel->kids[1]->kind != Node::CONST || sel->kids[2]->kind != Node::CONST) { if (!sem.r("PW_DYN_ZERO")) throw Refuse("part write target has a dynamic selector (not established)"); bits.push_back(off); return bits; }
      auto r = psel_range(*sel->kids[1], *sel->kids[2], -1);   // destination width checked by the caller (exact cover + range)
      for (int64_t b = r.first + off; b >= r.second + off; b--) bits.push_back(b);
    }
    return bits;
  }
  // Constant contract (new cut). A first-table entry has two planes: unknown (must be 0) and value,
  // plus a width from the section's width table. IDX = a selector index: width 32, unknown plane 0, value >= 0. SIGNED = the
  // range offset of a part select (our proven psel reading; may be negative): width 32, unknown plane 0. VAL = a concatenated
  // constant: unknown plane 0 and the table width must equal the width the context gives. Refused: absent entry (sentinel),
  // an alternate-table entry (storage / strength class, never an integer; width 1 alone admits nothing), any nonzero unknown
  // plane, a width other than the one the use needs. Wider constants are not read through these paths (their planes are kept
  // whole; no rule uses them yet). With no width table (planted old cut, POOL_OLD_CUT) the earlier reading applies.
  enum CK { C_IDX, C_SIGNED, C_VAL };
  long long pool_c(uint32_t k, CK kind, long long wantW = 32) const {
    if (F.B.poolWidth.empty()) return pool_int(k);
    auto it = F.B.pool.find(k); if (it == F.B.pool.end()) throw Refuse("constant " + std::to_string(k) + " not in pool");
    std::string K = "constant " + std::to_string(k);
    if (F.B.poolAlt.count(k)) throw Refuse(K + " is an alternate-table entry (not an integer)");
    if (it->second.size() != 8) throw Refuse(K + " is not a one-word two-plane entry (planes kept whole; no rule reads it)");
    if (u32(it->second.data()) != 0) throw Refuse(K + " has a nonzero unknown plane");
    auto w = F.B.poolWidth.find(k); if (w == F.B.poolWidth.end()) throw Refuse(K + " has no width");
    long long need = kind == C_VAL ? wantW : 32;
    if ((long long)w->second != need) throw Refuse(K + " width " + std::to_string(w->second) + " vs " + std::to_string(need) + " needed");
    long long v = i32(it->second.data() + 4);   // value plane
    if (kind == C_IDX && v < 0) throw Refuse(K + " is negative on the index path");
    if (kind == C_SIGNED && v < 0) {
      if (!sem.admit_negoff) throw Refuse(K + " is a negative range offset (strict run: no contract yet)");
      if (F.B.poolNew.count(k) && !sem.admit_newneg) throw Refuse(K + " is a negative range offset newly readable by the corrected cut (not proven)");
      if (sem.r("RED_NEGOFF_UNSIGNED")) v = (long long)u32(it->second.data() + 4);   // planted: the same word read unsigned
    }
    return v;
  }
  // PCONST: the value of a part write with no operand that is a bare pool constant, read as a value of the written part's w
  // bits. The entry must be a one-word two-plane entry (8 bytes), not an alternate-table entry, with unknown plane 0 (no x or z
  // bit) and a width-table entry of exactly w, 1 to 32 bits, and its value plane must hold no bit at or above w. Value bit j =
  // value-plane bit j (the reading the concatenate path, OCONST, uses). Anything else keeps the refusal it had before the rule,
  // "constant used as a value". Planted (test builds), one per check: RED_PCONST_W (any width), RED_PCONST_UNK (unknown plane
  // ignored), RED_PCONST_ALT (alternate-table entry read), RED_PCONST_WIDE (first word of a wider entry), RED_PCONST_HIGH (bits
  // at or above w ignored), RED_PCONST_NOT (value inverted), RED_PCONST_SHIFT (one bit higher).
  // PCONSTW: a part of w > 32 bits whose value is an all-zero multi-word entry: exactly 2 x ceil(w/32) words (the unknown
  // plane's words, then the value plane's, as the constant section lays them out), a width-table width of w, and every word
  // of both planes 0. Real dumps reach only all-zero wide constants, so no other value is admitted: a nonzero word in either
  // plane keeps "constant used as a value", as does every other shape. Planted (test builds): RED_PCONSTW_W (any width),
  // RED_PCONSTW_UNK (unknown plane ignored), RED_PCONSTW_NZ (nonzero value words admitted, read least significant word
  // first), RED_PCONSTW_OFF (rule off).
  PV pconstWide(uint32_t k, const Bytes &e, size_t w) const {
    static const char *R = "constant used as a value";
    const size_t nw = (w + 31) / 32; if (e.size() != 8 * nw) throw Refuse(R);
    auto wt = F.B.poolWidth.find(k); if (wt == F.B.poolWidth.end() || (wt->second != w && !sem.r("RED_PCONSTW_W"))) throw Refuse(R);
    for (size_t i = 0; i < nw; i++) if (u32(e.data() + 4 * i) != 0 && !sem.r("RED_PCONSTW_UNK")) throw Refuse(R);
    for (size_t i = 0; i < nw; i++) if (u32(e.data() + 4 * (nw + i)) != 0 && !sem.r("RED_PCONSTW_NZ")) throw Refuse(R);
    PV v(w);
    if (sem.r("RED_PCONSTW_NZ")) for (size_t i = 0; i < nw; i++) { const uint32_t x = u32(e.data() + 4 * (nw + i)); for (unsigned b = 0; b < 32 && 32 * i + b < w; b++) if ((x >> b) & 1) v.setBit(32 * i + b, 1, 0); }
    return v;
  }
  PV pconstVal(uint32_t k, size_t w) const {
    static const char *R = "constant used as a value";
    if (w == 0 || (w > 32 && sem.r("RED_PCONSTW_OFF")) || F.B.poolWidth.empty()) throw Refuse(R);
    auto it = F.B.pool.find(k); if (it == F.B.pool.end()) throw Refuse(R);
    if (F.B.poolAlt.count(k) && !sem.r("RED_PCONST_ALT")) throw Refuse(R);
    if (it->second.size() != 8 && w > 32 && !sem.r("RED_PCONSTW_OFF")) return pconstWide(k, it->second, w);
    if (it->second.size() != 8 && !(sem.r("RED_PCONST_WIDE") && it->second.size() > 8)) throw Refuse(R);
    if (w > 32) throw Refuse(R);   // a one-word entry holds at most 32 bits
    if (u32(it->second.data()) != 0 && !sem.r("RED_PCONST_UNK")) throw Refuse(R);
    auto wt = F.B.poolWidth.find(k); if (wt == F.B.poolWidth.end() || (wt->second != w && !sem.r("RED_PCONST_W"))) throw Refuse(R);
    const uint64_t c = u32(it->second.data() + (it->second.size() == 8 ? 4 : it->second.size() / 2));   // value plane (first word)
    if (w < 32 && (c >> w) != 0 && !sem.r("RED_PCONST_HIGH")) throw Refuse(R);
    uint64_t v = c & (w == 32 ? 0xffffffffull : ((1ull << w) - 1));
    if (sem.r("RED_PCONST_SHIFT")) v = (v << 1) & (w == 32 ? 0xffffffffull : ((1ull << w) - 1));
    PV r = pvo::pbits_of((long long)v, w); if (sem.r("RED_PCONST_NOT")) r = pvo::b_not(r); return r;
  }
  // Part-select range (signed endpoint-delta contract): b = first constant (a bit coordinate, index path),
  // d = second constant (signed 32-bit endpoint delta). d < 0: bits b .. b+d (low b+d, width 1-d); d >= 0: bits b+d .. b (low b,
  // width d+1). Guards (64-bit arithmetic, no wrap): d != INT32_MIN; low >= 0; every bit < the container width cw (the selected
  // operand, or the destination of a part write); cw < 0 = not known here (checked by the caller). Planted: RED_PSEL_WRONG
  // reads (b, d) as low b, width 1-d (a wrong select); RED_NEGOFF_UNSIGNED (in pool_c) reads d unsigned.
  std::pair<long long, long long> psel_range(const Node &bn, const Node &dn, long long cw) const {
    if (bn.kind != Node::CONST || dn.kind != Node::CONST) throw Refuse("variable part select");
    long long b = pool_c(bn.v, C_IDX), d = pool_c(dn.v, C_SIGNED);
    if (d == (long long)INT32_MIN) throw Refuse("part select range delta INT32_MIN");
    long long hi = d < 0 ? b : b + d, lo = d < 0 ? b + d : b;
    if (sem.r("RED_PSEL_WRONG") && d < 0) { lo = b; hi = b - d; }
    if (lo < 0) throw Refuse("part select range below bit 0");
    if (cw >= 0 && hi >= cw) throw Refuse("part select range outside its container (" + std::to_string(hi) + " vs width " + std::to_string(cw) + ")");
    return {hi, lo};
  }
  long long pool_int(uint32_t k) const {   // earlier reading (planted old cut / no width table only)
    auto it = F.B.pool.find(k); if (it == F.B.pool.end()) throw Refuse("constant " + std::to_string(k) + " not in pool");
    int32_t lo = i32(it->second.data());
    if (it->second.size() == 8 && u32(it->second.data() + 4) != 0) throw Refuse("constant " + std::to_string(k) + " has nonzero upper word");
    return lo;
  }
  const Hist &hist(const NodeId &n) {
    auto it = memo.find(n);
    if (it != memo.end()) { if (it->second.gap) gapSeen++; if (!it->second.ok) throw Refuse(it->second.why); return *it->second.h; }
    if (openMemo) { SharedMemo::Ent e; if (openMemo->peek(SharedMemo::Key{sem.r("RED_SHARED_KEY") ? NodeId{0, n.v} : n, shT0, shT1}, e)) {
        used[n] = e.used; memo[n] = {e.ok, e.h, e.why, e.gap}; if (e.gap) gapSeen++; if (!e.ok) throw Refuse(e.why); return *e.h; } }
    if (!shared) return hist0(n);
    // planted (test build): RED_SHARED_KEY keys an answer by its local id only (two instances of one template collide);
    // RED_SHARED_WINDOW keys it without the window (an answer of another window is taken)
    const SharedMemo::Key k{sem.r("RED_SHARED_KEY") ? NodeId{0, n.v} : n, sem.r("RED_SHARED_WINDOW") ? 0 : shT0, sem.r("RED_SHARED_WINDOW") ? 0 : shT1};
    SharedMemo::Ent e; const int g = shared->get(k, shW, e);
    if (g == 1) { used[n] = e.used; memo[n] = {e.ok, e.h, e.why, e.gap}; if (e.gap) gapSeen++; if (!e.ok) throw Refuse(e.why); return *e.h; }
    if (g == 2) return hist0(n);
    try { const Hist &h = hist0(n); auto &m = memo[n]; shared->put(k, true, m.h, "", used[n], m.gap); return h; }
    catch (const Refuse &x) { const std::string w = x.what(); if (w.compare(0, 40, "history over the per-history memory cap ") == 0) shared->drop(k); else shared->put(k, false, nullptr, w, used[n], memo[n].gap); throw; }
    catch (...) { shared->drop(k); throw; }
  }
  const Hist &hist0(const NodeId &n) {
    // a re-entered node is a logic loop; the text names no node, so the refusal list does not depend on which node of the
    // loop was entered first (thread count, work order and memory budget change that order)
    memo[n] = {false, nullptr, "cycle: a logic loop in the derivation records"};
    // planted (test build): RED_GAP_FLAG records no answer as having met a gap
    const uint64_t g0 = gapSeen; auto met = [&] { return gapSeen != g0 && !sem.r("RED_GAP_FLAG"); };
    struct Depth { int &d; explicit Depth(int &x) : d(x) { ++d; } ~Depth() { --d; } } depth(fastDepth);
    try { sameSet = false; std::shared_ptr<const Hist> h = fast ? fast(*this, n, fastDepth) : nullptr; if (!h) h = hist_(n);
      if (sameSet && sameCand.first == n) { auto c = memo.find(sameCand.second); if (c != memo.end() && c->second.ok && c->second.h == h) sameAs[n] = sameCand.second; }
      sameSet = false; { auto fn = forcedNode.find(n); if (fn != forcedNode.end()) used[n].insert("FORCED:" + fn->second); } auto &m = memo[n]; m.ok = true; m.gap = met(); if (h.use_count() == 1) memoBytes += histBytes(*h); m.h = std::move(h); m.why.clear(); return *m.h; }
    catch (const Refuse &e) { auto &m = memo[n]; m.ok = false; m.gap = met(); m.why = e.what(); throw; }
    catch (const Defer &) { memo.erase(n); throw; }   // nothing is recorded: the same node evaluates later
  }
  void checkAllow(const Words &w) const {
    if (!allow) return; std::string bad; for (auto &x : w) if (x.compare(0, 7, "FORCED:") != 0 && !allow->count(x)) bad += (bad.empty() ? "" : ",") + x;
    if (!bad.empty()) throw Refuse("not proven: " + bad);
  }
  // effective rule (derive_side --outside-writes=effective:<list>): ownStream(n, o) is true when a name with its own stream
  // in the dump sits on node n. The node then takes that stream as its value (a force, a deposit or any write onto that
  // name is in it) and every name computed from n reads it, never n's definition. A stream that starts after the dump start
  // (onset > 0: the name had no stream before its first write) keeps the node's derived prefix: n's own definition over
  // [0, onset), then the stream from the onset on, holding between its updates, with no return to the derived value at a
  // release (the reference reader's history for such a name, outside-write study E-11). If the prefix cannot be computed the
  // node is refused with that reason. o.refuse set: the node is refused by name with it (streams that disagree).
  struct OwnS { std::shared_ptr<const Hist> h; uint64_t onset = 0; std::string refuse; };
  std::function<bool(const NodeId &, OwnS &)> ownStream;
  size_t ownTaken = 0, ownSpliced = 0;
  // storedId (derive_side's write run): the stream of a stored ID that has no name in the planner's list, read from the dump
  // by ID; nullptr = no stream; why set = refused (the reason). Unset: such an ID is not carried (refused by name).
  std::function<std::shared_ptr<const Hist>(uint64_t, std::string &)> storedId; size_t carrierTaken = 0, resolvedTaken = 0;   // nodes that took a whole own stream / a derived prefix and an own stream (counts)
  // prefix gate (derive_side): for the node of a stream the dump stores only as a prefix, called with the node's history
  // computed from its records; it refuses (throws Refuse) when the computed rows before the prefix end differ from the
  // stored prefix
  std::function<void(const NodeId &, const Hist &)> prefixGate;
  std::shared_ptr<const Hist> hist_(const NodeId &n) {
    OwnS o;
    if (!ownStream || !ownStream(n, o)) { auto h = histDef_(n); if (prefixGate) prefixGate(n, *h); return h; }
    if (!o.refuse.empty()) throw Refuse(o.refuse);
    if (!o.h || o.h->empty()) throw Refuse("own stream with no rows");
    if (o.onset == 0) { used[n] = {}; ownTaken++; return o.h; }
    if (o.h->time(0) != o.onset) throw Refuse("own stream does not start at its onset");
    auto base = histDef_(n);   // the derived prefix (its words stay in used[n])
    auto r = std::make_shared<Hist>();
    for (size_t i = 0; i < base->size() && base->time(i) < o.onset; i++) r->push(*base, i);
    r->append(*o.h); r->shrink(); ownSpliced++; return r;
  }
  std::shared_ptr<const Hist> histDef_(const NodeId &n) {
    auto d = G.define(n); int64_t w = G.width(n);
    if (d.k == Graph::Def::STORED) {
      F.need(d.ids);
      for (auto k : d.ids) {
        auto in = F.idn.find(k); if (in == F.idn.end()) continue;
        for (auto &nm : in->second) {
          auto h = stored(strip_name(nm));
          if (h && histCap && histBytes(*h) > histCap) throw Refuse(capWhy());
          if (h) { used[n] = {}; if (forcedStored) { auto fs = forcedStored->find(k); if (fs != forcedStored->end()) used[n].insert("FORCED:" + fs->second); } if (!h->empty() && h->time(0) == 0) return h; auto o = std::make_shared<Hist>(); o->push(0, X(!h->empty() ? h->width(0) : (size_t)std::max<int64_t>(w, 0))); o->append(*h); return o; }
        }
      }
      // an ID with no name in the planner's list (an internal carrier the dump declares without a public name): its stream
      // read by ID from the dump (storedId; the converter's per-stream rules first: a refused stream refuses by name)
      if (storedId) for (auto k : d.ids) {
        if (F.idn.count(k)) continue;
        std::string why; auto h = storedId(k, why); if (!why.empty()) throw Refuse(why);
        if (!h) continue;
        if (w >= 0 && !h->empty() && (int64_t)h->width(0) != w) throw Refuse("internal carrier width differs from the node (" + std::to_string(h->width(0)) + " vs " + std::to_string(w) + ")");
        if (histCap && histBytes(*h) > histCap) throw Refuse(capWhy());
        used[n] = {}; carrierTaken++;
        if (!h->empty() && h->time(0) == 0) return h;
        auto o = std::make_shared<Hist>(); o->push(0, X(!h->empty() ? h->width(0) : (size_t)std::max<int64_t>(w, 0))); o->append(*h); return o;
      }
      // an ID with no name of its own that the planner resolves other names to (ids.tsv "resolved"): its stream is the one
      // those names carry in the converted file, so it is read through the first of them that is carried. A width that differs
      // from the node is refused.
#ifndef WCZ_DERIVE_TEST_NORESOLVED
      for (auto k : d.ids) {
        if (F.idn.count(k)) continue;
        auto rn = F.resn.find(k); if (rn == F.resn.end()) continue;
        for (auto &nm : rn->second) {
          auto h = stored(strip_name(nm)); if (!h) continue;
          if (w >= 0 && !h->empty() && (int64_t)h->width(0) != w) throw Refuse("a name resolved to the stored id differs in width from the node (" + std::to_string(h->width(0)) + " vs " + std::to_string(w) + ")");
          if (histCap && histBytes(*h) > histCap) throw Refuse(capWhy());
          used[n] = {}; if (forcedStored) { auto fs = forcedStored->find(k); if (fs != forcedStored->end()) used[n].insert("FORCED:" + fs->second); }
          resolvedTaken++;
          if (!h->empty() && h->time(0) == 0) return h;
          auto o = std::make_shared<Hist>(); o->push(0, X(!h->empty() ? h->width(0) : (size_t)std::max<int64_t>(w, 0))); o->append(*h); return o;
        }
      }
#endif
      throw Refuse("stored value not carried in the converted file");
    }
    if (d.k == Graph::Def::NONE) throw Refuse("input unavailable: " + d.why);
    if (d.k == Graph::Def::ALIAS) {
      NodeId p = d.alias; if (sem.r("TUPLE_RED") && p.x != 0) p.v += 1;
      hist(p); Words u = used[p]; u.insert("TUPLE"); used[n] = u; sameCand = {n, p}; sameSet = true; return memo[p].h;
    }
    if (w < 0) throw Refuse("no width");
    if (d.k == Graph::Def::ROOT) { auto h = std::make_shared<Hist>(rootHist(n, *d.root, (size_t)w)); h->shrink(); return h; }
    if (d.recs.size() > 1) { auto h = std::make_shared<Hist>(multi(n, d.recs, (size_t)w)); h->shrink(); return h; }
    Words wd; std::shared_ptr<const Hist> same; Hist r = apply(n, *d.recs[0], (size_t)w, wd, &same); used[n] = wd;
    if (same) { sameCand = {n, G.args_of(n.x, *d.recs[0])[0]}; sameSet = true; return same; }   // a plain copy: the operand's own history
    auto h = std::make_shared<Hist>(std::move(r)); h->shrink(); return h;
  }
  // a root record's value (type-3 span): its operands concatenated, the first serialized operand the least significant
  // (by name against the reference reader: Earl Grey in_i = {ping_n, ping_p} has operands [ping_p, ping_n]). Operand: a node FN of the same instance; bit 31 set on FN adds an
  // offset word, bit 31 set on the offset adds a width word (a count); the markers are cleared; offset 0 and width 1 by
  // default. The part is bits offset .. offset + width - 1 of the node. The parts must add up to the destination's width.
  // Words: ROOT, plus ROOT_O (an operand with an offset word), ROOT_W (with a width word), ROOT_CAT (more than one operand).
  Hist rootHist(const NodeId &n, const Root &r, size_t w) {
    struct Op { NodeId m; uint32_t off, wid; };
    std::vector<Op> ops; Words words{"ROOT"};
    for (auto &o : r.ops) {
      Op q{NodeId{n.x, o[0] & 0x7fffffffu}, 0, 1};
      if (o.size() >= 2) { q.off = o[1] & 0x7fffffffu; words.insert("ROOT_O"); }
      if (o.size() == 3) { q.wid = o[2]; words.insert("ROOT_W"); }
      ops.push_back(q);
    }
    if (ops.empty()) throw Refuse("root record with no operand");
    if (ops.size() > 1) words.insert("ROOT_CAT");
    if (!sem.r("RED_ROOT_ORDER")) std::reverse(ops.begin(), ops.end());   // concat below takes the most significant part first;
                                                                          // planted (test builds): the first operand taken as the most significant
    std::vector<const Hist *> hs; for (auto &o : ops) hs.push_back(&hist(o.m));
    for (auto &o : ops) { auto &u = used[o.m]; words.insert(u.begin(), u.end()); }
    size_t sw = 0;
    for (size_t i = 0; i < ops.size(); i++) {
      if (hs[i]->empty()) throw Refuse("input with no history");
      if (ops[i].wid == 0 || (uint64_t)ops[i].off + ops[i].wid > hs[i]->width(0)) throw Refuse("root operand part outside its node");
      sw += ops[i].wid; }
    if (sw != w) throw Refuse("root operand widths do not add up to the node's width");
    Hist out;
    merge(hs, [&](uint64_t t, const std::vector<const PV *> &vals) {
      std::vector<PV> parts; parts.reserve(vals.size());
      for (size_t i = 0; i < vals.size(); i++) {
        if (!vals[i]) { parts.push_back(pvo::pX(ops[i].wid)); continue; }
        parts.push_back(pvo::fit(pvo::shr_fill(*vals[i], ops[i].off, '0'), ops[i].wid)); }
      std::vector<const PV *> pp; for (auto &p : parts) pp.push_back(&p); out.pushChange(t, pvo::concat(pp));
    });
    used[n] = words; checkAllow(words); return out;
  }
  // settled merge: at every change time of any input, the value of each input (nullptr before its first change). The value
  // passed is the last one at or before that time, unpacked (class PV) once per input change. Inputs in time order (all of
  // them, as written by this evaluator and the stored reader) are merged as they are read; otherwise the times are
  // collected and sorted first. Both give the same times and the same values.
  // chg (optional): per input, set when its value was read anew at this step
  template <class Fn> void merge(const std::vector<const Hist *> &hs, Fn fn, std::vector<char> *chg = nullptr) {
    const size_t n = hs.size(); std::vector<size_t> idx(n, 0); std::vector<PV> buf(n); std::vector<const PV *> cur(n, nullptr);
    if (chg) chg->assign(n, 0);
    auto step = [&](uint64_t t) {
      for (size_t i = 0; i < n; i++) { auto &h = *hs[i]; size_t k = idx[i]; while (k < h.size() && h.time(k) <= t) k++;
        if (chg) (*chg)[i] = k != idx[i];
        if (k != idx[i]) { h.getP(k - 1, buf[i]); cur[i] = &buf[i]; idx[i] = k; } }
      fn(t, cur);
    };
    bool sorted = true; for (auto *h : hs) if (!h->sorted()) sorted = false;
    if (sorted) {
      for (;;) { bool any = false; uint64_t t = 0;
        for (size_t i = 0; i < n; i++) if (idx[i] < hs[i]->size()) { const uint64_t ti = hs[i]->time(idx[i]); if (!any || ti < t) t = ti; any = true; }
        if (!any) break; step(t); }
      return;
    }
    std::vector<uint64_t> times; for (auto *h : hs) for (size_t j = 0; j < h->size(); j++) times.push_back(h->time(j));
    std::sort(times.begin(), times.end()); times.erase(std::unique(times.begin(), times.end()), times.end());
    for (uint64_t t : times) step(t);
  }
  static void nodewords(const Node &t, const Node *parent, Words &acc) {
    if (t.kind == Node::CONST) { if (parent && parent->kind == Node::CONCAT) acc.insert("OCONST"); if (parent && parent->kind == Node::PWRITE && parent->kids.size() > 1 && parent->kids[1].get() == &t) acc.insert("PCONST"); return; }
    acc.insert(t.kind == Node::ARG ? "COPY" : t.kind == Node::LIT ? "LIT" : opname(t));
    for (auto &k : t.kids) nodewords(*k, &t, acc);
  }
  static std::string opname(const Node &t) {
    char b[8];
    switch (t.kind) { case Node::UN: snprintf(b, sizeof b, "u%02x", t.v); return b; case Node::BIN: snprintf(b, sizeof b, "b%02x", t.v); return b;
      case Node::BSEL: return "bsel"; case Node::PSEL: return "psel"; case Node::PWRITE: return "pwrite"; case Node::CONCAT: return "concat";
      case Node::ARG: return "arg"; case Node::LIT: return "lit"; case Node::CONST: return "const"; }
    return "?";
  }
  // share (optional): when the record is a plain copy of its one operand at the same width (a bare operand, under copy
  // words u95 only), the result has exactly the operand's times and values; it is then given back here as the operand's own
  // history instead of a rebuilt one (same words, same refusals). Not with planted errors (test builds).
  Hist apply(const NodeId &n, const Rec &rec, size_t w, Words &words, std::shared_ptr<const Hist> *share = nullptr) {
    uint64_t x = n.x; auto args = G.args_of(x, rec); std::vector<const Hist *> hs; const NodeId &trn = n; (void)trn;
    for (auto &m : args) hs.push_back(&hist(m));
    std::vector<size_t> aw; for (auto *h : hs) { if (h->empty()) throw Refuse("input with no history"); aw.push_back(h->width(0)); }
    for (auto &m : args) { auto &u = used[m]; words.insert(u.begin(), u.end()); }
    std::function<PV(const std::vector<const PV *> &)> f; char kk = rec.key.k; std::shared_ptr<FastProg> rowProg;
    if (kk == 'Q') {
      std::string q = "Q" + std::to_string(rec.key.id);
      if (rec.key.id == 1) f = [this](const std::vector<const PV *> &v) { return sem.r("RED_Q1") ? pvo::b_not(*v.at(0)) : *v.at(0); };
      else if (rec.key.id == 3 && sem.q3_invert) { f = [this](const std::vector<const PV *> &v) { return sem.r("Q3_COPY") ? *v.at(0) : pvo::b_not(*v.at(0)); };
        if (aw.size() == 1 && aw[0] >= 1 && aw[0] <= 64) { rowProg = std::make_shared<FastProg>(); rowProg->ops = {{FA_ARG, (uint8_t)aw[0], 0, 0}, {FA_NOT, (uint8_t)aw[0], 0, 0}};
          rowProg->args = {0}; rowProg->w = aw[0]; rowProg->state = (sem.anyRed() && !(sem.r("RED_ROW_XZ") && sem.redCount() == 1)) ? 2 : 1; } }
      // Q2: a one-input scalar buffer, 0 -> 0, 1 -> 1, x -> x, z -> x;
      // only for a one-bit value of one one-bit operand, else refused as before
      else if (rec.key.id == 2 && sem.q2_buf && w == 1 && aw.size() == 1 && aw[0] == 1) f = [this](const std::vector<const PV *> &v) {
        PV r = *v.at(0); if (!sem.r("RED_Q2_Z")) for (size_t k = 0; k < r.nw(); k++) r.A()[k] &= ~r.B()[k]; return r; };   // z (A and B set) -> x (B only)
      else throw Refuse("second-kind record " + q + " (meaning unknown)");
      words.insert(q);
    } else if (kk == 'B') {
      const Prog *pp = F.progAt(rec.key.id); if (!pp) throw Refuse("code block " + std::to_string(rec.key.id) + " not parsed");
      const Prog &prog = *pp; for (auto &i : prog.words) words.insert(i.op);
      if (prog.hasOut && prog.msb - prog.lsb + 1 != (int64_t)w) throw Refuse("code block writes only part of its value");
      std::vector<uint8_t> opc = opcodes(prog);   // each word's instruction, decoded once per record (not per value)
      std::vector<FileData::DeclR> dr; for (auto &m : args) dr.push_back(F.declOf(m.x, m.v));   // operand i = CALL_ARG_VAL i+2
      f = [this, &prog, opc, aw, w, dr](const std::vector<const PV *> &v) { return run_block(prog, opc, v, aw, w, &dr); };
    } else {
      if (rec.key.id >= F.codes.size()) throw Refuse("op-table node UNPARSED not established");
      const Node *tree = F.codes[rec.key.id].get();
      if (!tree) { words.insert("UNPARSED"); f = [](const std::vector<const PV *> &) -> PV { throw Refuse("op-table node UNPARSED not established"); }; }
      else {
        nodewords(*tree, nullptr, words);
        // two-state fast path: after one evaluation through ex() (every static refusal and side effect seen), a tree made only of
        // the ops below is compiled once into a flat program over the value bits; a step whose inputs are all 0/1 at their
        // declared widths (<= 64 bits) runs it, any other step goes through ex() as before. Off with any planted error except
        // RED_FAST_XZ (a planted fast path that also takes x/z inputs).
        auto fp = std::make_shared<FastProg>(); rowProg = fp; const Node *ct = tree; while (ct->kind == Node::UN && (ct->v == 0x95 || ct->v == 0x94)) ct = ct->kids[0].get();
        const int64_t cwv = ct->kind == Node::CONCAT ? (int64_t)w : -1;
        f = [this, tree, aw, w, fp, cwv](const std::vector<const PV *> &v) {
          cw = cwv;
          if (fp->state == 1) { PV r; if (fastRun(*fp, v, aw, r)) { fastSteps++; return r; } }
          PV r = ex(*tree, v, aw).first; exSteps++;
          if (fp->state == 0) fp->state = fastCompile(*tree, aw, *fp) ? 1 : 2;
          return r;
        };
      }
    }
    checkAllow(words);
    Hist out; ctxw.clear(); RowCap rc{*this};
    // strict: a z on any input of an instruction is refused (no z-bearing case is proven); a plain copy passes it on
    bool copyOnly = false;
    bool planted = false;
#ifdef WCZ_DERIVE_TEST_REDS
    planted = !sem.red.empty();
#endif
    if ((kk == 'P' || kk == 'T') && rec.key.id < F.codes.size() && F.codes[rec.key.id]) { const Node *tt = F.codes[rec.key.id].get(); while (tt->kind == Node::UN && tt->v == 0x95) tt = tt->kids[0].get(); copyOnly = tt->kind == Node::ARG || (sem.r("TRY_8186") && tt->kind == Node::UN && tt->v == 0x81 && tt->kids[0]->kind == Node::ARG);   // test flag: a buffer of one operand normalises z
      if (!ispw(F.codes[rec.key.id].get()) && admitted(F.codes[rec.key.id].get(), w, aw, false)) copyOnly = true; }   // admitted 0x81/0x94 forms take z by rule
    const bool caseEq = words.count("EQU") || words.count("NEQU") || words.count("CASEZ_EQU");   // === / !== see z and x apart, casez treats z as a wildcard: z-ops does not cover them
    if (share && !planted && (kk == 'P' || kk == 'T') && hs.size() == 1 && rec.key.id < F.codes.size() && F.codes[rec.key.id]) {
      const Node *tt = strip95(F.codes[rec.key.id].get());
      if (tt->kind == Node::ARG && tt->v == 0 && hs[0]->allOfWidth(w) && hs[0]->strictlyIncreasing()) {
        auto it = memo.find(args[0]);
        if (it != memo.end() && it->second.ok && it->second.h.get() == hs[0]) { cw = -1; *share = it->second.h;
#ifdef RUN_PLAN_TEST_HOOKS
          if (trace) trace->push_back({n, "SHARED copy " + std::string(1, kk) + std::to_string(rec.key.id), 1, hs[0]->size(), 0, hs[0]->size(), 0.0});
#endif
          return out; }   // cw as the copy's own evaluation leaves it
      }
    }
    // the one-input copy (built-in Q1: the value as it is, x and z included) of an operand of this width whose rows are strictly
    // increasing in time, with no two adjacent rows equal and (strict rule) no z: the merge below would push every row as it
    // is (pushChange keeps each, no RESIZE, no z refusal), so the result is the operand's own history. The row cap gives the
    // same answer the row-by-row build would: the first threshold the rows pass (the cap first when both pass at one row).
    if (share && !planted && kk == 'Q' && rec.key.id == 1 && hs.size() == 1 && hs[0]->strictlyIncreasing() && hs[0]->allOfWidth(w)) {
      auto it = memo.find(args[0]);
      if (it != memo.end() && it->second.ok && it->second.h.get() == hs[0]) {
        const Hist &a = *hs[0]; auto pc = plainOf.find(&a); bool plain;
        if (pc != plainOf.end()) plain = pc->second;
        else { plain = true; const size_t pl = (w + 7) / 8;
          for (size_t i = 0; i < a.size() && plain; i++) { const uint8_t *p = a.planes(i);
            if (sem.strict) for (size_t k = 0; k < pl; k++) if (p[k] & p[pl + k]) { plain = false; break; }
            if (plain && i && a.same(i - 1, a, i)) plain = false; }
          plainOf.emplace(&a, plain); }
        if (plain) {
          const uint64_t rb = Hist::rowBytes(w), n = a.size(), UN = UINT64_MAX;
          const uint64_t kc = histCap ? histCap / rb + 1 : UN, kb = bigCap && !bigOk ? bigCap / rb + 1 : UN;   // the row at which each is passed
          // (the cap branch is a guard: an operand of these rows has passed the same cap; the large-history line does not apply to stored operands)
          if (kc <= n && kc <= kb) throw Refuse(capWhy());
          if (kb <= n) throw Defer("large computed history");
          cw = -1; *share = it->second.h; checkAllow(words);
#ifdef RUN_PLAN_TEST_HOOKS
          if (trace) trace->push_back({trn, "SHARED copy Q1", 1, a.size(), 0, a.size(), 0.0});
#endif
          return out; }
      }
    }
    std::vector<PV> zt; std::vector<const PV *> zv;
#ifdef RUN_PLAN_TEST_HOOKS
    uint64_t trSteps = 0; const auto tr0 = std::chrono::steady_clock::now();
#endif
    auto stepFn = [&](uint64_t t, const std::vector<const PV *> &vals) {
      WCZ_TRACE_STEP();
      bool zin = false;
      if (sem.strict && !copyOnly) for (auto *p : vals) if (p && pvo::hasZ(*p)) zin = true;
      if (zin && !sem.zops) throw Refuse("z input reaching an instruction (not proven)");
      if (zin && caseEq && !sem.r("RED_ZCASE_OFF")) throw Refuse("z-ops: z input reaching a case equality (not proven)");
      PV r = f(zin ? zsub(vals, zt, zv) : vals);
      if (zin && pvo::hasZ(r) && !sem.r("RED_ZKEEP_OFF")) throw Refuse("z-ops: z reaches the result through a copy-like op (not proven)");
      if (r.size() != w) {
        if (kk == 'P' || kk == 'T' || kk == 'Q') { r = pvo::fit(r, w); words.insert("RESIZE"); }
        else throw Refuse("result width " + std::to_string(r.size()) + " vs value width " + std::to_string(w));
      }
      rc.add(r.size()); out.pushChange(t, r);
    };
    // one input, rows strictly increasing in time, all of its declared width (<= 64 bits), and a compiled program whose result
    // has the value width: each row is one step of the merge, so the rows are read in order with no merge. A 0/1 row runs the
    // program on its value plane and is written as a word; any other row (x or z) takes the step above. The first row always
    // takes the step above (the program is compiled after one evaluation). RED_ROW_XZ (planted): x/z rows also run the program.
    const Hist *h1 = hs.size() == 1 ? hs[0] : nullptr;
    if (h1 && rowProg && h1->strictlyIncreasing() && h1->allOfWidth(aw[0]) && aw[0] >= 1 && aw[0] <= 64) {
      const size_t n1 = h1->size(), W = aw[0], pl = (W + 7) / 8; const bool rxz = sem.r("RED_ROW_XZ") != 0; PV pv; std::vector<const PV *> one1(1, &pv);
      out.reserveRows(n1, w); const uint8_t *base = h1->planes(0); const size_t stride = 2 * pl; const uint64_t mW = fmask(W), mw = fmask(w); int shape = -1;
      for (size_t j = 0; j < n1; j++) {
        const uint8_t *q = base + j * stride; uint64_t a = 0, b = 0; if (pl == 1) { a = q[0]; b = q[1]; } else { memcpy(&a, q, pl); memcpy(&b, q + pl, pl); }
        if (rowProg->state == 1 && rowProg->w == w && (b == 0 || rxz)) {
          if (shape < 0) shape = fastShape(*rowProg);
          a &= mW; const FastOp &o1 = rowProg->ops.back();
          const uint64_t r = shape == 1 ? ~a & mw : shape == 2 ? (a >> (o1.i - o1.lo - o1.w)) & mw : fastPlane(*rowProg, a) & mw;
          WCZ_TRACE_STEP(); rc.add(w); out.pushChangeWordFast(h1->time(j), w, r); rowSteps++; continue; }
        h1->getP(j, pv); stepFn(h1->time(j), one1);
      }
      if (kk == 'P' || kk == 'T') cw = -1;   // as the tree's own evaluation leaves it (no concatenation in a compiled program)
    } else if (hs.size() == 2 && rowProg && hs[0]->strictlyIncreasing() && hs[1]->strictlyIncreasing() && hs[0]->allOfWidth(aw[0]) && hs[1]->allOfWidth(aw[1]) &&
               aw[0] >= 1 && aw[0] <= 64 && aw[1] >= 1 && aw[1] <= 64) {
      // two inputs, each as above: the merge times are walked with one index per input (the time merge of merge(), two rows
      // at a time); a step where both values are 0/1 runs the program on the value planes, any other step takes the step above
      const Hist &ha = *hs[0], &hb = *hs[1]; const size_t na = ha.size(), nb = hb.size(), pla = (aw[0] + 7) / 8, plb = (aw[1] + 7) / 8;
      const bool rxz = sem.r("RED_ROW_XZ") != 0; PV pa, pb; std::vector<const PV *> two(2, nullptr); size_t ia = 0, ib = 0; out.reserveRows(na + nb, w); int shape2 = -1;
      while (ia < na || ib < nb) {
        const uint64_t t = ib >= nb || (ia < na && ha.time(ia) <= hb.time(ib)) ? ha.time(ia) : hb.time(ib);
        if (ia < na && ha.time(ia) == t) ia++;
        if (ib < nb && hb.time(ib) == t) ib++;
        if (ia && ib && rowProg->state == 1 && rowProg->w == w) {
          const uint8_t *qa = ha.planes(ia - 1), *qb = hb.planes(ib - 1); uint64_t x[2] = {0, 0}, ya = 0, yb = 0;
          if (pla == 1) { x[0] = qa[0]; ya = qa[1]; } else { memcpy(&x[0], qa, pla); memcpy(&ya, qa + pla, pla); }
          if (plb == 1) { x[1] = qb[0]; yb = qb[1]; } else { memcpy(&x[1], qb, plb); memcpy(&yb, qb + plb, plb); }
          if ((ya | yb) == 0 || rxz) { WCZ_TRACE_STEP(); rc.add(w); x[0] &= fmask(aw[0]); x[1] &= fmask(aw[1]); if (shape2 < 0) shape2 = fastShape(*rowProg);
            const uint64_t r = shape2 == 3 ? x[0] & x[1] : shape2 == 4 ? x[0] | x[1] : shape2 == 5 ? x[0] ^ x[1] : fastPlaneN(*rowProg, x) & fmask(w);
            out.pushChangeWordFast(t, w, r & fmask(w)); rowSteps++; continue; }
        }
        two[0] = ia ? (ha.getP(ia - 1, pa), &pa) : nullptr; two[1] = ib ? (hb.getP(ib - 1, pb), &pb) : nullptr; stepFn(t, two);
      }
      if (kk == 'P' || kk == 'T') cw = -1;
    } else merge(hs, stepFn);
#ifdef RUN_PLAN_TEST_HOOKS
    if (trace) { uint64_t ir = 0; for (auto *h : hs) ir += h->size();
      std::string what = std::string(1, kk) + std::to_string(rec.key.id);
      if ((kk == 'P' || kk == 'T') && rec.key.id < F.codes.size() && F.codes[rec.key.id]) what += " " + treeStr(*F.codes[rec.key.id]);
      trace->push_back({n, what, hs.size(), ir, trSteps, out.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - tr0).count()}); }
#endif
    words.insert(ctxw.begin(), ctxw.end()); ctxw.clear();
    checkAllow(words);
    return out;
  }
  // ---- admission rules. 0x81 = per-bit buffer: 0/1 kept, x and z become x. 0x94 = fixed-width
  // normalisation: 0/1 kept, x and z become 0. Both only with operand width == result width > 0, over a bound operand.
  //   0x81: whole vector u81(aK), or scalarised u81(bsel(aK,#c)) as the value of a bit part write (the multi-record path then
  //         checks the target select and the exact cover). 0x94: u94(aK), or u94 over one bit/part select of aK whose bounds are
  //         constants inside aK and whose width equals the destination width; the result is that select's own bits.
  //   Refused: 0x81/0x94 anywhere else in an expression, any other operand (arithmetic / coercion), widening or narrowing without
  //   a select, unbound operands, non-constant or out-of-range selects, constants without an established slot size.
  //   Signedness is never taken from the state-type byte. u95 copies around the operand are looked through (u95 = copy, proven).
  static const Node *strip95(const Node *t) { while (t && t->kind == Node::UN && t->v == 0x95 && !t->kids.empty()) t = t->kids[0].get(); return t; }
  static int countUn(const Node &t, unsigned v) { int c = (t.kind == Node::UN && t.v == v) ? 1 : 0; for (auto &k : t.kids) c += countUn(*k, v); return c; }
  size_t admSel(const Node &o, const std::vector<size_t> &aw) const {   // width of a validated select / bound operand
    if (o.kind == Node::ARG) { if (o.v >= aw.size()) throw Refuse("admission: unbound operand"); return aw[o.v]; }
    const Node *b = strip95(o.kids[0].get());
    if (b->kind != Node::ARG) throw Refuse("admission: select over an expression (not admitted)");
    if (b->v >= aw.size()) throw Refuse("admission: unbound operand");
    long long wa = (long long)aw[b->v];
    if (o.kind == Node::BSEL) {
      if (o.kids[1]->kind != Node::CONST) throw Refuse("admission: variable bit select");
      long long i = pool_c(o.kids[1]->v, C_IDX); if (i < 0 || i >= wa) throw Refuse("admission: bit select outside its operand"); return 1;
    }
    if (o.kids[1]->kind != Node::CONST || o.kids[2]->kind != Node::CONST) throw Refuse("admission: variable part select");
    try { auto r = psel_range(*o.kids[1], *o.kids[2], wa); return (size_t)(r.first - r.second + 1); }
    catch (const Refuse &e) { std::string m = e.what(); if (m.find("part select range") == 0) throw Refuse("admission: part select outside its operand: " + m); throw; }
  }
  // true: val is an admitted 0x81/0x94 form for destination width dw. false: no 0x81/0x94 under an enabled rule. Refuse otherwise.
  bool admitted(const Node *val, size_t dw, const std::vector<size_t> &aw, bool inPw) const {
    int n81 = sem.admit81 ? countUn(*val, 0x81) : 0, n94 = sem.admit94 ? countUn(*val, 0x94) : 0;
    if (!n81 && !n94) return false;
    const Node *t = strip95(val);
    if (t->kind != Node::UN || (t->v != 0x81 && t->v != 0x94) || countUn(*val, 0x81) + countUn(*val, 0x94) != 1)
      throw Refuse("admission: 0x81/0x94 inside a larger expression (not admitted)");
    const Node *o = strip95(t->kids[0].get()); bool sel = o->kind == Node::BSEL || o->kind == Node::PSEL;
    if (o->kind != Node::ARG && !sel) throw Refuse("admission: operand is an arithmetic or coercion expression (not admitted)");
    if (t->v == 0x81 && o->kind == Node::PSEL) throw Refuse("admission: 0x81 over a part select (not admitted)");
    if (t->v == 0x81 && o->kind == Node::BSEL && !inPw) throw Refuse("admission: scalarised 0x81 outside a part-write assembly");
    size_t ow = admSel(*o, aw);
    if (ow == 0 || ow != dw) throw Refuse(std::string("admission: ") + (t->v == 0x94 && dw > ow ? "widening 0x94" : "operand / result width differ") + " (" + std::to_string(ow) + " vs " + std::to_string(dw) + ")");
    return true;
  }
  static bool ispw(const Node *t) { return t && (t->kind == Node::PWRITE || (t->kind == Node::UN && t->v == 0x95 && t->kids[0]->kind == Node::PWRITE)); }
  Hist multi(const NodeId &n, const std::vector<const Rec *> &recs, size_t w) {
    uint64_t x = n.x; std::vector<const Node *> trees;
    for (auto *r : recs) trees.push_back((r->key.k == 'P' || r->key.k == 'T') && r->key.id < F.codes.size() ? F.codes[r->key.id].get() : nullptr);
    auto isB = [&](size_t j) { auto *r = recs[j]; if (r->key.k != 'B') return false; const Prog *p = F.progAt(r->key.id); return p && p->hasOut; };
    // an UNPARSED op-table code counts as a present tree (only its head is looked at)
    auto present = [&](size_t j) { auto *r = recs[j]; return (r->key.k == 'P' || r->key.k == 'T'); };
    bool allpw = true, allu95np = true;
    for (size_t j = 0; j < recs.size(); j++) {
      if (!(ispw(trees[j]) || isB(j))) allpw = false;
      if (!(present(j) && trees[j] && trees[j]->kind == Node::UN && trees[j]->v == 0x95 && !ispw(trees[j]))) allu95np = false;
    }
    if (allpw && !allu95np) {
      struct Part { std::vector<int64_t> bits; Hist h; bool seen = false; }; std::vector<Part> parts; Words words;
      for (size_t j = 0; j < recs.size(); j++) {
        const Rec &r = *recs[j];
        if (r.key.k == 'B') {
          const Prog &P = *F.progAt(r.key.id); int64_t m = P.msb, l = P.lsb; if (sem.r("MB_POS")) { m++; l++; }
          Part p; for (int64_t b = m; b >= l; b--) p.bits.push_back(b);
          Words wk; p.h = apply(n, r, (size_t)(m - l + 1), wk); words.insert(wk.begin(), wk.end()); words.insert("OUTRANGE"); parts.push_back(std::move(p)); continue;
        }
        const Node *pw = trees[j]->kind == Node::PWRITE ? trees[j] : trees[j]->kids[0].get(); const Node *sel = pw->kids[0].get();
        Part p; p.bits = pw_target(sel);
        for (auto b : p.bits) if (b < 0 || b >= (int64_t)w) throw Refuse("part write target outside the destination");
        if (sem.r("PWRITE_REV")) std::reverse(p.bits.begin(), p.bits.end());
        auto args = G.args_of(x, r); std::vector<const Hist *> hs; for (auto &m : args) hs.push_back(&hist(m));
        std::vector<size_t> aw; for (auto *h : hs) { if (h->empty()) throw Refuse("input with no history"); aw.push_back(h->width(0)); }
        nodewords(*pw->kids[1], pw, words); words.insert("PWRITE"); for (auto &m : args) { auto &u = used[m]; words.insert(u.begin(), u.end()); }
        const Node *val = pw->kids[1].get();
        const bool pwCaseEq = words.count("EQU") || words.count("NEQU") || words.count("CASEZ_EQU");   // same rule as the main path: === / !== see z and x apart
        if (sem.pwrite_cw) cw = (int64_t)p.bits.size();   // a constant inside a concat in the written value takes the target width (not a stale one)
        // strict z rule on this path too: a z on an input of the written value is refused unless the
        // value is a plain copy (or, under the TRY_8186 test flag only, a buffer u81 of one operand / one constant bit of it)
        bool vcopy = val->kind == Node::ARG || (sem.r("TRY_8186") && val->kind == Node::UN && val->v == 0x81 &&
                     (val->kids[0]->kind == Node::ARG || (val->kids[0]->kind == Node::BSEL && val->kids[0]->kids[0]->kind == Node::ARG && val->kids[0]->kids[1]->kind == Node::CONST)));
        if (admitted(val, p.bits.size(), aw, true)) vcopy = true;   // admitted 0x81/0x94 value of a part write takes z by rule
        RowCap prc{*this};
        std::vector<PV> zt; std::vector<const PV *> zv; FastProg fpv;   // the written value through the two-state fast path (as in apply)
        if (!hs.empty()) merge(hs, [&](uint64_t t, const std::vector<const PV *> &v) {
          bool zin = false;
          if (sem.strict && !vcopy && !sem.r("ZRULE_PW_OFF")) for (auto *q : v) if (q && pvo::hasZ(*q)) zin = true;
          if (zin && !sem.zops) throw Refuse("z input reaching an instruction (not proven)");
          if (zin && pwCaseEq && !sem.r("RED_ZCASE_OFF")) throw Refuse("z-ops: z input reaching a case equality (not proven)");
          const std::vector<const PV *> &vin = zin ? zsub(v, zt, zv) : v; PV pv;
          if (fpv.state == 1 && fastRun(fpv, vin, aw, pv)) fastSteps++;
          else { pv = ex(*val, vin, aw).first; exSteps++; if (fpv.state == 0) fpv.state = fastCompile(*val, aw, fpv) ? 1 : 2; }
          if (zin && pvo::hasZ(pv) && !sem.r("RED_ZKEEP_OFF")) throw Refuse("z-ops: z reaches the result through a copy-like op (not proven)");
          prc.add(p.bits.size()); p.h.pushChange(t, pv); });
        // no operand: the written value is a constant from time 0. A bare pool constant is read at the part's width (PCONST,
        // pconstVal gives the contract); any other value with no operand is evaluated as before
        else { if (val->kind == Node::CONST) { auto e = F.B.pool.find(val->v); if (e != F.B.pool.end() && e->second.size() > 8) words.insert("PCONSTW"); }   // a multi-word constant: its own rule word
          p.h.pushP(0, val->kind == Node::CONST && !sem.r("RED_PCONST_OFF") ? pconstVal(val->v, p.bits.size()) : ex(*val, std::vector<const PV *>(), std::vector<size_t>()).first); }
        if (!p.h.empty() && p.h.width(0) != p.bits.size()) throw Refuse("part write value width vs target");
        words.insert(ctxw.begin(), ctxw.end()); ctxw.clear();   // words of the value's evaluation (e.g. ARGNUM)
        parts.push_back(std::move(p));
      }
      checkAllow(words);
      std::vector<int64_t> cover; for (auto &p : parts) cover.insert(cover.end(), p.bits.begin(), p.bits.end()); std::sort(cover.begin(), cover.end());
      bool exact = cover.size() == w; for (size_t i = 0; exact && i < w; i++) if (cover[i] != (int64_t)i) exact = false;
      if (!exact) throw Refuse("parts do not cover the width exactly");
      if (sem.r("PART_SWAP") || sem.r("PART_SWAP_B")) {   // planted, cover-preserving: two equal-size parts trade positions
        bool needB = sem.r("PART_SWAP_B") != 0; bool done = false;
        for (size_t i = 0; i < parts.size() && !done; i++) for (size_t j = i + 1; j < parts.size() && !done; j++)
          if (parts[i].bits.size() == parts[j].bits.size() && (!needB || isB(i) || isB(j))) { std::swap(parts[i].bits, parts[j].bits); done = true; }
      }
      std::vector<const Hist *> hs; for (auto &p : parts) hs.push_back(&p.h); Hist out; RowCap rc{*this};
      // a part whose target bits run down one by one (hi .. lo) and whose values have that width is placed as one field
      std::vector<char> run(parts.size(), 0);
      for (size_t i = 0; i < parts.size(); i++) { auto &b = parts[i].bits; bool ok = !b.empty(); for (size_t q = 1; ok && q < b.size(); q++) ok = b[q] == b[0] - (int64_t)q; run[i] = ok; }
      // the value is kept from one merge time to the next and only the parts read anew are placed again: the parts cover
      // the width exactly (each bit belongs to one part), so this is the value rebuilt from all parts at every time
#ifdef RUN_PLAN_TEST_HOOKS
      uint64_t trSteps = 0; const auto tr0 = std::chrono::steady_clock::now();
#endif
      PV acc = pvo::pX(w), fld; std::vector<char> chg; size_t have = 0; const bool xfill = sem.r("RED_XFILL") != 0, stale = sem.r("RED_PART_STALE") != 0;
      merge(hs, [&](uint64_t t, const std::vector<const PV *> &v) {
        rc.add((size_t)w); WCZ_TRACE_STEP();
        for (size_t i = 0; i < parts.size(); i++) { if (!chg[i]) continue;
          if (i == 0 && parts[i].seen && stale) continue;   // planted: the first part keeps its first value
          if (v[i] && !parts[i].seen) { parts[i].seen = true; have++; }
          const auto &b = parts[i].bits; const PV &pv = *v[i]; const size_t L = pv.width(), nb = std::min(b.size(), L);
          if (run[i] && L == b.size()) { pvo::setField(acc, (size_t)b.back(), pv); continue; }
          for (size_t q = 0; q < nb; q++) { const size_t j = L - 1 - q; acc.setBit((size_t)b[q], pv.bitA(j), pv.bitB(j)); }   // text position q of the part -> target bit b[q]
          for (size_t q = nb; q < b.size(); q++) acc.setBit((size_t)b[q], 0, 1); }   // a value narrower than its part: the rest x
        if (have < parts.size() && !xfill) throw Refuse("a part without a value at a merge time (fill not established)");
        out.pushChange(t, acc);
      }, &chg);
#ifdef RUN_PLAN_TEST_HOOKS
      if (trace) { uint64_t ir = 0; for (auto *h : hs) ir += h->size();
        trace->push_back({n, "MULTI " + std::to_string(parts.size()) + " parts", hs.size(), ir, trSteps, out.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - tr0).count()}); }
#endif
      used[n] = words; return out;
    }
    bool allu95 = true; for (auto *t : trees) if (!(t && t->kind == Node::UN && t->v == 0x95)) allu95 = false;
    if (allu95) {
      std::vector<Hist> hs; Words words;
      for (size_t j = 0; j < recs.size(); j++) { Words wk; hs.push_back(apply(n, *recs[j], w, wk)); words.insert(wk.begin(), wk.end()); }
      checkAllow(words);
      int ty = G.typebyte(n); int kind = ty < 0 ? -1 : (ty >> 3) & 0x1f;
      if (kind < 0 || kind > 2) { char b[8]; snprintf(b, sizeof b, "%02x", ty); throw Refuse(std::string("several drivers on a net of unknown kind (type byte ") + (ty < 0 ? "None" : b) + ")"); }
      if (sem.r("RESOLVE_KIND_RED")) kind = kind == 0 ? 1 : kind == 1 ? 2 : 0;
      static const char *RK[3] = {"RESOLVE", "RESOLVE_WAND", "RESOLVE_WOR"}; words.insert(RK[kind]);
      std::vector<const Hist *> hp; for (auto &h : hs) hp.push_back(&h); Hist out; RowCap rc{*this};
      merge(hp, [&](uint64_t t, const std::vector<const PV *> &v) {
        for (auto *p : v) if (!p) throw Refuse("driver without a value at a merge time");
        rc.add((size_t)w);
        out.pushChange(t, (sem.r("RESOLVE_RED") || (kind == 0 && sem.r("RED_RESOLVE"))) ? *v[0] : pvo::resolve(v, kind));
      });
      used[n] = words; return out;
    }
    throw Refuse("several records on one value of mixed kinds");
  }
  // z-ops inputs: identity, except the planted reds (test builds): RED_Z0 reads z as 0, RED_ZX reads z as x. Two more planted
  // reds switch a z-ops check off on both paths: RED_ZCASE_OFF (case equality), RED_ZKEEP_OFF (a z left on the result).
  const std::vector<const PV *> &zsub(const std::vector<const PV *> &v, std::vector<PV> &tmp, std::vector<const PV *> &out) const {
    if (!sem.r("RED_Z0") && !sem.r("RED_ZX")) return v;
    const bool z0 = sem.r("RED_Z0") != 0; tmp.clear(); tmp.reserve(v.size()); out.clear();
    for (auto *p : v) { if (!p) { out.push_back(nullptr); continue; } tmp.push_back(*p); PV &q = tmp.back();
      for (size_t k = 0; k < q.nw(); k++) { const uint64_t z = q.A()[k] & q.B()[k]; q.A()[k] &= ~z; if (z0) q.B()[k] &= ~z; }   // z -> 0 (RED_Z0) or x (RED_ZX)
      out.push_back(&tmp.back()); }
    return out;
  }
  // ---- op-table expressions -> (value, width)
  // text form (tests): the same evaluation on text operands, the result given back as text
  std::pair<Val, size_t> ex(const Node &t, const std::vector<const Val *> &v, const std::vector<size_t> &aw) {
    std::vector<PV> pv(v.size()); std::vector<const PV *> pp(v.size(), nullptr);
    for (size_t i = 0; i < v.size(); i++) if (v[i]) { if (!pv[i].fromText(*v[i])) Hist::checkText(*v[i]); pp[i] = &pv[i]; }
    auto r = ex(t, pp, aw); return {r.first.text(), r.second};
  }
  // ---- two-state fast path (see apply): a postorder program over the A plane, every value 0/1 and at most 64 bits
  struct FastOp { uint8_t op, w, lo; uint32_t i; };
  struct FastProg { int state = 0; std::vector<FastOp> ops; std::vector<uint32_t> args; size_t w = 0; };   // state: 0 not tried, 1 compiled, 2 not eligible
  enum { FA_ARG, FA_LIT, FA_NOT, FA_PAR, FA_AND, FA_OR, FA_XOR, FA_XNOR1, FA_SH };
  uint64_t fastSteps = 0, exSteps = 0;
#ifdef RUN_PLAN_TEST_HOOKS
  // (test build) per evaluated node: what it is, its inputs and their rows, merge steps, rows out, and the time of its own
  // merge (inputs already evaluated)
  struct TraceRow { NodeId n; std::string what; size_t nin; uint64_t inRows, steps, outRows; double s; };
  std::vector<TraceRow> *trace = nullptr;
  static std::string treeStr(const Node &t) {
    auto kids = [&](size_t from) { std::string o; for (size_t i = from; i < t.kids.size(); i++) o += (i > from ? "," : "") + treeStr(*t.kids[i]); return o; };
    switch (t.kind) {
      case Node::ARG: return "a" + std::to_string(t.v); case Node::LIT: return std::to_string(t.v); case Node::CONST: return "#";
      case Node::UN: case Node::BIN: return opname(t) + "(" + kids(0) + ")"; case Node::BSEL: return "bsel(" + kids(0) + ")";
      case Node::PSEL: return "psel(" + kids(0) + ")"; case Node::CONCAT: return "cat(" + kids(0) + ")"; case Node::PWRITE: return "pw(" + kids(0) + ")"; }
    return "?"; }
#endif
  bool fastNode(const Node &t, const std::vector<size_t> &aw, FastProg &p, size_t &w, int &d, int &md) {
    auto push = [&](uint8_t op, size_t ow, uint8_t lo, uint32_t i, int dd) { p.ops.push_back({op, (uint8_t)ow, lo, i}); d += dd; md = std::max(md, d); w = ow; };
    switch (t.kind) {
      case Node::ARG: if (t.v >= aw.size() || aw[t.v] == 0 || aw[t.v] > 64) return false;
        if (std::find(p.args.begin(), p.args.end(), t.v) == p.args.end()) p.args.push_back(t.v);
        push(FA_ARG, aw[t.v], 0, t.v, 1); return true;
      case Node::LIT: if (t.v > 1) return false; push(FA_LIT, 1, 0, t.v, 1); return true;
      case Node::UN: {
        size_t a;
        if (t.v == 0x95 || (t.v == 0x81 && sem.admit81) || (t.v == 0x94 && sem.admit94)) return fastNode(*t.kids[0], aw, p, w, d, md);   // 0/1 in -> same bits out
        if (t.v == 0x82) { if (!fastNode(*t.kids[0], aw, p, a, d, md)) return false; push(FA_NOT, a, 0, 0, 0); return true; }
        if (t.v == 0xb9 && sem.ub9_xor) { if (!fastNode(*t.kids[0], aw, p, a, d, md)) return false; push(FA_PAR, 1, 0, 0, 0); return true; }
        return false;
      }
      case Node::BIN: {
        size_t a, b; if (!fastNode(*t.kids[0], aw, p, a, d, md) || !fastNode(*t.kids[1], aw, p, b, d, md) || a != b) return false;
        if (t.v == 0x83) push(FA_AND, a, 0, 0, -1); else if (t.v == 0x84) push(FA_OR, a, 0, 0, -1); else if (t.v == 0x85) push(FA_XOR, a, 0, 0, -1);
        else if (t.v == 0x86 && a == 1) push(FA_XNOR1, 1, 0, 0, -1); else return false;
        return true;
      }
      case Node::BSEL: {
        size_t a; if (t.kids[1]->kind != Node::CONST || !fastNode(*t.kids[0], aw, p, a, d, md)) return false;
        const long long i = pool_c(t.kids[1]->v, C_IDX); if (!(0 <= i && i < (long long)a)) return false;
        push(FA_SH, 1, (uint8_t)i, (uint32_t)a, 0); return true;
      }
      case Node::PSEL: {
        size_t a; if (!fastNode(*t.kids[0], aw, p, a, d, md)) return false;
        auto rg = psel_range(*t.kids[1], *t.kids[2], sem.strict ? (long long)a : -1);
        if (rg.second < 0 || rg.first >= (long long)a || rg.first < rg.second) return false;
        push(FA_SH, (size_t)(rg.first - rg.second + 1), (uint8_t)rg.second, (uint32_t)a, 0); return true;
      }
      default: return false;
    }
  }
  bool fastCompile(const Node &t, const std::vector<size_t> &aw, FastProg &p) {
    if (sem.anyRed() && !((sem.r("RED_FAST_XZ") || sem.r("RED_ROW_XZ")) && sem.redCount() == 1)) return false;
    int d = 0, md = 0; p.ops.clear(); p.args.clear();
    try { if (!fastNode(t, aw, p, p.w, d, md)) return false; } catch (const Refuse &) { return false; }
    return d == 1 && md <= 16 && p.w >= 1 && p.w <= 64;
  }
  static uint64_t fmask(size_t w) { return w >= 64 ? ~uint64_t(0) : (uint64_t(1) << w) - 1; }
  bool fastRun(const FastProg &p, const std::vector<const PV *> &v, const std::vector<size_t> &aw, PV &r) const {
    const bool xz = sem.r("RED_FAST_XZ") != 0;
    for (uint32_t i : p.args) { if (i >= v.size() || !v[i] || v[i]->width() != aw[i]) return false; if (!xz && v[i]->B()[0]) return false; }
    uint64_t st[16]; int sp = 0;
    for (const FastOp &o : p.ops) switch (o.op) {
      case FA_ARG: st[sp++] = v[o.i]->A()[0]; break;
      case FA_LIT: st[sp++] = o.i; break;
      case FA_NOT: st[sp - 1] = ~st[sp - 1] & fmask(o.w); break;
      case FA_PAR: st[sp - 1] = (uint64_t)(__builtin_popcountll(st[sp - 1]) & 1); break;
      case FA_AND: sp--; st[sp - 1] &= st[sp]; break;
      case FA_OR: sp--; st[sp - 1] |= st[sp]; break;
      case FA_XOR: sp--; st[sp - 1] ^= st[sp]; break;
      case FA_XNOR1: sp--; st[sp - 1] = ~(st[sp - 1] ^ st[sp]) & 1; break;
      case FA_SH: st[sp - 1] = (st[sp - 1] >> o.lo) & fmask(o.w); break;
    }
    r.resize(p.w); r.A()[0] = st[0]; return true;
  }
  // the same program over the value plane in history order (text position q = bit q): the bitwise ops are the same, a
  // select of input bits [lo, lo + w) (numeric) is the plane shift by (input width - lo - w); no bit reversal
  static uint64_t fastPlane(const FastProg &p, uint64_t x) { return fastPlaneN(p, &x); }
  // the common one-op programs without the interpreter: 1 not, 2 select, 3 and, 4 or, 5 xor (operands 0 and 1); 0 other
  static int fastShape(const FastProg &p) {
    const auto &o = p.ops;
    if (o.size() == 2 && o[0].op == FA_ARG && o[0].i == 0) return o[1].op == FA_NOT ? 1 : o[1].op == FA_SH ? 2 : 0;
    if (o.size() == 3 && o[0].op == FA_ARG && o[0].i == 0 && o[1].op == FA_ARG && o[1].i == 1) return o[2].op == FA_AND ? 3 : o[2].op == FA_OR ? 4 : o[2].op == FA_XOR ? 5 : 0;
    return 0;
  }
  static uint64_t fastPlaneN(const FastProg &p, const uint64_t *xs) {   // xs[i]: operand i's value plane
    uint64_t st[16]; int sp = 0;
    for (const FastOp &o : p.ops) switch (o.op) {
      case FA_ARG: st[sp++] = xs[o.i]; break;
      case FA_LIT: st[sp++] = o.i; break;
      case FA_NOT: st[sp - 1] = ~st[sp - 1] & fmask(o.w); break;
      case FA_PAR: st[sp - 1] = (uint64_t)(__builtin_popcountll(st[sp - 1]) & 1); break;
      case FA_AND: sp--; st[sp - 1] &= st[sp]; break;
      case FA_OR: sp--; st[sp - 1] |= st[sp]; break;
      case FA_XOR: sp--; st[sp - 1] ^= st[sp]; break;
      case FA_XNOR1: sp--; st[sp - 1] = ~(st[sp - 1] ^ st[sp]) & 1; break;
      case FA_SH: st[sp - 1] = (st[sp - 1] >> (o.i - o.lo - o.w)) & fmask(o.w); break;
    }
    return st[0];
  }
  uint64_t rowSteps = 0;   // steps taken by the one-input row loop (apply)
  std::pair<PV, size_t> ex(const Node &t, const std::vector<const PV *> &v, const std::vector<size_t> &aw) {
    using namespace pvo;
    switch (t.kind) {
      case Node::ARG: if (t.v >= v.size() || !v[t.v]) throw Refuse("arg ref beyond the record (operand numbering not established)"); return {sem.r("RED_COPY") ? b_not(*v[t.v]) : *v[t.v], aw[t.v]};
      case Node::LIT: return {one(char('0' + (t.v ^ (unsigned)sem.r("LIT_RED")))), 1};
      case Node::CONST: throw Refuse("constant used as a value");
      case Node::UN: {
        if (t.v == 0x95) { auto a = ex(*t.kids[0], v, aw);   // review item 3: one evaluation (ex has no side effects; the first result was discarded)
                            if (sem.r("RED_u95")) a.first = b_not(a.first); return a; }
        if (t.v == 0x82) { auto a = ex(*t.kids[0], v, aw); return {sem.r("RED_u82") ? a.first : b_not(a.first), a.second}; }
        if (t.v == 0xb9 && sem.ub9_xor) { auto a = ex(*t.kids[0], v, aw); PV r = (sem.r("UB9_XNOR") || sem.r("RED_ub9")) ? b_not(red_xor(a.first)) : red_xor(a.first); const size_t rw = r.size(); return {std::move(r), rw}; }
        if (t.v == 0x81 && sem.r("TRY_8186")) {   // not proven (test flag only): full-width buffer, z -> x
          auto a = ex(*t.kids[0], v, aw); PV r = a.first;
          if (sem.r("U81_IDENT")) return a;                                   // planted: plain identity (z passes)
          if (sem.r("U81_LOGIC")) return {fit(one(truth(r)), a.second), a.second};   // planted: logical value
          for (size_t k = 0; k < r.nw(); k++) r.A()[k] &= ~r.B()[k]; return {r, a.second};
        }
        if (t.v == 0x81 && sem.admit81) {   // admitted (shape checked by admitted()): per-bit buffer, x and z -> x
          auto a = ex(*t.kids[0], v, aw); if (sem.r("RED_A81_IDENT")) return a;
          PV r = a.first; const bool to0 = sem.r("RED_A81_XZ0") != 0;
          for (size_t k = 0; k < r.nw(); k++) { r.A()[k] &= ~r.B()[k]; if (to0) r.B()[k] = 0; } return {r, a.second};
        }
        if (t.v == 0x94 && sem.admit94) {   // admitted (shape checked by admitted()): fixed width, x and z -> 0
          auto a = ex(*t.kids[0], v, aw); const Node *o = strip95(t.kids[0].get());
          if (sem.r("RED_A94_SEL") && (o->kind == Node::BSEL || o->kind == Node::PSEL)) {   // planted: "keeps the low bits" of the operand
            auto b = ex(*o->kids[0], v, aw); bits(b.first, 0, std::min(b.first.size(), a.second), a.first); }
          PV r = a.first; const bool tox = sem.r("RED_A94_XZX") != 0;
          for (size_t k = 0; k < r.nw(); k++) { if (tox) r.A()[k] &= ~r.B()[k]; else { r.A()[k] &= ~r.B()[k]; r.B()[k] = 0; } } return {r, a.second};
        }
        char b[8]; snprintf(b, sizeof b, "u%02x", t.v); throw Refuse(std::string("op ") + b + " meaning not established");
      }
      case Node::BIN: {
        auto a = ex(*t.kids[0], v, aw); auto b = ex(*t.kids[1], v, aw);
        if (a.second != b.second) { char nm[8]; snprintf(nm, sizeof nm, "b%02x", t.v); throw Refuse(std::string(nm) + " on different widths " + std::to_string(a.second) + "/" + std::to_string(b.second)); }
        if (t.v == 0x83) return {sem.r("RED_b83") ? b_or(a.first, b.first) : b_and(a.first, b.first), a.second};
        if (t.v == 0x84) return {sem.r("RED_b84") ? b_and(a.first, b.first) : b_or(a.first, b.first), a.second};
        if (t.v == 0x85) return {sem.r("RED_b85") ? b_xnor(a.first, b.first) : b_xor(a.first, b.first), a.second};
        if (t.v == 0x86 && sem.r("TRY_8186")) {   // not proven (test flag only): per-bit XNOR, unknown in -> x
          const PV &p = a.first, &q = b.first;
          if (sem.r("B86_CASEEQ")) { const size_t n = p.size(); PV r(n); for (size_t i = 0; i < n; i++) if (p.chr(i) == q.chr(i)) r.setBit(n - 1 - i, 1, 0); return {r, a.second}; }
          if (sem.r("B86_NAND")) return {b_not(b_and(p, q)), a.second};
          if (sem.r("B86_NOR")) return {b_not(b_or(p, q)), a.second};
          if (sem.r("B86_ANDNOT")) return {b_and(p, b_not(q)), a.second};
          return {b_xnor(p, q), a.second};
        }
        // b86 on one bit with 0/1 inputs: XNOR (the default; the meaning measured on Earl Grey, 2,770 names SAME against the
        // same-run VCD, where NAND / NOR gave DIFFs). An x or z input, or a wider operand, stays not established (by name).
        if (t.v == 0x86 && a.second == 1) {
          const PV &p = a.first, &q = b.first; const char c0 = p.chr(0), c1 = q.chr(0);
          if ((c0 != '0' && c0 != '1') || (c1 != '0' && c1 != '1')) throw Refuse("op b86 with an x or z input: meaning not established");
          return {b_xnor(p, q), 1};
        }
        throw Refuse(a.second == 1 ? "op b86 meaning not established" : "op b86 on " + std::to_string(a.second) + " bits: meaning not established");
      }
      case Node::BSEL: {
        auto a = ex(*t.kids[0], v, aw); if (t.kids[1]->kind != Node::CONST) throw Refuse("variable bit select");
        long long i = pool_c(t.kids[1]->v, C_IDX) + sem.r("BSEL_OFF"); long long wa = (long long)a.second;
        if (!(0 <= i && i < wa) && !sem.r("RED_XFILL")) throw Refuse("a bit outside the operand width (fill not established)");   // was x: CVA6 '0-default bits came out x
        return {(0 <= i && i < wa) ? one(a.first.chr((size_t)(wa - 1 - i))) : one('x'), 1};
      }
      case Node::PSEL: {
        auto a = ex(*t.kids[0], v, aw);
        long long wa = (long long)a.second;
        auto rg = psel_range(*t.kids[1], *t.kids[2], sem.strict ? wa : -1); long long hi = rg.first + sem.r("PSEL_OFF"), lo = rg.second + sem.r("PSEL_OFF");
        if ((lo < 0 || hi >= wa) && !sem.r("RED_XFILL")) throw Refuse("a bit outside the operand width (fill not established)");
        PV r; const size_t rw = (size_t)(hi - lo + 1);
        if (lo >= 0 && hi < wa && (size_t)wa == a.first.size()) bits(a.first, (size_t)lo, rw, r);   // text positions wa-1-hi .. wa-1-lo = bits lo .. hi
        else { r = pX(rw); for (long long i = hi; i >= lo; i--) if (0 <= i && i < wa) { const char c = a.first.chr((size_t)(wa - 1 - i)); r.setBit((size_t)(i - lo), c == '1' || c == 'z', c == 'x' || c == 'z'); } }
        return {r, rw};
      }
      case Node::CONCAT: {
        if (t.v != 1) throw Refuse("concatenate with repeat " + std::to_string(t.v));
        // kids as (node, rewritten arg index): constants are counted among the operand positions (literal-first reading)
        struct K { const Node *n; bool rw; int64_t arg; }; std::vector<K> kids; size_t nc = 0; const Node *cn = nullptr;
        for (auto &c : t.kids) if (c->kind == Node::CONST) { nc++; cn = c.get(); }
        int seen = 0;
        for (auto &c : t.kids) {
          K k{c.get(), false, 0};
          if (c->kind == Node::CONST) { seen++; kids.push_back(k); continue; }
          if (sem.concat_pos && !sem.r("RED_CONCAT_POS_pos") && nc && c->kind == Node::ARG) { k.rw = true; k.arg = (int64_t)c->v - seen; ctxw.insert("CONCAT_POS_pos"); }
          kids.push_back(k);
        }
        // numbered-constant mode: one map for the whole concatenation (first occurrence decides), applied to every part
        std::vector<const PV *> nv; std::vector<size_t> naw; bool numd = false;
        if (nc && (sem.argnum == 2 || (sem.argnum == 1 && t.num)) && !sem.r("RED_ARGNUM")) {
          std::map<uint32_t, int64_t> m; int cs = 0;
          std::function<void(const Node &)> scan = [&](const Node &q) { if (q.kind == Node::ARG) { m.emplace(q.v, (int64_t)q.v - cs); return; } for (auto &c : q.kids) scan(*c); };
          for (auto &c : t.kids) { if (c->kind == Node::CONST) { cs++; continue; } scan(*c); }
          size_t mx = 0; for (auto &e : m) mx = std::max(mx, (size_t)e.first + 1);
          nv.assign(mx, nullptr); naw.assign(mx, 0);
          for (auto &e : m) { if (e.second != (int64_t)e.first) numd = true; if (e.second >= 0 && (size_t)e.second < v.size()) { nv[e.first] = v[e.second]; naw[e.first] = aw[e.second]; } }
          if (numd) { for (auto &k : kids) k.rw = false; ctxw.insert("ARGNUM"); }
        }
        auto exk = [&](const K &k) -> std::pair<PV, size_t> {
          if (numd) return ex(*k.n, nv, naw);
          if (k.rw) {
            int64_t i = k.arg; if (i < 0 || (size_t)i >= v.size() || !v[i]) throw Refuse("arg ref beyond the record (operand numbering not established)"); return {*v[i], aw[i]};
          }
          return ex(*k.n, v, aw);
        };
        std::vector<std::pair<PV, size_t>> parts;
        if (nc) {
          if (nc != 1 || cw < 0) throw Refuse("constant used as a value");
          std::vector<std::pair<PV, size_t>> rest; size_t sw = 0;
          for (auto &k : kids) if (k.n->kind != Node::CONST) { rest.push_back(exk(k)); sw += rest.back().second; }
          long long cwid = cw - (long long)sw, cv = pool_c(cn->v, C_VAL, cwid) + sem.r("OCONST_OFF") + sem.r("RED_OCONST");
          if (cwid <= 0 || cwid > 32 || cv < 0) throw Refuse("constant in concatenate not representable");
          size_t ri = 0; for (auto &k : kids) { if (k.n->kind == Node::CONST) parts.push_back({pbits_of(cv, (size_t)cwid), (size_t)cwid}); else parts.push_back(rest[ri++]); }
        } else for (auto &k : kids) parts.push_back(exk(k));
        if (sem.r("CONCAT_LSB_FIRST") || sem.r("RED_concat")) std::reverse(parts.begin(), parts.end());
        std::vector<const PV *> pp; size_t sw = 0; for (auto &p : parts) { pp.push_back(&p.first); sw += p.second; } return {concat(pp), sw};
      }
      default: throw Refuse("op-table node " + opname(t) + " not established");
    }
  }
  // ---- code blocks: stack machine
  // each word's instruction as a number (decoded once per record; 0 = not implemented: refused by name when reached)
  enum Op : uint8_t { O_NONE = 0, O_WIDTH, O_CALL_ARG_VAL, O_OPT_CONST, O_OPT_CONST_4ST, O_NOT, O_AND, O_OR, O_XOR, O_XNOR, O_M_EQU, O_EQU, O_M_NEQU, O_NEQU,
    O_MITECOND, O_SLICE, O_LNOT, O_LOGAND, O_LOGOR, O_XOR_REDUCE, O_XNOR_REDUCE, O_F2S, O_CONST, O_CONCATENATE, O_MULTI_CONCATENATE, O_PAD,
    O_SM_LT, O_SM_GE, O_SM_GT, O_SM_LE, O_SHIFT_R, O_SASHIFT_R, O_SHIFT_L, O_ADD, O_SUBTRACT, O_M_GT, O_M_LT, O_M_GE, O_M_LE, O_CASEZ_EQU };
  static uint8_t opcode(const std::string &op) {
    static const std::unordered_map<std::string, uint8_t> M = {
      {"WIDTH", O_WIDTH}, {"CALL_ARG_VAL", O_CALL_ARG_VAL}, {"OPT_CONST", O_OPT_CONST}, {"OPT_CONST_4ST", O_OPT_CONST_4ST}, {"NOT", O_NOT},
      {"AND", O_AND}, {"OR", O_OR}, {"XOR", O_XOR}, {"XNOR", O_XNOR}, {"M_EQU", O_M_EQU}, {"EQU", O_EQU}, {"M_NEQU", O_M_NEQU}, {"NEQU", O_NEQU},
      {"MITECONDNOINSTR", O_MITECOND}, {"SLICE", O_SLICE}, {"LNOT", O_LNOT}, {"LOGAND", O_LOGAND}, {"LOGOR", O_LOGOR},
      {"XOR_REDUCE", O_XOR_REDUCE}, {"XNOR_REDUCE", O_XNOR_REDUCE}, {"FOURTOTWOSTATE", O_F2S}, {"CONST", O_CONST},
      {"CONCATENATE", O_CONCATENATE}, {"MULTI_CONCATENATE", O_MULTI_CONCATENATE}, {"PAD", O_PAD},
      {"SM_LT", O_SM_LT}, {"SM_GE", O_SM_GE}, {"SM_GT", O_SM_GT}, {"SM_LE", O_SM_LE}, {"SHIFT_R", O_SHIFT_R}, {"SASHIFT_R", O_SASHIFT_R},
      {"SHIFT_L", O_SHIFT_L}, {"ADD", O_ADD}, {"SUBTRACT", O_SUBTRACT}, {"M_GT", O_M_GT}, {"M_LT", O_M_LT}, {"M_GE", O_M_GE}, {"M_LE", O_M_LE},
      {"CASEZ_EQU", O_CASEZ_EQU}};
    auto it = M.find(op); return it == M.end() ? (uint8_t)O_NONE : it->second;
  }
  static std::vector<uint8_t> opcodes(const Prog &prog) { std::vector<uint8_t> c; c.reserve(prog.words.size()); for (auto &w : prog.words) c.push_back(opcode(w.op)); return c; }
  Val run_block(const Prog &prog, const std::vector<const Val *> &v, const std::vector<size_t> &aw, size_t wout, const std::vector<FileData::DeclR> *dr = nullptr) {   // text form (tests)
    std::vector<PV> pv(v.size()); std::vector<const PV *> pp(v.size(), nullptr);
    for (size_t i = 0; i < v.size(); i++) if (v[i]) { if (!pv[i].fromText(*v[i])) Hist::checkText(*v[i]); pp[i] = &pv[i]; }
    return run_block(prog, opcodes(prog), pp, aw, wout, dr).text();
  }
  // SLICE f (code blocks): the index is the operand's DECLARED index; f gives the declaration's direction (E-8, 11-27: the
  // same OPT_CONST 0/2/4 in the ascending [0:4] and descending [4:0] fixtures, f 0 in every ascending record and 1 in every
  // descending one). f 1 (descending): the index is read as an offset from the lsb (unchanged). f 0 (ascending): declared bit j
  // of [L:R] is offset R - j, so n bits at k are offsets R-k-n+1 .. R-k; this needs the operand's declared range (the
  // operand pushed by CALL_ARG_VAL, its node's declared IDs), ascending and as wide as the operand. Anything else is refused
  // by name: no argument or another f, an ascending slice over an expression or over an operand whose range is not known,
  // over a descending operand or outside [L:R], a descending slice over an ascending operand.
  // Planted errors (test_derive_slice.sh): f 0 read as f 1 (the 15.16 reading), in both the fused and the word-by-word read.
  long long sliceLow(long long f, long long k, long long n, long long wa, const FileData::DeclR *d) const {
    if (f == 1) { if (d && d->ok && d->l < d->r) throw Refuse("SLICE descending over an ascending operand"); return k; }
    if (f != 0) throw Refuse("SLICE form " + std::to_string(f) + " not established");
    if (!d) throw Refuse("ascending SLICE over an expression (operand range not known)");
    if (!d->ok) throw Refuse("ascending SLICE: the operand's declared range is not known");
    if (d->l > d->r) throw Refuse("ascending SLICE over a descending operand");
    if (d->r - d->l + 1 != wa) throw Refuse("ascending SLICE: the operand's declared range is not its width");
    if (k < d->l || n < 1 || k + n - 1 > d->r) throw Refuse("a bit outside the operand width (fill not established)");
    return d->r - k - n + 1;
  }
  PV run_block(const Prog &prog, const std::vector<uint8_t> &opc, const std::vector<const PV *> &v, const std::vector<size_t> &aw, size_t wout, const std::vector<FileData::DeclR> *dr = nullptr) {
    using namespace pvo;
    (void)aw; (void)wout; long long W = -1;
    // operand provenance for SLICE: org = (stack depth, operand index) of values pushed by CALL_ARG_VAL and not touched since;
    // low = the lowest stack size reached during the last word (every slot at or above it was rewritten)
    std::vector<std::pair<size_t, long long>> org; size_t low = 0; long long pend = -1;
    auto declOfArg = [&](long long i) -> const FileData::DeclR * { static const FileData::DeclR none; return dr && i >= 0 && (size_t)i < dr->size() ? &(*dr)[(size_t)i] : &none; };
    // the value stack: one per thread, reused from step to step (its room stays allocated); a nested call has its own
    thread_local std::vector<PV> tls; thread_local bool busy = false; std::vector<PV> mine;
    struct Lease { std::vector<PV> &s; bool *b; ~Lease() { s.clear(); if (b) *b = false; } };
    const bool reuse = !busy; if (reuse) busy = true;
    std::vector<PV> &st = reuse ? tls : mine; Lease lease{st, reuse ? &busy : nullptr}; st.clear();
    auto pop = [&]() { if (st.empty()) throw Refuse("code block stack underflow"); PV a = std::move(st.back()); st.pop_back(); low = std::min(low, st.size()); return a; };
    auto needW = [&]() { if (W < 0) throw Refuse("code block word before WIDTH"); return (size_t)W; };
    for (size_t wi = 0; wi < prog.words.size(); wi++) {
      low = std::min(low, st.size()); while (!org.empty() && org.back().first >= low) org.pop_back();
      if (pend >= 0 && !st.empty()) org.push_back({st.size() - 1, pend});
      pend = -1; low = st.size();
      const Word &ins = prog.words[wi]; const std::string &op = ins.op; const uint8_t oc = opc[wi];
      auto A = [&](size_t i) -> long long { if (i >= ins.a.size()) throw Refuse("code-block word " + op + " arguments"); return ins.a[i]; };
      switch (oc) {
      case O_WIDTH: W = A(0); continue;
      case O_CALL_ARG_VAL: {
        long long i = A(0) - 2 + sem.r("ARGIDX_RED");
        if (i < 0 || i >= (long long)v.size() || !v[i]) throw Refuse("CALL_ARG_VAL index outside the record");
        if (sem.r("ARGSWAP") && v.size() >= 2 && (i == 0 || i == 1)) i = 1 - i;
        // CALL_ARG_VAL, WIDTH c, OPT_CONST k, WIDTH n, SLICE (n bits at a constant k of an operand): the bits are taken from
        // the operand itself, without a copy of the whole operand on the stack. The same value and the same refusal as the
        // five words one by one (k is a known constant there: 0 <= k < 2^c, c <= 62); not with planted errors (test builds)
        if (W > 0 && !sem.anyRed() && wi + 4 < prog.words.size() && opc[wi + 1] == O_WIDTH && opc[wi + 2] == O_OPT_CONST && opc[wi + 3] == O_WIDTH &&
            opc[wi + 4] == O_SLICE && !prog.words[wi + 1].a.empty() && !prog.words[wi + 2].a.empty() && !prog.words[wi + 3].a.empty()) {
          const long long c = prog.words[wi + 1].a[0], k = prog.words[wi + 2].a[0], n = prog.words[wi + 3].a[0];
          if (c >= 1 && c <= 62 && k >= 0 && k < (1LL << c) && n >= 0) {
            const PV &x = *v[i]; PV fx; const PV *a = &x; if (x.size() != (size_t)W) { fx = fit(x, (size_t)W); a = &fx; }
            const Word &sw = prog.words[wi + 4]; if (sw.a.empty()) throw Refuse("code-block word SLICE arguments");
            const long long lo = sliceLow(sw.a[0], k, n, W, declOfArg(i));
            if (lo < 0 || lo + n > W) throw Refuse("a bit outside the operand width (fill not established)");
            PV r; bits(*a, (size_t)lo, (size_t)n, r); st.push_back(std::move(r)); W = n; wi += 4; continue;
          }
        }
        st.push_back(W > 0 ? (sem.r("RED_WIDTH") && W > 1 ? fit(fit(*v[i], (size_t)W - 1), (size_t)W) : fit(*v[i], (size_t)W)) : *v[i]); pend = i; continue;   // planted WIDTH: one bit short, zero-filled
      }
      case O_OPT_CONST: { long long c = A(0) + sem.r("OPT_CONST_OFF") + sem.r("RED_OPT_CONST"); st.push_back(pbits_of(c, needW())); continue; }
      case O_OPT_CONST_4ST: {
        long long a = A(0), b = A(1), aval = b, bval = a; if (sem.r("CONST4_AB") || sem.r("RED_OPT_CONST_4ST")) { aval = a; bval = b; }
        size_t w = needW(); PV r(w);
        for (size_t j = 0; j < w; j++) { int p = pbitof(aval, j), q = pbitof(bval, j); r.setBit(j, p ^ q, q); }   // p q: 1 0 -> 1, 1 1 -> x, 0 1 -> z, 0 0 -> 0
        st.push_back(std::move(r)); continue;
      }
      case O_NOT: { PV a = pop(); st.push_back(sem.r("RED_NOT") ? a : b_not(a)); continue; }
      case O_AND: case O_OR: case O_XOR: case O_XNOR: {
        PV b = pop(), a = pop(); if (a.size() != b.size()) throw Refuse(op + " on different widths");
        uint8_t o2 = oc; if (sem.rop(op)) o2 = oc == O_AND ? O_OR : oc == O_OR ? O_AND : oc == O_XOR ? O_XNOR : O_XOR;
        st.push_back(o2 == O_AND ? b_and(a, b) : o2 == O_OR ? b_or(a, b) : o2 == O_XOR ? b_xor(a, b) : b_xnor(a, b)); continue;
      }
      case O_M_EQU: case O_EQU: case O_M_NEQU: case O_NEQU: {
        PV b = pop(), a = pop(); if (a.size() != b.size()) throw Refuse(op + " on different widths");
        PV r = oc == O_M_EQU ? l_eq(a, b) : oc == O_EQU ? c_eq(a, b) : oc == O_M_NEQU ? inv1(l_eq(a, b)) : inv1(c_eq(a, b));
        st.push_back(sem.rop(op) ? inv1(r) : r); continue;
      }
      case O_CASEZ_EQU: {   // casez equality: z bits of either operand are not compared (derive_pval.h casez_eq)
        PV b = pop(), a = pop(); if (a.size() != b.size()) throw Refuse(op + " on different widths");
        st.push_back(casez_eq(a, b)); continue;
      }
      case O_MITECOND: {
        PV c3 = pop(), c2 = pop(), c1 = pop();
        if (sem.r("COND_SWAP") || sem.r("RED_MITECONDNOINSTR")) st.push_back(cond(c1, c3, c2)); else st.push_back(cond(c1, c2, c3)); continue;
      }
      case O_SLICE: {
        const long long f = A(0); const FileData::DeclR *d = nullptr;   // the operand (second from the top) as CALL_ARG_VAL pushed it, if untouched since
        if (st.size() >= 2) for (auto &o : org) if (o.first == st.size() - 2) d = declOfArg(o.second);
        PV i = pop(), a = pop(); size_t w = needW();
        if (!known(i)) { if (f != 0 && f != 1) throw Refuse("SLICE form " + std::to_string(f) + " not established"); st.push_back(pX(w)); continue; }   // an unknown index: x in either direction
        long long k = sliceLow(f, (long long)uval(i), (long long)w, (long long)a.size(), d) + sem.r("SLICE_OFF") + sem.r("RED_SLICE"), wa = (long long)a.size();
        if ((k < 0 || k + (long long)w > wa) && !sem.r("RED_XFILL")) throw Refuse("a bit outside the operand width (fill not established)");
        PV r; if (k >= 0 && k + (long long)w <= wa) bits(a, (size_t)k, w, r);   // text positions wa-1-(k+w-1) .. wa-1-k = bits k .. k+w-1
        else { r = pX(w); for (long long j = k + (long long)w - 1; j >= k; j--) if (0 <= j && j < wa) r.setBit((size_t)(j - k), a.bitA((size_t)j), a.bitB((size_t)j)); }
        st.push_back(std::move(r)); continue;
      }
      case O_LNOT: { char t = truth(pop()); if (sem.r("RED_LNOT")) { st.push_back(one(t)); continue; } st.push_back(one(t == '1' ? '0' : t == '0' ? '1' : 'x')); continue; }
      case O_LOGAND: case O_LOGOR: {
        PV b = one(truth(pop())), a = one(truth(pop())); bool isand = oc == O_LOGAND; if (sem.r("LOG_SWAP") || sem.rop(op)) isand = !isand;
        st.push_back(isand ? b_and(a, b) : b_or(a, b)); continue;
      }
      case O_XOR_REDUCE: st.push_back(red_xor(pop())); continue;
      case O_XNOR_REDUCE: st.push_back(b_not(red_xor(pop()))); continue;
      case O_F2S: { PV a = pop(); if (!sem.r("F2S_RED")) for (size_t k = 0; k < a.nw(); k++) { a.A()[k] &= ~a.B()[k]; a.B()[k] = 0; } st.push_back(std::move(a)); continue; }
      case O_CONST: {
        long long n = A(0); if (n < 0 || A(1) != 0 || (long long)ins.a.size() - 2 < n) throw Refuse("CONST form not established");
        std::vector<long long> ws(ins.a.begin() + 2, ins.a.begin() + 2 + n); size_t w = needW();
        if (n == 0) { st.push_back(PV(w)); continue; }
        bool nz = false; for (auto q : ws) if (q) nz = true;
        // the immediate's words: count/2 pairs, least significant 32 bits first; in each pair the first word is the control
        // plane B and the second the value plane A; (B, A) 00 -> 0, 01 -> 1, 10 -> z, 11 -> x (checked
        // with a 96-bit known and four-state immediate against the source's values)
        if (nz) ctxw.insert("CONST_NZ");
        auto wbit = [&](int which, size_t j) -> int {   // which 0 = bval (even words), 1 = aval (odd words)
          size_t word = j / 32; if ((long long)word >= n / 2) return 0; return (int)(((uint64_t)(ws[2 * word + which] & 0xffffffffLL) >> (j % 32)) & 1);
        };
        bool swap = sem.r("CONST_HALF_SWAP") || sem.r("RED_CONST"); PV r(w);
        for (size_t j = 0; j < w; j++) { int a = wbit(swap ? 0 : 1, j), b = wbit(swap ? 1 : 0, j); r.setBit(j, a ^ b, b); }   // a b: 1 0 -> 1, 1 1 -> x, 0 1 -> z, 0 0 -> 0
        st.push_back(std::move(r)); continue;
      }
      case O_CONCATENATE: {
        long long n = A(0); if (n <= 0 || (size_t)n > st.size()) n = (long long)st.size();
        std::vector<PV> parts(std::make_move_iterator(st.end() - n), std::make_move_iterator(st.end())); st.resize(st.size() - n); low = std::min(low, st.size());
        if (sem.r("BCAT_LSB_FIRST") || sem.r("RED_CONCATENATE")) std::reverse(parts.begin(), parts.end());
        std::vector<const PV *> pp; for (auto &p : parts) pp.push_back(&p); PV r = concat(pp);
        if ((long long)r.size() != W) throw Refuse("CONCATENATE width " + std::to_string(r.size()) + " vs " + std::to_string(W));
        st.push_back(std::move(r)); continue;
      }
      case O_MULTI_CONCATENATE: {
        long long n = A(0), rep = A(1); if (n <= 0 || (size_t)n > st.size()) n = (long long)st.size();
        std::vector<const PV *> pp; for (auto it = st.end() - n; it != st.end(); ++it) pp.push_back(&*it); PV onev = concat(pp); st.resize(st.size() - n); low = std::min(low, st.size());
        PV r = repeat(onev, rep > 0 ? (size_t)rep : 0); if (sem.r("MCAT_RED") || sem.r("RED_MULTI_CONCATENATE")) r = fit(onev, r.size());
        st.push_back(std::move(r)); continue;
      }
      case O_PAD: {
        PV a = pop(); size_t w = needW();
        if (!sem.r("PAD_RED") && !sem.r("RED_PAD")) st.push_back(fit(a, w));
        else if (a.size() < w) { PV r = fit(a, w); const char c = a.size() ? a.chr(0) : '0'; for (size_t j = a.size(); j < w; j++) r.setBit(j, c == '1' || c == 'z', c == 'x' || c == 'z'); st.push_back(std::move(r)); }
        else st.push_back(fit(a, w));
        continue;
      }
      case O_SM_LT: case O_SM_GE: case O_SM_GT: case O_SM_LE: {
        PV b = pop(), a = pop(); if (!(known(a) && known(b))) { st.push_back(one('x')); continue; }
        int c = sem.rop(op) ? ucmp(a, b) : scmp(a, b); bool r = oc == O_SM_GT ? c > 0 : oc == O_SM_LT ? c < 0 : oc == O_SM_GE ? c >= 0 : c <= 0; st.push_back(one(r ? '1' : '0')); continue;
      }
      case O_SHIFT_R: case O_SASHIFT_R: {
        PV b = pop(), a = pop(); size_t w = needW(); if (!known(b)) { st.push_back(pX(w)); continue; }
        uint64_t k = uval(b); a = fit(a, w); bool arith = oc == O_SASHIFT_R; if (sem.rop(op)) arith = !arith; char fc = arith ? (w ? a.chr(0) : '\0') : '0'; size_t kk = (size_t)std::min<uint64_t>(k, w);
        st.push_back(shr_fill(a, kk, fc)); continue;
      }
      case O_SHIFT_L: if (!sem.r("RED_SHL_XALL")) {   // as SHIFT_R: x only for an unknown shift amount; the shifted value's x bits move with it
        PV b = pop(), a = pop(); size_t w = needW(); if (!known(b)) { st.push_back(pX(w)); continue; }
        uint64_t k = uval(b) + (uint64_t)sem.r("RED_SHIFT_L"); if (k >= 4096) { st.push_back(PV(w)); continue; }
        st.push_back(shl(a, (size_t)k, w)); continue;
      }
      [[fallthrough]];   // the planted RED_SHL_XALL takes the path below (as before)
      case O_ADD: case O_SUBTRACT: case O_M_GT: case O_M_LT: case O_M_GE: case O_M_LE: {
        PV b = pop(), a = pop();
        if (op[0] == 'M') { if (!(known(a) && known(b))) { st.push_back(one('x')); continue; } int c = ucmp(a, b); if (sem.rop(op)) c = -c;
          bool r = oc == O_M_GT ? c > 0 : oc == O_M_LT ? c < 0 : oc == O_M_GE ? c >= 0 : c <= 0; st.push_back(one(r ? '1' : '0')); continue; }
        size_t w = needW(); if (!(known(a) && known(b))) { st.push_back(pX(w)); continue; }
        if (oc == O_ADD) { st.push_back(addw(a, b, w, sem.r("RED_ADD") != 0)); continue; }
        if (oc == O_SUBTRACT) { st.push_back(addw(a, b, w, sem.r("RED_SUBTRACT") == 0)); continue; }
        uint64_t k = uval(b) + (uint64_t)sem.r("RED_SHIFT_L"); if (k >= 4096) { st.push_back(PV(w)); continue; }
        st.push_back(shl(a, (size_t)k, w)); continue;
      }
      default: break;
      }
      throw Refuse("code-block word " + op + " not implemented");
    }
    if (st.size() != 1) throw Refuse("code block left " + std::to_string(st.size()) + " stack items");
    return std::move(st[0]);
  }
};

// canon form of a history at width w (same-time collapse, x at 0 if it starts later, repeats dropped) + its sha256 hex
struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  unsigned char buf[64]; size_t nbuf = 0; uint64_t total = 0;
  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
  void block(const unsigned char *p) {
    static const uint32_t k[64] = {
      0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
      0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
      0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,
      0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
      0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
      0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = uint32_t(p[4*i]) << 24 | uint32_t(p[4*i+1]) << 16 | uint32_t(p[4*i+2]) << 8 | p[4*i+3];
    for (int i = 16; i < 64; i++) { uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3), s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10); w[i] = w[i-16] + s0 + w[i-7] + s1; }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) { uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i]; uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c)); hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2; }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  void add(const void *data, size_t n) {
    const unsigned char *p = static_cast<const unsigned char *>(data); total += n;
    if (nbuf) { size_t t = 64 - nbuf < n ? 64 - nbuf : n; memcpy(buf + nbuf, p, t); nbuf += t; p += t; n -= t; if (nbuf == 64) { block(buf); nbuf = 0; } }
    for (; n >= 64; p += 64, n -= 64) block(p);
    if (n) { memcpy(buf, p, n); nbuf = n; }
  }
  std::string hex() {
    uint64_t bits = total * 8; unsigned char pad = 0x80; add(&pad, 1); unsigned char z = 0; while (nbuf != 56) add(&z, 1);
    unsigned char len[8]; for (int i = 0; i < 8; i++) len[i] = (unsigned char)(bits >> (56 - 8 * i)); add(len, 8);
    static const char *x = "0123456789abcdef"; std::string o; for (uint32_t v : h) for (int i = 28; i >= 0; i -= 4) o.push_back(x[(v >> i) & 15]); return o;
  }
};
inline Hist canon(const Hist &rows, size_t w, std::string *hash = nullptr) {
  Hist o;
  if (rows.empty() || rows.time(0) != 0) o.push(0, X(w));
  for (size_t i = 0; i < rows.size(); i++) {
    if (i + 1 < rows.size() && rows.time(i + 1) == rows.time(i)) continue;   // same-time collapse: the last value at a time
    if (!o.empty() && o.same(o.size() - 1, rows, i)) continue;               // repeats dropped
    o.push(rows, i);
  }
  o.shrink();
  if (hash) { Sha256 s; Val v; for (size_t i = 0; i < o.size(); i++) { o.get(i, v); std::string l = std::to_string(o.time(i)) + " " + v + "\n"; s.add(l.data(), l.size()); } *hash = s.hex(); }
  return o;
}

// ---- window evaluation: the values of a computed name over a requested window [t0, t1] only.
// The evaluator is a settled merge: a result at time t depends only on each input's last value at or before t (every
// instruction maps the input values at one time to the result at that time; merge, apply, multi and the program
// interpreter stamp results with the merge time and keep no other state). So a window needs, per stored input, only its
// value at t0 (or the fact that it has none yet) and its rows in (t0, t1]. The window is evaluated rebased (t0 -> 0), so
// the evaluator's rule for time 0 (a stored input reads x until its first row) holds at the window start as at the dump
// start. Every rule word a name uses must be on the window-safe list (window-safe-words.txt; a FORCED marker never is), or
// the name is refused by name. Refusals are the ones met on the window's own values: a name that the whole-history run
// refuses for a value outside the window can be computed in that window.
inline size_t rowsAtOrBefore(const Hist &h, uint64_t t) {   // number of rows with time <= t (h in time order)
  size_t lo = 0, hi = h.size(); while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (h.time(m) <= t) lo = m + 1; else hi = m; } return lo;
}
// h cut to [t0, t1] and rebased: a first row at 0 with the last value at or before t0 (none if h has no row by then), then
// the rows in (t0, t1] at t - t0. keepState=false drops the first row (a planted error in the tests only).
inline Hist windowCut(const Hist &h, uint64_t t0, uint64_t t1, bool keepState = true) {
  if (!h.sorted()) throw Refuse("window: an input history is not in time order");
  Hist o; if (t1 < t0) return o;
  const size_t k = rowsAtOrBefore(h, t0), e = rowsAtOrBefore(h, t1);
  if (k > 0 && keepState) o.pushAt(0, h, k - 1);
  for (size_t j = k; j < e; j++) o.pushAt(h.time(j) - t0, h, j);
  o.shrink(); return o;
}
// a leaf source over another one, cut to a window (rebased); its own cache of cut histories
struct WindowSource final : LeafSource {
  LeafSource &base; uint64_t t0, t1; bool keepState = true;
  std::unordered_map<std::string, std::shared_ptr<const Hist>> cut; uint64_t bytes = 0;
  WindowSource(LeafSource &b, uint64_t a, uint64_t z) : base(b), t0(a), t1(z) {}
  std::shared_ptr<const Hist> hist(const std::string &name) override {
    auto c = cut.find(name); if (c != cut.end()) return c->second;
    auto f = base.hist(name); if (!f) return nullptr;
    auto h = std::make_shared<Hist>(windowCut(*f, t0, t1, keepState)); bytes += h->bytes(); cut.emplace(name, h); return h;
  }
  void dropCache() override { cut.clear(); bytes = 0; base.dropCache(); }
  uint64_t cachedBytes() const override { return bytes + base.cachedBytes(); }
};
// the words of a word list file (one or more per line, '#' starts a comment); readWordsText: the same from the file's text
inline void wordsOfLine(Words &w, std::string s) { auto h = s.find('#'); if (h != std::string::npos) s.resize(h);
  size_t i = 0; while (i < s.size()) { while (i < s.size() && isspace((unsigned char)s[i])) i++; size_t j = i; while (j < s.size() && !isspace((unsigned char)s[j])) j++; if (j > i) w.insert(s.substr(i, j - i)); i = j; } }
inline Words readWords(const std::string &path) {
  Words w; FILE *f = fopen(path.c_str(), "r"); if (!f) throw std::runtime_error("cannot read " + path);
  char line[4096]; while (fgets(line, sizeof line, f)) wordsOfLine(w, line);
  fclose(f); return w;
}
inline Words readWordsText(const std::string &text) { Words w; size_t a = 0; while (a < text.size()) { size_t b = text.find('\n', a); if (b == std::string::npos) b = text.size(); wordsOfLine(w, text.substr(a, b - a)); a = b + 1; } return w; }
// the words of a computed node that are not window-safe ("" when every one is); a FORCED marker never is
inline std::string notWindowSafe(const Words &used, const Words &safe) {
  std::string bad; for (auto &x : used) if (x.compare(0, 7, "FORCED:") == 0 || !safe.count(x)) bad += (bad.empty() ? "" : ",") + x; return bad;
}
// ---- effective rule (derive_side --outside-writes=effective:<list>, the helper's "outsideWrites": "effective"): the own
// streams of a dump, shared by the whole-history run and the window run. at = the copy-table nodes on which an id with a
// stream of its own sits (a stored name, or a stream that starts after the dump start: lateIds, its rows from late());
// hook() gives an evaluator's Eval::ownStream over its own leaf source: whole histories, or a window [t0, t1] rebased to t0
// (the leaf source is then a WindowSource; a late stream is cut the same way, so a stream that starts inside the window
// gives the derived rows before its onset in the window, and one that starts at or before t0 holds for the whole window).
struct OwnStreams {
  const FileData *F = nullptr; const Graph *G = nullptr;
  std::unordered_map<NodeId, std::vector<uint64_t>, NodeHash> at;
  std::unordered_set<uint64_t> lateIds;
  // atOf (optional; rows read per ID): called by every worker at once, so it must be safe under concurrent calls (the
  // helper's reads only tables fixed for the run and FileData::need, which locks what it records); node n's entry of at
  // made when the hook first asks for it (false: no entry), for a
  // caller that cannot list every stored name's node before the evaluation; at is not used then
  std::function<bool(const NodeId &, std::vector<uint64_t> &)> atOf;
  // a late stream's whole-time rows (first row at its onset) and the name it was read under; err set: the node is refused with it
  std::function<std::shared_ptr<const Hist>(uint64_t, std::string &name, std::string &err)> late;
  // the streams on one node agree when their canonical rows are the same. The first stream's canonical rows are built once
  // for all the comparisons on the node, and a stream that is the same history object as the first (one stored signal read
  // under several names: the stored reader keeps one history per signal) has the same rows with no comparison. The verdict
  // is the one comparing both canonical forms for every name gives; that rebuilt both for each name (CVA6 CoreMark's clock
  // net, 2.1M rows under many stored names: about 40 s per evaluation of the node).
  struct SameAsFirst {
    const Hist &a; std::unique_ptr<Hist> ca; explicit SameAsFirst(const Hist &x) : a(x) {}
    bool operator()(const Hist &b) {
      if (&b == &a) return true;
      if (!ca) ca.reset(new Hist(canon(a, a.width(0))));
      const Hist cb = canon(b, b.width(0)); if (ca->size() != cb.size()) return false;
      for (size_t i = 0; i < cb.size(); i++) if (ca->time(i) != cb.time(i) || !ca->same(i, cb, i)) return false; return true; }
  };
  std::function<bool(const NodeId &, Eval::OwnS &)> hook(StoredFn sf, bool window, uint64_t t0, uint64_t t1) const {
    return [this, sf, window, t0, t1](const NodeId &n, Eval::OwnS &o) -> bool {
      std::vector<uint64_t> atv; const std::vector<uint64_t> *atp = nullptr;
      if (atOf) { if (!atOf(n, atv)) return false; atp = &atv; }
      else { auto it = at.find(n); if (it == at.end()) return false; atp = &it->second; }
      std::vector<std::pair<std::string, std::shared_ptr<const Hist>>> full, lt;
      auto addFull = [&](uint64_t k) { F->need({k}); auto in = F->idn.find(k); if (in == F->idn.end()) return false;
        for (auto &n0 : in->second) { std::string nm = strip_name(n0); auto h = sf(nm); if (!h) continue;
          if (h->empty() || h->time(0) != 0) { auto x = std::make_shared<Hist>(); x->push(0, X(h->empty() ? (size_t)std::max<int64_t>(G->width(n), 1) : h->width(0))); x->append(*h); h = x; }
          full.push_back({nm, h}); return true; }
        return false; };
      for (uint64_t k : *atp) if (!addFull(k) && lateIds.count(k)) {
        std::string nm, err; auto h = late ? late(k, nm, err) : nullptr; if (!err.empty() || !h) { o.refuse = err.empty() ? "stream starting after the dump start: not read" : err; return true; }
        if (window) { auto c = std::make_shared<Hist>(windowCut(*h, t0, t1)); if (c->empty()) continue; h = c; }   // no row of it in the window: the node's definition
        lt.push_back({nm, h}); }
      { auto st = F->st_at.find({n.x, n.v}); if (st != F->st_at.end()) for (uint64_t k : st->second) addFull(k); }
      if (!full.empty()) {
        SameAsFirst same0(*full[0].second);
        for (size_t i = 1; i < full.size(); i++) if (!same0(*full[i].second)) { o.refuse = "own streams on one node differ: " + full[0].first + " and " + full[i].first; return true; }
        if (!lt.empty()) { o.refuse = "a stream that starts after the dump start (" + lt[0].first + ") on a node with a whole stream (" + full[0].first + ")"; return true; }
        o.h = full[0].second; o.onset = 0; return true; }
      if (lt.empty()) return false;
      SameAsFirst sameL(*lt[0].second);
      for (size_t i = 1; i < lt.size(); i++) if (!sameL(*lt[i].second)) { o.refuse = "own streams on one node differ: " + lt[0].first + " and " + lt[i].first; return true; }
      o.h = lt[0].second; o.onset = lt[0].second->time(0); return true; };
  }
};
// node n of an evaluator over a WindowSource (window start t0): its settled rows over the window at their own times
// (t0 first), or a refusal. bits = the declared width.
inline Hist windowHist(Eval &E, const NodeId &n, size_t bits, uint64_t t0, const Words &safe) {
  const Hist &h = E.hist(n); if (h.empty()) throw Refuse("empty history");
  if (h.width(0) != bits) throw Refuse("width " + std::to_string(h.width(0)) + " vs declared " + std::to_string(bits));
  { std::string bad = notWindowSafe(E.used[n], safe); if (!bad.empty()) throw Refuse("not window-safe: " + bad); }
  Hist c = canon(h, bits), o; for (size_t i = 0; i < c.size(); i++) o.pushAt(c.time(i) + t0, c, i);
  o.shrink(); return o;
}

}  // namespace dblk
