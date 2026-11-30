// SPDX-License-Identifier: MIT
// wcz_swrite.h: append-only writer for the WCZ1 segment layout (spec/SPEC.md, version 1), used both by a streaming
// (simulator) writer and by converters.
//
//   SegWriter w; w.begin(path, opts, err);
//   dictionary: str / addScope / addSignal / addVar / addEnum, then commitMeta()      (later: META_APPEND)
//   data:       change(sig, t, value) ...                                              (blocks close by rule R2)
//               cut(T)        sim-time interval: flush every partial block, claim t_cut = T     (streaming)
//               flushReady()  write the blocks closed so far (no new claim)
//               endSignal(i)  converter: no more changes for i; flush its partial block
//               addEncodedBlock(i, frame, info)  a block the caller encoded itself (decoded once here: checks,
//                             signal hash, nNorm)
//               prepareEncodedBlock(...) (any thread) + commitPrepared(i, ...) (writer, in order): the same check
//                             split so different signals' decodes run in parallel (fixed-width signals)
//               adoptExternalPrep(...) (any thread) + commitPrepared: a block a trusted encoder prepared itself (no
//                             decode here; only with Options.acceptExternalPrep, converters; see ExternalPrep)
//               adoptExternalPrepBatch(...): one signal's blocks in one call; ExternalPrep may borrow its LOD rows
//                             (lodOwner) and carry the frame's xxh64 (frameXxh; commit still hashes the frame)
//               prepareFromRaw(...) (any thread) + commitPrepared: prepare from the decompressed payload bytes a
//                             device checked against the frame (no zstd decompress; Options.acceptDeviceFrame)
//               auditPrepared(...): the CPU prepare of the same block compared field by field (audit mode)
//   close(t_end): LOD (when Options.lodBase is set) + INDEX + Trailer (+ fdatasync per options)
//   stats():      segments, bytes, fsync time, last claim, ready blocks, accounted memory and its peak
//
// Bytes are only ever appended; each segment is built in memory and written with its SegEnd last.
// Memory: pending rows + ready blocks + O(segments + signals). Block entries are not kept: close() reads the DATA
// footers back from the file to build INDEX.
// The memory budget is accounting only; it does not trigger a flush. Everything is counted at capacity, and
// reserved BEFORE it is allocated or grown (a growing vector holds old + new capacity during its copy):
//   pending rows (per signal, the open block only: a closed block's rows are given back, releaseRows), ready
//   blocks, the encoder workspace (this thread's, reserved from an exact projection of its growth before each
//   encode), the encoder's output, the decode scratch (addEncodedBlock),
//   the DATA body and every framed segment copy while written, the INDEX body and footer read-back at close.
//   Counted right after they grow (zstd-internal growth, amortised small vectors, dictionary input given before
//   commitMeta): the ZSTD contexts (ZSTD_sizeof_*), the segment/ready/dump-off lists, per-signal state, and the
//   dictionary (an ESTIMATE: string bytes x 3 + 64 B per entry), and the LOD state (per signal: the level-0 entries
//   not yet compressed and the compressed level-0 frames, held until close; at close the LOD body).
// Options.account (optional): every reservation goes to account->reserve(n) first (refused -> the failure below)
// and every release to account->release(n); the destructor releases everything still held. Without an account,
// warn mode (default) only sets stats().overBudget on a crossing; strict mode (strictBudget) refuses it. A refused
// reservation fails the writer stickily: that call and every later one return "memory budget exceeded" and nothing
// more is written, so the file is the published prefix (every complete segment recovers).
#pragma once
#define WCZ_HAS_EXTERNAL_PREP 1  // SegWriter::ExternalPrep / adoptExternalPrep / Options.acceptExternalPrep
#define WCZ_HAS_EXTPREP2 1       // adoptExternalPrepBatch, borrowed LOD rows, ExternalPrep::frameXxh, prepareFromRaw + Options.acceptDeviceFrame, auditPrepared
#define WCZ_SWRITE_HAS_FILEID_SEED 1  // Options.fileIdSeed / randomFileId; fileId 0 = derived from header + seed if seed != 0, else random (SPEC App. B)
#include "wcz_seg.h"
#include <memory>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <random>
#include <sys/uio.h>
#include <unistd.h>
#include <queue>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <atomic>

#ifdef WCZ_DEBUG_ACCOUNTING
#define WCZ_DEBUG_ACCOUNTING_ON 1  // SegWriter: every true-up scans the signal capacities and aborts if the cache differs
#else
#define WCZ_DEBUG_ACCOUNTING_ON 0
#endif
namespace wczpipe { class Pipe; }  // the converter's pipe (convert/fsdb/src/wczpipe.h): the only caller of SegWriter::addEncodedRows
namespace wcz {

// The durable data sync: fdatasync where it exists; on macOS F_FULLFSYNC (to the medium), else fsync.
inline int wczDataSync(int fd) {
#ifdef __APPLE__
  return fcntl(fd, F_FULLFSYNC) == 0 ? 0 : fsync(fd);
#else
  return fdatasync(fd);
#endif
}

#ifdef WCZ_HOTPATH_TEST
static std::atomic<uint64_t> testDecodes{0};  // frames decoded by addEncodedBlock (test counter)
#endif
class SegWriter {
 public:
  enum Fsync { FSYNC_NONE = 0, FSYNC_SEGMENT = 1, FSYNC_CLOSE = 2 };
  struct Account { virtual bool reserve(uint64_t n) = 0; virtual void release(uint64_t n) = 0; virtual ~Account() = default; };
  struct Options { int level = 3; Fsync fsync = FSYNC_NONE; uint32_t writer = WRITER_STREAM; int8_t tsExp = -12; uint16_t tsMult = 1; uint64_t tBegin = 0, stamp = 0, fileId = 0;
                   uint64_t budget = 256ull << 20; bool strictBudget = false; Account *account = nullptr; uint64_t blockBytes = BLOCK_BYTES;
                   bool cacheSignalAccounting = true, auditSignalAccounting = false;  // signal capacity total: cached (default) or scanned per write; audit: a scan must match the cache
                   uint64_t lodBase = 0; uint32_t lodChunk = 16384; uint64_t lodPending = 64ull << 20;
                   uint32_t lodRatio = 4; uint64_t lodMinChanges = 0;
                   // varReasons: this writer may record absent-var reasons (addVarReason, SPEC §II.4.7); sets compat bit 1
                   bool varReasons = false;
                   // the first commitMeta writes scopes breadth-first (array scopes last
                   // among siblings) and vars grouped by scope, plus a 'chld' section, and sets compat bit 2. Indexes given
                   // by addScope / varCount before that commit are mapped (scopeIndex / varIndex give the file's).
                   bool childRanges = false;
                   // the first META ends with an 'msum' section (an xxh64 per 64 KiB page
                   // of its body) and sets compat bit 3, so a reader can check the META per page as it uses it
                   bool metaPageSums = false;
                   // indexPageSums: an OPTIONAL page sum segment (type 12) before
                   // SEGNB, an xxh64 per 64 KiB page of the INDEX body from SigX on, and compat bit 4. Not with
                   // streamIndex (yet).
                   bool indexPageSums = false;
                   // assertionRecords: this writer may write an assertion records segment (type 13, OPTIONAL; wcz_asrt.h,
                   // setAssertionRecords) and sets compat bit 5. Off (the default) writes the same bytes as before.
                   bool assertionRecords = false;
                   // file_id (SPEC §II.2, Appendix B): fileId != 0 is used as given. Otherwise, when fileIdSeed != 0 (the
                   // caller's input identity + all output settings + tool version), it is derived from the header and the
                   // seed, so the same input, settings and seed give the same bytes; with no seed it is random, so unrelated
                   // files do not share one (source_stamp alone never derives it). randomFileId: random even with a seed.
                   uint64_t fileIdSeed = 0; bool randomFileId = false;
                   // dynamic block rows (0 = off: each signal's fixed block_rows): close a block, when time advances, once its
                   // estimated compressed bytes reach blockTarget, within [blockRowsMin, blockRowsMax] rows
                   uint64_t blockTarget = 0; uint32_t blockRowsMin = 4096, blockRowsMax = 65536;
                   // streamIndex: each DATA segment lists its blocks in signal order, and close() builds the INDEX from
                   // the DATA footers read back, streamed
                   bool streamIndex = false;
                   bool acceptExternalPrep = false;   // commitPrepared accepts adoptExternalPrep blocks (converters only; default off)
                   bool acceptDeviceFrame = false;    // commitPrepared accepts prepareFromRaw blocks (converters only; default off)
                 };
  struct Stats { uint64_t segments = 0, bytes = 0, fsyncNs = 0, fsyncMaxNs = 0, lastCut = NONE64, accounted = 0, accountedPeak = 0, scratch = 0,
                 rows = 0, externalBlocks = 0, deviceFrameBlocks = 0, verifiedBlocks = 0;  // rows, of accounted: the open blocks' pending rows, at capacity (format-neutral; e.g. for a cut trigger)
                 size_t readyBlocks = 0; bool overBudget = false; };
  struct VarIn { std::string_view name; uint32_t scope, signal; int32_t msb, lsb; uint8_t state, kind, dir, type, flags; uint32_t enm = NONE32; };

  ~SegWriter() { if (fd_ >= 0) ::close(fd_); if (zd_) ZSTD_freeDCtx(zd_); if (opt_.account && st_.accounted) opt_.account->release(st_.accounted); }
  SegWriter() = default; SegWriter(const SegWriter &) = delete; SegWriter &operator=(const SegWriter &) = delete;

  bool begin(const std::string &path, const Options &o, std::string &err) {
    opt_ = o;
    if (const char *z = zstdTooOld()) return fail(err, z);
    if (opt_.acceptExternalPrep && opt_.writer != WRITER_CONVERTER) return fail(err, "acceptExternalPrep is for converters");
    if (opt_.acceptDeviceFrame && opt_.writer != WRITER_CONVERTER) return fail(err, "acceptDeviceFrame is for converters");
    if (opt_.lodBase && (opt_.lodChunk < 1 || opt_.lodChunk > MAX_LOD_ENTRIES)) return fail(err, "lodChunk must be 1 ... 16384");
    if (opt_.blockTarget && (opt_.blockRowsMin < 1 || opt_.blockRowsMax > MAX_BLOCK_ROWS_TARGET || opt_.blockRowsMin > opt_.blockRowsMax))
      return fail(err, "dynamic block rows: need 1 <= blockRowsMin <= blockRowsMax <= 65536");
    std::vector<uint8_t> h; p32(h, FILE_MAGIC); p16(h, 1); p16(h, FHDR); p32(h, 0); p32(h, opt_.writer); h.push_back((uint8_t)opt_.tsExp); h.push_back(0); p16(h, opt_.tsMult); p16(h, 0); p16(h, (opt_.varReasons ? COMPAT_VRSN : 0) | (opt_.childRanges ? COMPAT_CHLD : 0) | (opt_.metaPageSums ? COMPAT_MSUM : 0) | (opt_.indexPageSums ? COMPAT_IXPS : 0) | (opt_.assertionRecords ? COMPAT_ASRT : 0));
    p64(h, opt_.tBegin); p64(h, opt_.stamp);
    if (!opt_.fileId && (opt_.randomFileId || !opt_.fileIdSeed)) { std::random_device rd; opt_.fileId = ((uint64_t)rd() << 32) ^ rd() ^ 0x9E3779B97F4A7C15ull; }
    else if (!opt_.fileId) { std::vector<uint8_t> k(h); p64(k, opt_.fileIdSeed); opt_.fileId = xxh64(k.data(), k.size()); }  // header bytes [0, 40) + seed
    if (!opt_.fileId) opt_.fileId = 1;
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644); if (fd_ < 0) return fail(err, "cannot create " + path);
    p64(h, opt_.fileId); p64(h, FHDR); p64(h, xxh64(h.data(), 56));
    return put(h, err);
  }

  // ---- dictionary (pending until commitMeta)
  uint32_t str(std::string_view s) { auto it = strIdx_.find(std::string(s)); if (it != strIdx_.end()) return it->second; uint32_t i = nStr_ + (uint32_t)pStr_.size(); pStr_.emplace_back(s); strIdx_.emplace(std::string(s), i); strBytes_ += s.size() + 32; return i; }
  uint32_t addScope(std::string_view name, uint32_t parent, uint8_t kind) { pScope_.push_back(ScopeE{str(name), scopeIndex(parent), kind}); return nScope_ + (uint32_t)pScope_.size() - 1; }
  // an index handed out before the first commit -> the file's index (identity otherwise)
  uint32_t scopeIndex(uint32_t s) const { return s != NONE32 && s < scopeMap_.size() ? scopeMap_[s] : s; }
  uint32_t varIndex(uint32_t v) const { return v < varMap_.size() ? varMap_[v] : v; }
  uint32_t addSignal(const SigSpec &s, uint32_t blockRows = 16384) { SigDecl d; d.spec = s; d.blockRows = blockRows; pSig_.push_back(d); return nSigDecl() - 1; }
  void addVar(const VarIn &v) { pVar_.push_back(VarE{str(v.name), scopeIndex(v.scope), v.signal, v.msb, v.lsb, v.state, v.kind, v.dir, v.type, v.flags, v.enm}); }
  // The next var's index (vars added so far, committed and pending): the VARS index addVar gives.
  uint32_t varCount() const { return (uint32_t)(dictCopy_.vars.size() + pVar_.size()); }
  // Why var (state 1 absent or 2 unsupported) has no values (SPEC §II.4.7; code from Appendix C, VR_*); text is optional
  // detail ("" = none). Needs Options::varReasons. Written in the vrsn section of the next commitMeta.
  bool addVarReason(uint32_t var, uint16_t code, std::string_view text, std::string &err) {
    var = varIndex(var);
    if (!opt_.varReasons) return fail(err, "addVarReason needs Options::varReasons (compat bit 1 is in the header)");
    if (var >= varCount()) return fail(err, "addVarReason: no such var");
    const uint8_t st = var < dictCopy_.vars.size() ? dictCopy_.vars[var].state : pVar_[var - dictCopy_.vars.size()].state;
    if (st != VS_ABSENT && st != VS_UNSUPPORTED) return fail(err, "addVarReason: the var is stored (state 0)");
    if (!reasonVars_.insert(var).second) return fail(err, "addVarReason: the var has a reason already");
    pReason_.push_back(VarReason{var, code, text.empty() ? NONE32 : str(text)});
    return true;
  }
  uint32_t addEnum(std::string_view name, uint32_t bits, const std::vector<std::pair<std::string, uint64_t>> &mem) {
    uint32_t first = nMem_ + (uint32_t)pMem_.size(); for (auto &m : mem) pMem_.push_back(EnumMem{str(m.first), m.second});
    pEnum_.push_back(EnumE{str(name), bits, first, (uint32_t)mem.size()}); return nEnum_ + (uint32_t)pEnum_.size() - 1;
  }
  bool commitMeta(std::string &err) {
    if (closed_) return fail(err, "writer closed");
    if (failed_) return fail(err, failMsg_);
    bool first = !metaWritten_;
    if (!first && pStr_.empty() && pScope_.empty() && pVar_.empty() && pSig_.empty() && pEnum_.empty() && pReason_.empty()) return true;
    // childRanges (SPEC §II.4.9, CONFORMANCE W-9): a META_APPEND adding scopes or vars would make the chld section unusable
    if (!first && opt_.childRanges && (!pScope_.empty() || !pVar_.empty())) return fail(err, "childRanges: a META_APPEND may not add scopes or vars (the chld section would be unusable)");
    if (!metaTrueUp()) return fail(err, failMsg_);  // the dictionary given so far
    if (first && opt_.childRanges) chldOrder();  // before the body is built
    std::vector<uint8_t> body; buildMeta(first, body); uint64_t bh = body.capacity(), ch = hMeta_;  // check copy ~ the dictionary
    if (!take(bh + ch)) return fail(err, failMsg_);
    // check it with the reader's own parser before writing (catches bad references early)
    if (!parseMetaBody(body.data(), body.size(), first, dictCopy_, err)) { give(bh + ch); return fail(err, "meta: " + err); }  // changes dictCopy_ only on success
    if (!dictCopy_.reasonsErr.empty()) { give(bh + ch); return fail(err, "meta: " + dictCopy_.reasonsErr); }
    bool okw = writeSeg(first ? SEG_META : SEG_META_APPEND, 0, body, NONE64, err); give(bh + ch); if (!okw) return false;
    std::vector<uint8_t>().swap(body);  // written: freed before the signal table grows
    dictCopy_.chld = nullptr;  // it pointed into body
    metaWritten_ = true;
    // the signal table is sized for the new signals at once (the first commit exactly; later ones at least double)
    if (sig_.capacity() < sig_.size() + pSig_.size()) sig_.reserve(std::max(sig_.size() + pSig_.size(), 2 * sig_.capacity()));
    if (opt_.lodBase && lod_.capacity() < lod_.size() + pSig_.size()) lod_.reserve(std::max(lod_.size() + pSig_.size(), 2 * lod_.capacity()));
    for (auto &s : pSig_) {
      sig_.emplace_back(); if (s.spec.vlen) sig_.back().kept.reserve(s.spec.vlen);  // the all-x start value is built when needed
      stateCapacity_ += sig_.back().kept.capacity();
      if (opt_.lodBase) lod_.emplace_back();
    }
    nStr_ += (uint32_t)pStr_.size(); nScope_ += (uint32_t)pScope_.size(); nMem_ += (uint32_t)pMem_.size(); nEnum_ += (uint32_t)pEnum_.size();
    // the pending lists are given back, not only cleared: their capacity is not in the accounting after this point
    std::vector<std::string>().swap(pStr_); std::vector<ScopeE>().swap(pScope_); std::vector<VarE>().swap(pVar_); std::vector<SigDecl>().swap(pSig_);
    std::vector<EnumE>().swap(pEnum_); std::vector<EnumMem>().swap(pMem_); std::vector<VarReason>().swap(pReason_);
    if (!smallTrueUp() || !metaTrueUp()) return fail(err, failMsg_);
    return true;
  }

