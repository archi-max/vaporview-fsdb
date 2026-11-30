// SPDX-License-Identifier: MIT
// ---- computed rows on a direct FSDB open (included by direct_source.cpp.inc, inside namespace dsrc) ----
//
// With the open statement "outsideWrites": "none" (the run wrote no design signal from outside the logic), every port
// copy the converter declares without values (reason code 2, a bit vector) gets a signal id after the stored and typed
// signals. Its values come from the dump's derivation records over the asked window only: the window run that
// derive_side --window runs (convert/fsdb/side/window_run.h, the same code), reading its stored inputs from this open's
// File (DirectFile over it: the same plan, records and per-stream verdicts as the stored rows), with the leaf scan.
// A window request with computed ids first evaluates those names over [t0, t1] (prepare); the rows are then served to
// the store's own window code as one block per name, so a computed row's answer has the stored rows' form. Each name
// that cannot be computed answers its reason by name; the stored rows are not affected.
// Kept per open, built on the first computed request: the dump's derivation block and graph, the planner's id list and
// unlinked-name list (fplan run in memory with the planner command's defaults, the inputs the side-file command gives derive_side),
// and the rule words (built in). Per request: the computed histories and input caches, inside a byte budget (the
// helper's memory room at the request); a name whose history alone passes the room is refused by name.
// Without the statement the dictionary is the one before (those names stay declared without values).
// (g_cOn, g_path, g_cDecl, g_cName: declared in direct_source.cpp.inc, before its dictionary)
static uint32_t nComputed() { return (uint32_t)g_cDecl.size(); }

// the rule words (convert/fsdb/side/proven-words.txt, window-safe-words.txt), built in by build.sh
#include "window_words.h"

// WISP_DIRECT_OPEN=named: the computed names' inputs are planned per request, by value ID, in two named plans of the dump
// (no planner pass over the whole file, no whole id list): A, a File of its own with the W2 pass's settings (port links
// off) plus the carriers as streams: its FSIDS1 rows (the id list rows of the planned scopes), refusals (the unlinked port
// copies, the late-start names) and the carrier streams; B, the named open itself grown with plan_more (this open's link
// settings and its own-stream list): the stored names and their reads. FileData reads its rows through this source (FileData::src); a request is evaluated in
// rounds until one round plans no new ID (computedPrepare).
static const char *const kNOIX = "extended ID has no qualified value index";
static const char *const kLATE = "stored history starts after the dump start (earlier values via an undecoded port link)";
struct CCtx;
struct NSrc final : dblk::IdSource {
  CCtx *c = nullptr;
  std::shared_ptr<dblk::DumpOpen> dA; sigread::File *A = nullptr; sigread::File *B = nullptr; std::unique_ptr<sigread::File> Bown;
  size_t opens = 0, planMores = 0;   // Files opened and plan_more calls made by this request's planning
  std::unordered_set<uint64_t> asked; std::string err;
  std::vector<std::string> lines; std::vector<uint64_t> lineId; std::vector<std::string> lineName;
  std::unordered_map<uint64_t, std::vector<size_t>> by; std::unordered_map<uint64_t, int64_t> w0;
  size_t grows = 0, rowsCalls = 0, widthCalls = 0; double planMs = 0;
  bool grow(const std::vector<uint64_t> &ids);
  std::string rows(const std::vector<uint64_t> &ids) override {
    rowsCalls++; if (!grow(ids)) throw dblk::Refuse("computed inputs not planned: " + err);
    std::vector<size_t> at; for (auto k : ids) { auto it = by.find(k); if (it != by.end()) at.insert(at.end(), it->second.begin(), it->second.end()); }
    std::sort(at.begin(), at.end()); at.erase(std::unique(at.begin(), at.end()), at.end());
    std::string o; for (auto i : at) { o += lines[i]; o += '\n'; } return o; }
  std::vector<int64_t> widths(const std::vector<uint64_t> &ids) override {
    widthCalls++; if (!grow(ids)) throw dblk::Refuse("computed inputs not planned: " + err);
    std::vector<int64_t> o; for (auto k : ids) { auto it = w0.find(k); o.push_back(it == w0.end() ? -1 : it->second); } return o; }
};

struct CCtx {
  const uint8_t *raw = nullptr; size_t n = 0;
  dblk::FileData F; std::unique_ptr<dblk::Graph> G; dblk::Sem sem; dblk::Words allow, safe;
  std::set<std::string> und;                                     // the planner's unlinked port copies (strip_name)
  std::unordered_map<std::string, std::set<uint64_t>> nameIds; std::unordered_map<std::string, uint64_t> name2id;
  std::vector<uint64_t> undIdent;   // the planner's unlinked names' own value ids
  std::unordered_set<std::string> scanned;   // names nameScan was asked for (found or not)
  bool absentWhole = false; std::unordered_set<std::string> absentAsked;   // absentAll / absentFor
  std::unordered_map<uint64_t, dblk::NodeId> t0k;
  std::unordered_set<uint64_t> noIdx; std::unordered_map<uint64_t, dblk::NodeId> t1k;   // the no-index recipe route (g_cRoutes): as derive_side --noindex-recipe
  std::map<std::string, std::pair<long long, long long>> absent; std::unordered_map<std::string, uint32_t> absentType;
  std::unique_ptr<dblk::DirectFile> df;
  std::unique_ptr<dblk::CarrierStreams> carriers;   // internal carriers read by ID from the dump (as derive_side's write run)
  // the effective rule (outsideWrites "effective"): the own-stream marks of listed copies with no stream, the own streams
  // (stored names of this open, late-start streams read from the dump), the late-start names
  std::unordered_map<dblk::NodeId, std::string, dblk::NodeHash> forcedNode; dblk::OwnStreams own; dblk::LateStreams lateS; std::set<std::string> lateNames;
  uint64_t forceAnnotDirs = 0;
  double buildMs = 0;
  // named open only: the source of FileData's rows, the late-start streams opened for the planned late ids, the IDs asked
  // through FileData::need so far (touch), the round counts of the last request
  std::unique_ptr<NSrc> ns; std::unique_ptr<dblk::LateStreams> lateN; std::set<uint64_t> lateOpened; std::unordered_set<uint64_t> touch;
  std::set<uint64_t> xbound;   // instances a round could not bind (Graph::xgaps), bound when the next round's graph is made
  bool routes = true; size_t rounds = 0; std::unordered_map<std::string, uint64_t> seedOf;   // (asked name key -> its own value id, from the open's refusals)
  ~CCtx() { if (raw) munmap((void *)raw, n); }
};
static std::unique_ptr<CCtx> g_cx;
static std::string g_cxErr;                // why no name of this file is computed ("" = none, or not built yet)
static double g_cxMs = 0;
// the last prepared window: per computed k, its rows (one block) or its reason
struct CRow { bool on = false, ok = false; std::string err; SrcRows rows; uint64_t nNorm = 0, tLast = UINT64_MAX; size_t n = 0; std::string sha; };
static std::vector<CRow> g_crow;
static std::vector<uint32_t> g_cTouched;   // the rows the last prepared window set: only these are reset (not every candidate)
static const char *staleRed() { const char *r = getenv("WISP_TEST_COMPUTED_STALE"); return r ? r : ""; }   // test only: planted reds
static void computedReset() { if (!strcmp(staleRed(), "rows")) return; for (uint32_t k : g_cTouched) if (k < g_crow.size()) g_crow[k] = CRow(); g_cTouched.clear(); }
static uint64_t g_cw0 = 0, g_cw1 = 0;
// the window run of this open, kept across requests: its workers (and their caches) serve the next request over the same
// window with the same thread count, and the leaf streams it checked are not scanned again (dropped at close)
static std::unique_ptr<dblk::WindowInputs> g_cwi; static std::unique_ptr<dblk::WindowRun> g_crun;
static void computedRunDrop() { g_crun.reset(); g_cwi.reset(); }
static struct { uint64_t requests = 0, names = 0, ok = 0, refused = 0; double lastMs = 0, lastParseMs = 0; size_t drops = 0; uint64_t rows = 0, reused = 0, leafScanned = 0, releases = 0; bool ownFromOpen = false; } g_cst;

