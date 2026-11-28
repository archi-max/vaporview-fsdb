// SPDX-License-Identifier: MIT
#include <fnmatch.h>
#include "reserved_scopes.h"
// knownSignals(n) -> Uint8Array(n + 1): 1 for every signal id (signal + 1) a var lists in a scope reachable from the
// top scopes through scopes other than the reserved ones the hierarchy leaves out ($trans_root, $hidden_class,
// $unreferenced_value_ids; $object_root and the object scopes under it are walked). It is the same set the helper
// got by walking readScopes / getScopeChildren / readVarsCols: the same scopes (each once), every child of a scope,
// and a scope's own vars plus its array scopes' vars, 16 levels deep. One pass over the source's own tables, in one
// call. Before, the walk made one call per scope and per children page through the library interface, on the first
// value request after an open.
// knownSignals(n, true), the helper's table (the pass above is kept for its tests): instead marks every stored
// signal known except those a var names under a reserved scope (anywhere in the tree), and walks only those subtrees:
// found from one pass over the scope table, not the variable table. It differs from the pass for a signal with no var
// (known here) and for a signal named both under a reserved scope and outside one (refused here).
namespace wczsrc {
static Napi::Value knownSignalsImpl(const Napi::CallbackInfo &info) {
  Napi::Env env = info.Env();
  const size_t n = (wargs::count(env, info, 1) && wargs::num(env, info[0])) ? (size_t)std::max(0.0, info[0].As<Napi::Number>().DoubleValue()) : 0;
  Napi::Uint8Array out = Napi::Uint8Array::New(env, n + 1);
  uint8_t *known = out.Data();
  if (!g_f.open) return out;
  const bool stored = info.Length() > 1 && info[1].IsBoolean() && info[1].As<Napi::Boolean>().Value();
  const wcz::Dict &d = dictOf();
  auto dollar = [&](uint32_t s) { return reservedScopeName(d.strs[d.scopes[s].name]); };  // (reserved_scopes.h)
  std::vector<uint8_t> seen(d.scopes.size(), 0);
  std::vector<uint32_t> todo;
  auto add = [&](uint32_t s) { if (s < seen.size() && !dollar(s) && !seen[s]) { seen[s] = 1; todo.push_back(s); } };
  if (stored) {
    for (size_t i = 1; i < n + 1; i++) known[i] = 1;  // (n = the stored signal count the helper passes)
    std::vector<uint32_t> res;
    for (uint32_t s = 0; s < g_f.nScopes && s < d.scopes.size(); s++) if (dollar(s)) { seen[s] = 1; res.push_back(s); }
    std::function<void(uint32_t, int)> clear = [&](uint32_t s, int depth) {  // the same vars as mark below, cleared
      for (const uint32_t v : varsOf(s)) { if (d.vars[v].state != wcz::VS_STORED) continue; const uint64_t id = (uint64_t)d.vars[v].signal + 1; if (id < n + 1) known[id] = 0; }
      if (depth >= 16) return;
      for (const uint32_t a : arraysOf(s)) clear(a, depth + 1);
    };
    for (size_t k = 0; k < res.size(); k++) {
      const uint32_t s = res[k];
      clear(s, 0);
      const File::Span c = kidsOf(s);
      for (size_t j = 0; j < c.size(); j++) if (c[j] < seen.size() && !seen[c[j]]) { seen[c[j]] = 1; res.push_back(c[j]); }
    }
    if (!g_f.direct) { const std::string e = g_f.rd.metaPageError(); if (!e.empty()) { Napi::Error::New(env, "WCZ1: the file is damaged (" + e + "); run the full check of the file").ThrowAsJavaScriptException(); return out; } }
    return out;
  }
  for (uint32_t s : g_f.top) add(s);
  std::function<void(uint32_t, int)> mark = [&](uint32_t s, int depth) {  // (readVarsCols' walk)
    for (const uint32_t v : varsOf(s)) { if (d.vars[v].state != wcz::VS_STORED) continue; const uint64_t id = (uint64_t)d.vars[v].signal + 1; if (id < n + 1) known[id] = 1; }
    if (depth >= 16) return;
    for (const uint32_t a : arraysOf(s)) mark(a, depth + 1);
  };
  for (size_t k = 0; k < todo.size(); k++) {
    const uint32_t s = todo[k];
    if (s >= g_f.nScopes) continue;
    mark(s, 0);
    const File::Span c = kidsOf(s);
    for (size_t j = 0; j < c.size(); j++) add(c[j]);  // (every child: the walk no longer stops at 256 pages)
  }
  // a damaged META page met on the way: the ids are not used (the request fails with the message)
  if (!g_f.direct) { const std::string e = g_f.rd.metaPageError(); if (!e.empty()) { Napi::Error::New(env, "WCZ1: the file is damaged (" + e + "); run the full check of the file").ThrowAsJavaScriptException(); return out; } }
  return out;
}
// findNames(scopeOffsetIdx (-1: every top scope), pattern, glob (bool), limit, shouldStop) -> {n, names, sig,
// scanned, truncated, cancelled}: the variables whose full dotted path (scope names from the top, then the var's own
// name) matches the pattern, in walk order (a scope's vars and its array scopes' vars, 16 levels, as readVarsCols;
// then its children, depth first; the reserved scopes left out, as the hierarchy listing). substring: the pattern
// anywhere in the path; glob: fnmatch on the whole path ('*' also crosses dots). names joined by '\0'; sig = the
// helper signal id (0: a var that is not stored). At most limit matches (truncated: more existed). shouldStop() is
// called every 4096 names; true ends the walk (cancelled). One pass over the scope and variable tables; memory: the
// matches plus one path per open scope level.
static Napi::Value findNamesImpl(const Napi::CallbackInfo &info) {
  Napi::Env env = info.Env();
  if (!wargs::count(env, info, 5) || !wargs::num(env, info[0]) || !wargs::str(env, info[1]) || !wargs::num(env, info[3]) || !info[4].IsFunction()) return env.Null();
  if (!g_f.open || g_f.direct) return env.Null();
  const double s0 = info[0].As<Napi::Number>().DoubleValue(); const std::string pat = info[1].As<Napi::String>().Utf8Value();
  const bool glob = info[2].ToBoolean().Value(); const size_t limit = (size_t)std::max(0.0, info[3].As<Napi::Number>().DoubleValue());
  Napi::Function stop = info[4].As<Napi::Function>();
  const wcz::Dict &d = dictOf();
  auto dollar = [&](uint32_t s) { return reservedScopeName(d.strs[d.scopes[s].name]); };  // (reserved_scopes.h)
  std::string names; std::vector<double> sigs; uint64_t scanned = 0; bool truncated = false, cancelled = false;
  std::string path;
  auto test = [&](const wcz::VarE &x) {
    if (cancelled || truncated) return;
    if ((++scanned & 4095) == 0 && stop.Call({}).ToBoolean().Value()) { cancelled = true; return; }
    const size_t at = path.size(); path += '.'; path += d.strs[x.name];
    const bool hit = glob ? fnmatch(pat.c_str(), path.c_str(), 0) == 0 : path.find(pat) != std::string::npos;
    if (hit) { if (sigs.size() >= limit) truncated = true; else { if (!sigs.empty()) names.push_back('\0'); names += path; sigs.push_back(x.state == wcz::VS_STORED ? (double)x.signal + 1 : 0); } }
    path.resize(at);
  };
  std::function<void(uint32_t, int)> vars = [&](uint32_t s, int depth) {  // (readVarsCols' walk: the array scopes inline)
    for (const uint32_t v : varsOf(s)) test(d.vars[v]);
    if (depth >= 16) return;
    for (const uint32_t a : arraysOf(s)) { const size_t at = path.size(); path += '.'; path += d.strs[d.scopes[a].name]; vars(a, depth + 1); path.resize(at); }
  };
  struct Fr { uint32_t s; size_t at; size_t k; };
  std::vector<Fr> st; std::vector<uint32_t> roots;
  if (s0 >= 0) { if (s0 >= (double)g_f.nScopes) { Napi::Error::New(env, "findNames: no such scope").ThrowAsJavaScriptException(); return env.Null(); } roots.push_back((uint32_t)s0); }
  else for (uint32_t s : g_f.top) roots.push_back(s);
  for (const uint32_t r : roots) {
    if (dollar(r)) continue;
    path.clear();
    { std::vector<uint32_t> chain; for (uint32_t s = r; s != wcz::NONE32 && chain.size() < 4096; s = d.scopes[s].parent) chain.push_back(s);
      for (size_t j = chain.size(); j-- > 0;) { if (!path.empty()) path += '.'; path += d.strs[d.scopes[chain[j]].name]; } }
    vars(r, 0); st.push_back(Fr{r, path.size(), 0});
    while (!st.empty() && !cancelled && !truncated) {
      Fr &f = st.back(); const File::Span c = kidsOf(f.s);
      if (f.k >= c.size()) { st.pop_back(); if (!st.empty()) path.resize(st.back().at); continue; }
      const uint32_t k = c[f.k++]; if (dollar(k)) continue;
      path.resize(f.at); path += '.'; path += d.strs[d.scopes[k].name];
      vars(k, 0); st.push_back(Fr{k, path.size(), 0});
    }
    st.clear();
    if (cancelled || truncated) break;
  }
  if (pageBad(env)) return env.Null();  // a damaged META page met on the way
  Napi::Float64Array sig = Napi::Float64Array::New(env, sigs.size()); for (size_t i = 0; i < sigs.size(); i++) sig[i] = sigs[i];
  Napi::Object o = Napi::Object::New(env);
  o.Set("n", Napi::Number::New(env, (double)sigs.size())); o.Set("names", Napi::String::New(env, names)); o.Set("sig", sig);
  o.Set("scanned", Napi::Number::New(env, (double)scanned)); o.Set("truncated", Napi::Boolean::New(env, truncated)); o.Set("cancelled", Napi::Boolean::New(env, cancelled));
  return o;
}
}  // namespace wczsrc
static Napi::Value knownSignals(const Napi::CallbackInfo &info) { return wczsrc::knownSignalsImpl(info); }
static Napi::Value findNames(const Napi::CallbackInfo &info) { return wczsrc::findNamesImpl(info); }