  // ---- data
  bool change(uint32_t i, uint64_t t, const uint8_t *v, size_t len, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (i >= sig_.size()) return fail(err, "change for an undeclared or uncommitted signal");
    Sig &g = sig_[i]; const SigDecl &d = dictCopy_.sigs[i];
    if (g.ended || g.ref != NONE32) return fail(err, "change after endSignal or for a REF signal");
    if (d.spec.vlen ? len != d.spec.vlen : len > MAX_STR) return fail(err, "bad value length");
    if (nRows(g) && t < g.rp->t.back()) return fail(err, "time goes backwards");
    if (g.any && !nRows(g) && t < g.lastT) return fail(err, "time goes backwards");
    if (anyCut_ && t <= lastCut_) return fail(err, "change at or before the last time cut");
    if (t < opt_.tBegin) return fail(err, "change before t_begin");
    // R2: close a full block (rows or bytes) only when time advances, or at the hard row or byte limit
    bool timeAdv = nRows(g) && t != g.rp->t.back(), split;
    uint32_t rowsT = d.blockRows, minR = 0; uint64_t bytesT = opt_.blockBytes;
    if (opt_.blockTarget) { rowsT = opt_.blockRowsMax; minR = opt_.blockRowsMin; bytesT = rawTarget(g); }
    if (closeBefore(nRows(g), g.rp ? g.rp->v.size() : 0, len, timeAdv, rowsT, bytesT, split, minR)) {
      if (!closeBlock(i, err, split)) return false;  // split: a hard limit splits a time group
    }
    Rows *grp = rowsOf(g); if (!grp) return fail(err, failMsg_);  // its own allocation is taken first; refused: nothing kept
    Rows &gr = *grp;
    if (!growRows(gr, len, !d.spec.vlen)) return fail(err, failMsg_);  // refused before it is stored
    if (d.spec.vlen) gr.pushFixed(t, v, len); else gr.push(t, v, len);
    if (d.spec.vtype == VT_BITS && d.spec.fourState && !g.bx && encdetail::anyNonzero(v + d.spec.vlen / 2, d.spec.vlen / 2)) g.bx = true;  // BlockEncoder's F_2ST test, row by row
    g.hash = hmix(g.hash, t, v, len); g.n++; g.any = true; g.lastT = t;
    if (g.n == 1) g.t0 = t;
    return true;
  }
  // Simulation-time interval boundary T: every change at t <= T has been given; all partial blocks are flushed
  // and the DATA segment claims t_cut = T.
  // A time cut at T (stream writers). T = NONE64 (2^64-1) is refused: SegEnd.t_cut = NONE64 means "no cut", so the file
  // could not record it (close(2^64-1) still ends the run there).
  bool cut(uint64_t T, std::string &err) {
    if (T == NONE64) return fail(err, "time cut at 2^64-1 (NONE64, the no-cut value of t_cut)");
    return cutAt(T, err);
  }
  bool flushReady(std::string &err) { if (failed_) return fail(err, failMsg_); return ready_.empty() && doffPend_.empty() ? true : writeData(NONE64, err); }
  size_t readyBlocks() const { return ready_.size(); }
  bool endSignal(uint32_t i, std::string &err) {
    if (i >= sig_.size()) return fail(err, "no such signal");
    Sig &g = sig_[i]; if (g.ended) return true;
    if (nRows(g) && !closeBlock(i, err, false)) return false;
    g.ended = true;
    if (opt_.lodBase && !lodEnd(i, true)) return fail(err, failMsg_);
    // no more rows for this signal: free its pending-rows capacity (closeBlock already did, unless it had no rows)
    if (!releaseRows(g)) return fail(err, failMsg_);
    return true;
  }
  // A block the caller encoded (same bytes as BlockEncoder would give for these rows, e.g. from a converter's
  // own encoder). The signal must have no pending rows; the block's first time must be after the signal's last change.
  // The frame is decoded once (strict, checksums verified) to check it and to update the signal hash and nNorm; a
  // caller nNorm that disagrees is an error.
  bool addEncodedBlock(uint32_t i, const uint8_t *frame, size_t len, const BlockInfo &in, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (i >= sig_.size()) return fail(err, "no such signal");
    Sig &g = sig_[i]; const SigDecl &d = dictCopy_.sigs[i];
    if (g.ended || g.ref != NONE32) return fail(err, "block after endSignal or for a REF signal");
    if (nRows(g)) return fail(err, "encoded block while the signal has pending rows");
    if (len != in.len) return fail(err, "frame length doesn't match the block entry");
    if (g.any && in.t0 <= g.lastT) return fail(err, "encoded block doesn't start after the signal's last change");
    if (anyCut_ && in.t0 <= lastCut_) return fail(err, "encoded block at or before the last time cut");
    if (in.t0 < opt_.tBegin) return fail(err, "encoded block before t_begin");
    if (in.rows < 1 || in.rows > MAX_ROWS || (d.spec.vlen && (uint64_t)in.rows * d.spec.vlen > MAX_DECODED) || in.rsize > MAX_DECODED + (uint64_t)in.rows * 20)
      return fail(err, "encoded block: bad row count or size");
    if (!zd_) { zd_ = ZSTD_createDCtx(); if (!zd_ || !hold(hDctx_, ZSTD_sizeof_DCtx(zd_))) return fail(err, zd_ ? failMsg_ : "out of memory"); }  // counted right after creation
    // decoded into one shared scratch (dec_), so no signal keeps a decoded block's capacity; reserved before decoding
    // at the sizes this block needs (rows, values or string bytes <= rsize, offsets, raw payload)
    Rows &q = dec_;
    { size_t vt = std::max<size_t>(q.t.capacity(), in.rows), vv = std::max<size_t>(q.v.capacity(), d.spec.vlen ? (size_t)in.rows * d.spec.vlen : in.rsize),
             vo = std::max<size_t>(q.off.capacity(), d.spec.vlen ? 1 : (size_t)in.rows + 1), vm = std::max<size_t>(tmp_.capacity(), std::max<uint32_t>(in.rsize, 1));
      if (!hold(hDec_, vt * 8 + vv + vo * 8 + vm)) return fail(err, failMsg_);
      q.t.reserve(vt); q.v.reserve(vv); q.off.reserve(vo); tmp_.reserve(vm); }
    auto decTrueUp = [&]() { return hold(hDec_, q.t.capacity() * 8 + q.v.capacity() + q.off.capacity() * 8 + tmp_.capacity()) && hold(hDctx_, std::max<uint64_t>(hDctx_, ZSTD_sizeof_DCtx(zd_))); };
#ifdef WCZ_HOTPATH_TEST
    testDecodes++;
#endif
    if (!BlockDecoder::decodeBlock(zd_, d.spec, in, frame, q, tmp_, true, err)) { q.clear(); decTrueUp(); scratchStat(); return fail(err, "encoded block: " + err); }
    bool fits = decTrueUp(); scratchStat();
    if (q.n() != in.rows || q.t.front() != in.t0 || q.t.back() != in.tLast) { q.clear(); return fail(err, "encoded block doesn't match its entry"); }
    if (!fits) { q.clear(); return fail(err, failMsg_); }
    uint64_t h = g.hash; for (uint32_t j = 0; j < q.n(); j++) h = hmix(h, q.t[j], q.val(j, d.spec.vlen), q.len(j, d.spec.vlen));
    std::vector<uint8_t> keptWas = g.kept; bool hadKept = g.hasKept;  // countNorm advances the kept value
    uint32_t nn = countNorm(g, q, d.spec, false);
    if (in.nNorm != nn) { q.clear(); const size_t before = g.kept.capacity(); g.kept.swap(keptWas); stateCapacity_ = stateCapacity_ - before + g.kept.capacity(); g.hasKept = hadKept; return fail(err, "encoded block's nNorm is " + std::to_string(in.nNorm) + ", rows give " + std::to_string(nn)); }
    if (!take(len)) { q.clear(); const size_t before = g.kept.capacity(); g.kept.swap(keptWas); stateCapacity_ = stateCapacity_ - before + g.kept.capacity(); g.hasKept = hadKept; return fail(err, failMsg_); }  // refused: nothing of this block is kept
    if (opt_.lodBase && !lodKept(i, q)) { q.clear(); return fail(err, failMsg_); }
    q.clear();
    g.hash = h;
    if (g.n == 0) g.t0 = in.t0;
    g.n += in.rows; g.nNorm += nn; g.any = true; g.lastT = in.tLast; g.nblocks++;
    Ready r; r.sig = i; r.info = in; r.bytes.assign(frame, frame + len); hReady_ += len; ready_.push_back(std::move(r));
    if (!smallTrueUp()) return fail(err, failMsg_);
    return true;
  }
  // As addEncodedBlock, for a block whose caller already decoded its frame (BlockDecoder::decodeBlock, verify = true)
  // on its own thread and checked the rows: hashBefore must equal the signal's hash, hashAfter is the signal hash after
  // the block's rows (hmix sequence), in.nNorm is by the nNorm rule, and last is the block's last row value. Every
  // entry check of addEncodedBlock except the frame decode is made here; the caller is trusted for the frame's
  // content. A writer with LOD (Options.lodBase) needs the rows, so it checks hashBefore and then takes the block
  // through addEncodedBlock (one decode). Fixed-width signals only.
  bool addVerifiedBlock(uint32_t i, const uint8_t *frame, size_t len, const BlockInfo &in, uint64_t hashBefore, uint64_t hashAfter,
                        const uint8_t *last, size_t lastLen, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (i >= sig_.size()) return fail(err, "no such signal");
    Sig &g = sig_[i]; const SigDecl &d = dictCopy_.sigs[i];
    if (hashBefore != g.hash) return fail(err, "verified block: hash sequence does not continue the signal's hash");
    if (opt_.lodBase) return addEncodedBlock(i, frame, len, in, err);
    if (g.ended || g.ref != NONE32) return fail(err, "block after endSignal or for a REF signal");
    if (nRows(g)) return fail(err, "encoded block while the signal has pending rows");
    if (!frame || len != in.len) return fail(err, "frame length doesn't match the block entry");
    if (g.any && in.t0 <= g.lastT) return fail(err, "encoded block doesn't start after the signal's last change");
    if (anyCut_ && in.t0 <= lastCut_) return fail(err, "encoded block at or before the last time cut");
    if (in.t0 < opt_.tBegin) return fail(err, "encoded block before t_begin");
    if (in.rows < 1 || in.rows > MAX_ROWS || (d.spec.vlen && (uint64_t)in.rows * d.spec.vlen > MAX_DECODED) || in.rsize > MAX_DECODED + (uint64_t)in.rows * 20)
      return fail(err, "encoded block: bad row count or size");
    if (!d.spec.vlen || !last || lastLen != d.spec.vlen) return fail(err, "verified block: last value missing or of the wrong width");
    if (in.nNorm > in.rows || in.tLast < in.t0) return fail(err, "verified block: nNorm or times do not fit the row count");
    if (!take(len)) return fail(err, failMsg_);  // refused: nothing of this block is kept
    if (in.nNorm) { const size_t before = g.kept.capacity(); g.kept.assign(last, last + lastLen); g.hasKept = true; stateCapacity_ = stateCapacity_ - before + g.kept.capacity(); }
    g.hash = hashAfter;
    if (g.n == 0) g.t0 = in.t0;
    g.n += in.rows; g.nNorm += in.nNorm; g.any = true; g.lastT = in.tLast; g.nblocks++; st_.verifiedBlocks++;
    Ready r; r.sig = i; r.info = in; r.bytes.assign(frame, frame + len); hReady_ += len; ready_.push_back(std::move(r));
    if (!smallTrueUp()) return fail(err, failMsg_);
    return true;
  }
  // ---- prepared blocks: the addEncodedBlock check split into a parallel prepare and an in-order commit
  // prepareEncodedBlock runs everything addEncodedBlock does that touches only one signal (strict decode with checksums,
  // row count and first/last time against the entry, first time after the signal's last change, the signal-hash chain,
  // nNorm by the same rule as the writer (normRows) and the caller's nNorm against it) on a caller-owned PrepScratch,
  // on any thread, with no writer state. commitPrepared then does the rest on the writer thread, in the caller's order:
  // the entry checks that need the writer (ended/REF, pending rows, time cut, t_begin), that the prepared state
  // continues the signal exactly (hash, kept value, last time, signal index and declaration), that the frame is the one
  // prepared (length and xxh64), the accounting, LOD level 0, and the ready block. The bytes are those of
  // addEncodedBlock for the same calls in the same order.
  // Contract: one signal's blocks are prepared in order on one PrepState (one thread at a time); different signals may
  // be prepared in parallel. A PrepState starts from prepStart (a signal with no changes yet) or from prepState(i) (the
  // writer's current state of signal i, writer thread only). Fixed-width signals only (bits and reals). A prepare that
  // fails leaves its PrepState unchanged. A commit that fails is sticky only where addEncodedBlock's would be.
  // Memory: the scratch (decoded rows, payload buffer, its ZSTD_DCtx) and each Prepared's LOD rows are reserved on
  // PrepScratch::account / Prepared's account BEFORE they grow (refused -> the prepare fails, nothing kept); nullptr
  // = not counted. The account is called from the preparing threads, so a shared account must be thread-safe.
  struct PrepState { uint32_t sig = NONE32; SigSpec spec; uint64_t hash = HASH_INIT, lastT = 0, n = 0; std::vector<uint8_t> kept, allX; bool hasKept = false, any = false; };
  struct PrepScratch {
    Account *account = nullptr; bool wantLod = false;  // wantLod: keep the normalised rows LOD level 0 needs (set it when Options.lodBase != 0)
    Rows q; std::vector<uint8_t> tmp; ZSTD_DCtx *zd = nullptr; uint64_t held = 0;
    PrepScratch() = default; PrepScratch(const PrepScratch &) = delete; PrepScratch &operator=(const PrepScratch &) = delete;
    ~PrepScratch() { if (zd) ZSTD_freeDCtx(zd); if (account && held) account->release(held); }
    bool hold(uint64_t want) { if (want > held) { if (account && !account->reserve(want - held)) return false; } else if (account) account->release(held - want); held = want; return true; }
    uint64_t now() const { return q.t.capacity() * 8 + q.v.capacity() + q.off.capacity() * 8 + tmp.capacity() + (zd ? ZSTD_sizeof_DCtx(zd) : 0); }
  };
  struct Prepared {
    bool valid = false, hasLod = false, anyBefore = false, hasKeptBefore = false, hasKeptAfter = false, external = false, deviceFrame = false;  // external: adoptExternalPrep; deviceFrame: prepareFromRaw
    uint32_t sig = NONE32, nNorm = 0; SigSpec spec; BlockInfo info; uint64_t hashBefore = 0, hashAfter = 0, lastTBefore = 0, frameXxh = 0;
    std::vector<uint8_t> keptBefore, keptAfter, lodV; std::vector<uint64_t> lodT;  // lodT/lodV: the normalised rows (wantLod)
    std::shared_ptr<const void> lodOwner; const uint64_t *lodTb = nullptr; const uint8_t *lodVb = nullptr; size_t lodNb = 0;  // or borrowed (adopt), kept alive by lodOwner
    size_t lodCount() const { return lodOwner ? lodNb : lodT.size(); }
    const uint64_t *lodTimes() const { return lodOwner ? lodTb : lodT.data(); }
    const uint8_t *lodValues() const { return lodOwner ? lodVb : lodV.data(); }
    Account *account = nullptr; uint64_t held = 0;
    Prepared() = default; Prepared(const Prepared &) = delete; Prepared &operator=(const Prepared &) = delete;
    Prepared(Prepared &&o) noexcept { *this = std::move(o); }
    Prepared &operator=(Prepared &&o) noexcept {
      if (this != &o) { drop(); valid = o.valid; hasLod = o.hasLod; anyBefore = o.anyBefore; hasKeptBefore = o.hasKeptBefore; hasKeptAfter = o.hasKeptAfter; external = o.external; deviceFrame = o.deviceFrame;
        lodOwner = std::move(o.lodOwner); lodTb = o.lodTb; lodVb = o.lodVb; lodNb = o.lodNb;
        sig = o.sig; nNorm = o.nNorm; spec = o.spec; info = o.info; hashBefore = o.hashBefore; hashAfter = o.hashAfter; lastTBefore = o.lastTBefore; frameXxh = o.frameXxh;
        keptBefore = std::move(o.keptBefore); keptAfter = std::move(o.keptAfter); lodV = std::move(o.lodV); lodT = std::move(o.lodT);
        account = o.account; held = o.held; o.held = 0; o.valid = false; }
      return *this;
    }
    ~Prepared() { drop(); }
    void drop() { if (account && held) account->release(held); held = 0; }
  };
  static bool sameSpec(const SigSpec &a, const SigSpec &b) { return a.vtype == b.vtype && a.bits == b.bits && a.vlen == b.vlen && a.fourState == b.fourState && a.keyRows == b.keyRows; }
  // The state of signal sig before its first change (as commitMeta sets it up).
  static PrepState prepStart(uint32_t sig, const SigSpec &spec) {
    PrepState p; p.sig = sig; p.spec = spec;
    if (spec.fourState) { p.allX.assign(spec.vlen, 0); for (uint32_t k = 0; k < spec.bits; k++) p.allX[spec.vlen / 2 + (k >> 3)] |= (uint8_t)(1u << (k & 7)); }
    return p;
  }
  // Writer thread only: signal i's current state (it must have no pending rows to prepare a block on it).
  bool prepState(uint32_t i, PrepState &p, std::string &err) const {
    if (i >= sig_.size()) return fail(err, "no such signal");
    const Sig &g = sig_[i]; p = PrepState(); p.sig = i; p.spec = dictCopy_.sigs[i].spec; p.hash = g.hash; p.lastT = g.lastT; p.n = g.n; p.kept = g.kept; allXFill(p.spec, p.allX); p.hasKept = g.hasKept; p.any = g.any;
    return true;
  }
  const SigSpec &specOf(uint32_t i) const { return dictCopy_.sigs.ownedAt(i).spec; }  // (dictCopy_ always owns its entries)
  // nNorm of rows r by the writer's rule (SPEC nNorm: the last change at each time counts if it differs from the kept
  // value; a 4-state signal starts as all-x); advances kept/hasKept; keep (optional) gets the indexes of the counted rows.
  // continues: the next change has the rows' last time (the 2^20-row split).
  static uint32_t normRows(const Rows &r, uint32_t vl, bool continues, std::vector<uint8_t> &kept, bool &hasKept, const std::vector<uint8_t> &allX, std::vector<uint32_t> *keep) {
    uint32_t n = r.n(), end = n, cnt = 0;
    if (continues) { uint64_t tl = r.t[n - 1]; while (end && r.t[end - 1] == tl) end--; }
    const uint8_t *kp = hasKept ? kept.data() : allX.data(); size_t kl = hasKept ? kept.size() : allX.size(); bool has = hasKept || !allX.empty();
    for (uint32_t j = 0; j < end; j++) {
      if (j + 1 < n && r.t[j + 1] == r.t[j]) continue;
      const uint8_t *p = r.val(j, vl); size_t l = r.len(j, vl);
      if (has && l == kl && (!l || !memcmp(p, kp, l))) continue;
      kp = p; kl = l; has = true; cnt++;
      if (keep) keep->push_back(j);
    }
    if (cnt) { kept.assign(kp, kp + kl); hasKept = true; }
    return cnt;
  }
  static bool prepareEncodedBlock(PrepState &st, const uint8_t *frame, size_t len, const BlockInfo &in, PrepScratch &sc, Prepared &out, std::string &err) {
    return prepareImpl(st, frame, len, nullptr, 0, false, in, sc, out, err);
  }
  // fromRaw: decode raw (every chunk's payload, decompressed, in chunk order) instead of decompressing the frame
  static bool prepareImpl(PrepState &st, const uint8_t *frame, size_t len, const uint8_t *raw, size_t rawLen, bool fromRaw, const BlockInfo &in, PrepScratch &sc, Prepared &out, std::string &err) {
    out = Prepared(); const SigSpec &s = st.spec;
    if (st.sig == NONE32) { err = "prepare: no signal (use prepStart or prepState)"; return false; }
    if (!s.vlen) { err = "prepare: fixed-width signals only"; return false; }
    if (!frame || len != in.len) { err = "frame length doesn't match the block entry"; return false; }
    if (st.any && in.t0 <= st.lastT) { err = "encoded block doesn't start after the signal's last change"; return false; }
    if (in.rows < 1 || in.rows > MAX_ROWS || (uint64_t)in.rows * s.vlen > MAX_DECODED || in.rsize > MAX_DECODED + (uint64_t)in.rows * 20) { err = "encoded block: bad row count or size"; return false; }
    Rows &q = sc.q;
#ifndef WCZ_PREP_MUTANT_SKIP_DECODE
    if (!fromRaw && !sc.zd) { sc.zd = ZSTD_createDCtx(); if (!sc.zd) { err = "out of memory"; return false; } if (!sc.hold(sc.now())) { err = "memory budget exceeded"; return false; } }
    { size_t vt = std::max<size_t>(q.t.capacity(), in.rows), vv = std::max<size_t>(q.v.capacity(), (size_t)in.rows * s.vlen), vo = std::max<size_t>(q.off.capacity(), 1),
             vm = fromRaw ? sc.tmp.capacity() : std::max<size_t>(sc.tmp.capacity(), std::max<uint32_t>(in.rsize, 1));
      if (!sc.hold(vt * 8 + vv + vo * 8 + vm + (sc.zd ? ZSTD_sizeof_DCtx(sc.zd) : 0))) { err = "memory budget exceeded"; return false; }
      q.t.reserve(vt); q.v.reserve(vv); q.off.reserve(vo); sc.tmp.reserve(vm); }
    bool dec = fromRaw ? BlockDecoder::decodeBlockRaw(s, in, frame, raw, rawLen, q, err) : BlockDecoder::decodeBlock(sc.zd, s, in, frame, q, sc.tmp, true, err);
    bool fits = sc.hold(std::max(sc.held, sc.now()));
    if (!dec) { q.clear(); err = "encoded block: " + err; return false; }
    if (!fits) { q.clear(); err = "memory budget exceeded"; return false; }
    if (q.n() != in.rows || q.t.front() != in.t0 || q.t.back() != in.tLast) { q.clear(); err = "encoded block doesn't match its entry"; return false; }
#else
    q.clear();  // MUTANT (tests only): trusts the frame; no decode, no hash, nNorm taken from the entry
#endif
    uint64_t h = st.hash; for (uint32_t j = 0; j < q.n(); j++) h = hmix(h, q.t[j], q.val(j, s.vlen), s.vlen);
    std::vector<uint8_t> kept = st.kept; bool hasKept = st.hasKept; std::vector<uint32_t> keep;
#ifndef WCZ_PREP_MUTANT_SKIP_DECODE
    uint32_t nn = normRows(q, s.vlen, false, kept, hasKept, st.allX, sc.wantLod ? &keep : nullptr);
#else
    uint32_t nn = in.nNorm;
#endif
    if (in.nNorm != nn) { q.clear(); err = "encoded block's nNorm is " + std::to_string(in.nNorm) + ", rows give " + std::to_string(nn); return false; }
    Prepared p; p.account = sc.account;
    if (sc.wantLod) {
      uint64_t need = (uint64_t)keep.size() * (8 + s.vlen);
      if (p.account && need && !p.account->reserve(need)) { q.clear(); err = "memory budget exceeded"; return false; }
      p.held = need; p.lodT.reserve(keep.size()); p.lodV.reserve((size_t)keep.size() * s.vlen);
      for (uint32_t j : keep) { p.lodT.push_back(q.t[j]); const uint8_t *v = q.val(j, s.vlen); p.lodV.insert(p.lodV.end(), v, v + s.vlen); }
      p.hasLod = true;
    }
    q.clear();
    p.valid = true; p.sig = st.sig; p.spec = s; p.info = in; p.nNorm = nn; p.hashBefore = st.hash; p.hashAfter = h; p.lastTBefore = st.lastT; p.anyBefore = st.any;
    p.keptBefore = st.kept; p.hasKeptBefore = st.hasKept; p.keptAfter = kept; p.hasKeptAfter = hasKept; p.frameXxh = xxh64(frame, len); p.deviceFrame = fromRaw;
    st.hash = h; st.lastT = in.tLast; st.n += in.rows; st.any = true; st.kept.swap(kept); st.hasKept = hasKept;
    out = std::move(p); return true;
  }
  // The agreed call shape: the declaration given explicitly (it must be the one the PrepState was started with).
  static bool prepareEncodedBlock(const SigSpec &spec, PrepState &st, const uint8_t *frame, size_t len, const BlockInfo &in, PrepScratch &sc, Prepared &out, std::string &err) {
    if (!sameSpec(spec, st.spec)) { out = Prepared(); err = "prepare: declaration differs from the PrepState's"; return false; }
    return prepareEncodedBlock(st, frame, len, in, sc, out, err);
  }
  // ---- externally prepared blocks. A trusted encoder that built the block from its rows gives the Prepared fields
  // prepareEncodedBlock would compute from a decode (ExternalPrep); adoptExternalPrep checks everything that needs no
  // decode and fills the Prepared exactly as prepare does, marked external. commitPrepared accepts it only when the
  // writer was opened with Options.acceptExternalPrep (converters only). The writer then no longer checks itself that
  // the frame decodes (checksums, strict block rules), that its rows match the entry (count, first/last time, order),
  // or that hashAfter, nNorm, keptAfter and the LOD rows are those of the rows: the encoder promises them, and a wrong
  // hashAfter is NOT caught by the next block's continuity check (it continues the same adopted chain). A reader
  // verify (SegReader::verify, complete files) or a CPU prepare of the same block (audit) catches it.
  // Same contract as prepareEncodedBlock: one signal's blocks in order on one PrepState; a failed adopt leaves it unchanged.
  struct ExternalPrep {
    uint32_t sig = NONE32; BlockInfo info;  // the writer signal and the block entry exactly as encoded
    uint64_t hashAfter = 0;                  // hmix over every row, from the PrepState's hash
    uint32_t nNorm = 0;                      // normRows(rows, vlen, false, kept, hasKept, allX): must equal info.nNorm
    std::vector<uint8_t> keptAfter; bool hasKeptAfter = false;
    bool hasLod = false; std::vector<uint64_t> lodT; std::vector<uint8_t> lodV;  // the counted rows, iff the scratch wantLod
    // or borrowed instead of lodT/lodV (no copy): lodN rows at lodTb / lodVb (lodN x vlen bytes), kept alive by lodOwner,
    // which the Prepared holds until it is committed or dropped; the buffers must not change until then
    std::shared_ptr<const void> lodOwner; const uint64_t *lodTb = nullptr; const uint8_t *lodVb = nullptr; size_t lodN = 0;
    // xxh64 of the frame from the encoder: adopt does not hash the frame; commitPrepared still does and refuses a mismatch
    bool hasFrameXxh = false; uint64_t frameXxh = 0;
  };
  static bool adoptExternalPrep(const SigSpec &spec, PrepState &st, const uint8_t *frame, size_t len, const ExternalPrep &x, PrepScratch &sc, Prepared &out, std::string &err) {
    out = Prepared(); const SigSpec &s = st.spec; const BlockInfo &in = x.info;
    auto no = [&](const std::string &m) { err = "adopt: " + m; return false; };
    if (st.sig == NONE32) return no("no signal (use prepStart or prepState)");
    if (x.sig != st.sig) return no("block was prepared for signal " + std::to_string(x.sig));
    if (!sameSpec(spec, s)) return no("declaration differs from the PrepState's");
    if (!s.vlen) return no("fixed-width signals only");
    if (!frame || len != in.len) return no("frame length doesn't match the block entry");
    if (in.nNorm != x.nNorm) return no("entry nNorm " + std::to_string(in.nNorm) + " differs from the prepared nNorm " + std::to_string(x.nNorm));
    if (in.rows < 1 || in.rows > MAX_ROWS || (uint64_t)in.rows * s.vlen > MAX_DECODED || in.rsize > MAX_DECODED + (uint64_t)in.rows * 20) return no("bad row count or size");
    if (st.any && in.t0 <= st.lastT) return no("block doesn't start after the signal's last change");
    if (in.t0 > in.tLast) return no("first time after last time");
    if (x.nNorm > in.rows) return no("nNorm larger than the row count");
    if (x.hasLod != sc.wantLod) return no(x.hasLod ? "LOD rows given, but the scratch has no wantLod" : "wantLod, but no LOD rows given");
    const bool borrow = x.lodOwner || x.lodTb || x.lodVb || x.lodN;
    if (borrow && (!x.lodT.empty() || !x.lodV.empty())) return no("LOD rows given both borrowed and in lodT/lodV");
    if (borrow && (!x.lodOwner || (x.lodN && (!x.lodTb || !x.lodVb)))) return no("borrowed LOD rows without an owner or without rows");
    const size_t LN = borrow ? x.lodN : x.lodT.size(), LVB = borrow ? x.lodN * s.vlen : x.lodV.size();
    const uint64_t *LT = borrow ? x.lodTb : x.lodT.data(); const uint8_t *LV = borrow ? x.lodVb : x.lodV.data();
    if (x.hasLod) {
      if (LN != x.nNorm) return no("LOD row count differs from nNorm");
      if (LVB != LN * s.vlen) return no("LOD value bytes differ from rows x vlen");
      for (size_t k = 0; k < LN; k++)
        if (LT[k] < in.t0 || LT[k] > in.tLast || (k && LT[k] <= LT[k - 1])) return no("LOD times not strictly increasing within the block");
    } else if (LN || LVB) return no("LOD rows without hasLod");
    if (x.nNorm) {
      if (!x.hasKeptAfter || x.keptAfter.size() != s.vlen) return no("kept value missing or not vlen bytes");
      if (x.hasLod && memcmp(x.keptAfter.data(), LV + (LN - 1) * s.vlen, s.vlen)) return no("kept value differs from the last LOD row");
    } else if (x.hasKeptAfter != st.hasKept || x.keptAfter != st.kept) return no("no counted change, but the kept value changed");
    Prepared p; p.account = sc.account;
    if (x.hasLod) {  // reserved before the copy, as prepare does
      uint64_t need = (uint64_t)LN * (8 + s.vlen);
      if (p.account && need && !p.account->reserve(need)) { err = "memory budget exceeded"; return false; }
      p.held = need; p.hasLod = true;
      if (borrow) { p.lodOwner = x.lodOwner; p.lodTb = LT; p.lodVb = LV; p.lodNb = LN; } else { p.lodT = x.lodT; p.lodV = x.lodV; }
    }
    p.valid = true; p.external = true; p.sig = st.sig; p.spec = s; p.info = in; p.nNorm = x.nNorm; p.hashBefore = st.hash; p.hashAfter = x.hashAfter; p.lastTBefore = st.lastT; p.anyBefore = st.any;
    p.keptBefore = st.kept; p.hasKeptBefore = st.hasKept; p.keptAfter = x.keptAfter; p.hasKeptAfter = x.hasKeptAfter; p.frameXxh = x.hasFrameXxh ? x.frameXxh : xxh64(frame, len);
    st.hash = x.hashAfter; st.lastT = in.tLast; st.n += in.rows; st.any = true; st.kept = x.keptAfter; st.hasKept = x.hasKeptAfter;
    out = std::move(p); return true;
  }
  // Batch: one signal's blocks in order in one call (frames[k] with xs[k]), each with adoptExternalPrep's checks. A
  // refused block k stops the batch: out holds blocks 0..k-1 (adopted, to be committed), done = k, st is the state
  // after them, and err names block k.
  struct ExtFrame { const uint8_t *data = nullptr; size_t len = 0; };
  static bool adoptExternalPrepBatch(const SigSpec &spec, PrepState &st, const ExtFrame *frames, const ExternalPrep *xs, size_t n, PrepScratch &sc,
                                     std::vector<Prepared> &out, size_t &done, std::string &err) {
    out.clear(); done = 0;
    if (!n) return true;
    if (!frames || !xs) { err = "adopt batch: no frames or no blocks"; return false; }
    out.reserve(n);
    for (size_t k = 0; k < n; k++) {
      Prepared p; std::string e;
      if (!adoptExternalPrep(spec, st, frames[k].data, frames[k].len, xs[k], sc, p, e)) {
#ifndef WCZ_MUTANT_BATCH_SKIP
        err = "adopt batch: block " + std::to_string(k) + ": " + e; return false;
#else
        continue;  // MUTANT (tests only): skips a refused block
#endif
      }
      out.push_back(std::move(p)); done = k + 1;
    }
    return true;
  }
  // Device frames: prepareEncodedBlock with the frame's payloads given decompressed (raw = every chunk's payload
  // in chunk order, as the device built them), so no zstd decompress runs here. Every other check of prepare runs (seek
  // table, chunk checksums over the frame, strict payload decode, rows/times against the entry, hash, nNorm, LOD). Not
  // checked: that the frame decompresses to raw (the device checked it). commitPrepared accepts the block only when the
  // writer was opened with Options.acceptDeviceFrame (converters only).
  static bool prepareFromRaw(const SigSpec &spec, PrepState &st, const uint8_t *frame, size_t len, const uint8_t *raw, size_t rawLen, const BlockInfo &in,
                             PrepScratch &sc, Prepared &out, std::string &err) {
    if (!sameSpec(spec, st.spec)) { out = Prepared(); err = "prepare: declaration differs from the PrepState's"; return false; }
    return prepareImpl(st, frame, len, raw, rawLen, true, in, sc, out, err);
  }
  // Audit mode: the CPU prepare of the same block on the auditor's own PrepState cpu (started as the adopting one was),
  // compared with p field by field. A difference fails with "audit: <field> ..." and leaves cpu unchanged.
  static bool auditPrepared(const SigSpec &spec, PrepState &cpu, const uint8_t *frame, size_t len, const Prepared &p, PrepScratch &sc, std::string &err) {
    PrepState save = cpu; Prepared c;
    if (!prepareEncodedBlock(spec, cpu, frame, len, p.info, sc, c, err)) { err = "audit: the CPU prepare refused the block: " + err; return false; }
    const char *bad = nullptr; const size_t vl = spec.vlen, ln = c.lodCount();
    if (c.hashAfter != p.hashAfter) bad = "hashAfter";
    else if (c.nNorm != p.nNorm) bad = "nNorm";
    else if (c.hasKeptAfter != p.hasKeptAfter || c.keptAfter != p.keptAfter) bad = "keptAfter";
    else if (c.hasLod != p.hasLod || ln != p.lodCount() || (ln && (memcmp(c.lodTimes(), p.lodTimes(), ln * 8) || memcmp(c.lodValues(), p.lodValues(), ln * vl)))) bad = "LOD rows";
    else if (c.frameXxh != p.frameXxh) bad = "frameXxh";
    else if (c.hashBefore != p.hashBefore || c.lastTBefore != p.lastTBefore || c.anyBefore != p.anyBefore || c.hasKeptBefore != p.hasKeptBefore || c.keptBefore != p.keptBefore) bad = "state before";
    if (bad) { cpu = save; err = std::string("audit: ") + bad + " differs from the CPU prepare"; return false; }
    return true;
  }
  bool commitPrepared(uint32_t i, Prepared &&p, const uint8_t *frame, size_t len, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (i >= sig_.size()) return fail(err, "no such signal");
    Sig &g = sig_[i]; const SigDecl &d = dictCopy_.sigs[i]; const BlockInfo &in = p.info;
    if (!p.valid) return fail(err, "commit: block was not prepared");
    if (p.external && !opt_.acceptExternalPrep) return fail(err, "commit: externally prepared block, writer not opened with acceptExternalPrep");
    if (p.deviceFrame && !opt_.acceptDeviceFrame) return fail(err, "commit: block prepared from device raw bytes, writer not opened with acceptDeviceFrame");
    if (p.sig != i) return fail(err, "commit: block was prepared for signal " + std::to_string(p.sig));
    if (!sameSpec(p.spec, d.spec)) return fail(err, "commit: prepared with a different declaration");
    if (g.ended || g.ref != NONE32) return fail(err, "block after endSignal or for a REF signal");
    if (nRows(g)) return fail(err, "encoded block while the signal has pending rows");
    if (!frame || len != in.len) return fail(err, "frame length doesn't match the block entry");
#ifdef WCZ_MUTANT_COMMIT_NO_XXH
    if (!p.external)  // MUTANT (tests only): trusts an adopted block's frame hash
#endif
    if (xxh64(frame, len) != p.frameXxh) return fail(err, "commit: frame is not the one prepared");
    if (g.any && in.t0 <= g.lastT) return fail(err, "encoded block doesn't start after the signal's last change");
    if (anyCut_ && in.t0 <= lastCut_) return fail(err, "encoded block at or before the last time cut");
    if (in.t0 < opt_.tBegin) return fail(err, "encoded block before t_begin");
    if (p.hashBefore != g.hash || p.anyBefore != g.any || (g.any && p.lastTBefore != g.lastT) || p.hasKeptBefore != g.hasKept || p.keptBefore != g.kept)
      return fail(err, "commit: prepared state does not continue the signal (out of order, or another state)");
    if (opt_.lodBase && !p.hasLod) return fail(err, "commit: LOD is on but the block was prepared without wantLod");
    if (!take(len)) return fail(err, failMsg_);  // refused: nothing of this block is kept
    if (opt_.lodBase) {
      const uint32_t vl = d.spec.vlen;
      const size_t ln = p.lodCount(); const uint64_t *lt = p.lodTimes(); const uint8_t *lv = p.lodValues();
      for (size_t k = 0; k < ln; k++) if (!lodRow(i, lt[k], lv + k * vl)) return fail(err, failMsg_);
    }
    { const size_t before = g.kept.capacity(); g.kept.swap(p.keptAfter); stateCapacity_ = stateCapacity_ - before + g.kept.capacity(); }
    g.hash = p.hashAfter; g.hasKept = p.hasKeptAfter;
    if (g.n == 0) g.t0 = in.t0;
    g.n += in.rows; g.nNorm += p.nNorm; g.any = true; g.lastT = in.tLast; g.nblocks++; if (p.external) st_.externalBlocks++; if (p.deviceFrame) st_.deviceFrameBlocks++;
    Ready r; r.sig = i; r.info = in; r.bytes.assign(frame, frame + len); hReady_ += len; ready_.push_back(std::move(r));
    p.drop(); p.valid = false;
    if (!smallTrueUp()) return fail(err, failMsg_);
    return true;
  }
  // Converter only: signal i is a copy of signal target (equal declaration and stream; the caller checked).
  bool setRef(uint32_t i, uint32_t target, std::string &err) {
    if (opt_.writer != WRITER_CONVERTER) return fail(err, "REF is for converters");
    if (i >= sig_.size() || target >= sig_.size() || i == target || sig_[i].any || sig_[target].ref != NONE32) return fail(err, "bad REF");
    sig_[i].ref = target; sig_[i].ended = true; return true;
  }
  void dumpOff(uint64_t t, bool on) { doffPend_.push_back(DoffE{t, on ? 1u : 0u}); }

