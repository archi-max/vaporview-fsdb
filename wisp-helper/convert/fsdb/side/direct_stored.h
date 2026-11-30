// SPDX-License-Identifier: MIT
// direct_stored.h: a leaf source over the FSDB file read directly (sigread, the lazy open), for a window [t0, t1].
// For each stored input it decodes only the records from the last one that starts at or before t0 (one earlier if that is
// an inline record) up to the first one past t1 (sigread File::changes_planes), not the whole history. The history it gives
// is partial, in file time: the last row at or before t0 (the window-start value), then the rows in (t0, t1]; with the
// stored-only file's rules (WczStored): rows at one time settle to the last, values are MSB-first 0/1/x/z text at the
// declared width, and an x row at time 0 when the first row is later. Wrapped in WindowSource, the cut is the same as the
// cut of the whole history: the rows at or before t0 that are left out do not change the value at t0.
// A stored input that has rows only after t1 gives one x row at 0 (its value at t0); a stream the converter refuses gives
// the refusal (Refuse) by name.
#pragma once
#include "derive_eval.h"
#include "sigread.h"
#include "wcz_stored.h"   // threadCpuNs, g_storedCpuNs / g_storedMisses (the same stored-read counters)
#include <atomic>
#include <memory>
#include <mutex>
#include <regex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace dblk {

// the file read directly, opened once and shared by every worker's source (sigread reads are thread-safe): opened here
// from a path (derive_side), or an existing open File the caller keeps (the helper's direct open; not owned)
struct DirectFile {
  std::unique_ptr<sigread::File> own;
  sigread::File *f = nullptr;
  struct V { uint64_t id; uint32_t bits; };
  std::unordered_map<std::string, V> var;   // full name (scope.name, range removed) -> stored id
  // deferred = true: the window reads skip the per-stream rules and record the ids they read (touched); the caller then
  // applies the rules to those ids at once (File::scan over them) and, if any of them is refused, evaluates again with
  // deferred = false (each read checked first), so no answer ever uses a refused stream.
  bool deferred = false; std::mutex mu; std::unordered_set<uint64_t> touched;
  explicit DirectFile(const std::string &path, int threads = 0) {
    std::string err; own = sigread::File::open_lazy(path, err, 0, threads);
    if (!own) throw std::runtime_error("direct read of " + path + ": " + err);
    f = own.get(); names();
  }
  explicit DirectFile(sigread::File &file) : f(&file) { names(); }
 private:
  void names() {
    auto full = [&](const std::vector<std::string> &sc, const std::string &nm) {
      std::string s; for (auto &c : sc) s += c + "."; return s + drop_range(nm); };
    const auto &vs = f->vars();
    if (const sigread::Names *N = f->names()) {  // a compact open: the names are in its table (var k: slots off[k] .. off[k + 1])
      for (size_t k = 0; k < vs.size(); k++)
        for (uint64_t sl = N->off[k]; sl < N->off[k + 1]; sl++) var.emplace(full(N->path(N->node[sl]), N->str[N->leaf[sl]]), V{vs[k].id, vs[k].bits});
      return;
    }
    for (auto &v : vs) {
      var.emplace(full(v.scope, v.name), V{v.id, v.bits});
      for (auto &a : v.aliases) var.emplace(full(a.scope, a.name), V{v.id, v.bits});
    }
  }
};

inline std::atomic<uint64_t> g_directRows{0}, g_directCalls{0};
// measurement switch (WISP_DIRECT_STATS=<file>): one line per stored input read, written when the process ends:
// id bits recs b_recs k0 recs_read rows_read rows_out t0rec_rows t0rec_span check_cpu_ns read_cpu_ns text_cpu_ns
struct DirectStats {
  std::mutex mu; std::vector<std::string> lines; const char *path = getenv("WISP_DIRECT_STATS");
  ~DirectStats() { if (!path || lines.empty()) return; FILE *f = fopen(path, "w"); if (!f) return;
    fputs("id\tbits\trecs\tb_recs\tk0\trecs_read\trows_read\trows_out\tt0rec_rows\tt0rec_span\tcheck_ns\tread_ns\ttext_ns\n", f);
    for (auto &l : lines) fputs(l.c_str(), f); fclose(f); }
};
inline DirectStats g_directStats;

