// SPDX-License-Identifier: MIT
// assert_records.h: the records of an assertion declaration (tags 0x36 / 0x38 / 0x3e), read from its own value ID's
// stream (Options::assertions, fplan --assertions F). Included by fplan.cpp inside its namespace, after the index
// locator and the time dictionaries. The rules below were checked record for record against the reference reader's
// listings on small fixture dumps made under every combination of the recording options, and on a full-chip dump.
// Anything else refuses that one assertion by name (AsrtOut::why); the rest of the file is planned as before.
//
// Outcome words: the file's string table. The header's u64 at 0x420 is the offset of a block: u32 (not used), u32 0,
// u32 length, then a checked payload of that length decoded in two stages; the strings are 0-terminated, back to
// back. A record's outcome code is the index of its word in that table. A file whose table does not read has its
// assertions refused by name.
// Field order: header byte 0x846. 1: code, then duration. 0: duration, then code.
// Index record: the ordinary bus-record layout, as record() reads it, except that bit 6 of the second byte is allowed
// (the stream holds records that share the previous record's time). Bit 7, inline records and a start-time summary
// flag other than 0 or 0x4 refuse the name. The index records chain like an ordinary stream's, one per period.
// Stream: the header 1b 03 10 00 00 00, then records until 0xc0 / 0xc1. Each record starts with a flag byte:
//   bits 0-1  width of the outcome code: 0 = 1 byte, 1 = 2 bytes (wider is not read)
//   bits 2-3  width of the duration: 0 = 1 byte, 1 = 2 bytes (wider is not read)
//   bits 4-5  the time code: 1, 2 or 4 bytes, an index into the period's time-delta dictionary as for ordinary
//             streams; 3 = the same time as the previous record (only with index bit 6, never first)
//   bits 6-7  0
// then the time code, then the code and the duration in the file's field order. The end time is the record time; the
// begin time is the record time minus the duration.
// Controls (the words on, off and kill; only with field order 1, code width 1 byte): flag bits 2-3 = 0: the code and
// two bytes; = 3 (flag 0x0c): the code and one byte. Those bytes are skipped (not interpreted); begin = end = the
// record time. A control in field order 0, or any other control flag, refuses the name.
#pragma once

struct AsrtWords { std::vector<std::string> s; std::string why; unsigned layout = 0; };  // why: the table or layout does not read

inline AsrtWords asrt_words(const Raw& r) {
  AsrtWords w; w.layout = unsigned(r.u(0x846, 1));
  Err e = capture([&] {
    if (w.layout > 1) throw ParseError("assertion field-order byte " + hx(w.layout) + " (not read)");
    const uint64_t o = r.u(0x420, 8); if (!o) throw ParseError("no string table");
    r.need(o, 12); const uint64_t len = r.u(o + 8, 4);
    if (r.u(o + 4, 4) != 0 || !len) throw ParseError("string table block header");
    r.need(o + 12, len);
    Bytes d = fsdbraw::decode_stages(r.b + o + 12, len, {0, 0}, true, MB2 * 8);
    if (d.empty() || d.back() != 0) throw ParseError("string table not 0-terminated");
    size_t i = 0; while (i < d.size()) { size_t e = i; while (d[e]) e++; w.s.emplace_back((const char*)d.data() + i, e - i); i = e + 1; }
  });
  if (e) { w.why = "string table: " + e.msg; w.s.clear(); }
  return w;
}
inline bool asrt_is_control(const std::string& x) { return x == "on" || x == "off" || x == "kill"; }