  // The assertion records segment body (wcz_asrt.h AsrtBuilder::build), written at close() after the LOD; needs
  // Options.assertionRecords. Once per file.
  bool setAssertionRecords(std::vector<uint8_t> body, std::string &err) {
    if (!opt_.assertionRecords) return fail(err, "assertion records need Options.assertionRecords (compat bit 5)");
    if (closed_ || !asrt_.empty() || asrtSet_) return fail(err, "assertion records already given, or the file is closed");
    if (body.empty() || (body.size() & 7)) return fail(err, "assertion records body empty or not a multiple of 8");
    asrt_ = std::move(body); asrtSet_ = true; return true;
  }
  bool close(uint64_t tEnd, std::string &err) {
    if (closed_) return fail(err, "already closed");
    if (failed_) return fail(err, failMsg_);
    if (!metaWritten_ && !commitMeta(err)) return false;
    if (opt_.writer == WRITER_STREAM) { if (!cutAt(std::max(tEnd, anyCut_ ? lastCut_ : 0), err)) return false; }
    else { for (uint32_t i = 0; i < sig_.size(); i++) if (!endSignal(i, err)) return false; if (!flushReady(err)) return false; }
    if (anyBlock_ && maxTLast_ > tEnd) return fail(err, "t_end before a change");
    if (tEnd < opt_.tBegin) return fail(err, "t_end before t_begin");
    if (opt_.lodBase && !writeLod(tEnd, err)) return false;
    if (!asrt_.empty()) { if (!take(asrt_.size())) return fail(err, failMsg_); const bool oka = writeSeg(SEG_ASRT_W, SF_OPTIONAL, asrt_, NONE64, err); give(asrt_.size()); std::vector<uint8_t>().swap(asrt_); if (!oka) return false; }
    if (opt_.indexPageSums && !writeIndexPageSums(err)) return false;
    // SEGNB (SPEC §II.8): each DATA footer's block count, read back from disk; the INDEX is checked against it
    std::vector<uint32_t> segNb; if (!writeSegNb(segNb, err)) return false;
    if (opt_.streamIndex) {
      uint64_t io = pos_; uint32_t nseg = (uint32_t)segs_.size() + 1;
      if (!writeIndexStream(segNb, err)) return false;
      return finish(io, nseg, tEnd, err);
    }
    // close peak: the INDEX body is built in memory (then copied once more by writeSeg)
    uint64_t nbl = 0; for (auto &g : sig_) if (g.ref == NONE32) nbl += g.onDisk;
    int64_t ixb = (int64_t)(24 + (uint64_t)SEGX * (segs_.size() + 1) + (uint64_t)SIGX * sig_.size() + (uint64_t)BLKX * nbl + (uint64_t)DENT * doffAll_.size());
    ixb += (int64_t)sig_.size() * 16;  // buildIndex's per-signal first/fill
    if (!take((uint64_t)ixb)) return fail(err, failMsg_);
    std::vector<uint8_t> ix; ix.reserve((size_t)ixb); uint64_t fb = 0; bool okb = buildIndex(ix, segNb, fb, err); give(fb);
    if (!okb) { give((uint64_t)ixb); return failed_ ? fail(err, failMsg_) : false; }
    uint64_t io = pos_; uint32_t nseg = (uint32_t)segs_.size() + 1;
    bool okx = writeSeg(SEG_INDEX, 0, ix, NONE64, err); give((uint64_t)ixb); if (!okx) return false;
    return finish(io, nseg, tEnd, err);
  }
  // the Trailer after the INDEX at io, then the close sync
  bool finish(uint64_t io, uint32_t nseg, uint64_t tEnd, std::string &err) {
    std::vector<uint8_t> t; p32(t, TRL_MAGIC); p16(t, 1); p16(t, TRL); p64(t, io); p32(t, nseg); p32(t, 0); p64(t, tEnd); p64(t, pos_ + TRL); p64(t, opt_.fileId); p64(t, segs_.back().xxh); p64(t, xxh64(t.data(), 56));
    if (!put(t, err)) return false;
    if (opt_.fsync != FSYNC_NONE && wczDataSync(fd_)) return fail(err, "fdatasync failed");
    ::close(fd_); fd_ = -1; closed_ = true; return true;
  }