struct DirectStored final : LeafSource {
  DirectFile &df; uint64_t t0, t1;
  std::unordered_map<uint64_t, std::shared_ptr<const Hist>> cache; uint64_t bytes = 0;
  DirectStored(DirectFile &d, uint64_t a, uint64_t z) : df(d), t0(a), t1(z) {}
  std::shared_ptr<const Hist> hist(const std::string &name) override {
    auto it = df.var.find(name); if (it == df.var.end()) return nullptr;
    const uint64_t id = it->second.id; const uint32_t w = it->second.bits;
    auto c = cache.find(id); if (c != cache.end()) return c->second;
    const uint64_t c0 = g_storedTiming ? threadCpuNs() : 0;
    auto h = std::make_shared<Hist>(); std::string err; std::vector<uint8_t> codes; std::string val(w, 'x'); uint64_t n = 0;
    static const char kC[4] = {'0', '1', 'x', 'z'};
    const bool st = g_directStats.path != nullptr; uint64_t s0 = 0, s1 = 0, tx = 0;
    if (st && !df.deferred) { s0 = threadCpuNs(); std::string why, e2; df.f->stream_refusal(id, why, e2); s1 = threadCpuNs(); }
    const bool dfr = df.deferred; if (dfr) { std::lock_guard<std::mutex> g(df.mu); df.touched.insert(id); }
    const bool ok = df.f->changes_planes(id, t0, t1, [&](uint64_t t, const uint8_t *p, size_t len) {
      const uint64_t q0 = st ? threadCpuNs() : 0;
      sigread::codes_from_planes(p, len, w, codes); for (uint32_t j = 0; j < w; j++) val[j] = kC[codes[j] & 3]; n++;
      if (!h->empty() && h->time(h->size() - 1) == t) h->setLast(val); else h->push(t, val);
      if (st) tx += threadCpuNs() - q0; }, err, !dfr);
    if (!ok) throw Refuse("stored input " + name + ": " + err);
    if (h->empty()) { bool any = false; for (auto &r : df.f->records(id)) if (r.count) { any = true; break; } if (any) h->push(0, X(w)); }
    else if (h->time(0) != 0) h->prepend(0, X(h->width(0)));
    if (st) { const uint64_t s2 = threadCpuNs(); auto rs = df.f->records(id); size_t k0 = 0, nb = 0, nr = 0; uint64_t rows = 0;
      for (size_t k = 0; k < rs.size(); k++) { if (rs[k].kind == 'B') nb++; if (rs[k].begin <= t0) k0 = k; }
      if (k0 > 0 && rs[k0].kind != 'B') k0--;
      for (size_t k = k0; k < rs.size() && rs[k].begin <= t1; k++) { nr++; rows += rs[k].count; }
      const uint64_t r0 = rs.empty() ? 0 : rs[k0].count, sp = rs.empty() ? 0 : (k0 + 1 < rs.size() ? rs[k0 + 1].begin : rs[k0].end) - rs[k0].begin;
      char b[256]; snprintf(b, sizeof b, "%llu\t%u\t%zu\t%zu\t%zu\t%zu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\n", (unsigned long long)id, w, rs.size(), nb, k0, nr,
        (unsigned long long)rows, (unsigned long long)n, (unsigned long long)r0, (unsigned long long)sp, (unsigned long long)(s1 - s0),
        (unsigned long long)(s2 - s1 - tx), (unsigned long long)tx);
      std::lock_guard<std::mutex> g(g_directStats.mu); g_directStats.lines.push_back(b); }
    h->shrink(); bytes += h->bytes(); cache.emplace(id, h); g_directRows += n; g_directCalls++;
    if (g_storedTiming) { g_storedCpuNs += threadCpuNs() - c0; g_storedMisses++; }
    return h;
  }
  void dropCache() override { cache.clear(); bytes = 0; }
  uint64_t cachedBytes() const override { return bytes; }
};

