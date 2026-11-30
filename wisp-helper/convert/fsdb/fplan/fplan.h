// SPDX-License-Identifier: MIT
// fplan: multithreaded C++17 FSRAWPLAN3 planner (same plans as the Python reference planner). Pure file parsing.
// Output (plan text, refusals, summary) is byte-identical to the Python reference planner for the same options (refusal and error texts use this planner's own wording).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "plan_names.h"

namespace fplan {

// Not-listed items of the extended declaration path (internal carriers): parsed declarations the planner does not enumerate as names. Kept as metadata
// keyed by the projected ID, separate from the public name list (filled only when carrier_rows is set).
struct CarrierRow { uint64_t raw_id, id; int64_t bits, left, right, fid; uint32_t dir; std::string scope, name; };
extern std::vector<CarrierRow>* carrier_rows;
// The state of the variable-record grammar between two records (ext_records): cursor, last ID, field-def row, class
// field ID, ID-carry flags, records emitted.
struct SkimSt { size_t i = 0; uint64_t last = 0; int64_t row = -1, cls_fid = -1; bool after_assert = false, seen = false, plant_assert = false; size_t cnt = 0; };
// Named open: the first pass's skim of one directory's variable bytes, kept for a later pass over the same bytes (the
// second declaration pass, plan_more). cps: the state every STRIDE records; end: after the last record; lo/hi: the value ID (as
// the planner plans it) range [lo, hi] of the records in each of those segments. A later pass skims only the
// segments whose range holds an asked ID, and resumes the grammar from the nearest saved state for each scope it builds.
struct SkimCache {
  static constexpr size_t STRIDE = 4096;  // records per segment
  std::vector<SkimSt> cps; SkimSt end; bool ok = false; size_t raw_size = 0; std::vector<uint64_t> lo, hi;
  std::vector<uint64_t> link_offs, link_cnt;  // the scope links' byte offsets (sorted) and the record ordinal at each (filled by the skim)
  std::vector<uint32_t> link_scope;           // the scope (an interned scope name id of NamedCache::names) each link opens
};
struct NamedCache { std::vector<SkimCache> dir; uint64_t reused = 0, resumed_records = 0; std::vector<std::shared_ptr<void>> scopes; /* per tree directory: its scope links sorted (fplan.cpp ScopeSnap) */ std::shared_ptr<void> tree; /* the scope tree, records and links after every directory (fplan.cpp TreeSnap) */ bool lend = false; /* scope_decls: the tree's tables are moved into the pass and back, not copied */ std::shared_ptr<void> links; /* the decoded port links (portlinks::Result) */
  std::shared_ptr<void> kal, plain, fields; /* the array alias table, the plain alias map and the field stream as parsed */ std::vector<std::shared_ptr<void>> vraw; /* per directory: the decoded variable bytes */
  std::shared_ptr<void> names; /* the whole scope tree after every directory (fplan.cpp ScopeTab), for ord_scope */ };
struct Options {
  bool allow_partial = false;                   // --allow-partial
  int threads = 0;                              // 0 = std::thread::hardware_concurrency()
  std::map<uint64_t, std::string> exclude_streams;  // --exclude-streams: native ID -> reason
  bool has_select_ids = false;                  // --select-ids given
  std::vector<uint64_t> select_ids;             //   IDs in file order
  bool accept_derived = true;                   // false = --strict-derived
  bool derived_prefix = false;                  // --derived-prefix: store the stored prefix of reader-computed streams (old behaviour)
  bool decl = false;                            // --decl F: proven declaration kinds (scope kind, var type, enum tables) into Result::decl
  bool decl_codes = false;                      // --decl-codes F: every scope and var with its source code, every decoded enum (DIAGNOSTIC listing for the proof compare)
  bool typed = false;                           // --typed F: decode real (field 16) and string (field 19) streams into Result::typed
  bool late_class = false;                      // --late-class F: class members that start at their instance's creation are carried (Result::late_ok)
  bool keep_late = false;                       // (library only: sigread LinkOptions::keep_late) a stream that starts after the dump start is planned;
                                                //   the per-stream rule names it on first use (sigread File::check), for readers that read its rows themselves
  bool carrier_streams = false;                 // (library only: sigread LinkOptions::carrier_streams) each not-listed carrier with an ID is planned as
                                                //   a stream named $carrier_id_<ID> in its scope, for a reader that reads it by ID (the computed side); never in a converted file
  bool ids = false;                             // --ids F: one row per declaration in file order (DIAGNOSTIC id map; no value decode)
  bool port_links = false;                      // link x=0 IDENTITY port copies from the FSDB. OFF by default, opt-in --port-links
  std::string force_log;                        // simulator force log (--force-log F); forced components are never linked
  std::string force_report;                     // --force-report F: one TSV row per force-log target with the match rule that fired
  bool links_file_rule = true;                  // with port links: a port copy with its own stream refuses every link in the file (always on; --no-links-file-rule turns it off only in the test build, FPLAN_TEST_HOOKS)
  bool own_stream_links = false;                // --own-stream-links: per-net own-stream link rule (no file-wide refusal); the per-name own-stream rule
  std::shared_ptr<NamedCache> named_cache;      // named open: the declaration skim kept between passes and plans of the same file (sigread plan_more)
  bool named_empty_ok = false;                  // named open: no plannable stream gives an empty plan (the asked declarations and refusals kept)
  bool link_decisions = false;                  // Result::link_decisions: one row per decoded port link and per refused port copy (in-process callers only)
  bool links_off_view = false;                  // Result::link_views (+ ids_off with Options::ids): each declared ID as with port links off too (in-process callers only)
  bool own_streams = false;                     // --own-streams-out F: list every value id on a net where a port copy has its own stream (Result::own_streams)
  bool full_scope = false;                      // --full-scope-dump, the producer declares a FULL-SCOPE dump of the linked scopes
  bool emit_text = true;                        // build Result::plan (FSRAWPLAN3 text)
  bool emit_struct = false;                     // build Result::sp (same plan as structs; no text needed)
  bool emit_names = false;                      // with emit_struct: the declarations as Result::names (one slot per V/D line, in plan order) and
                                                //   PlanVar::head / aliases left empty (no head text); with refusal_scope_ids, Refusal::names_node
  // emit_text with a sink: the plan text is handed to plan_sink in order, in pieces (no whole-plan copy is held);
  // Result::plan stays empty and Result::plan_bytes is the byte count. A false return fails the build.
  std::function<bool(const char*, size_t)> plan_sink;
  bool refusal_scopes = true;                   // fill Refusal::scope (components); the CLI needs them only for --undeclared
  bool refusal_scope_ids = false;               // with refusal_scopes: Refusal::scope_ix (a scope id) + Result::scope_recs (the
                                                //   scope record tables, handed over at the end) instead of a component copy in each Refusal::scope
  bool crc = true;                              // false: no whole-file CRC (StructPlan::crc = 0); for in-place readers that do not print the plan
  bool skip_dirs = false;                       // with allow_partial: a later tree directory holding a record kind not read is left out (its IDs listed by ID), not the file;
                                                //   false = refuse such a file whole (library callers that do not show the listing). The CLI and fsdb-compat-check set it
  bool index_willneed = false;                  // advise each index block's range before decoding (cold opens read only those)
  bool dump_off = false;                        // read a dump-off stream into the plan's O section; false = refuse such a file whole (the CLI sets it)
  bool assertions = false;                      // --assertions F: read each assertion declaration's records (Result::assertions; assert_records.h)
  // (library only: sigread File::open_named) plan only the declarations in these scopes (full scope names, each
  // a dot-prefix of an asked name). With port_links, the links are decoded only when an asked name or ID has no stream of
  // its own, and then the members of the asked nets are planned too. Empty = the whole file (default).
  std::vector<std::string> named_scopes;
  // (library only: sigread File::open_named with IDs) also plan every scope that holds a declaration with one of these value IDs
  // (the IDs a computed name's inputs use); with carrier_streams, an unlisted carrier there is planned as $carrier_id_<ID>.
  std::vector<uint64_t> named_ids;
  // (library only) the asked full names of a named open: only their nets (and the named_ids' nets) are resolved for port links
  std::vector<std::string> named_names;
};

// Structured FSRAWPLAN3: exactly the content of the text plan (to_text() reproduces it byte for byte).
struct PlanBlock { uint64_t off; uint32_t size, period; };                       // B / C lines
struct PlanPeriod { uint64_t begin, end; bool direct; std::vector<uint64_t> delta; };  // T lines (direct = empty table)
struct PlanWindow { uint32_t period; uint64_t start, end; };                      // W lines
struct PlanRec {  // R lines; same fields as "R kind period count index_block vc block offset begin end"
  char kind;       // 'S' scalar inline, 'I' bus inline, 'B' bus
  uint32_t period; uint64_t count; uint32_t index_blk, vc, block, offset; uint64_t begin, end;
};
struct PlanVar {
  uint64_t id; uint32_t bits; int64_t left, right;
  std::string head;                  // "bits left right nparts <scope hex...> <name hex>" (V line minus id/nrec)
  std::vector<std::string> aliases;  // alias lines minus the leading "D "
  std::vector<PlanRec> recs;
};
struct StructPlan {
  uint64_t size = 0; uint32_t crc = 0; int scale = 0; uint64_t tmin = 0, tmax = 0;
  uint64_t text_bytes = 0;  // size the FSRAWPLAN3 text would have
  std::vector<PlanBlock> bus, index_blk; std::vector<PlanPeriod> periods; std::vector<PlanWindow> windows; std::vector<PlanVar> vars;
  std::vector<PlanRec> doff;  // O section: the dump-off stream's records (1-bit inline), empty when never switched off
};
std::string to_text(const StructPlan& sp, int threads = 0);

// One assertion declaration (Options::assertions): its refusal row, its own value ID, and its records (word: index into
// Result::asrt_words, the file's string table), or why they were not read. No records and no why: the dump holds no
// records for it.
struct AsrtRec3 { uint64_t time, begin; uint32_t word; };
struct AsrtOut { size_t refusal = 0; uint64_t id = 0; std::string why; std::vector<AsrtRec3> recs; };
struct Refusal {
  std::string reason;
  uint64_t ident;
  std::string full_name;
  // declaration of the refused var (for --undeclared): scope path components, leaf name, range, kind of value
  std::vector<std::string> scope; uint32_t scope_ix = UINT32_MAX; std::string name; int64_t bits = 0, left = 0, right = 0; bool is_string = false; int nonbit = 0;  // nonbit: 1 real, 2 event
  uint32_t names_node = UINT32_MAX;  // Options::emit_names + refusal_scope_ids: the scope as a Result::names node (UINT32_MAX: none)
  uint64_t aid = 0;       // an assertion declaration's own value ID (ident stays 0)
  bool excluded = false;  // listed in Options::exclude_streams (the converter's re-plan): reason = the caller's text, unchanged
};

struct Derived {  // summary['derived_after'] rows: (idcode, stream_id, T file units, full_name)
  uint64_t ident, stream_id, t;
  std::string full_name;
};

struct Result {
  std::string plan;              // FSRAWPLAN3 text (empty when Options::plan_sink took it)
  uint64_t plan_bytes = 0;       // plan text bytes (built or handed to the sink)
  std::vector<Refusal> refusals;  // reference planner order (report .refusals.tsv)
  struct ScopeRecs {  // Options::refusal_scope_ids: scope id -> first record; record -> parent record, component name
    std::vector<uint32_t> first; std::vector<int32_t> parent; std::vector<std::string> rname;
    std::vector<std::string> components(uint32_t id) const {
      std::vector<std::string> v; for (int32_t a = int32_t(first[id]); a >= 0; a = parent[a]) v.push_back(rname[a]);
      std::reverse(v.begin(), v.end()); return v;
    }
  } scope_recs;
  std::vector<Derived> derived;   // export order
  std::string summary_json;       // json.dumps(summary, sort_keys=True)      (stdout line)
  std::string report_json;        // json.dumps(summary, indent=1, sort_keys=True) + "\n" (report .json)
  int scale_exponent = 0;
  std::string stats;              // DIAGNOSTIC phase timings (stderr)
  StructPlan sp;                  // filled when Options::emit_struct
  plannames::Names names;         // filled when Options::emit_names
  std::string typed;              // --typed side file text (FSTYPED1), empty unless Options::typed
  std::string decl, decl_note;    // --decl side file text (FSDECL1) and the report's decl_note, empty unless Options::decl
  uint64_t decl_set = 0, decl_scopes = 0;
  std::string decl_codes;         // --decl-codes listing (FSDECLCODES1 body), empty unless Options::decl_codes
  std::string late_ok;            // --late-class side file body: one "<V line ID> <creation time>" line per carried late class member
  uint64_t late_ok_vars = 0;
  std::string force_log_bytes; bool force_log_read = false;  // the force log exactly as parsed (the check record hashes these bytes)
  uint64_t typed_vars = 0, typed_rows = 0;
  std::string port_links;         // one-line PORTLINKS summary (stderr), empty unless Options::port_links
  // Options::link_decisions: the link rules' decision for every decoded link pair (copy, its owner or, when linked, the
  // stored ID it reads; rule as in the FPLAN_PL_DUMP status column) and for every copy the decode refused (copy, candidate
  // or 0, the decode status). Rules: linked, carried_via_alias, skip_*, refused_*, name_collision, width_mismatch;
  // decode: no_path, multi_owner, held_unproven, x_nonzero_refused.
  struct LinkDecision { uint64_t copy, source; const char* rule; };
  std::vector<LinkDecision> link_decisions;
  // Options::links_off_view: per declared value ID (declaration order, each ID once), the ID its values are read from and
  // whether it has values, with the port links of this plan (on) and without them (off); ids_off: the FSIDS1 rows as a
  // plan with port links off resolves them
  struct LinkView { uint64_t id, on, off; bool on_values, off_values; };
  std::vector<LinkView> link_views; std::string ids_off;
  std::unordered_map<uint64_t, std::string> link_reason;  // port copy id -> WCZ reason text when its link was refused by a full-scope / force-log rule
  std::string force_report;       // --force-report text (empty unless Options::port_links and a log was given)
  std::string port_links_note;    // one stderr line: links ON and no force log given
  // When not empty: the WCZ reason text for every port copy left without a link (in place of "port copy: values not linked
  // yet"), so that no computed value from a side file is filled for it. Set when the file shows a possible force or deposit
  // (a port copy with its own stream and no usable force log), when a usable force log lists forced nets, or when the port
  // links were not decoded (a force or deposit cannot be ruled out).
  std::string claim_block;
  std::vector<uint64_t> own_streams;  // --own-streams-out: ids of every member (link pairs + alias table) of a net with an own-stream port copy, ascending
  std::string pl_json_scope, pl_json_force;  // report keys port_links_full_scope / force_log (links ON only)
  std::string ids;                // --ids side file (FSIDS1), empty unless Options::ids
  std::vector<uint64_t> unref_ids;  // class-object layout: value-carrying native IDs no declaration references (ascending)
  std::vector<std::pair<uint64_t, std::string>> unref_dir;  // of unref_ids: the ones a skipped later tree directory introduces (ID, reason)
  std::vector<AsrtOut> assertions;  // Options::assertions: one per assertion declaration in the refusal list, in its order
  std::vector<std::string> asrt_words;  // Options::assertions: the file's string table (AsrtRec3::word indexes it)
  uint64_t stored_streams = 0;    // native IDs with a stream in the file's value index (every open, named or whole)
};

// Returns false and sets err (the text printed after "plan3 rejected: ") on rejection.
// data/n: the whole FSDB file (e.g. a read-only mmap). Thread-safe; no global state.
bool build(const uint8_t* data, size_t n, const Options& opt, Result& out, std::string& err);
// The declared width and range of each asked value ID, from the declaration records alone (no index, no links, no
// stream planning). nc (optional): the named open's cache; its record skim is reused and filled. declared = false: no
// declaration of the file carries this ID (a port-copy carrier, or an ID the file does not have). decls = the number of
// declarations with the ID; bits/left/right are its first declaration's.
struct IdWidth { uint64_t id = 0; bool declared = false; uint32_t decls = 0; int64_t bits = 0, left = 0, right = 0; };
bool id_widths(const uint8_t* data, size_t n, const std::vector<uint64_t>& ids, NamedCache* nc, std::vector<IdWidth>& out, std::string& err);
// The default open (sigread File::open_tree): the time header, the scope tree and the variable record count, with no
// declaration listed and no stream planned. nc keeps the scope tree and the record skim for the calls below and for a
// later named plan. parent[i] / comp[i]: scope name id i (scopeintern::ROOT for a top scope).
struct TreeInfo { int scale = 0; uint64_t tmin = 0, tmax = 0; std::vector<uint32_t> parent; std::vector<std::string> comp; uint64_t records = 0; };
bool tree_info(const uint8_t* data, size_t n, NamedCache* nc, TreeInfo& out, std::string& err);
// every name declared in each asked scope (full scope names), in record order, without planning: ord = the declaring
// record's ordinal in file order (later tree directories continue the count; the same in every open of the file;
// UINT64_MAX for a name a scope record declares), id = its value ID (0: declared without one), why = the declaration
// refusal when the planner refuses it before any stream is read (else "").
struct ScopeDecl { uint64_t ord = UINT64_MAX; std::string name; uint64_t id = 0; int64_t bits = 0, left = 0, right = 0; uint8_t tag = 0, kind = 4; std::string why; };  // kind: 0 bit vector, 1 real, 2 string, 3 event, 4 declared with no values
// the full scope name holding the record with ordinal ord (a ScopeDecl::ord), from the scope links and their record
// ordinals tree_info cached in nc; a dump with one tree directory only (false with err otherwise)
bool ord_scope(NamedCache* nc, uint64_t ord, std::string& scope, std::string& err);
// decode the port links into nc (as a named plan does on its first need), so a later named plan of the same file finds them
void prefetch_links(const uint8_t* data, size_t n, NamedCache* nc);
bool scope_decls(const uint8_t* data, size_t n, NamedCache* nc, const std::vector<std::string>& scopes, std::vector<std::vector<ScopeDecl>>& out, std::string& err);

}  // namespace fplan

// Convenience entry point for in-process callers (GPU converter).
bool fplan_build(const uint8_t* data, size_t n, const fplan::Options& opt, std::string& planText, std::string& err);
// Structured plan, no text built (opt.emit_text/emit_struct are overridden). Same checks and rejections as the text path.
bool fplan_build_struct(const uint8_t* data, size_t n, const fplan::Options& opt, fplan::StructPlan& plan, std::string& err);