// Reads one assertion's records; throws ParseError with the reason (the caller refuses the name with it).
inline void asrt_decode(const Locator& nv, const Tables& tables, const AsrtWords& W, uint64_t logical, std::vector<AsrtRec3>& out) {
  if (!W.why.empty()) throw ParseError(W.why);
  struct IR { uint32_t period; uint64_t count, begin, end; bool same; uint32_t bus; size_t off; };
  std::vector<IR> chain; uint64_t seen = 0;
  while (logical) {
    if (++seen > nv.index_limit) throw ParseError("index: index cycle/limit");
    const uint64_t index = logical >> 16, off = logical & 0xffff;
    if (index >= nv.index_blk.size()) throw ParseError("index: logical index block number");
    if (nv.cerr[index]) nv.cerr[index].raise();
    const Bytes& raw = nv.cdec[index]; const uint8_t* b = raw.data(); const size_t n = raw.size(); size_t p = off;
    auto num = [&](unsigned k) -> uint64_t { if (p + k > n) throw ParseError("index: truncated index record"); uint64_t v = le(b + p, k); p += k; return v; };
    auto sot = [&](unsigned mode) -> uint64_t {
      if (mode == 3) { if (p + 8 > n) throw ParseError("index: truncated index record"); uint64_t hi = le(b + p, 4), lo = le(b + p + 4, 4); p += 8; return (hi << 32) | lo; }
      return num(mode == 0 ? 1 : mode == 1 ? 2 : 4);
    };
    const unsigned flag = unsigned(num(1)), second = unsigned(num(1));
    if ((flag & 3) == 3) throw ParseError("index: extended64-bit backdelta unsupported");
    const uint64_t delta = num(1u << (flag & 3));
    if (delta >= logical && delta) throw ParseError("index: invalid backward index delta");
    if ((flag & 0xc0) == 0xc0) throw ParseError("an inline index record (not read for assertions)");
    if (fc_arm("asbit6") && (second & 0x40)) throw ParseError("index second byte " + hx(second) + " (red: bit 6 not read)");
    if (second & 0x80) throw ParseError("index second byte " + hx(second) + " (not read for assertions)");
    const uint64_t vc = num(1u << ((flag >> 2) & 3)); sot((flag >> 4) & 3);
    const unsigned mode = flag >> 6; const uint64_t count = num(mode == 0 ? 1 : mode == 1 ? 2 : 4);
    const uint64_t begin = sot(second & 3), end = sot((second >> 2) & 3);
    const uint64_t bi = vc >> 16, bo = vc & 0xffff;
    if (bi >= nv.bus.size() || nv.bus[bi].period != nv.index_blk[index].period || begin > end || !count) throw ParseError("index: bus reference/range/count invalid");
    chain.push_back({nv.index_blk[index].period, count, begin, end, (second & 0x40) != 0, uint32_t(bi), size_t(bo)});
    logical = delta ? logical - delta : 0;
  }
  std::reverse(chain.begin(), chain.end());
  for (size_t i = 1; i < chain.size(); i++) if (chain[i - 1].period >= chain[i].period) throw ParseError("index: repeated/backwards stream period");
  std::map<uint32_t, Bytes> blocks;  // decoded bus blocks of this name (a chained stream reads one or two per period)
  auto block = [&](uint32_t i) -> const Bytes& {
    auto it = blocks.find(i); if (it != blocks.end()) return it->second;
    if (blocks.size() >= 4) blocks.clear();
    const BlockDesc& d = nv.bus[i]; nv.r.need(d.offset, d.size);
    Bytes x = fsdbraw::decode_stages(nv.r.b + d.offset, d.size, {2, 0}, true, MB2);
    if (x.empty() || x.size() > 65536) throw ParseError("decoded bus block length");
    return blocks.emplace(i, std::move(x)).first->second;
  };
  const std::vector<std::string>& S = W.s; uint64_t prev_time = 0; bool any = false;
  for (const IR& ir : chain) {
    const Period& per = nv.periods.at(ir.period);
    const uint64_t t0 = tables.start.at(ir.period), t1 = tables.start.at(ir.period + 1);
    if (t0 == t1) throw ParseError("a direct-time period (not read for assertions)");
    const uint64_t* dict = tables.vals.data() + t0; const uint64_t nd = t1 - t0;
    uint32_t bi = ir.bus; size_t p = ir.off;
    auto byte = [&]() -> uint8_t {
      for (;;) { const Bytes& d = block(bi); if (p < d.size()) return d[p++];
        if (bi + 1 >= nv.bus.size() || nv.bus[bi + 1].period != ir.period) throw ParseError("assertion stream runs past its period's blocks");
        bi++; p = 0; }
    };
    auto num = [&](unsigned k) { uint64_t v = 0; for (unsigned j = 0; j < k; j++) v |= uint64_t(byte()) << (8 * j); return v; };
    auto word = [&](uint64_t c) -> uint32_t { if (c >= S.size()) throw ParseError("outcome code " + u2s(c) + " outside the string table");
      if (S[c].empty() || S[c].size() > 255) throw ParseError("outcome word " + u2s(c) + " is empty or over 255 bytes"); return uint32_t(c); };
    static const uint8_t H[6] = {0x1b, 0x03, 0x10, 0x00, 0x00, 0x00};
    for (unsigned j = 0; j < 6; j++) if (byte() != H[j]) throw ParseError("assertion stream header (not read)");
    uint64_t t = 0, got = 0, first = 0, last = 0;
    for (;;) {
      const uint8_t f = byte();
      if (f == 0xc0 || f == 0xc1) break;
      if (got >= ir.count) throw ParseError("assertion stream holds more records than its index record");
      if (f & 0xc0) throw ParseError("assertion record flag " + hx(f) + " (not read)");
      const unsigned cw = f & 3, dw = (f >> 2) & 3, tm = (f >> 4) & 3;
      if (cw > 1) throw ParseError("assertion outcome code width " + hx(f) + " (not read)");
      if (tm == 3) { if (!ir.same || !got) throw ParseError("a same-time assertion record without the index bit"); }
      else { const uint64_t code = num(1u << tm); if (code >= nd) throw ParseError("VC delta code outside native dictionary");
        if (dict[code] > UINT64_MAX - t) throw ParseError("VC timestamp overflow"); t += dict[code]; }
      uint32_t w; uint64_t begin = t;
      if (W.layout == 1) {
        w = word(num(1u << cw));
        if (asrt_is_control(S[w])) {
          if (cw != 0 || (f & 0x30) == 0x30) throw ParseError("assertion control record flag " + hx(f) + " (not read)");
          if (dw == 0) { byte(); byte(); } else if (dw == 3) byte(); else throw ParseError("assertion control record flag " + hx(f) + " (not read)");
        } else {
          if (dw > 1) throw ParseError("assertion record duration width " + hx(f) + " (not read)");
          const uint64_t d = num(1u << dw); if (d > t) throw ParseError("assertion attempt begins before time 0"); begin = t - d;
        }
      } else {
        if (dw > 1) throw ParseError("assertion record duration width " + hx(f) + " (not read)");
        const uint64_t d = num(1u << dw); w = word(num(1u << cw));
        if (asrt_is_control(S[w])) throw ParseError("a control record in field order 0 (not read)");
        if (d > t) throw ParseError("assertion attempt begins before time 0"); begin = t - d;
      }
      if (!(t >= per.begin && t <= per.end)) throw ParseError("value timestamp outside range");
      if (any && t < prev_time) throw ParseError("assertion record times go backwards");
      if (!got) first = t; last = t; got++; any = true; prev_time = t;
      out.push_back({t, begin, w});
    }
    if (got != ir.count) throw ParseError("native record count mismatch");
    if (first != ir.begin || last != ir.end) throw ParseError("native record range mismatch");
  }
}
