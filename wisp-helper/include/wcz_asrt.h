// SPDX-License-Identifier: MIT
// wcz_asrt.h: the assertion records segment (type 13, OPTIONAL; compat_features bit 5). spec/ext/assertion-records.md.
//
// An assertion's history is a list of records, each with a record time, a begin time and an outcome word, kept in the
// order the source gave them (attempts can overlap, and several can end at one time). The record time is the end
// time. The segment holds, per assertion var, a list of blocks; each block is one zstd frame of records:
//   varint dt (from the previous record in the block; the first record's dt is from the block's t_first, so 0),
//   varint length (record time minus begin), varint word (an index into the segment's word list).
//
//   AsrtBuilder b; b.add(var, records); ... std::vector<uint8_t> body; b.build(body, err);   (writer side)
//   SegWriter::setAssertionRecords(body)  with Options.assertionRecords (compat bit 5)
//   AsrtSection s; s.load(reader, err) ... s.records / s.window / s.point / s.verifyAll       (reader side)
//
// Untrusted input: load() checks the segment's tables and word list; each block is checked when it is decoded
// (verifyAll() decodes every block). Every refusal names its reason, starting "assertion records: ".
#pragma once
#include "wcz_seg.h"
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace wcz {

enum { SEG_ASRT = 13 };
static const uint32_t ASRT_HDR = 48, ASRT_AENT = 16, ASRT_BENT = 48;
static const uint32_t ASRT_MAX_BLOCK_RECORDS = 65536, ASRT_MAX_WORDS = 65536, ASRT_MAX_WORD_LEN = 255;
static const uint64_t ASRT_MAX_BLOCK_RSIZE = 30ull * ASRT_MAX_BLOCK_RECORDS;  // three varints of at most 10 bytes per record
// reason code for a var whose history is in this segment (SPEC §II.4.7 code 8)
enum { VR_ASSERTION_RECORDS = 8 };

// One record as stored: time = record time = end; begin = time - length; word = index into the word list.
struct AsrtRec { uint64_t time = 0, begin = 0; uint32_t word = 0; };
// One record as the writer is given it: the word as text.
struct AsrtIn { uint64_t time = 0, begin = 0; std::string word; };

// A word that names a control record (switches checking or ends the attempts in flight), not a result.
static inline bool asrtControlWord(const std::string &w) { return w == "on" || w == "off" || w == "kill"; }

namespace asrtdetail {
inline bool fail(std::string &err, const std::string &m) { err = "assertion records: " + m; return false; }
inline void putU(std::vector<uint8_t> &b, uint64_t v) { putVar(b, v); }
}  // namespace asrtdetail

// ---------------------------------------------------------------- writer side
class AsrtBuilder {
 public:
  explicit AsrtBuilder(uint32_t blockRecords = 4096, int level = 3) : per_(blockRecords), level_(level) {}
  // var: the assertion's var index in the file. Records in the source's order; var indexes strictly increasing
  // over add() calls. An assertion with no records may be added (it is listed with no blocks).
  bool add(uint32_t var, const std::vector<AsrtIn> &recs, std::string &err) {
    if (!vars_.empty() && var <= vars_.back().var) return asrtdetail::fail(err, "vars must be added in strictly increasing order");
    A a; a.var = var; uint64_t prev = 0;
    for (size_t i = 0; i < recs.size(); i++) {
      const AsrtIn &r = recs[i];
      if (r.begin > r.time) return asrtdetail::fail(err, "var " + std::to_string(var) + " record " + std::to_string(i + 1) + ": begin after the record time");
      if (i && r.time < prev) return asrtdetail::fail(err, "var " + std::to_string(var) + " record " + std::to_string(i + 1) + ": record time before the previous record's");
      if (r.word.empty() || r.word.size() > ASRT_MAX_WORD_LEN || r.word.find('\0') != std::string::npos) return asrtdetail::fail(err, "var " + std::to_string(var) + " record " + std::to_string(i + 1) + ": word empty, longer than 255 bytes or holding a NUL");
      auto it = wix_.find(r.word);
      uint32_t w;
      if (it == wix_.end()) { if (words_.size() >= ASRT_MAX_WORDS) return asrtdetail::fail(err, "more than 65536 distinct words"); w = (uint32_t)words_.size(); wix_.emplace(r.word, w); words_.push_back(r.word); }
      else w = it->second;
      a.recs.push_back(AsrtRec{r.time, r.begin, w}); prev = r.time;
    }
    vars_.push_back(std::move(a)); return true;
  }
  bool empty() const { return vars_.empty(); }
  uint64_t records() const { uint64_t n = 0; for (auto &a : vars_) n += a.recs.size(); return n; }
  // the segment body (a multiple of 8 bytes)
  bool build(std::vector<uint8_t> &body, std::string &err) const {
    if (vars_.empty() || !records()) return asrtdetail::fail(err, "no record to write (a file without records has no assertion records segment)");
    struct BE { uint32_t var, count; uint64_t t0, t1, bmin, off; uint32_t csize, rsize; };
    std::vector<BE> be; std::vector<uint8_t> data; std::vector<uint32_t> first(vars_.size()), nb(vars_.size());
    ZSTD_CCtx *zc = ZSTD_createCCtx(); if (!zc) return asrtdetail::fail(err, "zstd context");
    ZSTD_CCtx_setParameter(zc, ZSTD_c_compressionLevel, level_); ZSTD_CCtx_setParameter(zc, ZSTD_c_checksumFlag, 0); ZSTD_CCtx_setParameter(zc, ZSTD_c_contentSizeFlag, 1);
    std::vector<uint8_t> raw, cb;
    for (size_t k = 0; k < vars_.size(); k++) {
      const A &a = vars_[k]; first[k] = (uint32_t)be.size(); nb[k] = 0;
      for (size_t s = 0; s < a.recs.size(); s += per_) {
        const size_t e = std::min(a.recs.size(), s + (size_t)per_);
        raw.clear(); uint64_t t = a.recs[s].time, bmin = ~0ull;
        for (size_t i = s; i < e; i++) { const AsrtRec &r = a.recs[i]; asrtdetail::putU(raw, r.time - t); asrtdetail::putU(raw, r.time - r.begin); asrtdetail::putU(raw, r.word); t = r.time; bmin = std::min(bmin, r.begin); }
        cb.resize(ZSTD_compressBound(raw.size()));
        const size_t c = ZSTD_compress2(zc, cb.data(), cb.size(), raw.data(), raw.size());
        if (ZSTD_isError(c)) { ZSTD_freeCCtx(zc); return asrtdetail::fail(err, "zstd compress failed"); }
        be.push_back(BE{a.var, (uint32_t)(e - s), a.recs[s].time, a.recs[e - 1].time, bmin, (uint64_t)data.size(), (uint32_t)c, (uint32_t)raw.size()});
        data.insert(data.end(), cb.begin(), cb.begin() + c); nb[k]++;
      }
    }
    ZSTD_freeCCtx(zc);
    pad8(data);
    std::vector<uint8_t> wl; for (auto &w : words_) { wl.push_back((uint8_t)w.size()); wl.insert(wl.end(), w.begin(), w.end()); } pad8(wl);
    body.clear();
    p32(body, (uint32_t)vars_.size()); p32(body, (uint32_t)words_.size()); p32(body, (uint32_t)be.size()); p32(body, 0);
    p64(body, wl.size()); p64(body, records()); p64(body, data.size()); p64(body, 0);
    for (size_t k = 0; k < vars_.size(); k++) { p32(body, vars_[k].var); p32(body, first[k]); p32(body, nb[k]); p32(body, 0); }
    for (auto &b : be) { p32(body, b.var); p32(body, b.count); p64(body, b.t0); p64(body, b.t1); p64(body, b.bmin); p64(body, b.off); p32(body, b.csize); p32(body, b.rsize); }
    body.insert(body.end(), wl.begin(), wl.end()); body.insert(body.end(), data.begin(), data.end());
    return true;
  }

 private:
  struct A { uint32_t var; std::vector<AsrtRec> recs; };
  uint32_t per_; int level_; std::vector<A> vars_; std::vector<std::string> words_; std::unordered_map<std::string, uint32_t> wix_;
};

// ---------------------------------------------------------------- reader side
// What a point read at t returns (spec/ext/assertion-records.md): the attempts in flight at t (begin <= t <= time, results
// only, in stored order), the last control record at or before t, and the last result at or before t.
struct AsrtPoint { std::vector<AsrtRec> attempts; bool hasControl = false, hasResult = false; AsrtRec control, result; };

class AsrtSection {
 public:
  struct Block { uint32_t var, count; uint64_t t0, t1, bmin, off; uint32_t csize, rsize; };
  struct Assert { uint32_t var, first, nblocks; uint64_t records; };
  // false + err: the segment is present and compat bit 5 is set, but it breaks a rule (named). true: either loaded
  // (present() true) or there is nothing to load (no segment, or the bit is clear: read as if it had no segment).
  bool load(const SegReader &r, std::string &err) {
    *this = AsrtSection();
    const uint8_t *img = r.image(); const Dict &D = r.dict();
    const SegInfo *seg = nullptr; size_t nseg = 0;
    for (const SegInfo &s : r.segments()) if (s.type == SEG_ASRT) { nseg++; seg = &s; }
    if (!nseg) return true;
    if (!(r.header().compat & COMPAT_ASRT)) { ignored_ = "segment present but compat_features bit 5 is clear (read as if it had none)"; return true; }
    if (nseg > 1) return asrtdetail::fail(err, "more than one assertion records segment");
    if (!(seg->flags & SF_OPTIONAL)) return asrtdetail::fail(err, "the segment's OPTIONAL flag is clear");
    if (xxh64(img + seg->off, SEGH + seg->bodyLen + 24) != seg->xxh) return asrtdetail::fail(err, "segment checksum mismatch");
    return parseBody(img + seg->off + SEGH, seg->bodyLen, D, r.complete() ? r.horizon() : NONE64, err);
  }
  // the body's rules (load() checks the segment's checksum first). tEnd: the file's t_end, or NONE64 for no bound.
  bool parseBody(const uint8_t *b, uint64_t L, const Dict &D, uint64_t tEnd, std::string &err) {
    *this = AsrtSection();
    if (L < ASRT_HDR) return asrtdetail::fail(err, "body shorter than its 48-byte header");
    const uint32_t na = ld32(b), nw = ld32(b + 4), nb = ld32(b + 8);
    const uint64_t wlen = ld64(b + 16), total = ld64(b + 24), dlen = ld64(b + 32);
    if (ld32(b + 12) || ld64(b + 40)) return asrtdetail::fail(err, "header pad is not 0");
    if (!na) return asrtdetail::fail(err, "no assertion listed");
    if (na > D.vars.size()) return asrtdetail::fail(err, "more assertions listed than the file has vars");
    if (nw > ASRT_MAX_WORDS || !nw) return asrtdetail::fail(err, "word count 0 or over 65536");
    if ((wlen & 7) || (dlen & 7)) return asrtdetail::fail(err, "word list or payload length not a multiple of 8");
    const uint64_t need = (uint64_t)ASRT_HDR + (uint64_t)ASRT_AENT * na + (uint64_t)ASRT_BENT * nb;
    if (need > L || wlen > L - need || dlen > L - need - wlen || need + wlen + dlen != L) return asrtdetail::fail(err, "table sizes do not add up to the body length");
    const uint8_t *at = b + ASRT_HDR, *bt = at + (uint64_t)ASRT_AENT * na, *wp = bt + (uint64_t)ASRT_BENT * nb;
    data_ = wp + wlen; dlen_ = dlen;
    // word list: nw entries of (u8 length >= 1, bytes), then zero bytes to wlen
    { const uint8_t *p = wp, *e = wp + wlen; std::unordered_map<std::string, uint32_t> seen;
      for (uint32_t k = 0; k < nw; k++) {
        if (p >= e) return asrtdetail::fail(err, "word list truncated");
        const uint32_t n = *p++; if (!n) return asrtdetail::fail(err, "word " + std::to_string(k) + " is empty");
        if (n > (uint64_t)(e - p)) return asrtdetail::fail(err, "word list truncated");
        std::string w((const char *)p, n); p += n;
        if (w.find('\0') != std::string::npos) return asrtdetail::fail(err, "word " + std::to_string(k) + " holds a NUL byte");
        if (!seen.emplace(w, k).second) return asrtdetail::fail(err, "word " + std::to_string(k) + " repeats an earlier word");
        words_.push_back(std::move(w));
      }
      if ((uint64_t)(e - p) >= 8) return asrtdetail::fail(err, "word list longer than its words");
      for (; p < e; p++) if (*p) return asrtdetail::fail(err, "word list pad is not 0"); }
    // assertion table: vars strictly increasing, each an unsupported var (state 2); blocks listed in order, contiguous
    uint32_t nextBlk = 0; uint64_t sum = 0, off = 0;
    for (uint32_t k = 0; k < na; k++) {
      const uint8_t *q = at + (uint64_t)ASRT_AENT * k; Assert a{ld32(q), ld32(q + 4), ld32(q + 8), 0};
      if (ld32(q + 12)) return asrtdetail::fail(err, "assertion entry " + std::to_string(k) + " pad is not 0");
      if (a.var >= D.vars.size()) return asrtdetail::fail(err, "assertion entry " + std::to_string(k) + " names var " + std::to_string(a.var) + ", which does not exist");
      if (k && a.var <= as_.back().var) return asrtdetail::fail(err, "assertion entries are not in strictly increasing var order");
      if (D.vars[a.var].state != VS_UNSUPPORTED) return asrtdetail::fail(err, "var " + std::to_string(a.var) + " is not in state 2 (unsupported)");
      if (a.first != nextBlk || a.nblocks > nb - nextBlk) return asrtdetail::fail(err, "assertion entry " + std::to_string(k) + ": its blocks do not follow the previous entry's");
      uint64_t prevT1 = 0;
      for (uint32_t j = 0; j < a.nblocks; j++) {
        const uint8_t *e = bt + (uint64_t)ASRT_BENT * (a.first + j);
        Block x{ld32(e), ld32(e + 4), ld64(e + 8), ld64(e + 16), ld64(e + 24), ld64(e + 32), ld32(e + 40), ld32(e + 44)};
        const std::string bn = "block " + std::to_string(a.first + j) + " (var " + std::to_string(a.var) + ")";
        if (x.var != a.var) return asrtdetail::fail(err, bn + ": its var differs from its assertion entry");
        if (!x.count || x.count > ASRT_MAX_BLOCK_RECORDS) return asrtdetail::fail(err, bn + ": record count 0 or over 65536");
        if (x.t0 > x.t1) return asrtdetail::fail(err, bn + ": first record time after the last");
        if (j && x.t0 < prevT1) return asrtdetail::fail(err, bn + ": starts before the previous block's last record time");
        if (x.bmin > x.t0) return asrtdetail::fail(err, bn + ": earliest begin after the first record time");
        if (tEnd != NONE64 && x.t1 > tEnd) return asrtdetail::fail(err, bn + ": last record time after t_end");
        if (x.off != off || !x.csize || x.csize > dlen - off) return asrtdetail::fail(err, bn + ": payload offset or size outside the payload area");
        if (x.rsize < 3ull * x.count || x.rsize > 30ull * x.count) return asrtdetail::fail(err, bn + ": decoded size cannot hold its records");
        off += x.csize; a.records += x.count; prevT1 = x.t1; bl_.push_back(x);
      }
      nextBlk += a.nblocks; sum += a.records; byVar_[a.var] = (uint32_t)as_.size(); as_.push_back(a);
    }
    if (nextBlk != nb) return asrtdetail::fail(err, "block entries not named by any assertion entry");
    if (sum != total) return asrtdetail::fail(err, "the header's record total differs from the blocks' counts");
    if (dlen - off >= 8) return asrtdetail::fail(err, "payload area longer than its blocks");
    for (const uint8_t *p = data_ + off; p < data_ + dlen; p++) if (*p) return asrtdetail::fail(err, "payload pad is not 0");
    present_ = true; return true;
  }
  bool present() const { return present_; }
  const std::string &ignored() const { return ignored_; }  // why a present segment is not used ("" if none)
  const std::vector<Assert> &assertions() const { return as_; }
  const std::vector<std::string> &words() const { return words_; }
  const Assert *find(uint32_t var) const { auto it = byVar_.find(var); return it == byVar_.end() ? nullptr : &as_[it->second]; }
  // block i decoded and checked against its entry
  bool decodeBlock(uint32_t i, std::vector<AsrtRec> &out, std::string &err) const {
    out.clear(); if (i >= bl_.size()) return asrtdetail::fail(err, "block index outside the segment");
    const Block &x = bl_[i]; const std::string bn = "block " + std::to_string(i) + " (var " + std::to_string(x.var) + ")";
    const uint8_t *f = data_ + x.off;
    const unsigned long long fc = ZSTD_findFrameCompressedSize(f, x.csize);
    if (ZSTD_isError(fc) || fc != x.csize) return asrtdetail::fail(err, bn + ": payload is not one zstd frame of its size");
    const unsigned long long cs = ZSTD_getFrameContentSize(f, x.csize);
    if (cs != x.rsize) return asrtdetail::fail(err, bn + ": payload's content size differs from the entry's decoded size");
    std::vector<uint8_t> raw(x.rsize);
    const size_t dn = ZSTD_decompress(raw.data(), raw.size(), f, x.csize);
    if (ZSTD_isError(dn) || dn != x.rsize) return asrtdetail::fail(err, bn + ": payload does not decompress to its decoded size");
    const uint8_t *p = raw.data(), *e = p + raw.size(); uint64_t t = x.t0, bmin = ~0ull;
    out.reserve(x.count);
    for (uint32_t k = 0; k < x.count; k++) {
      uint64_t dt, len, w;
      if (!getVar(p, e, dt) || !getVar(p, e, len) || !getVar(p, e, w)) return asrtdetail::fail(err, bn + " record " + std::to_string(k) + ": bad or truncated varint");
      if (!k && dt) return asrtdetail::fail(err, bn + ": the first record's time delta is not 0");
      if (dt > x.t1 - t) return asrtdetail::fail(err, bn + " record " + std::to_string(k) + ": record time after the block's last record time");
      t += dt;
      if (len > t) return asrtdetail::fail(err, bn + " record " + std::to_string(k) + ": length longer than its record time");
      if (w >= words_.size()) return asrtdetail::fail(err, bn + " record " + std::to_string(k) + ": word number outside the word list");
      out.push_back(AsrtRec{t, t - len, (uint32_t)w}); bmin = std::min(bmin, t - len);
    }
    if (p != e) return asrtdetail::fail(err, bn + ": bytes left after its records");
    if (t != x.t1) return asrtdetail::fail(err, bn + ": last record time differs from the entry");
    if (bmin != x.bmin) return asrtdetail::fail(err, bn + ": earliest begin differs from the entry");
    return true;
  }
  // every record of the assertion var, in stored order
  bool records(uint32_t var, std::vector<AsrtRec> &out, std::string &err) const {
    out.clear(); const Assert *a = find(var); if (!a) return asrtdetail::fail(err, "var " + std::to_string(var) + " has no assertion entry");
    std::vector<AsrtRec> tmp;
    for (uint32_t j = 0; j < a->nblocks; j++) { if (!decodeBlock(a->first + j, tmp, err)) return false; out.insert(out.end(), tmp.begin(), tmp.end()); }
    return true;
  }
  // every record whose interval [begin, time] touches [a, b], in stored order; blocks whose earliest begin is after b,
  // or whose last record time is before a, are not decoded
  bool window(uint32_t var, uint64_t a, uint64_t b, std::vector<AsrtRec> &out, std::string &err) const {
    out.clear(); const Assert *as = find(var); if (!as) return asrtdetail::fail(err, "var " + std::to_string(var) + " has no assertion entry");
    if (a > b) return asrtdetail::fail(err, "window start after its end");
    std::vector<AsrtRec> tmp;
    for (uint32_t j = 0; j < as->nblocks; j++) {
      const Block &x = bl_[as->first + j]; if (x.t1 < a || x.bmin > b) continue;
      if (!decodeBlock(as->first + j, tmp, err)) return false;
      for (auto &r : tmp) if (r.begin <= b && r.time >= a) out.push_back(r);
    }
    return true;
  }
  bool point(uint32_t var, uint64_t t, AsrtPoint &pt, std::string &err) const {
    pt = AsrtPoint(); const Assert *as = find(var); if (!as) return asrtdetail::fail(err, "var " + std::to_string(var) + " has no assertion entry");
    std::vector<AsrtRec> tmp;
    for (uint32_t j = 0; j < as->nblocks; j++) {
      const Block &x = bl_[as->first + j];
      const bool upTo = x.t0 <= t, inFlight = x.bmin <= t && x.t1 >= t;  // records at or before t; attempts spanning t
      if (!upTo && !inFlight) continue;
      if (!decodeBlock(as->first + j, tmp, err)) return false;
      for (auto &r : tmp) {
        const bool ctl = asrtControlWord(words_[r.word]);
        if (r.time <= t) { if (ctl) { pt.hasControl = true; pt.control = r; } else { pt.hasResult = true; pt.result = r; } }
        if (!ctl && r.begin <= t && r.time >= t) pt.attempts.push_back(r);
      }
    }
    return true;
  }
  // every block decoded and checked
  bool verifyAll(std::string &err, uint64_t *recs = nullptr) const {
    std::vector<AsrtRec> tmp; uint64_t n = 0;
    for (uint32_t i = 0; i < bl_.size(); i++) { if (!decodeBlock(i, tmp, err)) return false; n += tmp.size(); }
    if (recs) *recs = n;
    return true;
  }

 private:
  bool present_ = false; std::string ignored_; const uint8_t *data_ = nullptr; uint64_t dlen_ = 0;
  std::vector<std::string> words_; std::vector<Assert> as_; std::vector<Block> bl_; std::unordered_map<uint32_t, uint32_t> byVar_;
};

}  // namespace wcz