// the dump's own second open (no port links), made once on first use and shared by the readers below that need it: the
// internal carriers planned as streams (sigread LinkOptions::carrier_streams) and/or the stored-prefix streams kept
// (LinkOptions::keep_derived). The two options add streams independently, so one open serves both readers; each reader
// keeps its own id/name tables and row cache. With named set (the carrier IDs of the planner's --carriers list and the
// prefix names), the open plans only the scopes that declare them (sigread open_named) instead of the whole file.
struct DumpOpen {
  std::string path; bool carriers, prefix; std::once_flag once; std::unique_ptr<sigread::File> f; std::string err;
  bool named = false; std::vector<uint64_t> ids; std::vector<std::string> names;   // set before the first get()
  DumpOpen(std::string p, bool c, bool pr) : path(std::move(p)), carriers(c), prefix(pr) {}
  sigread::File *get(std::string &e) {
    std::call_once(once, [&] { sigread::LinkOptions lo; lo.port_links = false; lo.full_scope = false; lo.carrier_streams = carriers; lo.keep_derived = prefix;
      if (named) { std::vector<std::pair<std::string, std::string>> fb; f = sigread::File::open_named(path, names, err, fb, 0, 1, lo, ids); }
      else f = sigread::File::open_lazy(path, err, 0, 1, lo); });
    e = err; return f.get(); }
};

// internal carriers: IDs the dump declares as not-listed items (no public name; the planner's --carriers rows). The
// converted file holds no stream for them, so a stored node on one is read here: the dump opened once, on first use, with
// the carriers planned as streams (sigread LinkOptions::carrier_streams, no port links), each stream checked with the
// converter's per-stream rules (a refused one gives its reason, refused by name), then read whole with the stored-only
// file's rules (rows at one time settle to the last, MSB-first 0/1/x/z text at the declared width). Nothing is declared in
// the output: only the names computed from these nodes gain values.
struct CarrierStreams {
  std::shared_ptr<DumpOpen> d; std::once_flag once; sigread::File *f = nullptr; std::string openErr; std::unordered_map<uint64_t, uint32_t> bits;
  std::mutex mu; struct R { std::string err; std::shared_ptr<const Hist> h; }; std::unordered_map<uint64_t, R> cache;
  size_t reads = 0, refused = 0, none = 0; uint64_t bytes = 0;
  // IDs never read as a carrier: those with a name, or that names resolve to, in the planner's list. A whole-file open plans
  // no carrier for them (the named stream holds it); an open of the carrier IDs alone may, where that name is not planned
  std::function<bool(uint64_t)> skip;
  explicit CarrierStreams(std::string p) : d(std::make_shared<DumpOpen>(std::move(p), true, false)) {}
  explicit CarrierStreams(std::shared_ptr<DumpOpen> o) : d(std::move(o)) {}
  std::shared_ptr<const Hist> rows(uint64_t id, std::string &err) {
    std::call_once(once, [&] { f = d->get(openErr);
      // on an open shared with the prefix reader (keep_derived) a reader-computed carrier is planned for its stored prefix
      // only: it is left out, as the carriers-only open refuses it, so its prefix is never read as its whole history
      std::unordered_set<uint64_t> pre; if (f && d->prefix) pre.insert(f->derived_ids().begin(), f->derived_ids().end());
      const sigread::Names *N = f ? f->names() : nullptr;   // (a named open: the names as slots)
      if (f) for (size_t k = 0; k < f->vars().size(); k++) { const auto &v = f->vars()[k]; const std::string &nm = N ? N->str[N->leaf[N->off[k]]] : v.name;
        if (nm.rfind("$carrier_id_", 0) == 0 && !pre.count(v.id) && !(skip && skip(v.id))) bits.emplace(v.id, v.bits); } });
    std::lock_guard<std::mutex> g(mu); auto c = cache.find(id); if (c != cache.end()) { err = c->second.err; return c->second.h; }
    R r; auto b = bits.find(id);
    if (!f) r.err = "internal carrier " + std::to_string(id) + ": the dump's own read failed: " + openErr;
    else if (b != bits.end()) { std::string why, e; const uint32_t w = b->second;
      if (!f->stream_refusal(id, why, e)) r.err = "internal carrier " + std::to_string(id) + ": " + e;
      else if (!why.empty()) r.err = "internal carrier stream refused: " + why;
      else { auto h = std::make_shared<Hist>(); std::vector<uint8_t> codes; std::string val(w, 'x'); static const char kC[4] = {'0', '1', 'x', 'z'};
        if (!f->changes_planes(id, 0, UINT64_MAX, [&](uint64_t t, const uint8_t *p, size_t len) {
              sigread::codes_from_planes(p, len, w, codes); for (uint32_t j = 0; j < w; j++) val[j] = kC[codes[j] & 3];
              if (!h->empty() && h->time(h->size() - 1) == t) h->setLast(val); else h->push(t, val); }, e, false))
          r.err = "internal carrier " + std::to_string(id) + ": " + e;
        else if (!h->empty()) { h->shrink(); r.h = h; bytes += h->bytes(); } } }
    if (!r.err.empty()) refused++; else if (r.h) reads++; else none++;
    cache.emplace(id, r); err = r.err; return r.h; }
};

