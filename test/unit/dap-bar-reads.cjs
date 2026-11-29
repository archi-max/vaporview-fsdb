// vscode-port: a stop's driver-bar reads (src/cmux/dap/bar_reads.ts). Two quick stops: the first
// stop's remaining chunks are never sent once the second stop came. Run: node test/unit/dap-bar-reads.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-bar-reads-' + process.pid + '.cjs');
esbuild.build({ entryPoints: [path.join(__dirname, '../../src/cmux/dap/bar_reads.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(async () => {
  const { barValuesAt, BAR_CHUNK } = require(out);
  const vars = Array.from({ length: 276 }, (_, i) => i);
  // 1. two quick stops: stop 1's read is cut after the chunk in flight when stop 2 came
  {
    let stop = 1; const sent = [];
    const read = (vs, t) => { sent.push({ stop, n: vs.length }); return new Promise((r) => setTimeout(() => r(vs.map((v) => 'b' + v)), 5)); };
    const first = barValuesAt(vars, 100, read, () => stop === 1);
    await new Promise((r) => setTimeout(r, 12)); stop = 2;   // the second stop, during stop 1's reads
    const got = await first;
    const ofFirst = sent.filter((s) => s.stop === 1).reduce((a, s) => a + s.n, 0) + sent.filter((s) => s.stop === 2).reduce((a, s) => a + s.n, 0);
    assert.strictEqual(got, null, 'a superseded stop reads on: ' + JSON.stringify(got && got.length));
    assert.ok(ofFirst <= 3 * BAR_CHUNK, `${ofFirst} of 276 names read for the superseded stop (expected at most a few chunks of ${BAR_CHUNK})`);
    console.log(`  superseded stop: ${ofFirst} of 276 names read, ${sent.length} requests`);
  }
  // 2. a current stop reads every name, in order, in chunks
  {
    const sizes = [];
    const read = (vs) => { sizes.push(vs.length); return Promise.resolve(vs.map((v) => 'b' + v)); };
    const got = await barValuesAt(vars, 100, read, () => true);
    assert.deepStrictEqual(got, vars.map((v) => 'b' + v));
    assert.ok(Math.max(...sizes) <= BAR_CHUNK, 'chunk sizes ' + JSON.stringify(sizes));
  }
  // 3. a stop superseded before its read begins reads nothing
  {
    let n = 0; const got = await barValuesAt(vars, 100, () => { n++; return Promise.resolve([]); }, () => false);
    assert.strictEqual(got, null); assert.strictEqual(n, 0);
  }
  require('fs').rmSync(out, { force: true });
  console.log('dap-bar-reads: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