static void computedClose() { g_cOn = false; g_cEff = false; g_cRoutes = true; g_cDecl.clear(); g_cName.clear(); computedRunDrop(); g_cx.reset(); g_cxErr.clear(); g_cxMs = 0; g_crow.clear(); g_cTouched.clear(); g_cst = {}; }

// a declaration's scope path, dotted (the open's names table)
static std::string declScope(const sigread::wczform::Decl &d) { std::string s; for (auto &c : g_N->path(d.node)) s += (s.empty() ? "" : ".") + c; return s; }

// derive_side's name key (dblk::strip_name: no backslashes or spaces, no trailing [msb:lsb]) without a regex per name;
// WISP_TEST_STRIP_CHECK=1 (test only) compares every name with dblk::strip_name and counts the differences in stats
// (computed.stripMismatches)
static uint64_t g_stripBad = 0;
static size_t rangeTail(const std::string &s) {   // where a trailing [-?d+:-?d+] starts, or npos
  size_t i = s.size(); if (i < 5 || s[i - 1] != ']') return std::string::npos; i--;
  auto digits = [&](size_t &j) { size_t n = 0; while (j > 0 && s[j - 1] >= '0' && s[j - 1] <= '9') { j--; n++; } return n > 0; };
  if (!digits(i)) return std::string::npos; if (i > 0 && s[i - 1] == '-') i--;
  if (i == 0 || s[i - 1] != ':') return std::string::npos; i--;
  if (!digits(i)) return std::string::npos; if (i > 0 && s[i - 1] == '-') i--;
  if (i == 0 || s[i - 1] != '[') return std::string::npos; return i - 1;
}
static std::string dropRange(std::string s) { const size_t c = rangeTail(s); if (c != std::string::npos) s.resize(c); return s; }
static std::string nameKey(const std::string &n) {
  std::string o; o.reserve(n.size()); for (char ch : n) if (ch != '\\' && ch != ' ') o += ch;
  o = dropRange(std::move(o));
  static const bool chk = getenv("WISP_TEST_STRIP_CHECK") != nullptr;
  if (chk && o != dblk::strip_name(n)) g_stripBad++;
  return o;
}
// at open (from buildDict): the computed candidates, in the converter's refused order. Only their declarations are listed
// here; a candidate's name (as derive_side lists it) and its row state are made on the first request that asks for it
// (computedName, computedPrepare), so an open whose client asks for no computed name pays nothing more for them
static void computedNames() {
  g_cDecl.clear(); g_cName.clear(); g_crow.clear(); g_cTouched.clear();
  if (!g_cOn) return;
  std::set<std::string> askKeys; if (g_named) for (auto &a : g_namedAsk) askKeys.insert(nameKey(a));
  for (uint32_t k = 0; k < g_decl.refused.size(); k++) {
    const auto &r = g_decl.refused[k];
    // the effective rule: a name whose stream starts after the dump start is a candidate too (its derived prefix, then its stream)
    const bool late = g_cEff && r.code == 7 && r.reason == "stored history starts after the dump start (earlier values via an undecoded port link)";
    if ((r.code != 2 && !late) || r.state != 1 || r.type != 0) continue;
    if (g_named) {   // a named open: only the asked names (the anchor's scopes declare others)
      std::string p = declScope(r.decl); p += (p.empty() ? "" : ".") + g_N->str[r.decl.leaf]; const std::string key = nameKey(p);
      if (!askKeys.count(key)) continue; }
    g_cDecl.push_back(k);
  }
}
// computed candidate k's name as derive_side lists it (its name key: strip_name of its dotted path), made once
static const std::string &computedName(uint32_t k) {
  if (g_cName.size() != g_cDecl.size()) g_cName.assign(g_cDecl.size(), std::string());
  std::string &nm = g_cName[k];
  if (nm.empty()) { const auto &d = g_decl.refused[g_cDecl[k]].decl; std::string p = declScope(d); p += (p.empty() ? "" : ".") + g_N->str[d.leaf]; nm = nameKey(p); }
  return nm;
}

static double crss() {  // this process's resident bytes less file-backed ones (as the helper's bounds count them)
  FILE *f = fopen("/proc/self/statm", "r"); if (!f) return 0;
  unsigned long size = 0, res = 0, shared = 0; const int n = fscanf(f, "%lu %lu %lu", &size, &res, &shared); fclose(f);
  return n == 3 ? (double)(res > shared ? res - shared : 0) * (double)sysconf(_SC_PAGESIZE) : 0;
}
static std::string mib(double b) { return std::to_string((long long)(b / 1048576.0)); }
// The WISP_TEST_COMPUTED_* hooks are for the helper's own tests only (as WISP_TEST_MAX_ROWS). Each can only refuse or
// narrow (a planted failure, a narrower prepared window, a lower kept-rows bound) or write the answers it gives; none
// widens what a request may use.
// WISP_TEST_COMPUTED_THROW=build|run throws inside the build / the window run (build-alloc|run-alloc: out of memory)
// WISP_TEST_COMPUTED_ROUTES_OFF=1 builds without the three routes while the open asks for them (a planted red for the routes test)
// WISP_TEST_COMPUTED_REFUSE_ID=<signal id> refuses that computed name in its evaluation, as a rule refusal is raised there
// WISP_TEST_COMPUTED_NORECIPE_ID=<signal id> answers that computed name as one the planner gives no recipe for
// WISP_TEST_COMPUTED_WHOLE=1 fails the whole window request when one of its computed names is refused (a planted red: the
// failure-isolation test must catch it)
static int64_t testId(const char *name) { const char *v = getenv(name); return v && *v ? (int64_t)strtoll(v, nullptr, 10) : -1; }
static void plantedThrow(const char *where) {
  if (const char *t = getenv("WISP_TEST_COMPUTED_THROW")) {
    if (!strcmp(t, where)) throw std::runtime_error(std::string("planted test failure (") + where + ")");
    if (!strncmp(t, where, strlen(where)) && !strcmp(t + strlen(where), "-alloc")) throw std::bad_alloc();
  }
}

// name -> ids (name2id: the first id in the id list's order, nameIds: every id) for the names in want only, in one pass
// over the id list. A name without a backslash or a space is its own key less a trailing range, so most names are matched
// as a view (no copy); the others go through nameKey. Names asked once stay (scanned), so a later request's names that
// were asked before cost nothing.
static void nameScan(CCtx &c, const std::set<std::string> &want) {
  std::unordered_set<std::string_view> w; for (auto &nm : want) if (!c.scanned.count(nm)) w.insert(std::string_view(nm));
  if (w.empty()) return;
  for (auto k : c.F.idOrder) { auto in = c.F.idn.find(k); if (in == c.F.idn.end()) continue;
    for (auto &nm : in->second) {
      std::string_view v(nm); std::string slow;
      if (nm.find_first_of("\\ ") == std::string::npos) { const size_t r = rangeTail(nm); if (r != std::string::npos) v = v.substr(0, r); }
      else { slow = nameKey(nm); v = std::string_view(slow); }
      auto h = w.find(v); if (h == w.end()) continue;
      const std::string sn(v); c.name2id.emplace(sn, k); c.nameIds[sn].insert(k); } }
  for (auto &x : w) c.scanned.insert(std::string(x));
}

// the names the converted file declares without values (its WCZ dictionary: this open's refused declarations), as
// "scope.leaf" with the leaf's range dropped, first declaration first. absentAll: every one (the own-stream marks of
// shared stored nodes ask for names of any id); absentFor: only the asked names, by one pass that builds a scope string
// only for a declaration whose leaf matches
static void absentPut(CCtx &c, const sigread::wczform::Undeclared &r, std::string nm) {
  c.absent.emplace(nm, std::make_pair((long long)r.decl.msb, (long long)r.decl.lsb)); c.absentType.emplace(std::move(nm), (uint32_t)r.type); }