  uint64_t bytesWritten() const { return pos_; }
  // signal i's stream hash and change count so far (hmix from HASH_INIT over every change given or decoded)
  uint64_t signalHash(uint32_t i) const { return i < sig_.size() ? sig_[i].hash : 0; }
  uint64_t signalChanges(uint32_t i) const { return i < sig_.size() ? sig_[i].n : 0; }
  uint64_t blockCount() const { uint64_t n = 0; for (const Sig &g : sig_) n += g.nblocks; return n; }  // blocks closed or added so far
  Stats stats() const { Stats s = st_; s.segments = segs_.size(); s.bytes = pos_; s.lastCut = anyCut_ ? lastCut_ : NONE64; s.readyBlocks = ready_.size(); s.rows = hRows_; return s; }
  uint32_t nSigDecl() const { return (uint32_t)(dictCopy_.sigs.size() + pSig_.size()); }
  // small-list accounting (tests): the bytes held for it, the same sum recomputed over every signal, and how many
  // per-signal visits the per-write true-up has made in all
  uint64_t smallHeld() const { return hSmall_; }
  uint64_t smallRecount() const {
    uint64_t s = smallFixed(); for (const Sig &g : sig_) s += g.kept.capacity();
    return s;
  }
  uint64_t smallTrueUpVisits() const { return smallVisits_; }
#ifdef WCZ_ACCOUNTING_TEST
  bool testAddEncodedRows(uint32_t i, const uint8_t *frame, size_t len, const BlockInfo &in, const Rows &rows, std::string &err) { return addEncodedRows(i, frame, len, in, rows, err); }
  bool testCapacityInvariant() const { uint64_t n = 0; for (const auto &g : sig_) n += g.kept.capacity(); return n == stateCapacity_; }
  size_t testKeptCapacity(uint32_t i) const { return sig_.at(i).kept.capacity(); }
  void testSkewCapacity(int64_t d) { stateCapacity_ = (uint64_t)((int64_t)stateCapacity_ + d); }  // a cache that drifted, to test the audit
#endif

