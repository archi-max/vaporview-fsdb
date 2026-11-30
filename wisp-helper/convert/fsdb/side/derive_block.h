// SPDX-License-Identifier: MIT
// derive_block.h (file-only route): read the derivation block of a dump from its bytes: the port-copy and
// stored tables, the record stream, the op table, the code-block table, the local templates, the tail tuples and the
// constant pool. Same method and results as the reference decoder it was ported from (not shipped).
#pragma once
#include <cstdint>
#include <array>
#include <cstring>
#include <algorithm>
#include <map>
#include <set>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>
#include <zlib.h>

namespace dblk {

static inline uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline int32_t i32(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
#ifdef WCZ_DERIVE_TEST_REDS
inline bool pool_old_cut = false;   // planted red: the earlier constant-section cut, test builds only
#else
constexpr bool pool_old_cut = false;
#endif
// The tail tuple table is taken only from the block directory (tuple_span() below), never from the last template's parsed
// end. derive_side --tuples-end is accepted and does nothing (kept for compatibility).
#ifdef WCZ_DERIVE_TEST_REDS
inline int tuples_red = 0;   // planted reds (test builds only): 1 = table start 4 bytes late (phase), 2 = append a quad with a duplicate key,
                             // 3 = append a duplicate-key quad for each of the last 100 quads
inline int tuples_guard_red = 0;   // planted guard removals (test builds only): bit 0 = a key listed twice keeps its first
                                   // quad; bit 1 = quads are not checked (well formed, instances in the stored tables)
#else
constexpr int tuples_red = 0;
constexpr int tuples_guard_red = 0;
#endif
using Bytes = std::vector<uint8_t>;

// ---- the LZ decoder of the two-stage tables
inline Bytes lz0(const uint8_t *src, size_t n) {
  size_t pos = 0; Bytes out; bool after = false;
  auto b = [&]() -> uint8_t { if (pos >= n) throw std::runtime_error("lz0: input ends"); return src[pos++]; };
  auto lit = [&](size_t k) { if (pos + k > n) throw std::runtime_error("lz0: literal past input"); out.insert(out.end(), src + pos, src + pos + k); pos += k; };
  auto match = [&](size_t d, size_t k) { if (d > out.size()) throw std::runtime_error("lz0: distance"); size_t s = out.size(); for (size_t i = 0; i < k; i++) out.push_back(out[s - d + i]); };
  for (;;) {
    uint8_t t = b();
    if (t <= 31) {
      if (after) { size_t d = 1 + t + ((size_t)b() << 5); match(d, 3); lit(1); after = true; continue; }
      size_t k = t; bool lng = false;
      if (!k) { uint8_t e = b(); lng = e >= 248; k = e <= 248 ? 32 + e : (size_t)256 << (e - 248); }
      lit(k); after = !lng; continue;
    }
    if (t > 63) { size_t d = 1 + (t & 31) + ((size_t)b() << 5); match(d, (t >> 5) + 1); after = false; continue; }
    size_t length = t & 31;
    if (!length) { size_t z = 0; for (;;) { uint8_t v = b(); if (v) { length = z + 31 + v; break; } z += 255; } }
    uint8_t low = b(), high = b(); size_t d = (low & 63) + ((size_t)high << 6);
    if (!d) return out;
    match(d, length + 3); size_t tail = low >> 6; lit(tail); after = tail != 0;
  }
}

struct Key { char k; uint32_t id; };                  // P / T / Q / C op-table kinds, B code block
struct Rec { uint32_t dst; Key key; std::vector<uint32_t> args; };
struct Entry { uint32_t na; Bytes body; uint8_t tag = 0; };   // tag: the entry's leading header byte (0x00 or 0xc0)
struct Tpl { size_t off; uint32_t N, K; std::vector<uint32_t> W; Bytes types; std::vector<Rec> recs; size_t nrec_pos, end; };
struct Trip { uint64_t k, x, v; };
// a root record of a type-3 span: destination local, operands (each one word, or a top-bit word and one or two more words)
struct Root { uint32_t dst; std::vector<std::vector<uint32_t>> ops; };

struct Block {
  bool present = false; std::string none, ver;
  uint32_t NV = 0, K = 0;
  std::vector<Trip> t0, t1, t2;   // t2: the third f0 table (ID -> node), kept as a separate fact, never merged into t1
  std::string t2_why;   // the third table is there but could not be read: why (then t2 is empty; --third-table refuses by name with it)
  size_t nchunks = 0, ntables = 0;   // ntables: tables after joining continuation chunks
  std::vector<uint32_t> W; Bytes types;
  std::vector<Rec> recs; std::vector<Entry> T, B;
  std::vector<Tpl> tpl; std::vector<std::array<uint32_t, 4>> tuples; size_t tuples_gap = 0;   // gap: bytes between the last template's end and the table
  std::string tuples_why;   // why no tuple was read (table not located or not well formed); empty = read
  std::map<uint32_t, Bytes> pool;
  std::map<uint32_t, uint32_t> poolWidth;   // (new cut only)
  std::set<uint32_t> poolNew;               // first-table entries the earlier cut could not read (its 8 bytes had a nonzero 2nd word): newly readable
  std::set<uint32_t> poolAlt;               // entries named by the second (alternate) table: a storage / strength class, not integers   // per-entry width table of the constant section (not used by any rule yet)
  std::map<uint32_t, uint32_t> barity;   // code block index -> words its records hold: the bytecode selector + A+B+C (see read)
  std::vector<Entry> Q;                   // the built-in table records after the code blocks: record k is op Q<k>
  Bytes S, z0;
  // the module map (read_bind below): instance -> module key(s) of the group(s) listing it, module key -> start in S of its
  // type-1 directory entry (the instance's local template). bind_why: why the map was not read ("" = read).
  std::string bind_why = "not read"; std::map<uint64_t, std::vector<uint32_t>> xkey; std::map<uint32_t, uint64_t> key1; size_t bind_groups = 0;
  // block 1's directory: (type, key) -> (start in S, length); dir_why: why it was not read ("" = read)
  std::map<std::pair<unsigned, uint32_t>, std::pair<uint64_t, uint64_t>> dir0, dir1; std::string dir_why = "not read";   // dir0: block 0's
  size_t rec_end = 0, op_at = 0, op_end = 0, txt_at = 0; Bytes op_trailer;   // where the record stream ends, the op table starts, the built-in records start, the first code block's body starts (0: none); op_trailer: always empty (the built-ins are read)
  // type-3 spans: module key -> its root records (key 0xffffffff: the instance-0 roots); a span that does not parse to its
  // exact end has no roots and the reason in roots_why
  std::map<uint32_t, std::vector<Root>> roots; std::map<uint32_t, std::string> roots_why;
};

// inflate one zlib stream at j (fed in 1 MiB slices); -> consumed bytes, or 0 if it is not a complete stream
inline size_t inflate_at(const uint8_t *raw, size_t len, size_t j, Bytes &out) {
  z_stream zs{}; if (inflateInit(&zs) != Z_OK) return 0; out.clear(); uint8_t buf[1 << 16]; size_t q = j; int rc = Z_OK;
  while (rc != Z_STREAM_END && q < len) {
    size_t sl = std::min<size_t>(1 << 20, len - q); zs.next_in = const_cast<uint8_t *>(raw + q); zs.avail_in = (uInt)sl;
    while (zs.avail_in) {
      zs.next_out = buf; zs.avail_out = sizeof buf; rc = inflate(&zs, Z_NO_FLUSH);
      out.insert(out.end(), buf, buf + (sizeof buf - zs.avail_out));
      if (rc == Z_STREAM_END) break;
      if (rc != Z_OK && rc != Z_BUF_ERROR) { inflateEnd(&zs); return 0; }
      if (rc == Z_BUF_ERROR && zs.avail_out) break;
      if (out.size() > (size_t(1) << 31)) { inflateEnd(&zs); return 0; }
    }
    q += sl - zs.avail_in;
    if (rc != Z_STREAM_END && zs.avail_in) { inflateEnd(&zs); return 0; }
  }
  inflateEnd(&zs); return rc == Z_STREAM_END ? q - j : 0;
}

inline std::vector<Trip> trecs(const Bytes &b) {
  static const int Wd[4] = {1, 2, 4, 8}; std::vector<Trip> out; size_t i = 0;
  auto le = [&](size_t o, int w) { uint64_t v = 0; for (int k = 0; k < w; k++) v |= (uint64_t)b.at(o + k) << (8 * k); return v; };
  while (i < b.size()) {
    uint8_t t = b[i]; if (t >> 6 != 3) throw std::runtime_error("table: bad tag");
    int wa = Wd[t & 3], wb = Wd[(t >> 2) & 3], wc = Wd[(t >> 4) & 3];
    out.push_back({le(i + 1, wa), le(i + 1 + wa, wb), le(i + 1 + wa + wb, wc)}); i += 1 + wa + wb + wc;
  }
  return out;
}

// writer release part of the block version string ("<release>-<build stamp>"): equal to the proven release, else the
// whole file is refused (other writer versions are not proven)
inline bool release_is(const std::string &ver, const std::string &proven) { return ver == proven || (ver.size() > proven.size() && ver.compare(0, proven.size(), proven) == 0 && ver[proven.size()] == '-'); }

// where the tail tuple table is. The derivation block holds two outer blocks after its version text: at h0 a
// format word 0x300 and flags 0x27 (64-bit lengths), then per outer block a u64 length and its bytes. The second outer block
// (the one whose frames make S) ends with a directory: its last u32 is a count N, and the N 24-byte entries before it are
// (u64 frame position relative to the block start, u32 offset in that frame's bytes, u32 length low, u32 type | length
// high << 26 in bits 6-7, u32 key). The entries must cover S exactly once (no gap, no overlap, every frame position known).
// The tuple table is the one type-6 entry with key 0: it must end at the end of S and hold whole 16-byte entries.
// Returns "" and the table's offset/length in S, or why it was not located (then no tuple is read).
inline std::string tuple_span(const uint8_t *raw, size_t len, size_t h0, const std::vector<std::pair<size_t, size_t>> &frames, size_t SL,
                              size_t &T0, size_t &TL) {
  if (h0 > len || len - h0 < 16 || u32(raw + h0) != 0x300 || u32(raw + h0 + 4) != 0x27) return "outer block header is not the 64-bit layout";
  const size_t o0 = h0 + 8; const uint64_t l0 = u64(raw + o0); if (l0 > len - o0 - 8) return "first outer block length past the file end";
  const size_t o1 = o0 + 8 + (size_t)l0; if (o1 > len || len - o1 < 8) return "second outer block header past the file end";
  const uint64_t l1 = u64(raw + o1); const size_t s1 = o1 + 8; if (l1 > len - s1 || l1 < 4) return "second outer block length past the file end";
  const size_t e1 = s1 + (size_t)l1; const uint32_t n = u32(raw + e1 - 4);
  if (n == 0 || (uint64_t)n * 24 > l1 - 4) return "block directory count does not fit the block";
  const size_t d = e1 - 4 - (size_t)n * 24;
  std::map<size_t, size_t> fb; for (auto &f : frames) fb[f.first] = f.second;
  std::vector<std::pair<uint64_t, uint64_t>> spans; int n6 = 0;
  for (uint32_t k = 0; k < n; k++) {
    const uint8_t *e = raw + d + 24 * (size_t)k; const uint64_t off = u64(e); const uint32_t packed = u32(e + 8), lo = u32(e + 12), tw = u32(e + 16), key = u32(e + 20);
    const uint64_t L = ((uint64_t)(tw & 0xc0) << 26) | lo; const unsigned type = tw & 0x3f;
    auto f = fb.find(s1 + (size_t)off); if (off > l1 || f == fb.end()) return "block directory entry " + std::to_string(k) + " names no frame of the block";
    const uint64_t st = (uint64_t)f->second + packed; spans.push_back({st, L});
    if (type == 6) { n6++; if (key != 0) return "type-6 directory entry with key " + std::to_string(key); T0 = (size_t)st; TL = (size_t)L; }
  }
  std::sort(spans.begin(), spans.end()); uint64_t at = 0;
  for (auto &p : spans) { if (p.first != at) return "block directory entries do not cover the stream exactly (at " + std::to_string(at) + ")"; at += p.second; }
  if (at != SL) return "block directory entries do not cover the stream exactly (end " + std::to_string(at) + " of " + std::to_string(SL) + ")";
  if (n6 != 1) return std::to_string(n6) + " type-6 directory entries";
  if (T0 + TL != SL || TL % 16) return "type-6 entry does not end the stream in whole 16-byte entries";
  return "";
}
// read the quads of [T0, SL). Every quad must be well formed (every word below 2^28; a key on instance 0 names a
// handle, NV <= local < NV + K; a target on instance 0 names a value below NV + K), else no quad is read.
inline std::string tuple_quads(const uint8_t *s, size_t SL, size_t T0, uint32_t NV, uint32_t K, std::vector<std::array<uint32_t, 4>> &out) {
  out.clear(); if (T0 > SL || ((SL - T0) % 16 && !(tuples_guard_red & 2))) return "tuple table is not whole 16-byte entries";
  const uint64_t VM = (uint64_t)NV + K;
  for (size_t q = T0; q + 16 <= SL; q += 16) {
    uint32_t a = u32(s + q), b = u32(s + q + 4), c = u32(s + q + 8), d = u32(s + q + 12);
    if (!(tuples_guard_red & 2) && (((a | b | c | d) >> 28) || (a == 0 && !(b >= NV && b < VM)) || (c == 0 && d >= VM))) { out.clear(); return "tuple entry at stream offset " + std::to_string(q) + " is not well formed"; }
    out.push_back({a, b, c, d});
  }
  return "";
}
struct ChunkRunError : std::runtime_error { using std::runtime_error::runtime_error; };   // a malformed table chunk run (refused by name)
// The section+0xf0 tables (port-copy table t0, stored table t1, third table t2), each table's rows as one byte run (the
// chunks of a table joined). This is the one reader of these tables: read() below and the planner's port-link decoder
// (fplan/port_links.h) both take them from here. one_chunk: each chunk is a table, the reader before tables were read across
// chunks; callers pass it only from a test-only switch (WCZ_DERIVE_TEST_REDS, PORTLINKS_TEST_REDS).
struct Tables { std::vector<Bytes> t; size_t nchunks = 0; };
inline Tables read_tables(const uint8_t *raw, size_t len, size_t sec, bool one_chunk = false) {
  // ---- section+0xf0 tables: chunks of u32 length + lz0(lz0(...))
  uint64_t p = u64(raw + sec + 0xf0); size_t end = len;
  { const uint8_t mk[4] = {0x21, 0x43, 0x65, 0x87}; for (size_t q = p; q + 4 <= len; q++) if (!memcmp(raw + q, mk, 4)) { end = q; break; } }
  // Each table is written in chunks (u32 length L, then L bytes: L-1 bytes of lz0(lz0(rows)) and one more byte), at most about
  // 1 MiB of rows each; a table longer than one chunk continues in the chunk that follows with no gap (its rows continue the
  // same key sequence), and a zero u32 after a chunk ends the table. So a chunk found d bytes after the previous chunk's data
  // (d counts that chunk's last byte) continues its table when d = 1 and starts the next table when d = 5 and the 4 bytes
  // between are zero. Any other spacing between two chunks is refused by name (the run is not read as tables).
  std::vector<Bytes> chunks; std::vector<std::vector<size_t>> groups; size_t pos = p;
  while (pos + 4 < end && chunks.size() < 65536) {
    bool found = false;
    for (int d = 0; d < 16 && !found; d++) {
      size_t q = pos + d; if (q + 4 > end) break; int64_t n = (int64_t)u32(raw + q) - 1;
      if (!(1 <= n && n <= (int64_t)(end - q - 4))) continue;
      try { Bytes s1 = lz0(raw + q + 4, (size_t)n); Bytes s2 = lz0(s1.data(), s1.size());
        if (chunks.empty() || one_chunk) groups.push_back({});
        else if (d == 5 && u32(raw + pos + 1) == 0) groups.push_back({});
        else if (d != 1) throw ChunkRunError("port-copy / stored tables: chunk " + std::to_string(chunks.size()) + " starts " + std::to_string(d) + " bytes after the previous chunk's data (1 for the same table, 5 with a zero word for the next table)");
        groups.back().push_back(chunks.size()); chunks.push_back(std::move(s2)); pos = q + 4 + n; found = true; }
      catch (const ChunkRunError &) { throw; }
      catch (const std::exception &) {}
    }
    if (!found) break;
  }
  if (groups.size() < 2) throw std::runtime_error("port-copy / stored tables not found");
  Tables T; T.nchunks = chunks.size();
  for (auto &g : groups) { Bytes b; for (size_t k : g) b.insert(b.end(), chunks[k].begin(), chunks[k].end()); T.t.push_back(std::move(b)); }
  return T;
}
// The block's streams: the version text, the first stream z0 (joined across its frames) and S (the frames after the gap,
// joined), with each S frame's file position and its offset in S. The one reader of these streams, as read_tables() above.
// one_frame: z0 is its first frame only (the reader before); callers pass it only from a test-only switch.
struct Streams { std::string ver; size_t vl = 0; Bytes z0, S; std::vector<std::pair<size_t, size_t>> sframes; };
inline Streams read_streams(const uint8_t *raw, size_t len, size_t p538, size_t z0_frame = 262144, bool one_frame = false) {
  Streams R;
  if (p538 > len || len - p538 < 8 || memcmp(raw + p538, "!Ce\x87", 4)) throw std::runtime_error("derivation block magic");
  uint32_t vl = u32(raw + p538 + 4);
  if (vl > len - p538 - 8) throw std::runtime_error("derivation block version length past the end of the file");
  { const char *v = (const char *)raw + p538 + 8; R.ver.assign(v, strnlen(v, vl)); }
  std::vector<Bytes> outs; std::vector<size_t> fpos; size_t i = p538 + 8 + vl;   // fpos: file position of each frame's length word
  while (outs.size() < 2) {
    size_t j = i; Bytes o; size_t c = 0;
    for (;;) {
      if (j >= len) throw std::runtime_error("no framed zlib stream");
      const uint8_t *f = (const uint8_t *)memmem(raw + j, len - j, "\x78\x01", 2); if (!f) throw std::runtime_error("no framed zlib stream");
      j = f - raw; if (j < 4) throw std::runtime_error("no framed zlib stream");
      c = inflate_at(raw, len, j, o); if (c && u32(raw + j - 4) == c) break; j++;
    }
    outs.push_back(std::move(o)); fpos.push_back(j - 4); i = j + c;
    // the first stream (z0) is written in frames of z0_frame bytes like every stream: a z0 longer than one frame continues in
    // the frames that follow it with no gap (S starts after a gap). Each frame of z0 but its last must hold exactly z0_frame
    // bytes, else the run of frames is refused (it is not read as z0).
    if (outs.size() == 1 && !one_frame) {
      const size_t Z0_FRAME = z0_frame ? z0_frame : 1; size_t last = outs[0].size();
      while (i + 6 <= len && raw[i + 4] == 0x78 && raw[i + 5] == 0x01) {
        uint32_t n = u32(raw + i); Bytes o2; size_t c2 = inflate_at(raw, len, i + 4, o2); if (!c2 || c2 != n) break;
        if (last != Z0_FRAME) throw std::runtime_error("derivation block first stream: a frame of " + std::to_string(last) + " bytes (not " + std::to_string(Z0_FRAME) + ") is followed by another frame with no gap");
        if (o2.size() > Z0_FRAME) throw std::runtime_error("derivation block first stream: a frame of " + std::to_string(o2.size()) + " bytes (more than " + std::to_string(Z0_FRAME) + ")");
        last = o2.size(); outs[0].insert(outs[0].end(), o2.begin(), o2.end()); i += 4 + n;
      }
    }
  }
  while (i + 6 <= len && raw[i + 4] == 0x78 && raw[i + 5] == 0x01) {
    uint32_t n = u32(raw + i); Bytes o; size_t c = inflate_at(raw, len, i + 4, o); if (!c || c != n) break;
    outs.push_back(std::move(o)); fpos.push_back(i); i += 4 + n;
  }
  R.vl = vl; R.z0 = std::move(outs[0]);
  for (size_t k = 1; k < outs.size(); k++) { R.sframes.push_back({fpos[k], R.S.size()}); R.S.insert(R.S.end(), outs[k].begin(), outs[k].end()); }
  return R;
}
// The block directory of one outer block (block start s0, length l): its last u32 is a count n and the n 24-byte entries before
// it are (u64 frame position relative to the block start, u32 packed: bits 0-23 offset in that frame's bytes, u32 length low,
// u32 tag: type = bits 0-5, length bits 32 and up = (tag & ~0x3f) << 26, u32 key). The frames (u32 length, then one zlib
// stream) run from s0 + 2 to the directory. Every entry must name a frame, (type, key) must be unique, and the spans must
// cover the joined bytes exactly once. join: keep the joined bytes in J. Returns "" or why the directory was not read.
struct DirE { unsigned type; uint32_t key; uint64_t st, L; };
inline std::string read_dir(const uint8_t *raw, size_t len, size_t s0, uint64_t l, bool join, std::vector<DirE> &out, Bytes &J, uint64_t &total) {
  if (s0 > len || l < 4 || l > len - s0) return "outer block past the file end";
  const size_t e = s0 + (size_t)l; const uint32_t n = u32(raw + e - 4);
  if (n == 0 || (uint64_t)n * 24 + 4 + 2 > l) return "directory count does not fit the block";
  const size_t d = e - 4 - (size_t)n * 24; std::map<size_t, uint64_t> fb; size_t c = s0 + 2; uint64_t lg = 0;
  while (c + 4 <= d) {
    const uint32_t sz = u32(raw + c); if (sz == 0 || sz > d - c - 4) return "a frame runs past the directory";
    Bytes o; if (inflate_at(raw, len, c + 4, o) != sz) return "a frame is not one whole zlib stream";
    fb[c - s0] = lg; lg += o.size(); if (join) J.insert(J.end(), o.begin(), o.end()); c += 4 + sz;
  }
  if (c != d) return "the frames do not end at the directory";
  std::set<std::pair<unsigned, uint32_t>> seen; std::vector<std::pair<uint64_t, uint64_t>> sp;
  for (uint32_t k = 0; k < n; k++) {
    const uint8_t *q = raw + d + 24 * (size_t)k; const uint64_t off = u64(q); const uint32_t packed = u32(q + 8), lo = u32(q + 12), tw = u32(q + 16), key = u32(q + 20);
    if (packed >> 24) return "directory entry " + std::to_string(k) + " has packed bits above the frame offset";
    auto f = fb.find((size_t)off); if (off > l || f == fb.end()) return "directory entry " + std::to_string(k) + " names no frame of the block";
    DirE de{tw & 0x3fu, key, f->second + (packed & 0xffffffu), ((uint64_t)(tw & 0xffffffc0u) << 26) | lo};
    if (!seen.insert({de.type, key}).second) return "directory (type, key) listed twice";
    sp.push_back({de.st, de.L}); out.push_back(de);
  }
  std::sort(sp.begin(), sp.end()); uint64_t at = 0;
  for (auto &x : sp) { if (x.first != at) return "directory entries do not cover the block exactly (at " + std::to_string(at) + ")"; at += x.second; }
  if (at != lg) return "directory entries do not end at the block end";
  total = lg; return "";
}
// The module map, read from the block's directories (h0: the format word after the version text; SL: the length of S).
// Header selector bytes 0x530 and 0x91d must both be 0 (the port-table route whose second tuple integer is the instance
// coordinate EI). Block 0's type-0 key-0 entry: u32 archive count, per archive two u32-length-prefixed strings and two u32,
// then u32 capacity, u32 instance maximum, u32 group count, then the groups: u32 module key, u32 archive index, u32 archive
// module number, u32 n, n u32 raw instance ids; the groups end exactly at the entry's end. A raw id r is instance EI r + 1
// (module key 0xffffffff: the sentinel group, EI r). Block 1's type-1 entries give each module key's local template: the
// entry's start in block 1's joined bytes, which must be S. Returns "" (R.xkey, R.key1 filled) or why the map was not read.
inline std::string read_bind(const uint8_t *raw, size_t len, size_t h0, size_t SL, Block &R) {
  if (h0 > len || len - h0 < 16 || u32(raw + h0) != 0x300 || u32(raw + h0 + 4) != 0x27) return "outer block header is not the 64-bit layout";
  const size_t o0 = h0 + 8; const uint64_t l0 = u64(raw + o0); if (l0 > len - o0 - 8) return "first outer block past the file end";
  std::vector<DirE> d0, d1; Bytes J, none; uint64_t t0 = 0, t1 = 0;
  std::string w = read_dir(raw, len, o0 + 8, l0, true, d0, J, t0); if (!w.empty()) return "first outer block: " + w;
  const size_t o1 = o0 + 8 + (size_t)l0; if (o1 > len || len - o1 < 8) return "second outer block past the file end";
  w = read_dir(raw, len, o1 + 8, u64(raw + o1), false, d1, none, t1); if (!w.empty()) return "second outer block: " + w;
  if (t1 != SL) return "second outer block bytes are not the stream S";
  R.dir0.clear(); R.dir1.clear(); for (auto &e : d0) R.dir0[{e.type, e.key}] = {e.st, e.L}; for (auto &e : d1) R.dir1[{e.type, e.key}] = {e.st, e.L}; R.dir_why = "";
  if (len < 0x91e || raw[0x530] != 0 || raw[0x91d] != 0) return "header selector bytes do not choose the port-table route of the instance coordinate";
  const DirE *g = nullptr; for (auto &e : d0) if (e.type == 0 && e.key == 0) g = &e;
  if (!g) return "no type-0 key-0 directory entry";
  const uint8_t *z = J.data() + g->st; const uint64_t zl = g->L; uint64_t o = 0; bool bad = false;
  auto rd = [&]() -> uint32_t { if (o + 4 > zl) { bad = true; return 0; } const uint32_t v = u32(z + o); o += 4; return v; };
  const uint32_t na = rd(); if (bad || na == 0 || (uint64_t)na * 16 > zl) return "module map archive count";
  for (uint32_t a = 0; a < na && !bad; a++) { for (int k = 0; k < 2 && !bad; k++) { const uint32_t L = rd(); if (L > zl - o) return "module map archive string past its entry"; o += L; } rd(); rd(); }
  rd(); const uint32_t imax = rd(), ng = rd(); if (bad) return "module map header past its entry";
  std::map<uint64_t, std::vector<uint32_t>> xk;
  for (uint32_t gi = 0; gi < ng; gi++) {
    const uint32_t k = rd(); rd(); rd(); const uint32_t n = rd();
    if (bad || n > imax || (uint64_t)n * 4 > zl - o) return "module map group " + std::to_string(gi) + " past its entry";
    for (uint32_t i = 0; i < n; i++) { const uint32_t r = rd(); xk[k == UINT32_MAX ? (uint64_t)r : (uint64_t)r + 1].push_back(k); }
  }
  if (o != zl) return "module map does not end at its entry's end";
  for (auto &e : d1) if (e.type == 1) R.key1[e.key] = e.st;
  // root records (type-3 spans): u32 destination node, u32 operand count, then the operands: a node word; bit 31 set on it
  // adds an offset word; bit 31 set on the offset adds a width word. Read only inside the entry's span, to its exact end.
  for (auto &e : d1) if (e.type == 3) {
    if (R.S.size() != SL) { R.roots_why[e.key] = "the stream S is not read"; continue; }   // R.S: the second outer block's bytes
    const uint8_t *q = R.S.data() + e.st; const uint64_t L = e.L; uint64_t o = 0; std::vector<Root> rs; std::string bad;
    auto rw = [&]() -> uint32_t { if (o + 4 > L) { bad = "root record past its span"; return 0; } const uint32_t v = u32(q + o); o += 4; return v; };
    while (o < L && bad.empty()) {
      Root r; r.dst = rw(); const uint32_t n = rw(); if (!bad.empty()) break;
      if ((uint64_t)n * 4 > L - o) { bad = "root operand count past its span"; break; }
      for (uint32_t i = 0; i < n && bad.empty(); i++) { std::vector<uint32_t> op{rw()};
        if (op[0] >> 31) { const uint32_t a = rw(); op.push_back(a); if (a >> 31) op.push_back(rw()); }
        r.ops.push_back(std::move(op)); }
      if (bad.empty()) rs.push_back(std::move(r));
    }
    if (bad.empty() && o != L) bad = "root records do not end at the span end";
    if (bad.empty()) R.roots[e.key] = std::move(rs); else R.roots_why[e.key] = bad;
  }
  R.xkey = std::move(xk); R.bind_groups = ng; return "";
}
// read the derivation block. z0_frame: the writer's frame size (every frame of a stream but its last holds this many bytes); a
// test passes a smaller size to write a small dump's first stream in several frames. red_one_frame (honoured only in a build
// with -DWCZ_DERIVE_TEST_REDS): z0 is the first frame only, the reader before z0 was read across frames (test_derive_z0_frames).
// red_one_chunk (the same builds only): each section+0xf0 table is its first chunk only and the chunks are taken as tables in
// order, the reader before tables were read across chunks (test_derive_table_chunks).
inline Block read(const uint8_t *raw, size_t len, size_t z0_frame = 262144, bool red_one_frame = false, bool red_one_chunk = false) {
#ifdef WCZ_DERIVE_TEST_REDS
  const bool one_frame = red_one_frame, one_chunk = red_one_chunk;
#else
  (void)red_one_frame; (void)red_one_chunk; const bool one_frame = false, one_chunk = false;
#endif
  Block R; if (len < 0x540) throw std::runtime_error("file too short");
  const size_t sec = (size_t)raw[0x3c] * 256; if (sec != 1024) throw std::runtime_error("header section size is not 1024");
  const uint64_t p538 = u64(raw + 0x538);
  if (!p538) { R.none = "no 0x538 derivation block"; return R; }
  R.present = true;
  // ---- section+0xf0 tables (read_tables above)
  { Tables T = read_tables(raw, len, sec, one_chunk); R.t0 = trecs(T.t[0]); R.t1 = trecs(T.t[1]); R.nchunks = T.nchunks; R.ntables = T.t.size();
    if (T.t.size() > 2) { try { R.t2 = trecs(T.t[2]); } catch (const std::exception &e) { R.t2.clear(); R.t2_why = e.what(); } } }
  // ---- derivation streams (read_streams above)
  Streams ST = read_streams(raw, len, p538, z0_frame, one_frame); const size_t vl = ST.vl;
  R.ver = ST.ver; R.z0 = std::move(ST.z0); R.S = std::move(ST.S);
  const Bytes &S = R.S; const uint8_t *s = S.data(); const size_t SL = S.size();
  if (SL < 8) throw std::runtime_error("derivation stream too short");
  R.NV = u32(s); R.K = u32(s + 4); const uint64_t VM = (uint64_t)R.NV + R.K;
  // ---- block 1's directory (read_bind above reads it, then the module map): every span below is taken from its entry
  R.bind_why = read_bind(raw, len, p538 + 8 + vl, SL, R);
  if (!R.dir_why.empty()) throw std::runtime_error("derivation block directory not read: " + R.bind_why);
  auto span = [&](unsigned t, uint32_t k, const char *what) -> std::pair<size_t, size_t> {
    auto e = R.dir1.find({t, k}); if (e == R.dir1.end()) throw std::runtime_error(std::string("no ") + what + " directory entry");
    return {(size_t)e->second.first, (size_t)(e->second.first + e->second.second)}; };
  const auto G1 = span(1, UINT32_MAX, "type-1 sentinel-key (global records)"), O2 = span(2, 0, "type-2 key-0 (op table)");
  const size_t OE = O2.second;
  // The op table, in order to its directory entry's end: the descriptor Q<nT> u32 nB, nT table records,
  // nB code-block records, then the built-in table records.
  // A table record's header by its full leading tag: 0x00 / 0x01 (scalar): count (tag & 0xbf) + u8 B + u8 C, body length
  // u16, 5 bytes; 0xc0 (vector, numbered constants): count u32, body length u32, 9 bytes. Any other tag (0x40: an alternate
  // scalar path with an extra blob; 0x80: vector without numbered constants; others) is not read: the table is refused
  // with the tag named.
  // A code-block record has no tag: three u8 input counts A, B, C, then a u16 body length, 5 bytes; its count is A+B+C.
  // Every body is the stored length of bytes after its header (no text search).
  std::string tag_why;
  auto table = [&](size_t o, size_t n, size_t lim, std::vector<Entry> &out) -> std::pair<bool, size_t> {
    out.clear(); size_t q = o;
    for (size_t k = 0; k < n; k++) {
      if (n == SIZE_MAX && q == lim) break;
      if (q >= lim) return {false, q};
      uint32_t na, cl; size_t h; const uint8_t tag = s[q];
      if (tag == 0x00 || tag == 0x01) { if (q + 5 > lim) return {false, q}; uint16_t b; memcpy(&b, s + q + 3, 2); na = (tag & 0xbf) + s[q + 1] + s[q + 2]; cl = b; h = 5; }
      else if (tag == 0xc0) { if (q + 9 > lim) return {false, q}; na = u32(s + q + 1); cl = u32(s + q + 5); h = 9; }
      else { char b[96]; snprintf(b, sizeof b, "a table record with tag 0x%02x (not read) at S %zu", tag, q); tag_why = b; return {false, q}; }
      if (q + h + cl > lim) return {false, q};
      out.push_back({na, Bytes(s + q + h, s + q + h + cl)}); out.back().tag = tag; q += h + cl;
    }
    return {true, q};
  };
  auto codes = [&](size_t o, size_t n, size_t lim, std::vector<Entry> &out) -> std::pair<bool, size_t> {
    out.clear(); size_t q = o;
    for (size_t k = 0; k < n; k++) {
      if (q + 5 > lim) return {false, q};
      uint16_t L; memcpy(&L, s + q + 3, 2); const uint32_t na = (uint32_t)s[q] + s[q + 1] + s[q + 2];
      if (q + 5 + L > lim) return {false, q};
      out.push_back({na, Bytes(s + q + 5, s + q + 5 + L)}); q += 5 + (size_t)L;
    }
    return {true, q};
  };
  const size_t desc = O2.first; size_t be = 0;
  { const size_t o = desc; bool ok = o + 8 <= OE && s[o + 3] == 0x80;
    const uint32_t nT = ok ? (u32(s + o) & 0x3fffffff) : 0, nB = ok ? u32(s + o + 4) : 0;
    ok = ok && 0 < nT && (uint64_t)nT * 5 <= OE - o - 8 && (uint64_t)nB * 5 <= OE - o - 8;
    if (ok) { auto rt = table(o + 8, nT, OE, R.T); ok = rt.first && R.T.size() == nT; be = rt.second; }
    if (ok && nB) { R.txt_at = be + 5; auto rb = codes(be, nB, OE, R.B); ok = rb.first && R.B.size() == nB; be = rb.second; } else if (ok) R.B.clear();
    if (!ok) throw std::runtime_error("op table at its directory entry does not parse" + (tag_why.empty() ? std::string() : ": " + tag_why));
    R.op_end = be;
    { auto rq = table(be, SIZE_MAX, OE, R.Q);
#ifdef WCZ_DERIVE_TEST_QONE
      rq = {true, OE}; R.Q.assign(5, Entry{1, {}});   // TEST-ONLY red (side/test_derive_builtins.sh): the reader before, built-ins unread and Q = 1
#endif
      if (!rq.first || rq.second != OE || R.Q.empty()) throw std::runtime_error("op table: the built-in records after the code blocks do not end at the entry's end" + (tag_why.empty() ? std::string() : ": " + tag_why)); }
    R.op_trailer.clear(); }
  R.op_at = (size_t)desc;
  // A record of a code block holds the bytecode selector, then A+B+C operand words. The selector is kept as args[0] (the
  // evaluator skips it): its low 24 bits are the code block index, the upper 8 bits are selector flags. It is not read;
  // the code block comes from the record header, which equals the selector's low 24 bits on every dump we hold.
  for (uint32_t i = 0; i < R.B.size(); i++) R.barity[i] = R.B[i].na + 1;
#ifdef WCZ_DERIVE_TEST_QONE
  // TEST-ONLY red (side/test_derive_builtins.sh): the reader before, a code block's count from its text (the largest
  // CALL_ARG_VAL index, 1 if none), not from its record
  R.barity.clear();
  for (uint32_t i = 0; i < R.B.size(); i++) { const std::string t(R.B[i].body.begin(), R.B[i].body.end()); size_t p = t.find("bcid "); if (p == std::string::npos) continue;
    uint32_t mx = 0; bool any = false; for (size_t c = t.find("CALL_ARG_VAL,", p); c != std::string::npos; c = t.find("CALL_ARG_VAL,", c + 1)) { mx = std::max<uint32_t>(mx, (uint32_t)atoi(t.c_str() + c + 13)); any = true; }
    R.barity[i] = any ? mx : 1; }
#endif
  auto key = [](uint32_t x) -> Key { uint32_t t = x >> 30, v = x & 0x3fffffff; if (v >> 28 == 1) return {'B', v & 0x0fffffff}; return {"PTQC"[t], v}; };
  auto arity = [&](const Key &k) -> int64_t {
    if (k.k == 'B') { auto it = R.barity.find(k.id); return it == R.barity.end() ? -1 : it->second; }
    if (k.k == 'Q') return k.id < R.Q.size() ? (int64_t)R.Q[k.id].na : -1;   // built-in record k's count
    if ((k.k == 'P' || k.k == 'T') && k.id < R.T.size()) { uint32_t a = R.T[k.id].na; if (k.k == 'P' && a == 0) return -1; return a; }
    return -1;
  };
  auto parse_stream = [&](size_t off, size_t n, std::vector<Rec> &out) -> int64_t {
    size_t o = off; out.clear();
    for (size_t k = 0; k < n; k++) {
      if (o + 8 > SL) return -1;
      Rec r; r.dst = u32(s + o); r.key = key(u32(s + o + 4)); o += 8; int64_t a = arity(r.key);
      if (a < 0 || o + 4 * (size_t)a > SL) return -1;
      for (int64_t q = 0; q < a; q++) r.args.push_back(u32(s + o + 4 * q)); o += 4 * a; out.push_back(std::move(r));
    }
    return (int64_t)o;
  };
  // width list (tag 3 = n one-bit values; any other word = one value of width w & 0x3fffffff)
  auto widths = [&](size_t off, size_t n_expect, size_t lim, std::vector<uint32_t> &W) -> int64_t {
    W.clear(); size_t o = off;
    while (W.size() < n_expect && o + 4 <= lim) { uint32_t w = u32(s + o); o += 4; if (w >> 30 == 3) W.insert(W.end(), w & 0x3fffffff, 1); else W.push_back(w & 0x3fffffff); }
    return W.size() == n_expect ? (int64_t)o : -1;
  };
  // the global records: the type-1 sentinel-key entry, from 0: u32 NV, u32 K, the width list, NV type bytes, u32 count, the
  // records; they must end exactly at the entry's end
  { bool okrec = G1.first == 0; int64_t o = okrec ? widths(8, R.NV, G1.second, R.W) : -1;
    if (o >= 0 && (size_t)o + R.NV + 4 <= G1.second) {
      size_t q = o + R.NV; uint32_t h = u32(s + q); int64_t e = (uint64_t)h * 8 <= G1.second - q - 4 ? parse_stream(q + 4, h, R.recs) : -1;
      okrec = e == (int64_t)G1.second; if (okrec) { R.rec_end = (size_t)e; for (auto &r : R.recs) if (r.dst >= R.NV) okrec = false; }
      if (okrec) R.types.assign(s + q - R.NV, s + q);
    } else okrec = false;
    if (!okrec) throw std::runtime_error("global records do not parse to the end of their directory entry"); }
  // ---- local templates: one per keyed type-1 entry, at its start, to its exact end: u32 N (1 or more), u32 K, the width
  // list, N type bytes, u32 record count, the records. An entry that does not parse holds no template (its instances are
  // refused by name: "the type-1 entry of module key K is not a template the reader reads").
  auto typeb = [](uint8_t b) { return b >= 1 && b < 0xc0; };
  { std::vector<std::pair<size_t, size_t>> ents; for (auto &e : R.dir1) if (e.first.first == 1 && e.first.second != UINT32_MAX) ents.push_back({(size_t)e.second.first, (size_t)(e.second.first + e.second.second)});
    std::sort(ents.begin(), ents.end());
    for (auto &en : ents) {
      const size_t off = en.first, E = en.second; if (off + 12 > E) continue;
      const uint32_t N = u32(s + off); if (!(1 <= N && (uint64_t)N + 12 <= E - off)) continue;
      Tpl t; t.off = off; t.N = N; t.K = u32(s + off + 4);
      const int64_t o = widths(off + 8, N, E, t.W); if (o < 0 || (size_t)o + N + 4 > E) continue;
      const size_t q = (size_t)o + N; bool all = true; for (size_t k = o; k < q; k++) if (!typeb(s[k])) { all = false; break; }
      if (!all) continue;
      const uint32_t n = u32(s + q); if ((uint64_t)n * 8 > E - q - 4) continue;
      std::vector<Rec> rr; const int64_t e = parse_stream(q + 4, n, rr); if (e != (int64_t)E) continue;
      bool big = false; for (auto &r : rr) { if (r.dst >> 28) big = true; for (size_t a = (r.key.k == 'B' ? 1 : 0); a < r.args.size(); a++) if (r.args[a] >> 28) big = true; }
      if (big) continue;
      t.types.assign(s + o, s + q); t.recs = std::move(rr); t.nrec_pos = q; t.end = E; R.tpl.push_back(std::move(t));
    } }
  const size_t E0s = OE;
  size_t tail = R.tpl.empty() ? E0s : R.tpl.back().end;
  {
    const std::vector<std::pair<size_t, size_t>> &frames = ST.sframes;   // (frame position, offset of its bytes in S) for S's frames
    size_t T0 = 0, TL = 0; R.tuples_why = tuple_span(raw, len, p538 + 8 + vl, frames, SL, T0, TL);
    if (R.tuples_why.empty()) { if (tuples_red == 1) T0 += 4; R.tuples_why = tuple_quads(s, SL, T0, R.NV, R.K, R.tuples); }
    if (R.tuples_why.empty()) { R.tuples_gap = T0 >= tail ? T0 - tail : 0; if (tuples_red == 2 && !R.tuples.empty()) { auto q = R.tuples.back(); q[3] ^= 1; R.tuples.push_back(q); }
      if (tuples_red == 3) { const size_t n = R.tuples.size(), k0 = n > 100 ? n - 100 : 0; for (size_t k = k0; k < n; k++) { auto q = R.tuples[k]; q[3] ^= 1; R.tuples.push_back(q); } } }
    else R.tuples.clear();
  }
  // ---- constant section in stream 0 (corrected layout): u32 176, N,
  // first table N i32 (8-byte entries), second table N i32 (4-byte entries), u32 S payload size, payload, N u32 widths; the
  // section must end exactly at the stream end. An 8-byte entry is (first word, value word); kept as value word + first word,
  // so a nonzero first word still reads as a nonzero upper word and stays refused. pool_old_cut = planted red (earlier cut).
  if (!pool_old_cut) { const Bytes &z = R.z0; const uint8_t *zp = z.data(); size_t zl = z.size();
    // located by these checks alone (no marker word): exact end, one table per entry, first-table entry = 2 x ceil(w/32)
    // words (two planes), second-table entry = 4 bytes, entries cover the payload exactly; exactly one position must fit.
    auto rd = [&](size_t o) { return u32(zp + o); }; auto ri = [&](size_t o) { return i32(zp + o); };
    size_t ii = 4; for (int k = 0; k < 2; k++) { uint32_t L = rd(ii); ii += 4 + L; }
    struct E { bool alt; int64_t off, len; uint32_t w; }; struct C { size_t base; std::vector<E> e; }; std::vector<C> fits;
    for (size_t p = ii; p + 8 < zl; p++) {
      uint32_t N = rd(p); if (N == 0 || N > (1u << 22) || p + 8 + 8 * (size_t)N > zl) continue;
      uint32_t S = rd(p + 4 + 8 * (size_t)N); size_t base = p + 8 + 8 * (size_t)N;
      if (base + (size_t)S + 4 * (size_t)N != zl) continue;
      C c{base, {}}; bool ok = true;
      for (uint32_t k = 0; k < N && ok; k++) {
        int32_t a = ri(p + 4 + 4 * k), b = ri(p + 4 + 4 * (size_t)N + 4 * k); uint32_t w = rd(base + S + 4 * (size_t)k);
        if ((a == -1) == (b == -1) || w == 0) ok = false;
        else c.e.push_back(a != -1 ? E{false, a, 8 * (((int64_t)w + 31) / 32), w} : E{true, b, 4, w});
      }
      if (!ok) continue;
      std::vector<std::pair<int64_t, int64_t>> x; for (auto &e : c.e) x.push_back({e.off, e.len}); std::sort(x.begin(), x.end());
      int64_t q = 0; for (auto &y : x) { if (y.first != q) { ok = false; break; } q += y.second; }
      if (ok && q == (int64_t)S) fits.push_back(std::move(c));
    }
    if (fits.size() == 1) {
      auto &c = fits[0];
      for (uint32_t k = 0; k < c.e.size(); k++) {   // raw bytes in section order; first-table: unknown plane words, then value plane words
        auto &e = c.e[k]; R.pool[k] = Bytes(zp + c.base + e.off, zp + c.base + e.off + e.len); R.poolWidth[k] = e.w; if (e.alt) R.poolAlt.insert(k);
        if (!e.alt && c.base + e.off + 12 <= zl && u32(zp + c.base + e.off + 8) != 0) R.poolNew.insert(k);
      }
    }
  } else
  // ---- (planted red only) earlier cut: constant pool in stream 0 (u32 176, N, T1 = N i32 offsets of 8-byte constants, T2 = N+1 of 4-byte, u32 0, data)
  { const Bytes &z = R.z0; const uint8_t *zp = z.data(); size_t zl = z.size();
    auto rd = [&](size_t o) { return u32(zp + o); }; auto ri = [&](size_t o) { return i32(zp + o); };
    size_t ii = 4; for (int k = 0; k < 2; k++) { uint32_t L = rd(ii); ii += 4 + L; }
    struct C { size_t o, outerEnd, ds; uint32_t N; }; std::vector<C> cands;
    for (size_t o = ii; o + 8 < zl; o++) {
      if (rd(o) != 176) continue; uint32_t N = rd(o + 4); if (N == 0 || N > (1u << 22)) continue;
      size_t t1 = o + 8, t2 = t1 + 4 * (size_t)N, pad = t2 + 4 * ((size_t)N + 1), ds = pad + 4;
      if (ds > zl || rd(pad) != 0) continue;
      int64_t dl = zl - ds, l1 = -1, l2 = -1, e1 = 0; bool good = true;
      for (uint32_t k = 0; k < N && good; k++) { int32_t x = ri(t1 + 4 * k); if (x == -1) continue; if (x < 0 || x % 8 || x <= l1 || x + 8 > dl) good = false; else { l1 = x; e1 = x + 8; } }
      for (uint32_t k = 0; k <= N && good; k++) { int32_t x = ri(t2 + 4 * k); if (x == -1) continue; if (x < 0 || x <= l2 || x < e1 || x + 4 > dl) good = false; else l2 = x; }
      if (good) cands.push_back({o, pad + 4, ds, N});
    }
    std::vector<C> outer; for (auto &a : cands) { bool in = false; for (auto &b : cands) if (&b != &a && b.o < a.o && a.o < b.outerEnd) in = true; if (!in) outer.push_back(a); }
    if (outer.size() == 1) {
      auto &c = outer[0]; size_t t1 = c.o + 8, t2 = t1 + 4 * (size_t)c.N;
      for (uint32_t k = 0; k <= c.N; k++) {
        int32_t a = k < c.N ? ri(t1 + 4 * k) : -1, b = ri(t2 + 4 * k);
        if (a != -1 && b != -1) throw std::runtime_error("constant pool: both offsets set");
        if (a != -1) R.pool[k] = Bytes(zp + c.ds + a, zp + c.ds + a + 8); else if (b != -1) R.pool[k] = Bytes(zp + c.ds + b, zp + c.ds + b + 4);
      }
    } }
  return R;
}

}  // namespace dblk
