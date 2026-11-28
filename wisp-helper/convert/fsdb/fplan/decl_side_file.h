// SPDX-License-Identifier: MIT
// decl_side_file.h: the planner's --decl side file body (written as FSDECL3 by fplan_main.cpp): proven scope kinds, var types and enum tables,
// plus the counts of what stayed at the default. fplan.cpp fills the inputs from the declarations it decoded; the unit test
// (tests/test_decl_side.cpp) fills them by hand, so the write path is checked in every make check with no dump.
#pragma once
#include <charconv>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace declside {

// Each source code the planner decodes maps to one SPEC field value (VARS kind, type, direction, flags; scope kind). A row
// is proven when its mapping matched the reference reader's listing by full name on every name it covers in three real
// dumps (a CPU core with packed structs, a full SoC, a UVM bench); only proven rows write anything. An unproven row writes
// nothing (the converter keeps 0) and its names are counted in the report's decl_note.
struct DeclRow { int32_t code; uint8_t value; bool proven; const char* what; uint8_t flags = 0; };
// the code of a scope name whose records carry scope tag t and field-def kind code f (t < 0x100, f = 0x1000 | kind)
constexpr int32_t decl_mix(int32_t t, int32_t f) { return 0x40000000 | (t << 16) | f; }
static const DeclRow DECL_SCOPE[] = {  // scope tag, or 0x1000 | field-def kind -> SPEC scope kind
    {0x00, 0, true, "scope tag 0x00 (module)"}, {0x01, 1, false, "scope tag 0x01 (task)"}, {0x02, 2, false, "scope tag 0x02 (function)"},
    {0x03, 3, false, "scope tag 0x03 (named block)"}, {0x07, 5, true, "scope tag 0x07 (generate block)"},
    {0x1f, 6, false, "scope tag 0x1f (interface instance)"}, {0x20, 13, false, "scope tag 0x20 (modport)"},
    {0x21, 6, false, "scope tag 0x21 (generic interface port)"}, {0x1000 | 0, 0, true, "field-def scope kind 0 (module)"},
    {0x1000 | 1, 7, false, "field-def scope kind 1 (listed as a module by the reference reader)"}, {0x1000 | 2, 12, false, "field-def scope kind 2 (program)"},
    {0x1000 | 3, 6, true, "field-def scope kind 3 (interface)"}, {0x1000 | 4, 5, true, "field-def scope kind 4 (generate block)"},
    {0x1000 | 5, 3, true, "field-def scope kind 5 (named block)"}, {0x1000 | 6, 2, true, "field-def scope kind 6 (function)"},
    {0x1000 | 7, 1, true, "field-def scope kind 7 (task)"}, {0x1000 | 8, 13, true, "field-def scope kind 8 (modport)"},
    // a scope name whose records carry two codes (a scope tag and a field-def kind): the pair is its own row
    {decl_mix(0x00, 0x1000 | 0), 0, true, "scope tag 0x00 with field-def scope kind 0 (module)"},
    {decl_mix(0x03, 0x1000 | 5), 3, true, "scope tag 0x03 with field-def scope kind 5 (named block)"},
    {decl_mix(0x07, 0x1000 | 4), 5, true, "scope tag 0x07 with field-def scope kind 4 (generate block)"},
    {decl_mix(0x1f, 0x1000 | 3), 6, true, "scope tag 0x1f with field-def scope kind 3 (interface)"},
    {decl_mix(0x20, 0x1000 | 8), 13, true, "scope tag 0x20 with field-def scope kind 8 (modport)"}};
// var type: 1 = a decoded enum datatype; 0x100 | field-def tag; 0x200 | built-in base ID of a field-typed var (the base ID
// namespace of the field stream: 0/1 logic, 2/3 reg, 4/5 bit, 6/7 longint, 8/9 int, 10/11 integer, 12/13 shortint,
// 14/15 byte, 18 time; even IDs 6-14 signed). Only the IDs seen in the proving dumps are proven.
static const DeclRow DECL_VAR[] = {
    {1, 3, false, "decoded enum datatype"}, {0x300, 3, true, "field-def enum datatype"}, {0x100 | 0x11, 4, false, "field-def tag 0x11 (packed struct)"},
    {0x100 | 0x13, 4, false, "field-def tag 0x13 (packed union)"},
    {0x200 | 0, 0, true, "built-in base 0 (logic)"}, {0x200 | 1, 0, false, "built-in base 1 (unsigned logic)"},
    {0x200 | 2, 0, false, "built-in base 2 (reg)"}, {0x200 | 3, 0, false, "built-in base 3 (unsigned reg)"},
    {0x200 | 4, 1, true, "built-in base 4 (bit)"}, {0x200 | 5, 1, false, "built-in base 5 (unsigned bit)"},
    {0x200 | 6, 2, true, "built-in base 6 (longint)", 1}, {0x200 | 7, 2, false, "built-in base 7 (unsigned longint)"},
    {0x200 | 8, 2, true, "built-in base 8 (int)", 1}, {0x200 | 9, 2, false, "built-in base 9 (unsigned int)"},
    {0x200 | 10, 2, true, "built-in base 10 (integer)", 1}, {0x200 | 11, 2, false, "built-in base 11 (unsigned integer)"},
    {0x200 | 12, 2, false, "built-in base 12 (shortint)", 1}, {0x200 | 13, 2, false, "built-in base 13 (unsigned shortint)"},
    {0x200 | 14, 2, true, "built-in base 14 (byte)", 1}, {0x200 | 15, 2, false, "built-in base 15 (unsigned byte)"},
    {0x200 | 18, 2, true, "built-in base 18 (time)"}};
