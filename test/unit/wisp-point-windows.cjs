// vscode-port: the computed 1-point window cache keeps only answers. A cancelled request's reply ({"cancelled": true},
// no error, no result: another reader moved on) was kept for the open, and every later read of that point said "no
// answer" (CVA6 inline/link values). Run: node test/unit/wisp-point-windows.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-point-windows-' + process.pid + '.cjs');
esbuild.build({ entryPoints: [path.join(__dirname, '../../src/cmux/wisp/computed.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(async () => {
  const { PointWindowCache } = require(out);
  const answer = { line: { id: 2, result: { signals: [{ signalId: 7, exact: true, count: 0 }] } }, bin: Buffer.alloc(7) };
  const cancelled = { line: { id: 1, cancelled: true }, bin: null };
  // 1. a cancelled reply is not kept: the next read of the point asks the helper again and gets the answer
  let asked = 0;
  const replies = [cancelled, answer];
  const c = new PointWindowCache();
  const req = () => { asked++; return Promise.resolve(replies.shift() || answer); };
  const first = await c.get('7:1:13430:13431:4', req);
  const second = await c.get('7:1:13430:13431:4', req);
  assert.ok(second.line.result && second.line.result.signals[0].signalId === 7, 'second read after a cancelled one: ' + JSON.stringify(second.line) + ' (first ' + JSON.stringify(first.line) + ')');
  // 2. readers sharing one request that another reader cancelled get an answer (they ask again)
  let n = 0; const c2 = new PointWindowCache();
  const req2 = () => { n++; return Promise.resolve(n === 1 ? cancelled : answer); };
  const [a, b] = await Promise.all([c2.get('k', req2), c2.get('k', req2)]);
  assert.ok(a.line.result && b.line.result, 'shared cancelled reply: ' + JSON.stringify([a.line, b.line]));
  // 3. an answer is kept (one helper request for repeated reads); an error is not
  let m = 0; const c3 = new PointWindowCache();
  const req3 = () => { m++; return Promise.resolve(answer); };
  await c3.get('k', req3); await c3.get('k', req3); await c3.get('k', req3);
  assert.strictEqual(m, 1, 'answers kept');
  let e = 0; const c4 = new PointWindowCache();
  const req4 = () => { e++; return Promise.resolve(e === 1 ? { line: { error: 'busy' }, bin: null } : answer); };
  await c4.get('k', req4); await new Promise((r) => setImmediate(r));
  const again = await c4.get('k', req4);
  assert.ok(again.line.result && e === 2, 'error not kept');
  // 4. not kept once the file is gone (live false)
  const c5 = new PointWindowCache();
  await c5.get('k', () => Promise.resolve(answer), () => false); await new Promise((r) => setImmediate(r));
  assert.strictEqual(c5.size, 0);
  require('fs').rmSync(out, { force: true });
  console.log('wisp-point-windows: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