static void absentAll(CCtx &c) {
  if (c.absentWhole) return; c.absentWhole = true;
  for (auto &r : g_decl.refused) { std::string nm = declScope(r.decl); nm += "." + dropRange(g_N->str[r.decl.leaf]); absentPut(c, r, std::move(nm)); }
}
static void absentFor(CCtx &c, const std::vector<std::string> &names) {
  if (c.absentWhole) return;
  std::unordered_map<std::string, std::vector<std::string>> byLeaf;   // leaf (range dropped) -> the asked names ending in ".leaf"
  for (auto &nm : names) { if (c.absentAsked.count(nm)) continue; c.absentAsked.insert(nm); const size_t d = nm.rfind('.'); if (d != std::string::npos) byLeaf[nm.substr(d + 1)].push_back(nm); }
  if (byLeaf.empty()) return;
  for (auto &r : g_decl.refused) {
    auto b = byLeaf.find(dropRange(g_N->str[r.decl.leaf])); if (b == byLeaf.end()) continue;
    std::string nm = declScope(r.decl); nm += "." + b->first;
    for (auto &w : b->second) if (w == nm) { absentPut(c, r, std::move(nm)); break; }
  }
}
// derive_side's stored-name test (the name, as nameKey makes it, is a name of this open's DirectFile), without a new
// string per name
static bool storedKey(const CCtx &c, const std::string &n, std::string &buf) {
  buf.clear(); for (char ch : n) if (ch != '\\' && ch != ' ') buf += ch;
  const size_t r = rangeTail(buf); if (r != std::string::npos) buf.resize(r);
  return c.df->var.count(buf) > 0;
}