 private:
  friend class wczpipe::Pipe;
  // The one trusted commit (private: wczpipe::Pipe only, which passes the rows its worker just encoded from): addEncodedBlock for a frame the caller encoded from `rows` (the capture pipe's own
  // encoder, optionally verified by its worker): the same entry checks plus checkInfo and a rows/entry match, but the
  // frame is not decoded again; the signal hash and nNorm come from `rows`. The file is the same as addEncodedBlock's for
  // the same frames. Nothing of a refused block is kept (the kept value changes only once the block is accepted).
  bool addEncodedRows(uint32_t i, const uint8_t *frame, size_t len, const BlockInfo &in, const Rows &rows, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (i >= sig_.size()) return fail(err, "no such signal");
    Sig &g = sig_[i]; const SigDecl &d = dictCopy_.sigs[i];
    if (g.ended || g.ref != NONE32) return fail(err, "block after endSignal or for a REF signal");
    if (nRows(g)) return fail(err, "encoded block while the signal has pending rows");
    if (opt_.lodBase) return fail(err, "trusted blocks with LOD are not supported (use addEncodedBlock)");  // it feeds lodKept from the decoded rows
    if (len != in.len) return fail(err, "frame length doesn't match the block entry");
    if (g.any && in.t0 <= g.lastT) return fail(err, "encoded block doesn't start after the signal's last change");
    if (anyCut_ && in.t0 <= lastCut_) return fail(err, "encoded block at or before the last time cut");
    if (in.t0 < opt_.tBegin) return fail(err, "encoded block before t_begin");
    if (in.rows < 1 || in.rows > MAX_ROWS || (d.spec.vlen && (uint64_t)in.rows * d.spec.vlen > MAX_DECODED) || in.rsize > MAX_DECODED + (uint64_t)in.rows * 20)
      return fail(err, "encoded block: bad row count or size");
    if (!BlockDecoder::checkInfo(d.spec, in, err)) return fail(err, "encoded block: " + err);
    if (rows.n() != in.rows || !rows.n() || rows.t.front() != in.t0 || rows.t.back() != in.tLast || (d.spec.vlen && rows.v.size() != (size_t)in.rows * d.spec.vlen))
      return fail(err, "encoded block doesn't match its rows");
    uint64_t h = g.hash; for (uint32_t j = 0; j < rows.n(); j++) h = hmix(h, rows.t[j], rows.val(j, d.spec.vlen), rows.len(j, d.spec.vlen));
    const uint8_t *kp = nullptr; size_t kl = 0; const uint32_t nn = normScan(g, allXOf(g, d.spec), rows, d.spec.vlen, false, kp, kl);
    if (in.nNorm != nn) return fail(err, "encoded block's nNorm is " + std::to_string(in.nNorm) + ", rows give " + std::to_string(nn));
    if (!take(len)) return fail(err, failMsg_);  // refused: nothing of this block is kept
    if (nn) { const size_t before = g.kept.capacity(); g.kept.assign(kp, kp + kl); stateCapacity_ = stateCapacity_ - before + g.kept.capacity(); g.hasKept = true; }
    g.hash = h;
    if (g.n == 0) g.t0 = in.t0;
    g.n += in.rows; g.nNorm += nn; g.any = true; g.lastT = in.tLast; g.nblocks++;
    Ready r; r.sig = i; r.info = in; r.bytes.assign(frame, frame + len); hReady_ += len; ready_.push_back(std::move(r));
    if (!smallTrueUp()) return fail(err, failMsg_);
    return true;
  }
  // cut()'s body, also close()'s final cut (where T = NONE64 is allowed: the INDEX completes the file)
  bool cutAt(uint64_t T, std::string &err) {
    if (failed_) return fail(err, failMsg_);
    if (opt_.writer != WRITER_STREAM) return fail(err, "time cuts are for streaming writers");
    if (anyCut_ && T < lastCut_) return fail(err, "time cut decreases");
    for (uint32_t i = 0; i < sig_.size(); i++) {
      Sig &g = sig_[i]; if (nRows(g) && g.rp->t.back() > T) return fail(err, "a change after the time cut was already given");
      if (nRows(g) && !closeBlock(i, err, false)) return false;
    }
    if (!writeData(T, err)) return false;
    lastCut_ = T; anyCut_ = true; return true;
  }
  // kept: the last settled value (SPEC nNorm: the last change at each time counts if it differs from it; a 4-state
  // signal starts as all-x: allXOf).
  // rp: the pending rows, allocated at the signal's first change() and freed when its block closes (block-adopt routes never make one)
  struct Sig { std::unique_ptr<Rows> rp; std::vector<uint8_t> kept; bool hasKept = false; uint64_t hash = HASH_INIT, n = 0, nNorm = 0, t0 = 0, lastT = 0, bt0 = 0, btLast = 0, rawB = 0, encB = 0; uint32_t nblocks = 0, onDisk = 0, ref = NONE32; bool any = false, ended = false;
               bool bx = false;  // the open block has a row with an x/z bit (4-state bits): encoded at full width, else F_2ST
               };
  // the capacity cache keeps each Sig's vector capacities across sig_ growth: that needs a move, not a copy
  static_assert(std::is_nothrow_move_constructible<Sig>::value, "SegWriter::Sig must stay nothrow-move-constructible (capacity cache)");
  struct Ready { uint32_t sig; BlockInfo info; std::vector<uint8_t> bytes; };
  Options opt_; int fd_ = -1; uint64_t pos_ = 0; bool metaWritten_ = false, closed_ = false, anyCut_ = false; uint64_t lastCut_ = 0;
  std::vector<uint8_t> asrt_; bool asrtSet_ = false;  // the assertion records segment body (setAssertionRecords), written at close()
  enum { SEG_ASRT_W = 13 };  // the assertion records segment type (wcz_asrt.h SEG_ASRT)
  std::vector<uint32_t> scopeMap_, varMap_; std::vector<uint8_t> chldSec_;  // childRanges
  std::vector<std::string> pStr_; std::vector<ScopeE> pScope_; std::vector<VarE> pVar_; std::vector<SigDecl> pSig_; std::vector<EnumE> pEnum_; std::vector<EnumMem> pMem_;
  uint32_t nStr_ = 0, nScope_ = 0, nEnum_ = 0, nMem_ = 0; std::unordered_map<std::string, uint32_t> strIdx_; Dict dictCopy_;
  std::vector<VarReason> pReason_; std::unordered_set<uint32_t> reasonVars_;  // vrsn entries pending / vars with a reason
  std::vector<Sig> sig_; std::vector<Ready> ready_; std::vector<DoffE> doffPend_, doffAll_;
  std::vector<SegInfo> segs_; BlockEncoder enc_{3}; ZSTD_DCtx *zd_ = nullptr; std::vector<uint8_t> tmp_; Rows dec_;
  Stats st_; bool anyBlock_ = false, failed_ = false; uint64_t maxTLast_ = 0; std::string failMsg_;
  // Dynamic block rows: the pending (raw) bytes at which a block's estimated compressed size reaches blockTarget,
  // from the signal's running compressed/raw ratio, else the file's (its first block), else 1/8; no compression twice.
  uint64_t rawAll_ = 0, encAll_ = 0;
  uint64_t rawTarget(const Sig &g) const {
    uint64_t raw = g.encB ? g.rawB : encAll_ ? rawAll_ : 8, enc = g.encB ? g.encB : encAll_ ? encAll_ : 1;
    unsigned __int128 r = (unsigned __int128)opt_.blockTarget * raw / enc;
    return r > opt_.blockBytes ? opt_.blockBytes : std::max<uint64_t>(1, (uint64_t)r);
  }
  // ---- LOD (SPEC §II.7). A level's open bucket (cur: cnt changes, fl bit 0 any x/z, bit 1 the value after), its
  // entries not yet compressed (buf: varint delta + flag byte each), and its compressed chunks (d, ch). Level 0 is
  // kept per signal from the changes; the other levels are built from it at close.
  struct LodChunkW { uint64_t b0, off; uint32_t csize, n, rsize; uint64_t xxh; };
  struct LodLevW { std::vector<uint8_t> buf, d; std::vector<LodChunkW> ch; uint64_t cur = 0, cnt = 0, last = 0, chunkB0 = 0, entries = 0; uint32_t inChunk = 0; uint8_t fl = 0; bool has = false; };
  struct LodSigW { LodLevW l0; };
  std::vector<LodSigW> lod_; std::vector<uint32_t> lodIdx_; std::vector<uint8_t> lodZ_, lodTmp_; uint64_t hLod_ = 0, lodPend_ = 0, hKeep_ = 0; std::vector<uint32_t> lodKeep_;
  // ---- memory accounting (see the header comment). Held amounts by part, in bytes of capacity:
  uint64_t hRows_ = 0, hReady_ = 0, hWs_ = 0, hCctx_ = 0, hDec_ = 0, hDctx_ = 0, hSmall_ = 0, hMeta_ = 0, strBytes_ = 0;
  uint64_t smallVisits_ = 0;  // smallTrueUpVisits (per-signal visits: only when scanning or auditing)
  uint64_t stateCapacity_ = 0;  // sum of stored Sig kept capacities; not an extra reservation
  std::vector<uint8_t> allXTmp_;  // allXOf's scratch
  // take: reserve n before holding it (the account, or the strict budget, may refuse: a sticky failure)
  bool take(uint64_t n) {
    if (failed_) return false;
    if (!n) return true;
    bool ok = opt_.account ? opt_.account->reserve(n) : !(opt_.strictBudget && st_.accounted + n > opt_.budget);
    if (!ok) { st_.overBudget = true; failed_ = true; failMsg_ = "memory budget exceeded"; return false; }
    st_.accounted += n; if (st_.accounted > st_.accountedPeak) st_.accountedPeak = st_.accounted;
    if (st_.accounted > opt_.budget) st_.overBudget = true;
    return true;
  }
  void give(uint64_t n) { if (!n) return; if (opt_.account) opt_.account->release(n); st_.accounted -= n; }
  // set a part's held amount to want (take the difference first when it grows)
  bool hold(uint64_t &h, uint64_t want) { if (want > h) { if (!take(want - h)) return false; } else give(h - want); h = want; return true; }
  void scratchStat() { st_.scratch = hWs_ + hCctx_ + hDec_ + hDctx_; }
  // a pending-rows push of addV value bytes: grow t / v / off to explicit capacities, holding old + new during the copy
  // free a signal's pending rows (all capacity), with the accounting following
  bool releaseRows(Sig &g) {
    // a fresh Rows' own capacity (its offsets list starts with one entry) was never taken, so it is not given back either;
    // the Rows object itself (ROWS_OBJ_BYTES, taken by rowsOf) is given back with it
    static const uint64_t base = Rows().off.capacity() * 8;
    const bool had = (bool)g.rp;
    const uint64_t was = had ? g.rp->t.capacity() * 8 + g.rp->v.capacity() + g.rp->off.capacity() * 8 : base; g.rp.reset(); g.bx = false;
    if (had) { give(ROWS_OBJ_BYTES); hRows_ -= ROWS_OBJ_BYTES; }
    const uint64_t now = base;  // as before: the next block's rows start from a fresh Rows (made at the signal's next change)
    if (was > now) { give(was - now); hRows_ -= was - now; } else if (now > was) { if (!take(now - was)) return false; hRows_ += now - was; }
    return true;
  }
  bool growRows(Rows &r, size_t addV, bool str) {
    size_t ct = r.t.capacity(), cv = r.v.capacity(), co = r.off.capacity();
    size_t nt = r.t.size() + 1 > ct ? std::max<size_t>(16, ct * 2) : ct, nv = r.v.size() + addV > cv ? std::max(r.v.size() + addV, cv * 2) : cv;
    size_t no = str && r.off.size() + 1 > co ? std::max<size_t>(16, co * 2) : co;
    uint64_t add = (nt != ct ? nt * 8 : 0) + (nv != cv ? nv : 0) + (no != co ? no * 8 : 0), drop = (nt != ct ? ct * 8 : 0) + (nv != cv ? cv : 0) + (no != co ? co * 8 : 0);
    if (!add) return true;
    if (!take(add)) return false;
    r.t.reserve(nt); r.v.reserve(nv); r.off.reserve(no);  // exactly these capacities, so the push below doesn't grow
    give(drop); hRows_ += add - drop; return true;
  }
  // this thread's encoder workspace, at capacity, and what it will be after ensure(rawMax, n, vlen) (encdetail)
  static uint64_t wsNow() {
    const encdetail::Workspace &W = encdetail::ws();
    return W.xb.capacity() + W.db.capacity() + W.cbx.capacity() + W.cbd.capacity() + W.zero.capacity() + W.tab.capacity() * 4ull + W.tagh.capacity() * 8ull + W.dvi.capacity() * 4ull;
  }
  static uint64_t wsAfter(size_t rawMax, uint32_t n, uint32_t vlen) {
    const encdetail::Workspace &W = encdetail::ws();
    auto grown = [](size_t cap, size_t size, size_t want) { return size >= want || cap >= want ? cap : want; };  // Workspace::growTo: exactly want
    size_t cb = ZSTD_compressBound(rawMax); uint32_t tc = 1; while (tc < 2 * n) tc <<= 1;
    uint64_t r = grown(W.xb.capacity(), W.xb.size(), rawMax) * 2ull + grown(W.cbx.capacity(), W.cbx.size(), cb) * 2ull;  // xb + db, cbx + cbd (resized together)
    r += std::max<size_t>(W.zero.capacity(), vlen) + (uint64_t)std::max<size_t>(W.tab.capacity(), tc) * 4 + (uint64_t)std::max<size_t>(W.tagh.capacity(), tc) * 8;
    r += (uint64_t)std::max<size_t>(W.dvi.capacity(), 2 * (size_t)n) * 4;  // push_back up to n entries (doubling)
    return r;
  }
  // small lists that grow amortised, and per-signal state: counted right after they grow
  uint64_t smallFixed() const {
    return segs_.capacity() * sizeof(SegInfo) + ready_.capacity() * sizeof(Ready) + (doffPend_.capacity() + doffAll_.capacity()) * sizeof(DoffE) +
           sig_.capacity() * sizeof(Sig) + lod_.capacity() * sizeof(LodSigW) + lodIdx_.capacity() * 4;
  }
  // O(1) by default: the per-signal kept / all-x capacities are a maintained total (stateCapacity_, updated at commitMeta,
  // countNorm and both addEncodedBlock rollbacks), not a pass over every signal per write (that pass made a many-signal
  // write quadratic). cacheSignalAccounting = false scans instead; auditSignalAccounting scans and fails the writer on a
  // mismatch. WCZ_DEBUG_ACCOUNTING (asan harden): scan and abort on a mismatch.
  bool smallTrueUp() {
    uint64_t state = stateCapacity_;
    if (!opt_.cacheSignalAccounting || opt_.auditSignalAccounting || WCZ_DEBUG_ACCOUNTING_ON) {
      uint64_t scanned = 0; for (const Sig &g : sig_) scanned += g.kept.capacity();
      if (!opt_.cacheSignalAccounting || opt_.auditSignalAccounting) smallVisits_ += sig_.size();  // the debug build's own check isn't counted
      if (WCZ_DEBUG_ACCOUNTING_ON && scanned != stateCapacity_) { fprintf(stderr, "SegWriter: signal capacity cache %llu, scan %llu\n", (unsigned long long)stateCapacity_, (unsigned long long)scanned); abort(); }
      if (opt_.auditSignalAccounting && scanned != stateCapacity_) { failed_ = true; failMsg_ = "signal capacity cache mismatch"; return false; }
      if (!opt_.cacheSignalAccounting) state = scanned;
    }
    return hold(hSmall_, smallFixed() + state);
  }
  // the dictionary: what was given (pending lists, the string index) and the committed copy; an ESTIMATE
  bool metaTrueUp() {
    uint64_t n = pStr_.size() + pScope_.size() + pVar_.size() + pSig_.size() + pEnum_.size() + pMem_.size() + dictCopy_.strs.size() + dictCopy_.scopes.size() + dictCopy_.vars.size() +
                 dictCopy_.sigs.size() + dictCopy_.enums.size() + dictCopy_.mems.size() + strIdx_.size();
    return hold(hMeta_, strBytes_ * 3 + n * 64);
  }
  static bool fail(std::string &err, const std::string &m) { err = m; return false; }
  // a failed write leaves a torn segment: the writer fails stickily (every later call returns the same error)
  bool wfail(std::string &err) { failed_ = true; failMsg_ = "write failed"; return fail(err, failMsg_); }
  bool put(const std::vector<uint8_t> &b, std::string &err) {
    size_t o = 0; while (o < b.size()) { ssize_t k = ::write(fd_, b.data() + o, b.size() - o); if (k < 0) { if (errno == EINTR) continue; return wfail(err); } o += (size_t)k; }
    pos_ += b.size(); return true;
  }
  // write the pieces in order, in batched writev calls (a short write resumes mid-piece); v is consumed
  bool putv(struct iovec *v, size_t n, std::string &err) {
    static const size_t IOVB = 512;  // under IOV_MAX on Linux and macOS
    while (n && !v->iov_len) { v++; n--; }
    while (n) {
      ssize_t k = ::writev(fd_, v, (int)std::min(n, IOVB));
      if (k < 0) { if (errno == EINTR) continue; return wfail(err); }
      if (k == 0) return wfail(err);
      pos_ += (uint64_t)k; size_t r = (size_t)k;
      while (n && r >= v->iov_len) { r -= v->iov_len; v++; n--; }
      if (r) { v->iov_base = (uint8_t *)v->iov_base + r; v->iov_len -= r; }
      while (n && !v->iov_len) { v++; n--; }
    }
    return true;
  }
  bool writeSeg(uint16_t type, uint16_t flags, const std::vector<uint8_t> &body, uint64_t tCut, std::string &err) {
    struct iovec v; v.iov_base = (void *)body.data(); v.iov_len = body.size();
    return writeSegV(type, flags, &v, 1, body.size(), tCut, err);
  }
  // a segment whose body is the pieces in order (bodyLen bytes; the caller accounts them); no framed copy is built
  bool writeSegV(uint16_t type, uint16_t flags, const struct iovec *parts, size_t np, uint64_t bodyLen, uint64_t tCut, std::string &err) {
    // transient: the piece list, header and end
    uint64_t tr = SEGH + SEGE + (np + 2) * sizeof(struct iovec); if (!take(tr)) return fail(err, failMsg_);
    bool ok = writeSegNow(type, flags, parts, np, bodyLen, tCut, err); give(tr);
    if (ok && !smallTrueUp()) return fail(err, failMsg_);
    return ok;
  }
  // SegHeader, the body pieces, SegEnd: hashed as written, in batches (the hash covers SegEnd up to t_cut)
  bool writeSegNow(uint16_t type, uint16_t flags, const struct iovec *parts, size_t np, uint64_t bodyLen, uint64_t tCut, std::string &err) {
    uint32_t seq = (uint32_t)segs_.size(); const uint64_t off = pos_;
    std::vector<uint8_t> hd, en; hd.reserve(SEGH); en.reserve(SEGE);
    p32(hd, SEG_MAGIC); p16(hd, type); p16(hd, SEGH); p32(hd, seq); p32(hd, flags); p64(hd, bodyLen); p64(hd, opt_.fileId);
    p32(en, END_MAGIC); p32(en, seq); p64(en, off); p64(en, tCut);
    uint64_t sum = 0; for (size_t i = 0; i < np; i++) sum += parts[i].iov_len;
    if (sum != bodyLen) return fail(err, "segment body length differs from its pieces");
    Xxh64Stream x; x.update(hd.data(), hd.size());
    static const size_t BATCH = 64;
    std::vector<struct iovec> v; v.reserve(std::min(np, BATCH) + 1);
    { struct iovec h; h.iov_base = hd.data(); h.iov_len = hd.size(); v.push_back(h); }
    for (size_t i = 0; i < np; i++) {
      x.update(parts[i].iov_base, parts[i].iov_len); v.push_back(parts[i]);
      if (v.size() >= BATCH) { if (!putv(v.data(), v.size(), err)) return false; v.clear(); }
    }
    x.update(en.data(), en.size()); const uint64_t h = x.digest(); p64(en, h);
    { struct iovec e; e.iov_base = en.data(); e.iov_len = en.size(); v.push_back(e); }
    if (!putv(v.data(), v.size(), err)) return false;
    SegInfo si; si.off = off; si.bodyLen = bodyLen; si.tCut = tCut; si.xxh = h; si.type = type; si.flags = flags; si.seq = seq;
    if (opt_.fsync == FSYNC_SEGMENT) {
      auto a = std::chrono::steady_clock::now(); if (wczDataSync(fd_)) return fail(err, "fdatasync failed");
      uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - a).count(); st_.fsyncNs += ns; st_.fsyncMaxNs = std::max(st_.fsyncMaxNs, ns);
    }
    segs_.push_back(si); return true;
  }
  // A 4-state signal's start value (all x; empty for 2-state signals). It is not stored per signal: allXOf builds it in
  // allXTmp_ (writer thread) only while the signal has no kept value, the one case the norm rule reads it.
  static void allXFill(const SigSpec &s, std::vector<uint8_t> &a) {
    a.clear(); if (s.fourState) { a.assign(s.vlen, 0); for (uint32_t k = 0; k < s.bits; k++) a[s.vlen / 2 + (k >> 3)] |= (uint8_t)(1u << (k & 7)); }
  }
  static uint32_t nRows(const Sig &g) { return g.rp ? g.rp->n() : 0; }
  // a signal's pending Rows, made at its first change: the object's own heap block (ROWS_OBJ_BYTES, with the allocator's
  // overhead) is taken before it is made and given back by releaseRows; nullptr = refused (the writer has failed)
  static constexpr uint64_t ROWS_OBJ_BYTES = sizeof(Rows) + 16;
  Rows *rowsOf(Sig &g) {
    if (g.rp) return g.rp.get();
    if (!take(ROWS_OBJ_BYTES)) return nullptr;
    try { g.rp.reset(new Rows()); } catch (...) { give(ROWS_OBJ_BYTES); failed_ = true; failMsg_ = "allocating pending rows failed"; return nullptr; }
    hRows_ += ROWS_OBJ_BYTES; return g.rp.get();
  }
  const std::vector<uint8_t> &allXOf(const Sig &g, const SigSpec &s) { if (g.hasKept) allXTmp_.clear(); else allXFill(s, allXTmp_); return allXTmp_; }
  // countNorm without changing the signal: the count, and the kept value it would leave (kp/kl, when the count > 0).
  static uint32_t normScan(const Sig &g, const std::vector<uint8_t> &allX, const Rows &r, uint32_t vl, bool continues, const uint8_t *&kpOut, size_t &klOut) {
    uint32_t n = r.n(), end = n, cnt = 0;
    if (continues) { uint64_t tl = r.t[n - 1]; while (end && r.t[end - 1] == tl) end--; }
    const uint8_t *kp = g.hasKept ? g.kept.data() : allX.data(); size_t kl = g.hasKept ? g.kept.size() : allX.size(); bool has = g.hasKept || !allX.empty();
    for (uint32_t j = 0; j < end; j++) {
      if (j + 1 < n && r.t[j + 1] == r.t[j]) continue;
      const uint8_t *p = r.val(j, vl); size_t l = r.len(j, vl);
      if (has && l == kl && (!l || !memcmp(p, kp, l))) continue;
      kp = p; kl = l; has = true; cnt++;
    }
    kpOut = kp; klOut = kl; return cnt;
  }
  // nNorm of the closing block in one pass over its rows. continues: the next change has the block's last time (the
  // 2^20-row split).
  uint32_t countNorm(Sig &g, const Rows &rows, const SigSpec &sp, bool continues) {
    lodKeep_.clear(); const size_t before = g.kept.capacity();
    const uint32_t cnt = normRows(rows, sp.vlen, continues, g.kept, g.hasKept, allXOf(g, sp), opt_.lodBase ? &lodKeep_ : nullptr);
    if (cnt) stateCapacity_ = stateCapacity_ - before + g.kept.capacity();  // the cached signal capacity total
    return cnt;
  }
  bool closeBlock(uint32_t i, std::string &err, bool continues) {
    Sig &g = sig_[i]; Ready r; r.sig = i; const SigSpec &s = dictCopy_.sigs[i].spec; const Rows &gr = *g.rp;  // callers close only a signal with pending rows
    // reserve before encoding: the workspace's exact growth (encdetail::Workspace::ensure) and the encoder output
    // (compress bound; multi-chunk: per-chunk copies too); the ZSTD context's internal growth is counted right after
    uint32_t n = gr.n(), nch = expectedChunks(n, s.keyRows), K = nch > 1 ? s.keyRows : n;
    size_t rawMax = (size_t)K * 10 + (s.vlen ? (size_t)K * (s.vlen + 10) : (size_t)K * 20 + gr.v.size());
    // the encoder's workspace is sized by the width the rows are stored at (vlen / 2 for a 4-state block with no x/z)
    const size_t wsRaw = encdetail::rawBound(K, s.vlen, (s.vtype == VT_BITS && s.fourState && !g.bx) ? s.vlen / 2 : s.vlen, s.vlen ? 0 : gr.v.size());
    uint64_t wsWant = std::max<uint64_t>(hWs_, wsAfter(wsRaw, K, s.vlen ? s.vlen : 1)), cb = ZSTD_compressBound(rawMax);
    uint64_t ccWant = std::max<uint64_t>(hCctx_, encdetail::ws().zc ? ZSTD_sizeof_CCtx(encdetail::ws().zc) : 0);  // its growth is counted after
    uint64_t outB = nch > 1 ? (uint64_t)nch * (3 * cb + SEEK_SIZE) : cb;
    if (!hold(hWs_, wsWant) || !hold(hCctx_, ccWant) || !take(outB)) return fail(err, failMsg_);
    enc_ = BlockEncoder(opt_.level);
    const uint64_t raw = pendingBytes(n, gr.v.size());
    bool ok = enc_.encode(s, gr, 0, n, r.bytes, r.info, err);
    if (ok) { g.rawB += raw; g.encB += r.bytes.size(); rawAll_ += raw; encAll_ += r.bytes.size(); }
    // settle: the real workspace and context sizes (taken now if beyond the reservation), the output at capacity
    // the output, now at capacity: keep it held (dropped on an encode error)
    uint64_t oc = ok ? r.bytes.capacity() : 0; bool outHeld = true;
    if (oc <= outB) give(outB - oc); else { give(outB); outHeld = take(oc); }
    bool fits = hold(hWs_, wsNow()) && hold(hCctx_, encdetail::ws().zc ? ZSTD_sizeof_CCtx(encdetail::ws().zc) : 0) && outHeld; scratchStat();
    if (!ok) return fail(err, "signal " + std::to_string(i) + ": " + err);
    if (!fits) { if (outHeld) give(oc); return fail(err, failMsg_); }  // the block is not queued, nothing more is written
    hReady_ += oc;
    r.info.nNorm = countNorm(g, gr, s, continues);
    if (opt_.lodBase && !lodKept(i, gr)) return fail(err, failMsg_);
    g.nNorm += r.info.nNorm; g.nblocks++; ready_.push_back(std::move(r));
    // the block is encoded: give its rows' capacity back; the next block's rows grow again from empty
    if (!releaseRows(g)) return fail(err, failMsg_);
    if (!smallTrueUp()) return fail(err, failMsg_);
    return true;
  }
  bool writeData(uint64_t tCut, std::string &err) {
    // the body is the ready frames in place (each padded to 8), then the entry table, the dump offsets and the
    // trailer; only the table is built (no body copy)
    static const uint8_t zpad[8] = {0};
    // streamIndex: the blocks in signal order (stable: SPEC §II.6.2)
    if (opt_.streamIndex) std::stable_sort(ready_.begin(), ready_.end(), [](const Ready &a, const Ready &b) { return a.sig < b.sig; });
    const uint64_t tl = 8 + (uint64_t)ready_.size() * BENT + (uint64_t)doffPend_.size() * DENT + 8;
    uint64_t hold0 = tl + (ready_.size() * 2 + 1) * sizeof(struct iovec); if (!take(hold0)) return fail(err, failMsg_);
    std::vector<uint8_t> tab; tab.reserve(tl); std::vector<struct iovec> parts; parts.reserve(ready_.size() * 2 + 1);
    uint64_t fo = 0;
    p32(tab, (uint32_t)ready_.size()); p32(tab, (uint32_t)doffPend_.size());
    for (size_t k = 0; k < ready_.size(); k++) {
      const BlockInfo &e = ready_[k].info; const std::vector<uint8_t> &fb = ready_[k].bytes;
      p32(tab, ready_[k].sig); p32(tab, e.rows); p32(tab, e.nNorm); p16(tab, e.nchunk); tab.push_back(e.mode); tab.push_back(e.flags);
      p64(tab, e.t0); p64(tab, e.tLast); p64(tab, fo); p32(tab, e.len); p32(tab, e.rsize); p64(tab, e.xxh); p64(tab, 0);
      struct iovec v; v.iov_base = (void *)fb.data(); v.iov_len = fb.size(); parts.push_back(v);
      const size_t pad = (8 - (fb.size() & 7)) & 7; if (pad) { v.iov_base = (void *)zpad; v.iov_len = pad; parts.push_back(v); }
      fo += fb.size() + pad;
    }
    for (auto &d : doffPend_) { p64(tab, d.t); p32(tab, d.kind); p32(tab, 0); }
    p64(tab, tab.size() + 8);
    { struct iovec v; v.iov_base = tab.data(); v.iov_len = tab.size(); parts.push_back(v); }
    bool okd = writeSegV(SEG_DATA, 0, parts.data(), parts.size(), fo + tab.size(), tCut, err); give(hold0); if (!okd) return false;
    for (auto &r : ready_) {
      Sig &g = sig_[r.sig]; if (!g.onDisk) g.bt0 = r.info.t0;
      g.btLast = r.info.tLast; g.onDisk++; anyBlock_ = true; maxTLast_ = std::max(maxTLast_, r.info.tLast); give(r.bytes.capacity()); hReady_ -= r.bytes.capacity();
    }
    doffAll_.insert(doffAll_.end(), doffPend_.begin(), doffPend_.end()); doffPend_.clear(); ready_.clear();
    return true;
  }
  // ---- LOD writing
  static uint64_t lodCap(const LodLevW &L) { return L.buf.capacity() + L.d.capacity() + L.ch.capacity() * sizeof(LodChunkW); }
  // the LOD state is counted right after it grows (amortised vectors), and released when it shrinks
  bool lodAdj(uint64_t before, uint64_t after) { if (after > before) { if (!take(after - before)) return false; } else give(before - after); hLod_ += after - before; return true; }
  // the normalised changes countNorm kept (lodKeep_, rows of r) into signal i's level 0
  bool lodKept(uint32_t i, const Rows &r) {
    const uint32_t vl = dictCopy_.sigs[i].spec.vlen;
    for (uint32_t j : lodKeep_) if (!lodRow(i, r.t[j], r.val(j, vl))) return false;
    uint64_t kc = lodKeep_.capacity() * 4ull; if (kc != hKeep_) { if (!lodAdj(hKeep_, kc)) return false; hKeep_ = kc; }
    return true;
  }
  // one change of signal i at t (value v) into its level-0 bucket
  bool lodRow(uint32_t i, uint64_t t, const uint8_t *v) {
    const SigSpec &s = dictCopy_.sigs[i].spec; LodLevW &L = lod_[i].l0; const uint64_t b = t / opt_.lodBase;
    if (!L.has || b != L.cur) {
      uint64_t c0 = lodCap(L), p0 = L.buf.capacity(); lodEntry(L);
      if (L.inChunk >= opt_.lodChunk && !lodChunkOut(L)) return false;
      uint64_t p1 = L.buf.capacity(); if (!lodAdj(c0, lodCap(L))) return false;
      lodPend_ += p1 - p0;
      L.cur = b; L.cnt = 0; L.fl = 0; L.has = true;
      if (lodPend_ > opt_.lodPending && !lodFlushAll()) return false;
    }
    L.cnt++;
    if (s.vtype == VT_BITS) {
      if (s.fourState && !(L.fl & 1)) for (uint32_t j = s.vlen / 2; j < s.vlen; j++) if (v[j]) { L.fl |= 1; break; }
      if (s.bits == 1) L.fl = (uint8_t)((L.fl & 1) | ((v[0] & 1) << 1));
    }
    return true;
  }
  // the open bucket as an entry: varint bucket delta (0 for a chunk's first) and the flag byte
  static void lodEntry(LodLevW &L) {
    if (!L.has) return;
    if (L.inChunk == 0) L.chunkB0 = L.cur;
    putVar(L.buf, L.cur - (L.inChunk ? L.last : L.chunkB0)); L.buf.push_back((uint8_t)((L.cnt < 2 ? L.cnt : 2) | (L.fl << 2)));
    L.last = L.cur; L.entries++; L.inChunk++; L.has = false;
  }
  // compress the level's pending entries into one chunk (the caller accounts the capacities)
  bool lodChunkOut(LodLevW &L) {
    if (!L.inChunk) return true;
    encdetail::Workspace &W = encdetail::ws();
    if (!W.zc) { W.zc = ZSTD_createCCtx(); if (!W.zc) { failed_ = true; failMsg_ = "out of memory"; return false; } }
    size_t need = ZSTD_compressBound(L.buf.size());
    if (lodZ_.capacity() < need) { uint64_t was = lodZ_.capacity(); if (!take(need)) return false; lodZ_.reserve(need); give(need); if (!lodAdj(was, lodZ_.capacity())) return false; }
    lodZ_.resize(need);
    size_t c = W.z(opt_.level, L.buf.data(), L.buf.size(), lodZ_.data(), lodZ_.size());
    if (!hold(hCctx_, std::max<uint64_t>(hCctx_, ZSTD_sizeof_CCtx(W.zc)))) return false;
    if (ZSTD_isError(c)) { failed_ = true; failMsg_ = "LOD compression failed"; return false; }
    LodChunkW e; e.b0 = L.chunkB0; e.off = L.d.size(); e.csize = (uint32_t)c; e.n = L.inChunk; e.rsize = (uint32_t)L.buf.size(); e.xxh = xxh64(lodZ_.data(), c);
    L.d.insert(L.d.end(), lodZ_.begin(), lodZ_.begin() + c); L.ch.push_back(e); L.buf.clear(); L.inChunk = 0;
    return true;
  }
  // level 0 of signal i: close its open bucket (when final) and compress its pending entries; release the buffer
  bool lodEnd(uint32_t i, bool final) {
    LodLevW &L = lod_[i].l0; uint64_t c0 = lodCap(L), p0 = L.buf.capacity();
    if (final) lodEntry(L);
    if (!lodChunkOut(L)) return false;
    std::vector<uint8_t>().swap(L.buf); lodPend_ -= p0;
    return lodAdj(c0, lodCap(L));
  }
  // past Options.lodPending of uncompressed level-0 entries: every signal's pending entries become a chunk
  bool lodFlushAll() { for (uint32_t i = 0; i < lod_.size(); i++) if (lod_[i].l0.buf.capacity() && !lodEnd(i, false)) return false; return true; }
  // The LOD segment (before INDEX): per signal with changes, level 0 as kept, levels 1 ... nlev-1 built from it,
  // frames in footer order; SigX.lod names each signal's LodSig.
  bool writeLod(uint64_t tEnd, std::string &err) {
    uint32_t nlev = 0; while ((opt_.lodBase << (2 * nlev)) < tEnd / 1024 && nlev < 24) nlev++;
    nlev++;
    for (uint32_t i = 0; i < lod_.size(); i++) if (!lodEnd(i, true)) return fail(err, failMsg_);
    lodIdx_.assign(sig_.size(), NONE32); if (!smallTrueUp()) return fail(err, failMsg_);
    std::vector<uint8_t> body, lsig, lev; std::vector<LodChunkW> ents; uint64_t hb = 0;  // hb: body, footer parts, ents and level scratch held
    auto trueUp = [&](const std::vector<LodLevW> &up) {
      uint64_t w = body.capacity() + lsig.capacity() + lev.capacity() + ents.capacity() * sizeof(LodChunkW) + lodTmp_.capacity() + up.capacity() * sizeof(LodLevW);
      for (auto &u : up) w += lodCap(u);
      return hold(hb, w);
    };
    std::vector<LodLevW> up; std::vector<LodBucket> items; std::string e2; uint32_t nls = 0, nlevAll = 0;
    if (!zd_) { zd_ = ZSTD_createDCtx(); if (!zd_ || !hold(hDctx_, ZSTD_sizeof_DCtx(zd_))) { give(hb); return fail(err, zd_ ? failMsg_ : "out of memory"); } }
    for (uint32_t i = 0; i < lod_.size(); i++) {
      LodLevW &L0 = lod_[i].l0; if (sig_[i].ref != NONE32 || !L0.entries) continue;
      up.assign(nlev - 1, LodLevW());
      if (!trueUp(up)) return fail(err, failMsg_);
      for (const LodChunkW &c : L0.ch) {  // levels 1 ... from level 0's entries
        lodTmp_.resize(c.rsize); size_t got = ZSTD_decompressDCtx(zd_, lodTmp_.data(), c.rsize, L0.d.data() + c.off, c.csize);
        if (ZSTD_isError(got) || got != c.rsize || !SegReader::lodPayload(lodTmp_.data(), c.rsize, c.b0, c.n, items, e2)) { give(hb); failed_ = true; failMsg_ = "LOD level 0 doesn't read back: " + e2; return fail(err, failMsg_); }
        for (const LodBucket &it : items) for (uint32_t l = 1; l < nlev; l++) {
          LodLevW &U = up[l - 1]; const uint64_t b = it.bucket >> (2 * l);
          if (!U.has || b != U.cur) { lodEntry(U); if (U.inChunk >= opt_.lodChunk && !lodChunkOut(U)) { give(hb); return fail(err, failMsg_); } U.cur = b; U.cnt = 0; U.fl = 0; U.has = true; }
          U.cnt += it.cnt; U.fl = (uint8_t)((U.fl | it.flags) & 1) | (it.flags & 2);
        }
        if (!trueUp(up)) return fail(err, failMsg_);
      }
      for (auto &U : up) { lodEntry(U); if (!lodChunkOut(U)) { give(hb); return fail(err, failMsg_); } }
      // the finest level stored: the first with lodRatio x entries <= the signal's normalised changes; none: no LOD
      const uint64_t nn = sig_[i].nNorm; uint32_t f = 0;
      auto entriesAt = [&](uint32_t l) { return l ? up[l - 1].entries : L0.entries; };
      while (f < nlev && (uint64_t)opt_.lodRatio * entriesAt(f) > nn) f++;
      if (f == nlev || nn < opt_.lodMinChanges) { uint64_t c0 = lodCap(L0); L0 = LodLevW(); up.clear(); if (!lodAdj(c0, lodCap(L0)) || !trueUp(up)) return fail(err, failMsg_); continue; }
      uint64_t nch = f ? 0 : L0.ch.size(); for (uint32_t l = std::max(f, 1u); l < nlev; l++) nch += up[l - 1].ch.size();
      if (nch > MAX_LOD_CHUNKS) { give(hb); return fail(err, "signal " + std::to_string(i) + ": more than 2^24 LOD chunks"); }
      // frames in footer order: level 0, then each level up
      p32(lsig, i); p32(lsig, nlev - f); p32(lsig, nlevAll); p32(lsig, (uint32_t)ents.size()); p64(lsig, opt_.lodBase << (2 * f)); p64(lsig, 0);
      uint32_t rel = 0;
      auto put1 = [&](const LodLevW &L) {
        p32(lev, rel); p32(lev, (uint32_t)L.ch.size()); p64(lev, L.entries); rel += (uint32_t)L.ch.size();
        uint64_t at = body.size(); body.insert(body.end(), L.d.begin(), L.d.end());
        for (LodChunkW c : L.ch) { c.off += at; ents.push_back(c); }
      };
      if (!f) put1(L0);
      for (uint32_t l = std::max(f, 1u); l < nlev; l++) put1(up[l - 1]);
      lodIdx_[i] = nls++; nlevAll += nlev - f;
      uint64_t c0 = lodCap(L0); L0 = LodLevW(); if (!lodAdj(c0, lodCap(L0)) || !trueUp(up)) return fail(err, failMsg_);  // level 0 is in the body now
    }
    if (!nls) { lodIdx_.assign(sig_.size(), NONE32); give(hb); return true; }
    pad8(body);  // the footer starts 8-aligned: 0-7 zero bytes after the last frame
    size_t fs = body.size(); p32(body, nls); p32(body, 0);
    body.insert(body.end(), lsig.begin(), lsig.end()); body.insert(body.end(), lev.begin(), lev.end());
    for (auto &c : ents) { p64(body, c.b0); p64(body, c.off); p32(body, c.csize); p32(body, c.n); p32(body, c.rsize); p32(body, 0); p64(body, c.xxh); }
    p64(body, body.size() - fs + 8);
    if (!trueUp(up)) return fail(err, failMsg_);
    bool ok = writeSeg(SEG_LOD, 0, body, NONE64, err); give(hb); return ok;
  }
  // reorder the pending scopes and vars (first commit only), remap every reference, and build
  // the chld section bytes.
  void chldOrder() {
    const uint32_t ns = (uint32_t)pScope_.size(), nv = (uint32_t)pVar_.size();
    std::vector<uint32_t> off(ns + 1, 0), kid;  // children per parent, declaration order
    for (auto &x : pScope_) if (x.parent != NONE32) off[x.parent + 1]++;
    for (uint32_t i = 0; i < ns; i++) off[i + 1] += off[i];
    kid.resize(off[ns]); { std::vector<uint32_t> at(off.begin(), off.end() - 1); for (uint32_t i = 0; i < ns; i++) if (pScope_[i].parent != NONE32) kid[at[pScope_[i].parent]++] = i; }
    std::vector<uint32_t> order; order.reserve(ns);
    for (uint32_t i = 0; i < ns; i++) if (pScope_[i].parent == NONE32) order.push_back(i);
    for (size_t k = 0; k < order.size(); k++) {
      const uint32_t s = order[k];
      for (uint32_t j = off[s]; j < off[s + 1]; j++) if (pScope_[kid[j]].kind != 10) order.push_back(kid[j]);
      for (uint32_t j = off[s]; j < off[s + 1]; j++) if (pScope_[kid[j]].kind == 10) order.push_back(kid[j]);
    }
    std::vector<uint32_t>().swap(kid);
    scopeMap_.assign(ns, NONE32); for (uint32_t k = 0; k < ns; k++) scopeMap_[order[k]] = k;
    std::vector<ScopeE> sc(ns); for (uint32_t k = 0; k < ns; k++) { sc[k] = pScope_[order[k]]; if (sc[k].parent != NONE32) sc[k].parent = scopeMap_[sc[k].parent]; }
    pScope_.swap(sc); std::vector<ScopeE>().swap(sc); std::vector<uint32_t>().swap(order);
    std::vector<uint32_t> voff(ns + 1, 0); for (auto &x : pVar_) voff[scopeMap_[x.scope] + 1]++;
    for (uint32_t i = 0; i < ns; i++) voff[i + 1] += voff[i];
    varMap_.assign(nv, 0); { std::vector<uint32_t> at(voff.begin(), voff.end() - 1); for (uint32_t v = 0; v < nv; v++) varMap_[v] = at[scopeMap_[pVar_[v].scope]]++; }
    std::vector<VarE> vs(nv); for (uint32_t v = 0; v < nv; v++) { VarE x = pVar_[v]; x.scope = scopeMap_[x.scope]; vs[varMap_[v]] = x; }
    pVar_.swap(vs); std::vector<VarE>().swap(vs);
    for (auto &r : pReason_) r.var = varMap_[r.var];
    std::unordered_set<uint32_t> rv; for (uint32_t v : reasonVars_) rv.insert(varMap_[v]); reasonVars_.swap(rv);
    // the section: child ranges from the new parents (consecutive by construction), var ranges from voff
    std::vector<uint32_t> cfirst(ns, NONE32), ccount(ns, 0);
    for (uint32_t k = 0; k < ns; k++) { const uint32_t p = pScope_[k].parent; if (p == NONE32) continue; if (!ccount[p]) cfirst[p] = k; ccount[p]++; }
    chldSec_.clear(); chldSec_.reserve((size_t)ns * CHLD_SZ);
    for (uint32_t k = 0; k < ns; k++) { const uint32_t c = voff[k + 1] - voff[k]; p32(chldSec_, cfirst[k]); p32(chldSec_, ccount[k]); p32(chldSec_, c ? voff[k] : NONE32); p32(chldSec_, c); }
  }
  void buildMeta(bool first, std::vector<uint8_t> &b) {
    struct S { uint32_t tag, count; std::vector<uint8_t> d; }; std::vector<S> secs;
    if (first || !pStr_.empty()) { S s{TAG_STRS, (uint32_t)pStr_.size(), {}}; uint32_t o = 0; p32(s.d, 0); for (auto &x : pStr_) { o += (uint32_t)x.size(); p32(s.d, o); } for (auto &x : pStr_) s.d.insert(s.d.end(), x.begin(), x.end()); secs.push_back(std::move(s)); }
    if (first || !pScope_.empty()) { S s{TAG_SCOP, (uint32_t)pScope_.size(), {}}; for (auto &x : pScope_) { p32(s.d, x.name); p32(s.d, x.parent); s.d.push_back(x.kind); for (int k = 0; k < 7; k++) s.d.push_back(0); } secs.push_back(std::move(s)); }
    if (first || !pVar_.empty()) { S s{TAG_VARS, (uint32_t)pVar_.size(), {}}; for (auto &x : pVar_) { p32(s.d, x.name); p32(s.d, x.scope); p32(s.d, x.signal); p32(s.d, (uint32_t)x.msb); p32(s.d, (uint32_t)x.lsb); s.d.push_back(x.state); s.d.push_back(x.kind); s.d.push_back(x.dir); s.d.push_back(x.type); s.d.push_back(x.flags); s.d.push_back(0); s.d.push_back(0); s.d.push_back(0); p32(s.d, x.enm); } secs.push_back(std::move(s)); }
    if (first || !pSig_.empty()) { S s{TAG_SIGD, (uint32_t)pSig_.size(), {}}; for (auto &x : pSig_) { p32(s.d, x.spec.bits); p32(s.d, x.spec.vlen); s.d.push_back(x.spec.fourState); s.d.push_back(x.spec.vtype); p16(s.d, 0); p32(s.d, x.blockRows); p32(s.d, x.spec.keyRows); p32(s.d, 0); p64(s.d, 0); } secs.push_back(std::move(s)); }
    if (!pEnum_.empty()) { S s{TAG_ENUM, (uint32_t)pEnum_.size(), {}}; for (auto &x : pEnum_) { p32(s.d, x.name); p32(s.d, x.bits); p32(s.d, x.first); p32(s.d, x.count); } secs.push_back(std::move(s));
                           S m{TAG_EMEM, (uint32_t)pMem_.size(), {}}; for (auto &x : pMem_) { p32(m.d, x.name); p32(m.d, 0); p64(m.d, x.value); } secs.push_back(std::move(m)); }
    if (!pReason_.empty()) {  // ancillary: after every uppercase section; entries in var order
      std::sort(pReason_.begin(), pReason_.end(), [](const VarReason &a, const VarReason &c) { return a.var < c.var; });
      S s{TAG_VRSN, (uint32_t)pReason_.size(), {}}; for (auto &x : pReason_) { p32(s.d, x.var); p16(s.d, x.code); p16(s.d, 0); p32(s.d, x.text); p32(s.d, 0); } secs.push_back(std::move(s));
    }
    if (first && opt_.childRanges) { S s{TAG_CHLD, (uint32_t)(chldSec_.size() / CHLD_SZ), {}}; s.d.swap(chldSec_); secs.push_back(std::move(s)); }
    uint64_t cov = 0, np = 0;  // last; covers the body before it
    if (first && opt_.metaPageSums) {
      cov = align8(8 + (uint64_t)SECT * (secs.size() + 1)); for (auto &s : secs) cov = align8(cov + s.d.size());
      np = (cov + (1ull << MSUM_SHIFT) - 1) >> MSUM_SHIFT;
      uint32_t un = 0; for (auto &x : pVar_) un += x.state != VS_STORED;  // the META is the first commit: every var is pending
      S s{TAG_MSUM, (uint32_t)np, {}}; p32(s.d, MSUM_SHIFT); p32(s.d, un); p64(s.d, cov); s.d.resize(16 + 8 * np + 8, 0); secs.push_back(std::move(s));
    }
    p32(b, (uint32_t)secs.size()); p32(b, 0);
    uint64_t off = align8(8 + (uint64_t)SECT * secs.size());
    for (auto &s : secs) { p32(b, s.tag); p32(b, s.count); p64(b, off); p64(b, s.d.size()); off = align8(off + s.d.size()); }
    pad8(b); for (auto &s : secs) { b.insert(b.end(), s.d.begin(), s.d.end()); pad8(b); }
    if (np) {
      uint8_t *m = b.data() + cov;
      for (uint64_t k = 0; k < np; k++) { const uint64_t a = k << MSUM_SHIFT; const uint64_t h = xxh64(b.data() + a, std::min<uint64_t>(cov - a, 1ull << MSUM_SHIFT)); for (int j = 0; j < 8; j++) m[16 + 8 * k + j] = (uint8_t)(h >> (8 * j)); }
      const uint64_t h = xxh64(m, 16 + 8 * np); for (int j = 0; j < 8; j++) m[16 + 8 * np + j] = (uint8_t)(h >> (8 * j));
    }
  }
  bool readAt(uint64_t off, void *dst, size_t n, std::string &err) {
    size_t o = 0; while (o < n) { ssize_t k = ::pread(fd_, (uint8_t *)dst + o, n - o, (off_t)(off + o)); if (k < 0 && errno == EINTR) continue; if (k <= 0) return fail(err, "cannot read a DATA footer back"); o += (size_t)k; }
    return true;
  }
  // the INDEX built once to hash its pages from SigX on (those bytes do not depend on the segments
  // written after this one), then the page sum segment; close() builds the INDEX again after SEGNB.
  bool writeIndexPageSums(std::string &err) {
    if (opt_.streamIndex) return fail(err, "indexPageSums with streamIndex is not supported yet");
    std::vector<uint32_t> nb((size_t)segs_.size(), 0);
    for (uint32_t si = 0; si < segs_.size(); si++) {
      const SegInfo &s = segs_[si]; if (s.type != SEG_DATA) continue;
      uint64_t fl; if (!readAt(s.off + SEGH + s.bodyLen - 8, &fl, 8, err)) return false;
      if (fl < 16 || fl > s.bodyLen) return fail(err, "DATA footer read back is invalid");
      if (!readAt(s.off + SEGH + s.bodyLen - fl, &nb[si], 4, err)) return false;
    }
    uint64_t nbl = 0; for (auto &g : sig_) if (g.ref == NONE32) nbl += g.onDisk;
    const uint64_t ixb = 24 + (uint64_t)SEGX * segs_.size() + (uint64_t)SIGX * sig_.size() + (uint64_t)BLKX * nbl + (uint64_t)DENT * doffAll_.size() + (uint64_t)sig_.size() * 16;
    if (!take(ixb)) return fail(err, failMsg_);
    std::vector<uint8_t> ix; ix.reserve((size_t)ixb); uint64_t fb = 0; bool okb = buildIndex(ix, nb, fb, err); give(fb);
    if (!okb) { give(ixb); return failed_ ? fail(err, failMsg_) : false; }
    // the pages from SigX on; `from` names the final INDEX, where this segment and SEGNB come before the INDEX
    const uint64_t from0 = 24 + (uint64_t)SEGX * segs_.size();
    std::vector<uint8_t> body = indexPageSumsBody(ix.data(), ix.size(), from0);
    { const uint64_t f = 24 + (uint64_t)SEGX * (segs_.size() + 2); for (int i = 0; i < 8; i++) body[8 + i] = (uint8_t)(f >> (8 * i)); }
    std::vector<uint8_t>().swap(ix); give(ixb);
    return writeSeg(SEG_IXPS, SF_OPTIONAL, body, NONE64, err);
  }
  // SEGNB segment (SPEC §II.8), written last before the INDEX: u32 n (segments before the INDEX, SEGNB included),
  // u32 0, u32 count[n] (a DATA footer's n_blocks; 0 for other segments), zeros to a multiple of 8.
  bool writeSegNb(std::vector<uint32_t> &segNb, std::string &err) {
    const uint32_t n = (uint32_t)segs_.size() + 1; segNb.assign(n, 0);
    for (uint32_t si = 0; si + 1 < n; si++) {
      const SegInfo &s = segs_[si]; if (s.type != SEG_DATA) continue;
      uint64_t fl; if (!readAt(s.off + SEGH + s.bodyLen - 8, &fl, 8, err)) return false;
      if (fl < 16 || fl > s.bodyLen) return fail(err, "DATA footer read back is invalid");
      uint32_t nb; if (!readAt(s.off + SEGH + s.bodyLen - fl, &nb, 4, err)) return false;
      segNb[si] = nb;
    }
    const uint64_t hb = align8(8 + 4ull * n); if (!take(hb)) return fail(err, failMsg_);
    std::vector<uint8_t> body; body.reserve((size_t)hb); p32(body, n); p32(body, 0); for (uint32_t c : segNb) p32(body, c); pad8(body);
    bool ok = writeSeg(SEG_SEGNB, SF_OPTIONAL, body, NONE64, err); give(hb); return ok;
  }
  // ---- streamed segments: the body comes from a generator in pieces, hashed and written in 64 KiB batches
  struct Emit {
    SegWriter *w; Xxh64Stream *x; std::string *err; std::vector<uint8_t> buf; uint64_t n = 0; bool ok = true;
    static const size_t CAP = 64 * 1024;
    bool put(const void *p, size_t l) {
      if (!ok) return false;
      x->update(p, l); n += l; const uint8_t *q = (const uint8_t *)p;
      while (l) { size_t k = std::min(l, CAP - buf.size()); buf.insert(buf.end(), q, q + k); q += k; l -= k; if (buf.size() == CAP && !flush()) return false; }
      return true;
    }
    bool flush() { if (buf.empty()) return ok; struct iovec v; v.iov_base = buf.data(); v.iov_len = buf.size(); if (!w->putv(&v, 1, *err)) return ok = false; buf.clear(); return ok; }
  };
  template <class F> bool writeSegGen(uint16_t type, uint16_t flags, uint64_t bodyLen, uint64_t tCut, F gen, std::string &err) {
    const uint64_t tr = Emit::CAP + SEGH + SEGE; if (!take(tr)) return fail(err, failMsg_);
    uint32_t seq = (uint32_t)segs_.size(); const uint64_t off = pos_;
    std::vector<uint8_t> hd, en; hd.reserve(SEGH); en.reserve(SEGE);
    p32(hd, SEG_MAGIC); p16(hd, type); p16(hd, SEGH); p32(hd, seq); p32(hd, flags); p64(hd, bodyLen); p64(hd, opt_.fileId);
    p32(en, END_MAGIC); p32(en, seq); p64(en, off); p64(en, tCut);
    Xxh64Stream x; Emit E; E.w = this; E.x = &x; E.err = &err; E.buf.reserve(Emit::CAP);
    bool ok = E.put(hd.data(), hd.size()) && gen(E) && E.flush();
    if (ok && E.n != bodyLen + SEGH) { give(tr); return fail(err, "segment body length differs from its pieces"); }
    if (ok) { x.update(en.data(), en.size()); p64(en, x.digest()); ok = put(en, err); }
    give(tr);
    if (!ok) return failed_ ? fail(err, failMsg_) : false;
    SegInfo si; si.off = off; si.bodyLen = bodyLen; si.tCut = tCut; si.xxh = ld64(en.data() + 24); si.type = type; si.flags = flags; si.seq = seq;
    if (opt_.fsync == FSYNC_SEGMENT) {
      auto a = std::chrono::steady_clock::now(); if (wczDataSync(fd_)) return fail(err, "fdatasync failed");
      uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - a).count(); st_.fsyncNs += ns; st_.fsyncMaxNs = std::max(st_.fsyncMaxNs, ns);
    }
    segs_.push_back(si); return smallTrueUp() ? true : fail(err, failMsg_);
  }
  // Streamed INDEX (Options.streamIndex; SPEC §II.8 layout, the same bytes buildIndex would give for these footers):
  // SegX and SigX from the writer's state, then BlkX by a k-way merge over the DATA footers read back (each footer
  // lists its blocks in signal order, see writeData; equal signals come out in segment order, i.e. file order), then
  // DoffX. Held: per DATA segment a cursor with ra entries read ahead (ra = 16, fewer when there are many segments,
  // so all read-ahead stays within FCUR_BYTES; 1 = one pread per block), per signal first/fill, one 64 KiB batch.
  static const uint32_t FCUR = 16; static const uint64_t FCUR_BYTES = 1ull << 20;
  struct FCur { uint32_t si = 0, nb = 0, k = 0, at = 0, got = 0, last = 0; uint64_t base = 0; std::vector<uint8_t> buf; };
  bool writeIndexStream(const std::vector<uint32_t> &segNb, std::string &err) {
    const uint32_t nsig = (uint32_t)sig_.size(); uint64_t nbl = 0;
    if (segNb.size() != segs_.size()) return fail(err, "SEGNB count differs from the segment list");
    uint32_t ncur = 0; for (uint32_t si = 0; si < segs_.size(); si++) if (segs_[si].type == SEG_DATA && segNb[si]) ncur++;
    const uint32_t ra = ncur ? (uint32_t)std::max<uint64_t>(1, std::min<uint64_t>(FCUR, FCUR_BYTES / ((uint64_t)ncur * BENT))) : FCUR;
    const uint64_t held = (uint64_t)nsig * 12 + (uint64_t)ncur * (sizeof(FCur) + (uint64_t)ra * BENT + 16) + 64 + SIGX;
    if (!take(held)) return fail(err, failMsg_);
    std::vector<uint64_t> first(nsig, 0); std::vector<uint32_t> fill(nsig, 0);
    for (uint32_t i = 0; i < nsig; i++) if (sig_[i].ref == NONE32) { first[i] = nbl; nbl += sig_[i].onDisk; }
    std::vector<FCur> cur; cur.reserve(ncur);
    for (uint32_t si = 0; si < segs_.size(); si++) {
      const SegInfo &s = segs_[si]; if (s.type != SEG_DATA || !segNb[si]) continue;
      uint64_t fl; if (!readAt(s.off + SEGH + s.bodyLen - 8, &fl, 8, err)) { give(held); return false; }
      if (fl < 16 || fl > s.bodyLen) { give(held); return fail(err, "DATA footer read back is invalid"); }
      uint32_t nb; if (!readAt(s.off + SEGH + s.bodyLen - fl, &nb, 4, err)) { give(held); return false; }
      if ((uint64_t)nb * BENT + 16 > fl || nb != segNb[si]) { give(held); return fail(err, "DATA footer read back doesn't match SEGNB"); }
      FCur c; c.si = si; c.nb = nb; c.base = s.off + SEGH + s.bodyLen - fl + 8; c.buf.resize((size_t)ra * BENT); cur.push_back(std::move(c));
    }
    auto refill = [&](FCur &c) { uint32_t n = std::min(ra, c.nb - c.k); c.at = 0; c.got = n; return readAt(c.base + (uint64_t)c.k * BENT, c.buf.data(), (size_t)n * BENT, err); };
    auto sigAt = [&](const FCur &c) { return ld32(c.buf.data() + (size_t)c.at * BENT); };
    const uint64_t bodyLen = 24 + (uint64_t)SEGX * segs_.size() + (uint64_t)SIGX * nsig + (uint64_t)BLKX * nbl + (uint64_t)DENT * doffAll_.size();
    bool ok = writeSegGen(SEG_INDEX, 0, bodyLen, NONE64, [&](Emit &E) {
      std::vector<uint8_t> b; b.reserve(SIGX);
      p32(b, (uint32_t)segs_.size()); p32(b, nsig); p64(b, nbl); p32(b, (uint32_t)doffAll_.size()); p32(b, 0); if (!E.put(b.data(), b.size())) return false;
      for (auto &s : segs_) { b.clear(); p64(b, s.off); p16(b, s.type); p16(b, s.flags); p32(b, s.seq); p64(b, s.bodyLen); p64(b, s.tCut); p64(b, s.xxh); if (!E.put(b.data(), b.size())) return false; }
      for (uint32_t i = 0; i < nsig; i++) {
        const Sig &g = sig_[i]; const Sig &src = g.ref == NONE32 ? g : sig_[g.ref]; b.clear();
        p64(b, src.n); p64(b, src.nNorm); p64(b, src.onDisk ? src.bt0 : 0); p64(b, src.onDisk ? src.btLast : 0); p64(b, src.hash);
        if (g.ref == NONE32) { p64(b, first[i]); p32(b, g.onDisk); b.push_back(0); b.push_back(0); p16(b, 0); p32(b, NONE32); }
        else { p64(b, 0); p32(b, 0); b.push_back(1); b.push_back(0); p16(b, 0); p32(b, g.ref); }
        p32(b, g.ref == NONE32 && i < lodIdx_.size() ? lodIdx_[i] : NONE32); p64(b, 0); p64(b, 0);
        if (!E.put(b.data(), b.size())) return false;
      }
      // the merge: smallest (signal, segment) first
      typedef std::pair<uint64_t, uint32_t> Key; std::priority_queue<Key, std::vector<Key>, std::greater<Key>> q;
      for (uint32_t c = 0; c < cur.size(); c++) { if (!refill(cur[c])) return false; q.push(Key(((uint64_t)sigAt(cur[c]) << 32) | cur[c].si, c)); }
      uint64_t outN = 0; uint8_t o[BLKX];
      while (!q.empty()) {
        FCur &c = cur[q.top().second]; q.pop(); const SegInfo &s = segs_[c.si]; const uint32_t sg = sigAt(c);
        for (;;) {
          const uint8_t *e = c.buf.data() + (size_t)c.at * BENT; const uint32_t es = ld32(e);
          if (es != sg) break;
          if (sg >= nsig || sig_[sg].ref != NONE32 || fill[sg] >= sig_[sg].onDisk || first[sg] + fill[sg] != outN) return fail(err, "DATA footer read back doesn't match the writer");
          memcpy(o, e, 32); uint64_t abs = s.off + SEGH + ld64(e + 32); memcpy(o + 32, &abs, 8); memcpy(o + 40, e + 40, 16);
          uint32_t seg = c.si, ent = c.k; memcpy(o + 56, &seg, 4); memcpy(o + 60, &ent, 4);
          if (!E.put(o, BLKX)) return false;
          fill[sg]++; outN++; c.k++; c.at++;
          if (c.k == c.nb) break;
          if (c.at == c.got && !refill(c)) return false;
          if (sigAt(c) < sg) return fail(err, "DATA footer read back is not in signal order");
        }
        if (c.k < c.nb) q.push(Key(((uint64_t)sigAt(c) << 32) | c.si, (uint32_t)(&c - cur.data())));
      }
      for (uint32_t i = 0; i < nsig; i++) if (sig_[i].ref == NONE32 && fill[i] != sig_[i].onDisk) return fail(err, "DATA footers read back are missing blocks");
      for (auto &d : doffAll_) { b.clear(); p64(b, d.t); p32(b, d.kind); p32(b, 0); if (!E.put(b.data(), b.size())) return false; }
      return true;
    }, err);
    give(held); return ok;
  }
  // INDEX from the DATA footers on disk (SPEC §II.8): BlkX grouped by signal, each signal's blocks in file order.
  bool buildIndex(std::vector<uint8_t> &b, const std::vector<uint32_t> &segNb, uint64_t &fHeld, std::string &err) {
    uint32_t nsig = (uint32_t)sig_.size(); uint64_t nbl = 0; std::vector<uint64_t> first(nsig, 0), fill(nsig, 0);
    for (uint32_t i = 0; i < nsig; i++) if (sig_[i].ref == NONE32) { first[i] = nbl; nbl += sig_[i].onDisk; }
    p32(b, (uint32_t)segs_.size()); p32(b, nsig); p64(b, nbl); p32(b, (uint32_t)doffAll_.size()); p32(b, 0);
    for (auto &s : segs_) { p64(b, s.off); p16(b, s.type); p16(b, s.flags); p32(b, s.seq); p64(b, s.bodyLen); p64(b, s.tCut); p64(b, s.xxh); }
    for (uint32_t i = 0; i < nsig; i++) {
      const Sig &g = sig_[i]; const Sig &src = g.ref == NONE32 ? g : sig_[g.ref];
      p64(b, src.n); p64(b, src.nNorm); p64(b, src.onDisk ? src.bt0 : 0); p64(b, src.onDisk ? src.btLast : 0); p64(b, src.hash);
      if (g.ref == NONE32) { p64(b, first[i]); p32(b, g.onDisk); b.push_back(0); b.push_back(0); p16(b, 0); p32(b, NONE32); }
      else { p64(b, 0); p32(b, 0); b.push_back(1); b.push_back(0); p16(b, 0); p32(b, g.ref); }
      p32(b, g.ref == NONE32 && i < lodIdx_.size() ? lodIdx_[i] : NONE32); p64(b, 0); p64(b, 0);
    }
    size_t bx = b.size(); b.resize(bx + (size_t)nbl * BLKX);
    std::vector<uint8_t> f; if (segNb.size() != segs_.size()) return fail(err, "SEGNB count differs from the segment list");
    for (uint32_t si = 0; si < segs_.size(); si++) {
      const SegInfo &s = segs_[si]; if (s.type != SEG_DATA) continue;
      uint64_t fl; if (!readAt(s.off + SEGH + s.bodyLen - 8, &fl, 8, err)) return false;
      if (fl < 16 || fl > s.bodyLen) return fail(err, "DATA footer read back is invalid");
      if (fl > f.capacity()) { if (!take(fl)) return fail(err, failMsg_); f.reserve(fl); give(fHeld); fHeld = fl; }
      f.resize(fl); if (!readAt(s.off + SEGH + s.bodyLen - fl, f.data(), fl, err)) return false;
      uint32_t nb = ld32(f.data()); if ((uint64_t)nb * BENT + 16 > fl) return fail(err, "DATA footer read back is invalid");
      if (nb != segNb[si]) return fail(err, "DATA footer read back doesn't match SEGNB");
      for (uint32_t k = 0; k < nb; k++) {
        const uint8_t *e = f.data() + 8 + (size_t)k * BENT; uint32_t sg = ld32(e);
        if (sg >= nsig || sig_[sg].ref != NONE32 || fill[sg] >= sig_[sg].onDisk) return fail(err, "DATA footer read back doesn't match the writer");
        uint8_t *o = b.data() + bx + (size_t)(first[sg] + fill[sg]++) * BLKX;
        memcpy(o, e, 32); uint64_t abs = s.off + SEGH + ld64(e + 32); memcpy(o + 32, &abs, 8); memcpy(o + 40, e + 40, 16);
        uint32_t seg = si, ent = k; memcpy(o + 56, &seg, 4); memcpy(o + 60, &ent, 4);
      }
    }
    for (uint32_t i = 0; i < nsig; i++) if (sig_[i].ref == NONE32 && fill[i] != sig_[i].onDisk) return fail(err, "DATA footers read back are missing blocks");
    for (auto &d : doffAll_) { p64(b, d.t); p32(b, d.kind); p32(b, 0); }
    return true;
  }
};

}  // namespace wcz