// var kind and direction: the two attribute bytes of a field-def element row (0xd5); 0x500 | second byte -> SPEC kind,
// 0x600 | first byte -> SPEC direction.
static const DeclRow DECL_KIND[] = {
    {0x500 | 0, 1, true, "element row kind 0 (variable)"}, {0x500 | 1, 3, true, "element row kind 1 (parameter)"},
    {0x500 | 2, 0, true, "element row kind 2 (net)"}};
static const DeclRow DECL_DIR[] = {
    {0x600 | 0, 0, true, "element row direction 0 (none)"}, {0x600 | 1, 1, true, "element row direction 1 (input)"},
    {0x600 | 2, 2, true, "element row direction 2 (output)"}, {0x600 | 3, 3, true, "element row direction 3 (inout)"}};
template <size_t N> static const DeclRow* decl_row(const DeclRow (&tab)[N], int32_t code) { for (auto& r : tab) if (r.code == code) return &r; return nullptr; }

struct Scope { int32_t code; bool ambiguous; };  // per scope id: source code (-1 none, -2 records disagree)
struct Enum { uint64_t bits; std::string name; std::vector<std::pair<std::string, uint64_t>> mem; };  // mem empty: over 64 bits
struct Var { int32_t code; bool field; uint32_t scope; int32_t en; const std::string* name; int32_t kcode = -1, dcode = -1; uint64_t bits = 0; };  // bits: the var's width (0: not known)  // code: DECL_VAR code (type), kcode: DECL_KIND, dcode: DECL_DIR, -1 none; field: field-typed source
struct Out { std::string body, note; uint64_t set = 0, scopes = 0; };

inline void hexTo(std::string& o, const std::string& x) { static const char* d = "0123456789abcdef"; const size_t k = o.size(); o.resize(k + x.size() * 2); char* p = &o[k]; for (unsigned char c : x) { *p++ = d[c >> 4]; *p++ = d[c & 15]; } }
inline std::string hexs(const std::string& x) { static const char* d = "0123456789abcdef"; std::string o; o.reserve(x.size() * 2); for (unsigned char c : x) { o += d[c >> 4]; o += d[c & 15]; } return o; }
inline void putu(std::string& o, uint64_t v) { char b[24]; auto r = std::to_chars(b, b + sizeof b, v); o.append(b, r.ptr); }
inline std::string hx(uint64_t v) { char b[32]; snprintf(b, sizeof b, "0x%llx", (unsigned long long)v); return b; }