// named open: plan ids (new ones only) into both named plans, then the source's row index, the stored names (DirectFile
// over B) and the carriers (CarrierStreams over A) again
bool NSrc::grow(const std::vector<uint64_t> &ids) {
  if (!err.empty()) return false;
  std::vector<uint64_t> nw; for (auto k : ids) if (asked.insert(k).second) nw.push_back(k);
  if (nw.empty()) return true;
  const auto t0 = std::chrono::steady_clock::now(); grows++;
  // the two views are separate Files: the links-off plan runs on its own thread while the links-on plan runs here
  // (WISP_NAMED_SERIAL=1: one after the other)
  const bool first = !A; if (first) for (uint64_t i : namedAnchor()) if (asked.insert(i).second) nw.push_back(i);   // (empty unless WISP_NAMED_ANCHOR_IDS)
  std::string eA, eB; std::vector<std::pair<std::string, std::string>> fbA, fbB; bool okA = true, okB = true;
  auto tA = t0, tB = t0;
  auto planA = [&] {
    if (first) {
      sigread::LinkOptions la; la.port_links = false; la.full_scope = false; la.carrier_streams = true;
      dA = std::make_shared<dblk::DumpOpen>(g_path, true, false);
      std::call_once(dA->once, [&] { dA->f = sigread::File::open_named(g_path, {}, dA->err, fbA, 0, (int)workThreads(), la, nw); });
      A = dA->f.get(); okA = A != nullptr; if (!okA) eA = dA->err;
    } else okA = A->plan_more(nw, {}, eA, fbA);
    tA = std::chrono::steady_clock::now(); };
  // the links-on view is the request's own named open (opened with carrier streams): the inputs are planned into it
  const bool intoOpen = g_named && g_file && g_lo.carrier_streams && !getenv("WISP_TEST_NAMED_OWN_B");
  auto planB = [&] {
    if (first && !intoOpen) {
      sigread::LinkOptions lb = g_lo; lb.carrier_streams = true;
      Bown = sigread::File::open_named(g_path, {}, eB, fbB, 0, (int)workThreads(), lb, nw); B = Bown.get(); okB = B != nullptr;
    } else { if (first) B = g_file.get(); if (B == g_file.get()) verifyQuiesce(); okB = B->plan_more(nw, {}, eB, fbB); }
    tB = std::chrono::steady_clock::now(); };
  if (first) opens += intoOpen ? 1 : 2; else planMores++;
  if (!(first && !intoOpen)) planMores++;
  if (getenv("WISP_NAMED_SERIAL")) { planA(); planB(); }
  else { std::thread ta; try { ta = std::thread(planA); } catch (const std::system_error &) { planA(); } planB(); if (ta.joinable()) ta.join(); }
  if (!okA) { err = "links-off plan: " + eA; return false; }
  if (!okB) { err = "plan: " + eB; return false; }
  tB = std::max(tA, tB);
  // FSIDS1 rows of A (the carriers' own rows left out: the W2 pass lists no carrier)
  lines.clear(); lineId.clear(); lineName.clear(); by.clear(); w0.clear();
  { const std::string &t = A->ids_text(); size_t a = 0;
    while (a < t.size()) { size_t b = t.find('\n', a); if (b == std::string::npos) b = t.size();
      if (b > a && t[a] != '#') { std::string l = t.substr(a, b - a); std::vector<std::string> cc; { size_t x = 0; while (true) { size_t y = l.find('\t', x); cc.push_back(l.substr(x, y == std::string::npos ? std::string::npos : y - x)); if (y == std::string::npos) break; x = y + 1; } }
        if (cc.size() >= 8 && cc[7].find("$carrier_id_") == std::string::npos) {
          const uint64_t k = std::stoull(cc[1]), r = std::stoull(cc[2]); const size_t i = lines.size();
          lines.push_back(std::move(l)); lineId.push_back(k); lineName.push_back(cc[7]); by[k].push_back(i); w0.emplace(k, std::stoll(cc[4]));
          if (r != k && r != 0) by[r].push_back(i); } }
      a = b + 1; } }
  // stored names (this open's link settings) and the carriers
  if (!c->df) c->df.reset(new dblk::DirectFile(*B)); else { dblk::DirectFile tmp(*B); c->df->var.swap(tmp.var); }
  if (!c->carriers) c->carriers.reset(new dblk::CarrierStreams(dA));
  { dblk::CarrierStreams &cs = *c->carriers; std::call_once(cs.once, [] {});
    std::lock_guard<std::mutex> g(cs.mu); cs.f = A; cs.bits.clear();
    const sigread::Names *N = A->names(); const auto &vs = A->vars();
    for (size_t k = 0; k < vs.size(); k++) { const std::string &lf = N ? N->str[N->leaf[N->off[k]]] : vs[k].name; if (lf.rfind("$carrier_id_", 0) == 0) cs.bits.emplace(vs[k].id, vs[k].bits); }
    for (auto it = cs.cache.begin(); it != cs.cache.end();) { if (!it->second.h && it->second.err.empty()) it = cs.cache.erase(it); else ++it; } }
  const auto t9 = std::chrono::steady_clock::now(); planMs += std::chrono::duration<double, std::milli>(t9 - t0).count();
  if (getenv("WISP_NAMED_STATS")) { auto ms = [](std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    fprintf(stderr, "named grow %zu: %zu new ids; links-off %s ends at %.0f ms, links-on plan_more ends at %.0f ms (%s), tables %.0f ms\n", grows, nw.size(), first ? "open" : "plan_more", ms(t0, tA), ms(t0, tB), getenv("WISP_NAMED_SERIAL") ? "one after the other" : "in parallel", ms(tB, t9)); }
  return true;
}

// named open, at the start of each round: the tables computedBuild makes from the W2 pass, from the planned scopes. FileData
// keeps the rows read so far (rounds only add); the own-stream list's ids and the ids of the shared stored nodes that the
// last round touched are read first, so the marks see them whole.
// the t0 ids FileData places on a node (t0at: sorted by node, table order within one)
static std::vector<uint64_t> t0ids(const dblk::FileData &F, const dblk::NodeId &n) {
  std::vector<uint64_t> ks; const auto key = std::make_pair(n.x, n.v);
  for (auto a = std::lower_bound(F.t0at.begin(), F.t0at.end(), std::make_pair(key, uint64_t(0)), [](const std::pair<std::pair<uint64_t, uint64_t>, uint64_t> &p, const std::pair<std::pair<uint64_t, uint64_t>, uint64_t> &q) { return p.first < q.first; });
       a != F.t0at.end() && a->first == key; ++a) ks.push_back(a->second);
  return ks; }
static void namedDerive(CCtx &c) {
  NSrc &s = *c.ns;
  if (g_cEff) c.F.need(s.B->own_streams());
  { std::vector<uint64_t> sh; for (auto &x : c.F.st_at) if (x.second.size() > 1) { bool t = false; for (auto k : x.second) t = t || c.touch.count(k); if (t) sh.insert(sh.end(), x.second.begin(), x.second.end()); }
    if (!sh.empty()) c.F.need(sh); }
  // unlinked port copies and late-start names: A's refusals, as the W2 pass's (port links off)
  c.und.clear(); c.undIdent.clear(); c.lateNames.clear();
  for (auto &r : s.A->refusals()) {
    if (r.reason == "duplicate full name" || r.full_name.find('.') == std::string::npos) continue;
    const bool noix = !r.is_string && r.nonbit != 1 && r.nonbit != 2 && r.reason == kNOIX, late = g_cEff && r.reason == kLATE;
    if (!noix && !late) continue;
    std::string sk = nameKey(r.full_name); if (late) c.lateNames.insert(sk); c.und.insert(std::move(sk)); c.undIdent.push_back(r.id); }
  // name -> ids over the planned rows, ids in their first row's order (as nameScan over the whole list)
  c.nameIds.clear(); c.name2id.clear();
  { std::vector<uint64_t> order; std::unordered_map<uint64_t, std::vector<size_t>> rowsOf;
    for (size_t i = 0; i < s.lines.size(); i++) { auto &v = rowsOf[s.lineId[i]]; if (v.empty()) order.push_back(s.lineId[i]); v.push_back(i); }
    for (auto k : order) for (auto i : rowsOf[k]) { const std::string sk = nameKey(s.lineName[i]); c.name2id.emplace(sk, k); c.nameIds[sk].insert(k); } }
  // routes
  c.noIdx.clear(); c.t1k.clear(); c.G.reset(new dblk::Graph(c.F, false));
  if (c.routes) {
    for (uint64_t k : c.undIdent) c.noIdx.insert(k);
    for (auto &t : c.F.B.t1) if (c.noIdx.count(t.k)) c.t1k.emplace(t.k, dblk::NodeId{t.x, t.v});
    c.G->noIndex = &c.noIdx;
    for (auto &t : c.F.B.t2) c.G->t2at[{t.x, t.v}].push_back(t.k);
    c.G->useT2 = true; }
  for (auto x : c.xbound) c.G->bindX(x);
  // declared without values: the open's own refusals, then B's (the planned scopes)
  c.absent.clear(); c.absentType.clear(); c.absentWhole = true;
  for (auto &r : g_decl.refused) { std::string nm = declScope(r.decl); nm += "." + dropRange(g_N->str[r.decl.leaf]); absentPut(c, r, std::move(nm)); }
  { sigread::wczform::Declarations dB; std::string e; sigread::Names *NB = s.B->names_mut();
    if (NB && sigread::wczform::declarations(*s.B, *NB, dB, e))
      for (auto &r : dB.refused) { std::string sc; for (auto &x : NB->path(r.decl.node)) sc += (sc.empty() ? "" : ".") + x; absentPut(c, r, sc + "." + dropRange(NB->str[r.decl.leaf])); } }
  if (!g_cEff) return;
  // the effective rule (as computedBuild's), over the planned scopes
  std::unordered_set<uint64_t> lateIds; for (auto &nm : c.lateNames) { auto a = c.nameIds.find(nm); if (a != c.nameIds.end() && a->second.size() == 1) lateIds.insert(*a->second.begin()); }
  CCtx *cp = &c;
  auto stored = [cp](uint64_t k) { std::string kb; auto in = cp->F.idn.find(k); if (in != cp->F.idn.end()) for (auto &nm : in->second) if (storedKey(*cp, nm, kb)) return true; return false; };
  std::unordered_map<uint64_t, std::string> listed;
  for (uint64_t id : s.B->own_streams()) { if (stored(id) || lateIds.count(id)) continue; auto in = c.F.idn.find(id); listed.emplace(id, in != c.F.idn.end() && !in->second.empty() ? dblk::strip_name(in->second[0]) : "id " + std::to_string(id)); }
  c.forcedNode.clear();
  dblk::ownStreamMarks(c.F, listed, c.t0k, [&](const std::string &nm) { return c.absent.count(nm) > 0; }, [&](const std::string &nm) { return c.df->var.count(nm) > 0; }, nullptr, c.t1k, c.forcedNode);
  if (c.routes) {
    std::vector<uint64_t> kept; std::string kb;
    for (uint64_t k : c.noIdx) { bool st = false;
      auto in = c.F.idn.find(k); if (in != c.F.idn.end()) { for (auto &nm : in->second) if (storedKey(c, nm, kb)) { st = true; break; } }
      else { auto b = s.by.find(k); if (b != s.by.end()) for (auto i : b->second) if (s.lineId[i] == k && storedKey(c, s.lineName[i], kb)) { st = true; break; } }
      if (st) kept.push_back(k); }
    for (uint64_t k : kept) c.noIdx.erase(k);
    for (auto &p : listed) { if (!c.noIdx.count(p.first)) continue; auto s1 = c.t1k.find(p.first); if (s1 == c.t1k.end()) continue;
      c.forcedNode.emplace(s1->second, p.second + " [no-index stored node: the route computes it from its records]"); }
  }
  c.own = dblk::OwnStreams(); c.own.F = &c.F; c.own.G = c.G.get(); c.own.lateIds = lateIds;
  c.own.atOf = [cp, stored](const dblk::NodeId &n, std::vector<uint64_t> &out) {
    const std::vector<uint64_t> ks = t0ids(cp->F, n); if (ks.empty()) return false; cp->F.need(ks);
    for (auto k : ks) if ((stored(k) || cp->own.lateIds.count(k)) && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
    return !out.empty(); };
  { std::set<uint64_t> want(lateIds.begin(), lateIds.end());
    if (!want.empty() && want != c.lateOpened) { std::string e3; c.lateN.reset(new dblk::LateStreams()); if (!c.lateN->open(g_path, e3, std::vector<uint64_t>(want.begin(), want.end()))) c.lateN.reset(); c.lateOpened = want; } }
  c.own.late = [cp](uint64_t k, std::string &nm, std::string &err) -> std::shared_ptr<const dblk::Hist> {
    auto in = cp->F.idn.find(k); if (in != cp->F.idn.end()) for (auto &n0 : in->second) { std::string s0 = nameKey(n0); if (cp->lateNames.count(s0)) { nm = s0; break; } }
    if (!cp->lateN) { err = "stream starting after the dump start: " + nm + " is not in the dump's own name table"; return nullptr; }
    return cp->lateN->rows(nm, err); };
}

// named open, before the rounds: the asked names' cones walked over the derivation records alone (no values), FileData
// frozen, so every id and instance the walk meets without rows is a gap of one pass; the gaps of a pass are planned at
// once and the walk runs again on the new tables, until a pass meets none (at most 32). The rounds then find what the walk
// cannot see (root operands, the evaluator's own reads); the walk only plans earlier, it decides nothing.
static void namedWalk(CCtx &c, const std::vector<std::string> &names, size_t &passes, size_t &nodes) {
  for (passes = 0; passes < 32;) {
    passes++; c.F.gaps.clear(); c.G->xgaps.clear(); c.F.frozen = true;
    std::unordered_set<dblk::NodeId, dblk::NodeHash> seen; std::vector<dblk::NodeId> st;
    for (auto &nm : names) { auto a = c.name2id.find(nm); if (a == c.name2id.end()) continue;
      auto t = c.t0k.find(a->second); if (t != c.t0k.end()) st.push_back(t->second);
      auto s1 = c.t1k.find(a->second); if (s1 != c.t1k.end()) st.push_back(s1->second); }
    try {
      while (!st.empty() && seen.size() < (size_t)4000000) {
        const dblk::NodeId n = st.back(); st.pop_back(); if (!seen.insert(n).second) continue;
        { auto a = t0ids(c.F, n); if (!a.empty()) c.F.need(a); }
        { auto b = c.F.st_at.find({n.x, n.v}); if (b != c.F.st_at.end()) c.F.need(b->second); }
        const auto d = c.G->define(n);
        if (d.k == dblk::Graph::Def::STORED) { c.F.need(d.ids); continue; }
        if (d.k == dblk::Graph::Def::ALIAS) { st.push_back(d.alias); continue; }
        if (d.k == dblk::Graph::Def::RECS) for (auto *r : d.recs) for (auto &m : c.G->args_of(n.x, *r)) st.push_back(m);
        if (d.k == dblk::Graph::Def::ROOT && d.root) for (auto &o : d.root->ops) if (!o.empty()) st.push_back(dblk::NodeId{n.x, o[0] & 0x7fffffffu});   // (as Eval::rootHist)
      }
    } catch (...) { c.F.frozen = false; throw; }
    c.F.frozen = false; nodes = seen.size();
    std::vector<uint64_t> gap(c.F.gaps.begin(), c.F.gaps.end());
    for (auto x : c.G->xgaps) { c.xbound.insert(x); auto r = c.G->xrows.find(x); if (r != c.G->xrows.end()) for (auto &e : r->second) if (e.hasK) gap.push_back(e.k); }
    if (gap.empty()) break;
    const size_t b0 = c.ns->asked.size(); c.F.need(gap); namedDerive(c);
    if (c.ns->asked.size() == b0 && c.G->xgaps.empty()) break;
  }
}

// the per-open part, on first use. room = the bytes this request may use (< 0: no bound). Its memory is checked before
// it is built: an estimate of 3,000 bytes per declared name + 2 bytes per dump byte for the planner passes, derivation
// records, graph and maps (the build's peak over the open, measured 2026-11-29: NVDLA 4.3 GB for 1.45M names, 3.0 kB a
// name; Earl Grey 1.9 GB for 0.71M, 2.7 kB). A build that does not fit refuses the computed names of this request by name and
// is tried again by a later request (its room may be larger); a build that fails refuses them for the rest of the open.
static bool computedBuild(std::string &why, double room) {
  if (g_cx) return true;
  if (!g_cxErr.empty()) { why = g_cxErr; return false; }
  const auto t0 = std::chrono::steady_clock::now();
  auto fail = [&](const std::string &w) { g_cxErr = w; why = w; return false; };
  struct stat fsb; const double fileBytes = stat(g_path.c_str(), &fsb) == 0 ? (double)fsb.st_size : 0;
  const double est = 3000.0 * (double)(g_file->vars().size() + g_decl.refused.size() + g_decl.typed.size()) + 2.0 * fileBytes;
  if (room >= 0 && est > room) { why = "computed names need about " + mib(est) + " MiB for this file's derivation records and planner tables (an estimate), over this request's memory room (" + mib(room) + " MiB; the helper's memory bound)"; return false; }
  try {
  plantedThrow("build");
  std::unique_ptr<CCtx> c(new CCtx);
  { const int fd = ::open(g_path.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) return fail("the dump cannot be read again for its derivation records");
    struct stat sb; if (fstat(fd, &sb) != 0) { ::close(fd); return fail("the dump cannot be read again for its derivation records"); }
    void *m = mmap(nullptr, (size_t)sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0); ::close(fd);
    if (m == MAP_FAILED) return fail("the dump cannot be mapped for its derivation records");
    c->raw = (const uint8_t *)m; c->n = (size_t)sb.st_size; }
  // (the effective rule: force-status directories are a force-annotation gap, the values follow what the dump records)
  { const std::string w = dblk::forceStatusRefusal(c->raw, c->n, g_cEff ? &c->forceAnnotDirs : nullptr); if (!w.empty()) return fail(w); }
  const bool routes = g_cRoutes && !getenv("WISP_TEST_COMPUTED_ROUTES_OFF");
  try { c->F.B = dblk::read(c->raw, c->n); } catch (const std::exception &e) { return fail(std::string("derivation block not readable: ") + e.what()); }
  if (!c->F.B.present) return fail("no derivation block");
  if (!dblk::proven_release(c->F.B.ver)) return fail("derivation block version '" + c->F.B.ver + "' is not the proven writer release");
  if (g_named) {   // named open: no planner pass here; the rows are read per ID from the named plans (NSrc), per request
    c->routes = routes; c->ns.reset(new NSrc()); c->ns->c = c.get(); c->F.src = c->ns.get(); c->F.touch = &c->touch;
    { std::istringstream in; dblk::load(c->F, in); }
    for (auto &t : c->F.B.t0) c->t0k.emplace(t.k, dblk::NodeId{t.x, t.v});
    for (auto &r : g_file->refusals()) c->seedOf.emplace(nameKey(r.full_name), r.id);
    c->sem.strict = true; if (getenv("WISP_TEST_COMPUTED_LENIENT")) c->sem.strict = false;
    c->allow = dblk::readWordsText(kProvenWords); c->safe = dblk::readWordsText(kWindowSafeWords);
    c->buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    g_cxMs = c->buildMs; g_cx = std::move(c);
    return true;
  }
  // the planner's id list and unlinked names, as the planner command gives them to derive_side (its defaults)
  fplan::Options o; o.dump_off = true; o.skip_dirs = true; o.ids = true; o.emit_text = false; o.emit_struct = true; o.crc = false; o.threads = (int)workThreads();
  fplan::Result res; std::string perr;
  if (!fplan::build(c->raw, c->n, o, res, perr)) return fail("the planner refuses the file for computed names: " + perr);
  { std::istringstream in(res.ids); dblk::load(c->F, in); }
  res.ids.clear(); res.ids.shrink_to_fit(); res.sp = fplan::StructPlan();
  for (auto &r : res.refusals) {
    if (r.reason == "duplicate full name" || r.scope.empty() || r.name.empty()) continue;
    const std::string why2 = r.is_string ? "string: decoder pending" : r.nonbit == 1 ? "real: decoder pending" : r.nonbit == 2 ? "event: not stored in WCZ v1" : r.reason == "extended ID has no qualified value index" ? (res.link_reason.count(r.ident) ? res.link_reason.at(r.ident) : std::string("port copy: values not linked yet")) : r.reason;
    const bool late = g_cEff && r.reason == "stored history starts after the dump start (earlier values via an undecoded port link)";
    if (why2 != "port copy: values not linked yet" && !late) continue;
    std::string nm; for (auto &x : r.scope) nm += (nm.empty() ? "" : ".") + x; nm += (nm.empty() ? "" : ".") + r.name;
    std::string sk = nameKey(nm); if (late) c->lateNames.insert(sk); c->und.insert(std::move(sk));
    c->undIdent.push_back(r.ident);   // (its own value id: the no-index route set, with no name -> id map)
  }
  c->G.reset(new dblk::Graph(c->F, false));
  nameScan(*c, c->lateNames);   // name -> ids for the late-start names here; the asked names per request (computedPrepare)
  for (auto &t : c->F.B.t0) c->t0k.emplace(t.k, dblk::NodeId{t.x, t.v});
  if (routes) {   // the no-index recipe and third-table routes, as derive_side --noindex-recipe --third-table (the converter's default)
    for (uint64_t k : c->undIdent) if (c->F.idn.count(k)) c->noIdx.insert(k);   // (an unlinked name's own id, as listed)
    for (auto &t : c->F.B.t1) if (c->noIdx.count(t.k)) c->t1k.emplace(t.k, dblk::NodeId{t.x, t.v});
    c->G->noIndex = &c->noIdx;
    for (auto &t : c->F.B.t2) c->G->t2at[{t.x, t.v}].push_back(t.k);
    c->G->useT2 = true;
  }
  // the names the converted file declares without values (its WCZ dictionary: this open's refused declarations)
  // (filled per asked name by absentFor, or whole by absentAll when the marks need it; not here)
  c->sem.strict = true;   // the converter's semantics (derive_side): nonzero block constants, z inputs and part-select ranges as it rules them
  if (getenv("WISP_TEST_COMPUTED_LENIENT")) c->sem.strict = false;   // test only: the planted red (the helper before this rule)
  c->allow = dblk::readWordsText(kProvenWords); c->safe = dblk::readWordsText(kWindowSafeWords);
  c->df.reset(new dblk::DirectFile(*g_file)); c->carriers.reset(new dblk::CarrierStreams(g_path));
  if (g_cEff) {   // the effective rule, as derive_side --outside-writes=effective:<list> (the list from the planner's port-link pass)
    // the list from the open's plan (same link settings; sigread LinkOptions::own_streams), else from a pass of its own
    fplan::Result r2;
    if (g_lo.own_streams) { r2.own_streams = g_file->own_streams(); g_cst.ownFromOpen = true; }
    else {
    fplan::Options o2; o2.dump_off = true; o2.skip_dirs = true; o2.allow_partial = true; o2.port_links = true; o2.full_scope = true; o2.own_streams = true;
    o2.emit_text = false; o2.emit_struct = true; o2.crc = false; o2.threads = (int)workThreads();
    std::string e2;
    if (!fplan::build(c->raw, c->n, o2, r2, e2)) return fail("the planner refuses the file for the own-stream list: " + e2);
    }
    std::unordered_set<uint64_t> lateIds; for (auto &nm : c->lateNames) { auto a = c->nameIds.find(nm); if (a != c->nameIds.end() && a->second.size() == 1) lateIds.insert(*a->second.begin()); }
    std::unordered_map<uint64_t, bool> storedMemo; std::string kb;   // (an id is asked once per t0 entry and per listed id)
    auto stored = [&](uint64_t k) { auto m = storedMemo.find(k); if (m != storedMemo.end()) return m->second; bool r = false;
      auto in = c->F.idn.find(k); if (in != c->F.idn.end()) for (auto &nm : in->second) if (storedKey(*c, nm, kb)) { r = true; break; }
      storedMemo.emplace(k, r); return r; };
    std::unordered_map<uint64_t, std::string> listed;   // listed ids with no stream of their own: marked (as ownstreams)
    for (uint64_t id : r2.own_streams) { if (stored(id) || lateIds.count(id)) continue; auto in = c->F.idn.find(id); listed.emplace(id, in != c->F.idn.end() && !in->second.empty() ? dblk::strip_name(in->second[0]) : "id " + std::to_string(id)); }
    // (the no-index part of the marks is done here, as derive_eval.h ownStreamMarks does it, with the stored test above;
    // the shared-node part asks for the absent names of any id, so the whole absent list is made only if a node is shared)
    { bool shared = false; for (auto &x : c->F.st_at) if (x.second.size() > 1) { shared = true; break; } if (shared) absentAll(*c); }
    dblk::ownStreamMarks(c->F, listed, c->t0k, [&](const std::string &nm) { return c->absent.count(nm) > 0; }, [&](const std::string &nm) { return c->df->var.count(nm) > 0; }, nullptr, c->t1k, c->forcedNode);
    if (routes) {
      std::vector<uint64_t> kept;
      for (uint64_t k : c->noIdx) { auto in = c->F.idn.find(k); if (in == c->F.idn.end()) continue; for (auto &nm : in->second) if (storedKey(*c, nm, kb)) { kept.push_back(k); break; } }
      for (uint64_t k : kept) c->noIdx.erase(k);
      for (auto &p : listed) { if (!c->noIdx.count(p.first)) continue; auto s1 = c->t1k.find(p.first); if (s1 == c->t1k.end()) continue;
        c->forcedNode.emplace(s1->second, p.second + " [no-index stored node: the route computes it from its records]"); }
    }
    c->own.F = &c->F; c->own.G = c->G.get(); c->own.lateIds = lateIds;
    for (auto &t : c->F.B.t0) if (stored(t.k) || lateIds.count(t.k)) { auto &v = c->own.at[dblk::NodeId{t.x, t.v}]; if (std::find(v.begin(), v.end(), t.k) == v.end()) v.push_back(t.k); }
    if (!lateIds.empty()) { std::string e3; if (!c->lateS.open(g_path, e3, std::vector<uint64_t>(lateIds.begin(), lateIds.end()))) return fail("the dump's own read for the late-start streams: " + e3); }
    CCtx *cp = c.get();
    c->own.late = [cp](uint64_t k, std::string &nm, std::string &err) -> std::shared_ptr<const dblk::Hist> {
      auto in = cp->F.idn.find(k); if (in != cp->F.idn.end()) for (auto &n0 : in->second) { std::string s0 = nameKey(n0); if (cp->lateNames.count(s0)) { nm = s0; break; } }
      return cp->lateS.rows(nm, err); };
  }
  c->buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  g_cxMs = c->buildMs; g_cx = std::move(c);
  return true;
  } catch (const std::bad_alloc &) { return fail("out of memory building the derivation records for computed names");
  } catch (const std::exception &e) { return fail(std::string("computed names cannot be built for this file: ") + e.what()); }
}

// one computed history as the store's raw rows (value plane, then x/z plane; position 0 the MSB), its normalized count
static bool computedRows(const dblk::Hist &h, uint32_t bits, CRow &r, std::string &err) {
  const uint32_t st = (bits + 7) / 8, vlen = wcz::SigSpec::vlenFor(wcz::VT_BITS, bits, true);
  if (vlen != 2 * st) { err = "plane length"; return false; }
  std::vector<uint8_t> allX(st, 0), last; bool haveLast = false;
  for (uint32_t k = 0; k < bits; k++) allX[k >> 3] |= (uint8_t)(1 << (k & 7));
  r.rows.clear(); r.nNorm = 0;
  r.rows.t.reserve(h.size()); r.rows.off.reserve(h.size() + 1); r.rows.v.reserve(h.size() * (size_t)vlen);
  for (size_t i = 0; i < h.size(); i++) {
    if (h.width(i) != bits) { err = "computed width " + std::to_string(h.width(i)) + " vs declared " + std::to_string(bits); return false; }
    const uint8_t *p = h.planes(i);
    r.rows.t.push_back(h.time(i)); r.rows.v.insert(r.rows.v.end(), p, p + vlen); r.rows.off.push_back(r.rows.v.size());
    if (i + 1 < h.size() && h.time(i + 1) == h.time(i)) continue;   // (the store keeps the last row at a time)
    const bool same = haveLast ? !memcmp(p, last.data(), vlen) : std::all_of(p, p + st, [](uint8_t b) { return b == 0; }) && !memcmp(p + st, allX.data(), st);
    if (!same) { r.nNorm++; last.assign(p, p + vlen); haveLast = true; }
  }
  r.tLast = h.size() ? h.time(h.size() - 1) : UINT64_MAX;
  return true;
}

// the computed names among ids over [t0, t1]; budget = the bytes the request may use (< 0: the helper has no memory bound)
static void computedPrepare(const std::vector<int64_t> &ids, uint64_t t0, uint64_t t1, double budget, unsigned threads) {
  const uint32_t base = nBits() + (uint32_t)g_decl.typed.size();
  std::vector<uint32_t> ks;
  for (int64_t id : ids) { if (id < 1) continue; const uint64_t i = (uint64_t)id - 1; if (i >= base && i < base + nComputed()) ks.push_back((uint32_t)(i - base)); }
  if (ks.empty()) return;
  std::sort(ks.begin(), ks.end()); ks.erase(std::unique(ks.begin(), ks.end()), ks.end());
  const auto c0 = std::chrono::steady_clock::now();
  if (g_crow.size() != nComputed()) g_crow.assign(nComputed(), CRow());   // (the first computed request of this open)
  computedReset(); g_cTouched = ks;   // every row this request sets is one of ks
  // evaluated from t0 - 1: the first row is then the value in effect before t0 (as a stored row's last change before t0),
  // and a change at t0 itself is a row at t0, so the window's records and counts mean what they mean for stored rows
  if (t0 > 0) t0--;
  g_cw0 = t0; g_cw1 = t1; g_cst.requests++; g_cst.names += ks.size();
  if (getenv("WISP_TEST_COMPUTED_NARROW")) g_cw0 = t0 + 2;   // test only: the guard on reads outside the prepared window
  auto refuseAll = [&](const std::string &w) { for (auto k : ks) { g_crow[k].on = true; g_crow[k].err = w; } g_cst.refused += ks.size(); };
  if (forceLog()) { refuseAll("computed values are not served with a force log (WISP_FORCE_LOG) on this open"); return; }
  // any failure past here refuses the computed names of this request by name; the stored rows are answered as usual
  const uint64_t ok0 = g_cst.ok, ref0 = g_cst.refused;
  auto recount = [&] { uint64_t n = 0; for (auto k : ks) n += g_crow[k].ok; g_cst.ok = ok0 + n; g_cst.refused = ref0 + (ks.size() - n); };  // (after a failure)
  try {
  std::string why;
  const double p0 = g_cxMs, r0 = crss();
  if (!computedBuild(why, budget)) { refuseAll(why); return; }
  g_cst.lastParseMs = g_cxMs - p0;
  if (budget >= 0 && g_cxMs != p0) budget = std::max(0.0, budget - std::max(0.0, crss() - r0));   // what the build kept
  CCtx &c = *g_cx;
  std::vector<std::string> names; std::vector<uint32_t> nk;
  const int64_t noRecipe = testId("WISP_TEST_COMPUTED_NORECIPE_ID"), refuseId = testId("WISP_TEST_COMPUTED_REFUSE_ID");
  std::string refuseName;   // (test only)
  if (g_named) {   // the asked names' own ids planned first, then the tables over the planned scopes
    std::vector<uint64_t> seed; for (auto k : ks) { auto it = c.seedOf.find(computedName(k)); if (it != c.seedOf.end()) seed.push_back(it->second); }
    c.F.need(seed); namedDerive(c);
  }
  for (auto k : ks) {
    const std::string &nm = computedName(k); CRow &r = g_crow[k]; r.on = true;
    if ((int64_t)(base + k + 1) == refuseId) refuseName = nm;
    if (!c.und.count(nm) || (int64_t)(base + k + 1) == noRecipe) { r.err = "not computed: the planner does not list this name as an unlinked port copy"; g_cst.refused++; continue; }
    names.push_back(nm); nk.push_back(k);
  }
  if (names.empty()) return;
  if (!g_named) {
  absentFor(c, names);   // (the asked names' declared ranges and types)
  { std::set<std::string> w(names.begin(), names.end()); nameScan(c, w); }   // (the asked names' ids)
  }
  std::vector<dblk::WindowAnswer> out; unsigned wiThreads = 1; uint64_t wiHistCap = 0; bool unfrozen = false;
  auto runOnce = [&]() -> bool {
  // the inputs are set again for every request (the room changes); the run reads them through its reference
  if (!g_cwi) g_cwi.reset(new dblk::WindowInputs()); dblk::WindowInputs &wi = *g_cwi; wi = dblk::WindowInputs(); wi.F = &c.F; wi.G = c.G.get(); wi.sem = &c.sem; wi.allow = &c.allow; wi.safe = &c.safe; wi.dumpPath = g_path; wi.df = c.df.get(); wi.carriers = c.carriers.get(); wi.absent = &c.absent;
  wi.severalIds = [&c](const std::string &nm) -> size_t { auto it = c.nameIds.find(nm); return it == c.nameIds.end() || it->second.size() < 2 ? 0 : it->second.size(); };
  wi.nonBit = [&c](const std::string &nm) -> uint32_t { auto it = c.absentType.find(nm); return it == c.absentType.end() || it->second <= 4 ? 0 : it->second; };
  wi.pickNode = [&c, refuseName](const std::string &nm, dblk::NodeId &nd) -> std::string {
    if (!refuseName.empty() && nm == refuseName) return "planted test refusal: op meaning not established";
    auto a = c.name2id.find(nm); if (a == c.name2id.end()) return "no table entry";
    auto t = c.t0k.find(a->second); if (t != c.t0k.end()) { nd = t->second; return ""; }
    // the no-index recipe route (g_cRoutes): the name's own no-index stored node, as derive_side's pickNode
    auto s1 = c.t1k.find(a->second); if (s1 == c.t1k.end()) return "no table entry";
    auto &own = c.F.st_at.at({s1->second.x, s1->second.v});
    if (own.size() != 1) return "no-index stored node shared by " + std::to_string(own.size()) + " ids (recipe not admitted)";
    nd = s1->second; return ""; };
  wi.forcedRefuse = [](const dblk::Words &w) { for (auto &x : w) if (x.compare(0, 7, "FORCED:") == 0) throw dblk::Refuse("computed from a forced or deposited signal: " + x.substr(7)); };
  if (g_cEff) { wi.own = &c.own; wi.forcedNode = c.forcedNode;
    wi.forcedRefuseAt = [&c](const dblk::Words &w, const dblk::NodeId &nd) { for (auto &x : w) if (x.compare(0, 7, "FORCED:") == 0) throw dblk::Refuse(dblk::ownStreamRefusal(c.forcedNode, nd, x.substr(7))); }; }
  wi.threads = unfrozen ? 1u : std::max(1u, threads); wi.leaves = true;   // (unfrozen: FileData plans rows while it runs)
  // memory: the request's room (the bytes left under the helper's refusal line) for the workers' caches; a history over
  // the room (or over 4 GiB) refused by name
  // the room is shared: half for the workers' caches (dropped and recomputed when over), half for the rows the request
  // keeps (all names together, the computed histories and then the served rows); one name over it is refused by name
  const uint64_t room = budget < 0 ? (6ull << 30) : (uint64_t)budget;
  wi.workerBudget = std::max<uint64_t>(1, room / 2 / wi.threads); wi.keptCap = std::max<uint64_t>(1, room / 2);
  wi.histCap = std::max<uint64_t>(1, std::min<uint64_t>(room / 2, 4ull << 30));
  if (const char *k = getenv("WISP_TEST_COMPUTED_KEPT")) if (*k) wi.keptCap = std::max<uint64_t>(1, std::min<uint64_t>(wi.keptCap, strtoull(k, nullptr, 10)));   // test only: a lower kept-rows bound in bytes
  if (!g_crun) { g_crun.reset(new dblk::WindowRun(wi)); g_crun->keepWorkers = true; g_crun->redAnyWindow = !strcmp(staleRed(), "window"); }
  dblk::WindowRun &run = *g_crun; out.clear(); wiThreads = std::max(1u, threads); wiHistCap = wi.histCap;
  plantedThrow("run");
  const bool ok1 = run.run(names, t0, t1, out, true, "", [](const char *, const std::string &) {});
  g_cst.drops += run.drops; g_cst.rows += run.rows; g_cst.reused += run.reused; g_cst.leafScanned += run.leafScanned;
  return ok1; };
  bool ok = false; std::string runErr;
  if (!g_named) { ok = runOnce(); runErr = g_crun ? g_crun->err : ""; }
  else {
    size_t wPass = 0, wNodes = 0; const double wp0 = c.ns->planMs; const auto wt0 = std::chrono::steady_clock::now();
    if (!getenv("WISP_TEST_NAMED_NO_WALK")) namedWalk(c, names, wPass, wNodes);
    if (getenv("WISP_NAMED_STATS")) fprintf(stderr, "named walk: passes %zu nodes %zu ids %zu plan_ms %.0f ms %.0f\n", wPass, wNodes, c.ns->asked.size(), c.ns->planMs - wp0, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wt0).count());   // rounds: each runs with FileData frozen (an ID it has no rows for is a gap, as is an instance it cannot bind);
    // the gaps are planned at once and the tables made again; the first round with no gap, after which the tables plan
    // nothing new either, is the answer
    bool settled = false; auto sz = [&c] { return c.ns->asked.size(); };
    const size_t maxRounds = getenv("WISP_NAMED_MAX_ROUNDS") ? std::max(1, atoi(getenv("WISP_NAMED_MAX_ROUNDS"))) : 8;
    const bool rlog = getenv("WISP_NAMED_STATS") != nullptr;
    // (test only: WISP_TEST_NAMED_UNFROZEN=1 skips the frozen rounds, so the unfrozen stage answers; its answers must
    // equal the default open's)
    if (getenv("WISP_TEST_NAMED_UNFROZEN")) ok = true;   // (no frozen round ran: the unfrozen stage starts from an open with no error)
    for (c.rounds = 0; c.rounds < maxRounds && !settled && !getenv("WISP_TEST_NAMED_UNFROZEN");) {
      if (c.rounds) computedRunDrop();
      c.F.gaps.clear(); c.G->xgaps.clear(); c.F.frozen = true; c.rounds++;
      try { ok = runOnce(); } catch (...) { c.F.frozen = false; throw; }
      c.F.frozen = false; runErr = g_crun->err; if (!ok) break;
      std::vector<uint64_t> gap(c.F.gaps.begin(), c.F.gaps.end());
      for (auto x : c.G->xgaps) { c.xbound.insert(x); auto r = c.G->xrows.find(x); if (r != c.G->xrows.end()) for (auto &e : r->second) if (e.hasK) gap.push_back(e.k); }
      const size_t b0 = sz(); if (!gap.empty()) c.F.need(gap);
      if (rlog) { std::string ex; size_t m = 0; for (auto k : c.F.gaps) { if (m++ == 3) break; auto in = c.F.idn.find(k); ex += " " + std::to_string(k) + "=" + (in != c.F.idn.end() && !in->second.empty() ? in->second[0] : std::string("?")); }
        fprintf(stderr, "named round %zu: gaps %zu xgaps %zu planned %zu -> %zu;%s\n", c.rounds, c.F.gaps.size(), c.G->xgaps.size(), b0, sz(), ex.c_str()); }
      const bool none = gap.empty() && c.G->xgaps.empty(); namedDerive(c); settled = none && sz() == b0; }
    // not settled (a chain the walk does not see, one link a round): a run on one thread with FileData not frozen, so
    // each id is planned when the evaluator asks for it; then the tables again and a frozen round that must meet no gap.
    // Repeated while the run plans new ids (ids are finite, so this ends); a run that plans nothing new was evaluated on
    // tables made from the same planned set, so its answer is the answer. No name is refused for lack of rounds.
    size_t late = 0;
    while (ok && !settled && !getenv("WISP_TEST_NAMED_NO_UNFROZEN")) {
      computedRunDrop(); unfrozen = true; const size_t b0 = sz();
      try { ok = runOnce(); } catch (...) { unfrozen = false; throw; }
      unfrozen = false; runErr = g_crun->err; c.rounds++; const size_t got = sz() - b0; late += got;
      if (!ok) break;
      if (!got) { settled = true; if (rlog) fprintf(stderr, "named unfrozen run: nothing new planned; its answer is kept\n"); break; }
      namedDerive(c); computedRunDrop(); c.F.gaps.clear(); c.G->xgaps.clear(); c.F.frozen = true; c.rounds++;
      try { ok = runOnce(); } catch (...) { c.F.frozen = false; throw; }
      c.F.frozen = false; runErr = g_crun->err; settled = c.F.gaps.empty() && c.G->xgaps.empty();
      if (rlog) fprintf(stderr, "named unfrozen run: %zu ids planned on demand; check round gaps %zu xgaps %zu\n", got, c.F.gaps.size(), c.G->xgaps.size());
    }
    computedRunDrop();   // (its graph and tables are this request's)
    if (ok && !settled) { ok = false; runErr = "computed inputs still growing after " + std::to_string(maxRounds) + " planning rounds (" + std::to_string(sz()) + " ids planned)"; }
    if (getenv("WISP_NAMED_STATS")) fprintf(stderr, "named computed: opens %zu plan_more %zu rounds %zu grows %zu ids %zu plan_ms %.0f row_calls %zu width_calls %zu lines %zu settled %d xbound %zu\n", c.ns->opens, c.ns->planMores, c.rounds, c.ns->grows, sz(), c.ns->planMs, c.ns->rowsCalls, c.ns->widthCalls, c.ns->lines.size(), (int)settled, c.xbound.size());
  }
  std::vector<size_t> conv;   // the answers to turn into served rows
  for (size_t j = 0; j < nk.size(); j++) {
    CRow &r = g_crow[nk[j]];
    if (!ok) { r.err = runErr; g_cst.refused++; continue; }
    dblk::WindowAnswer &a = out[j];
    if (a.st != "ok") {
      r.err = a.why;
      if (r.err.compare(0, 39, "history over the per-history memory cap") == 0) r.err = "history over this request's memory room (" + std::to_string(wiHistCap >> 20) + " MiB; the helper's memory bound)";
      g_cst.refused++; continue; }
    conv.push_back(j);
  }
  // the rows of each computed name, names on the request's threads (each name's rows are its own)
  std::vector<std::string> ce(nk.size()); std::vector<char> cok(nk.size(), 0); std::atomic<size_t> nx{0}; std::atomic<bool> oom{false};
  auto work = [&] {
    for (size_t q; (q = nx++) < conv.size() && !oom;) {
      const size_t j = conv[q]; CRow &r = g_crow[nk[j]];
      try {
        const auto &dc = g_decl.refused[g_cDecl[nk[j]]].decl; const uint32_t bits = (uint32_t)(std::llabs(dc.msb - dc.lsb) + 1);
        cok[j] = computedRows(out[j].h, bits, r, ce[j]); out[j].h = dblk::Hist();
      } catch (const std::bad_alloc &) { oom = true; }
    }
  };
  { const size_t nt = std::min<size_t>(wiThreads, conv.size()); std::vector<std::thread> T;
    for (size_t t = 1; t < nt; t++) { try { T.emplace_back(work); } catch (const std::system_error &) { break; } }   // (fewer threads if one cannot start)
    work(); for (auto &x : T) x.join(); }
  if (oom) throw std::bad_alloc();
  for (size_t j : conv) {
    CRow &r = g_crow[nk[j]];
    if (!cok[j]) { r.err = ce[j]; g_cst.refused++; continue; }
    r.ok = true; r.n = out[j].rows; r.sha = out[j].sha; g_cst.ok++;
  }
  } catch (const std::bad_alloc &) { for (auto k : ks) { CRow &r = g_crow[k]; if (!r.ok) { r = CRow(); r.on = true; r.err = "out of memory computing this name"; } } recount();
  } catch (const std::exception &e) { for (auto k : ks) { CRow &r = g_crow[k]; r = CRow(); r.on = true; r.err = std::string("computed names: ") + e.what(); } recount(); }
  g_cst.lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
  // test only: WISP_TEST_COMPUTED_OUT=<prefix>: request n's answers to <prefix>.<n>, in derive_side --window-out's columns
  // (the window evaluated, [t0 - 1, t1]) plus the signal id
  if (const char *to = getenv("WISP_TEST_COMPUTED_OUT")) if (*to) {
    if (FILE *f = fopen((std::string(to) + "." + std::to_string(g_cst.requests)).c_str(), "w")) { fprintf(f, "name\tstatus\trows\tsha256\tcheck\treason\tsignal_id\n");
      for (auto k : ks) { const CRow &r = g_crow[k]; fprintf(f, "%s\t%s\t%zu\t%s\t\t%s\t%u\n", computedName(k).c_str(), r.ok ? "ok" : "refused", r.n, r.sha.c_str(), r.ok ? "" : r.err.c_str(), base + k + 1); }
      fclose(f); } }
  if (getenv("WISP_TEST_COMPUTED_WHOLE")) for (auto k : ks) if (!g_crow[k].ok) throw std::runtime_error(g_crow[k].err);   // (test only: the planted red)
}

static uint64_t computedNRows(uint32_t k) { return k < g_crow.size() && g_crow[k].ok ? g_crow[k].rows.n() : 0; }
static uint64_t computedT0(uint32_t k) { return computedNRows(k) ? g_crow[k].rows.t[0] : UINT64_MAX; }
// after the window request: no computed values are served outside a window request (valueAt, count, edge, search);
// a request that computed names gives the freed memory back (giveBack), so the next request's room is not shrunk by it
static void computedDone() { bool any = false; for (uint32_t k : g_cTouched) if (k < g_crow.size()) any |= g_crow[k].on; computedReset(); if (any) giveBack(); }
// memory pressure (the helper's bound, main.cpp overMemory): the structures the first computed request built are
// dropped, so a stored request is served; the next computed request builds them again inside its own room, or its
// names are refused by name. Returns true when something was dropped.
static bool computedRelease() {
  if (!g_cx) return false;
  computedRunDrop(); g_cx.reset(); g_cst.releases++; giveBack(); return true;
}
// the block-source view of computed signal k (its last prepared window)
static const CRow *computedRow(uint32_t k, std::string &err) {
  if (k >= g_crow.size() || !g_crow[k].on) { err = "a computed signal answers window requests only"; return nullptr; }
  if (!g_crow[k].ok) { err = g_crow[k].err; return nullptr; }
  return &g_crow[k];
}