// effective rule: the dump's streams that start after the dump start, read whole (derive_side --outside-writes=effective, the
// helper's "outsideWrites": "effective"). The plan is the plain one (no port links) with those streams planned
// (sigread LinkOptions::keep_late); each stream is first checked with the converter's per-stream rules, and its rows are
// read unchecked only when the one rule that refuses it is the late start (any other refusal is given back by name).
struct LateStreams {
  std::unique_ptr<sigread::File> f; std::unordered_map<std::string, std::pair<uint64_t, uint32_t>> var;   // full name (range removed) -> id, bits
  std::mutex mu; struct R { std::string err; std::shared_ptr<const Hist> h; }; std::unordered_map<std::string, R> cache;
  static constexpr const char *LATE = "stored history starts after the dump start (first stored change after the dump start)";
  bool open(const std::string &path, std::string &err) {
    sigread::LinkOptions lo; lo.port_links = false; lo.full_scope = false; lo.keep_late = true;
    f = sigread::File::open_lazy(path, err, 0, 1, lo); if (!f) return false;
    auto full = [](const std::vector<std::string> &sc, const std::string &nm) { std::string t; for (auto &c : sc) t += c + "."; return strip_name(t + nm); };
    for (auto &v : f->vars()) { var.emplace(full(v.scope, v.name), std::make_pair(v.id, v.bits)); for (auto &a : v.aliases) var.emplace(full(a.scope, a.name), std::make_pair(v.id, v.bits)); }
    return true; }
  // the same for the given ids only: the dump planned for the scopes that declare them (sigread open_named by value ID),
  // not the whole file (the helper's first computed request); a name outside those scopes is not found (refused by name)
  bool open(const std::string &path, std::string &err, const std::vector<uint64_t> &ids) {
    sigread::LinkOptions lo; lo.port_links = false; lo.full_scope = false; lo.keep_late = true; std::vector<std::pair<std::string, std::string>> fb;
    f = sigread::File::open_named(path, {}, err, fb, 0, 1, lo, ids); if (!f) return false;
    const sigread::Names *N = f->names(); const auto &vs = f->vars(); if (!N) { err = "named open without a names table"; return false; }
    for (size_t k = 0; k < vs.size(); k++) for (uint64_t sl = N->off[k]; sl < N->off[k + 1]; sl++) var.emplace(strip_name(N->full(sl)), std::make_pair(vs[k].id, vs[k].bits));
    return true; }
  std::shared_ptr<const Hist> rows(const std::string &name, std::string &err) {
    std::lock_guard<std::mutex> g(mu); auto c = cache.find(name); if (c != cache.end()) { err = c->second.err; return c->second.h; }
    R r; auto v = var.find(name);
    if (!f || v == var.end()) r.err = "stream starting after the dump start: " + name + " is not in the dump's own name table";
    else { std::string why, e; const uint32_t w = v->second.second;
      if (!f->stream_refusal(v->second.first, why, e)) r.err = "stream starting after the dump start: " + name + ": " + e;
      else if (why != LATE) r.err = "stream of " + name + " refused: " + (why.empty() ? std::string("it does not start after the dump start") : why);
      else { auto h = std::make_shared<Hist>(); std::vector<uint8_t> codes; std::string val(w, 'x'); static const char kC[4] = {'0', '1', 'x', 'z'};
        if (!f->changes_planes(v->second.first, 0, UINT64_MAX, [&](uint64_t t, const uint8_t *p, size_t len) {
              sigread::codes_from_planes(p, len, w, codes); for (uint32_t j = 0; j < w; j++) val[j] = kC[codes[j] & 3];
              if (!h->empty() && h->time(h->size() - 1) == t) h->setLast(val); else h->push(t, val); }, e, false))
          r.err = "stream starting after the dump start: " + name + ": " + e;
        else if (h->empty()) r.err = "stream starting after the dump start: " + name + " has no rows";
        else { h->shrink(); r.h = h; } } }
    cache.emplace(name, r); err = r.err; return r.h; }
};

