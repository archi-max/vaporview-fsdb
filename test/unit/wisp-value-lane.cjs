// vscode-port: valueAt reads through the lane (src/cmux/wisp/value_lane.ts). A fake helper that,
// like wisp-helper, answers requests one at a time in arrival order, PER ms per id. A 276-id read (a stop's driver
// bars on CVA6) followed by a 1-id read (the stopped line's values): the small read answers within about one chunk,
// not after the whole big read. Run: node test/unit/wisp-value-lane.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-value-lane-' + process.pid + '.cjs');
const PER = 5;
function fakeHelper() {
  const q = []; let busy = false; const log = [];
  const pump = () => {
    if (busy || !q.length) { return; }
    busy = true; const { req, resolve } = q.shift(); const ids = req.signalIds;
    log.push(ids.length);
    setTimeout(() => {
      busy = false;
      if (req.fail && ids.includes(req.fail)) { resolve({ line: { error: 'bad id ' + req.fail }, bin: null }); }
      else { resolve({ line: { verified: true, result: { values: ids.map((i) => 'v' + i), prev: ids.map((i) => (i % 2 ? 'p' + i : null)), errors: ids.map(() => null) } }, bin: null }); }
      pump();
    }, ids.length * PER);
  };
  return { log, ask: (req) => new Promise((resolve) => { q.push({ req, resolve }); pump(); }) };
}
const ids = (n, from = 1) => Array.from({ length: n }, (_, i) => from + i);
esbuild.build({ entryPoints: [path.join(__dirname, '../../src/cmux/wisp/value_lane.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(async () => {
  const { ValueAtLane, LANE_CHUNK } = require(out);
  const chunkMs = LANE_CHUNK * PER;
  // 1. head-of-line: a 1-id read 10 ms after a 276-id read answers within about one chunk
  {
    const h = fakeHelper(), lane = new ValueAtLane();
    const t0 = Date.now();
    const big = lane.run({ cmd: 'valueAt', signalIds: ids(276), t: 5 }, h.ask);
    await new Promise((r) => setTimeout(r, 10));
    const t1 = Date.now();
    const small = await lane.run({ cmd: 'valueAt', signalIds: [9999], t: 6 }, h.ask);
    const smallMs = Date.now() - t1;
    const b = await big; const bigMs = Date.now() - t0;
    assert.deepStrictEqual(small.line.result.values, ['v9999']);
    assert.ok(smallMs <= 2 * chunkMs + 60, `1-id read waited ${smallMs} ms behind the 276-id read (limit about one chunk, ${chunkMs} ms; whole read ${276 * PER} ms)`);
    // 2. the big read's answer is the unchunked one, index-aligned
    assert.deepStrictEqual(b.line.result.values, ids(276).map((i) => 'v' + i));
    assert.deepStrictEqual(b.line.result.prev, ids(276).map((i) => (i % 2 ? 'p' + i : null)));
    assert.strictEqual(b.line.result.errors.length, 276);
    assert.strictEqual(b.line.verified, true);
    // 3. the big read costs about the same in total
    assert.ok(bigMs <= 276 * PER * 1.25 + 100, `276-id read took ${bigMs} ms (unchunked ${276 * PER} ms)`);
    console.log(`  head-of-line: 1-id read ${smallMs} ms behind a 276-id read (chunk ${chunkMs} ms); 276-id read ${bigMs} ms; helper requests ${JSON.stringify(h.log)}`);
  }
  // 4. a cancelled read sends no more chunks
  {
    const h = fakeHelper(), lane = new ValueAtLane(); let n = 0;
    const r = await lane.run({ cmd: 'valueAt', signalIds: ids(100), t: 5 }, (q) => { n++; return h.ask(q); }, () => n >= 2);
    assert.ok(n <= 2, `${n} chunks sent after the cancel`);
    assert.strictEqual(r.line.code, 'cancelled');
  }
  // 5. a chunk's helper error is the read's error
  {
    const h = fakeHelper(), lane = new ValueAtLane();
    const r = await lane.run({ cmd: 'valueAt', signalIds: ids(40), t: 5, fail: 30 }, h.ask);
    assert.ok(r.line.error && /bad id 30/.test(r.line.error), JSON.stringify(r.line));
  }
  // 6. a small read is one request, as it is
  {
    const h = fakeHelper(), lane = new ValueAtLane();
    const r = await lane.run({ cmd: 'valueAt', signalIds: [1, 2, 3], t: 5 }, h.ask);
    assert.deepStrictEqual(h.log, [3]); assert.deepStrictEqual(r.line.result.values, ['v1', 'v2', 'v3']);
  }
  require('fs').rmSync(out, { force: true });
  console.log('wisp-value-lane: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