// comp(scope id) -> the scope's path components (empty: not nameable); parts(var name) -> the name's own components.
// mode: TABLE = the proven rows; ALL / NONE = every row treated as proven / unproven (test switches; fplan takes them only
// in a test build, FPLAN_TEST_DECL_PROVEN=all / none).
enum Mode { TABLE, ALL, NONE };
template <class Comp, class Parts>
Out emit(const std::vector<Scope>& SC, const std::vector<Enum>& enums, const std::vector<Var>& vars, Comp comp, Parts parts, Mode mode) {
  auto proven = [&](const DeclRow& r) { return mode == ALL || (mode == TABLE && r.proven); };
  Out R; std::string& o = R.body; o = "FSDECL1\n"; o.reserve(vars.size() * 48); std::map<std::string, uint64_t> unproven; uint64_t n_ord = 0, n_fld = 0;
  // path nodes: "P <id> <parent id|-> <hex component>", written once before the first line that uses them, parents first
  std::map<std::pair<int64_t, std::string>, uint32_t> trie; uint32_t n_node = 0;
  auto node_of = [&](const std::vector<std::string>& c) {
    int64_t par = -1;
    for (auto& t : c) {
      auto it = trie.find({par, t});
      if (it == trie.end()) { it = trie.emplace(std::make_pair(par, t), n_node++).first; o += "P "; putu(o, it->second); o += ' '; if (par < 0) o += '-'; else putu(o, uint64_t(par)); o += ' '; hexTo(o, t); o += '\n'; }
      par = it->second;
    }
    return uint32_t(par);
  };
  std::vector<int64_t> snode(SC.size(), -2);  // per scope id: its path node (-1: not nameable, -2: not yet)
  auto scope_node = [&](uint32_t id) -> int64_t {
    if (id >= snode.size()) snode.resize(size_t(id) + 1, -2);
    if (snode[id] == -2) { auto cs = comp(id); snode[id] = cs.empty() ? -1 : int64_t(node_of(cs)); }
    return snode[id];
  };
  for (uint32_t id = 0; id < SC.size(); id++) {
    const int32_t c = SC[id].code; if (c == -2) { unproven["scope records with other codes"]++; continue; }
    if (c < 0 || SC[id].ambiguous) continue;
    const DeclRow* r = decl_row(DECL_SCOPE, c);
    if (!r) { unproven["scope code " + hx(uint64_t(c))]++; continue; }
    if (!proven(*r)) { if (r->value) unproven[r->what]++; continue; }
    if (!r->value) continue;  // module: the default
    const int64_t nd = scope_node(id); if (nd < 0) continue;
    o += "S " + std::to_string(r->value) + " " + std::to_string(nd) + "\n"; R.scopes++;
  }
  std::vector<int32_t> enum_out(enums.size(), -1); int32_t n_enum_out = 0;
  for (const Var& g : vars) {
    const DeclRow* r = g.code >= 0 ? decl_row(DECL_VAR, g.code) : nullptr;
    const DeclRow* rk = g.kcode >= 0 ? decl_row(DECL_KIND, g.kcode) : nullptr;
    const DeclRow* rd = g.dcode >= 0 ? decl_row(DECL_DIR, g.dcode) : nullptr;
    if (r && !proven(*r)) { unproven[r->what]++; r = nullptr; }
    if (rk && !proven(*rk)) { unproven[rk->what]++; rk = nullptr; }
    if (rd && !proven(*rd)) { unproven[rd->what]++; rd = nullptr; }
    uint8_t type = r ? r->value : 0, flags = r ? r->flags : 0, kind = rk ? rk->value : 0, dir = rd ? rd->value : 0;
    if (!type && !flags && !kind && !dir) { if (g.field) n_fld++; else n_ord++; continue; }  // nothing proven to write (or all at the default)
    if (g.scope < SC.size() && SC[g.scope].ambiguous) { unproven["ambiguous scope"]++; continue; }
    const int64_t nd = scope_node(g.scope); if (nd < 0) continue;
    const auto np = parts(*g.name); if (np.empty()) continue;
    int64_t en = -1;
    if (type == 3) {
      const Enum* tp = g.en >= 0 && size_t(g.en) < enums.size() ? &enums[size_t(g.en)] : nullptr;
      if (!tp) { unproven["enum with no decoded table (type 0)"]++; type = 0; }
      else if (g.bits && tp->bits != g.bits) { unproven["enum width differs from the var (type 0)"]++; type = 0; }
      else if (tp->mem.empty()) { unproven["enum over 64 bits (type 0)"]++; type = 0; }
      else {
        const Enum& t = *tp;
        if (enum_out[size_t(g.en)] < 0) {
          enum_out[size_t(g.en)] = n_enum_out++;
          o += "N " + std::to_string(enum_out[size_t(g.en)]) + " " + std::to_string(t.bits) + " " + (t.name.empty() ? std::string("-") : hexs(t.name)) + " " + std::to_string(t.mem.size()) + "\n";
          for (auto& m : t.mem) o += "M " + std::to_string(m.second) + " " + hexs(m.first) + "\n";
        }
        en = enum_out[size_t(g.en)];
      }
      if (!type && !flags && !kind && !dir) { n_fld++; continue; }
    }
    o += "V "; putu(o, kind); o += ' '; putu(o, type); o += ' '; putu(o, dir); o += ' '; putu(o, flags); o += ' ';
    if (en < 0) o += '-'; else putu(o, uint64_t(en));
    o += ' '; putu(o, uint64_t(nd)); for (auto& t : np) { o += ' '; hexTo(o, t); } o += '\n'; R.set++;
  }
  for (auto& kv : unproven) o += "U " + std::to_string(kv.second) + " " + hexs(kv.first) + "\n";
  R.note = std::to_string(n_ord + n_fld) + " vars kept default kind/type (not proven or the default): " + std::to_string(n_ord) + " ordinary records, " + std::to_string(n_fld) + " field-typed or enum codes not in the proven table; " + std::to_string(R.set) + " vars and " + std::to_string(R.scopes) + " scopes written from proven codes";
  return R;
}

}  // namespace declside