// streams the dump stores only as a prefix (the planner's "reader-computed after the stored prefix" names): the stored
// prefix read from the dump itself (sigread LinkOptions::keep_derived, no port links), each stream checked with the
// converter's per-stream rules first. derive_side compares it with the node computed from its records (the prefix gate).
struct PrefixStreams {
  std::shared_ptr<DumpOpen> d; std::once_flag once; sigread::File *f = nullptr; std::string openErr;
  std::unordered_map<std::string, std::pair<uint64_t, uint32_t>> var;   // full name (range removed) -> id, bits
  std::mutex mu; struct R { std::string err; std::shared_ptr<const Hist> h; }; std::unordered_map<std::string, R> cache;
  explicit PrefixStreams(std::string p) : d(std::make_shared<DumpOpen>(std::move(p), false, true)) {}
  explicit PrefixStreams(std::shared_ptr<DumpOpen> o) : d(std::move(o)) {}
  std::shared_ptr<const Hist> rows(const std::string &name, std::string &err) {
    std::call_once(once, [&] { f = d->get(openErr); if (!f) return;
      auto full = [](const std::vector<std::string> &sc, const std::string &nm) { std::string t; for (auto &c : sc) t += c + "."; return strip_name(t + nm); };
      const sigread::Names *N = f->names(); const auto &vs = f->vars();   // (a named open: the names as slots)
      if (N) { for (size_t k = 0; k < vs.size(); k++) for (uint64_t sl = N->off[k]; sl < N->off[k + 1]; sl++) var.emplace(strip_name(N->full(sl)), std::make_pair(vs[k].id, vs[k].bits)); }
      else for (auto &v : vs) { var.emplace(full(v.scope, v.name), std::make_pair(v.id, v.bits)); for (auto &a : v.aliases) var.emplace(full(a.scope, a.name), std::make_pair(v.id, v.bits)); } });
    std::lock_guard<std::mutex> g(mu); auto c = cache.find(name); if (c != cache.end()) { err = c->second.err; return c->second.h; }
    R r; auto v = f ? var.find(name) : var.end();
    if (!f) r.err = "stored prefix of " + name + ": the dump's own read failed: " + openErr;
    else if (v == var.end()) r.err = "stored prefix of " + name + ": not in the dump's own name table";
    else { std::string why, e; const uint32_t w = v->second.second;
      if (!f->stream_refusal(v->second.first, why, e)) r.err = "stored prefix of " + name + ": " + e;
      else if (!why.empty()) r.err = "stored prefix of " + name + " refused: " + why;
      else { auto h = std::make_shared<Hist>(); std::vector<uint8_t> codes; std::string val(w, 'x'); static const char kC[4] = {'0', '1', 'x', 'z'};
        if (!f->changes_planes(v->second.first, 0, UINT64_MAX, [&](uint64_t t, const uint8_t *p, size_t len) {
              sigread::codes_from_planes(p, len, w, codes); for (uint32_t j = 0; j < w; j++) val[j] = kC[codes[j] & 3];
              if (!h->empty() && h->time(h->size() - 1) == t) h->setLast(val); else h->push(t, val); }, e, false))
          r.err = "stored prefix of " + name + ": " + e;
        else { h->shrink(); r.h = h; } } }
    cache.emplace(name, r); err = r.err; return r.h; }
};

}  // namespace dblk
