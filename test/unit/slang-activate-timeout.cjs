// vscode-port: the editor link must not hang on the slang extension's activate().
// The slang extension awaits its "install slang-server?" prompt inside activate(), so while that prompt is
// unanswered ext.activate() never settles. A link request must then answer once the activation cap (5 s) is up, with a
// message that says why, and the link must use the extension once its activation does finish -- also when our own
// slang-server stood in for it meanwhile (slangConnection "auto").
// The cap timer is injected (slangTimers.after), so nothing here depends on real 5 s timers or the machine's load.
// Run: node test/unit/slang-activate-timeout.cjs
const path = require('path'), os = require('os'), fs = require('fs'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vv-slang-activate-'));
const out = path.join(tmp, 'slang.cjs');

// a minimal vscode: one slang extension whose activate() the test controls, and the link's settings
const S = globalThis.__vvSlang = { ext: undefined, cfg: {}, commands: [] };
const stubSrc = `
const S = globalThis.__vvSlang;
module.exports = {
  extensions: { getExtension: (id) => (id === 'hudson-river-trading.vscode-slang' ? S.ext : undefined) },
  workspace: { getConfiguration: () => ({ get: (k, d) => (k in S.cfg ? S.cfg[k] : d) }), workspaceFolders: [{ uri: { fsPath: S.root } }] },
  commands: { executeCommand: async (c) => { S.commands.push(c); } },
  Uri: { parse: (s) => ({ toString: () => s }), file: (p) => ({ fsPath: p, toString: () => 'file://' + p }) },
  Position: class {}, Range: class {}, Location: class {},
};`;
const stub = { name: 'vscode-stub', setup(b) {
  b.onResolve({ filter: /^vscode$/ }, () => ({ path: 'vscode', namespace: 'stub' }));
  b.onLoad({ filter: /.*/, namespace: 'stub' }, () => ({ contents: stubSrc, loader: 'js' }));
} };

// a fake slang-server (LSP over stdio): answers initialize, and every request with [] (logged to <root>/own.log)
S.root = tmp;
const fakeServer = path.join(tmp, 'fake-slang-server');
fs.writeFileSync(fakeServer, `#!${process.execPath}
const fs = require('fs'); let buf = Buffer.alloc(0);
const send = (m) => { const s = JSON.stringify(m); process.stdout.write('Content-Length: ' + Buffer.byteLength(s) + '\\r\\n\\r\\n' + s); };
process.stdin.on('data', (d) => { buf = Buffer.concat([buf, d]); for (;;) {
  const h = buf.indexOf('\\r\\n\\r\\n'); if (h < 0) return; const len = Number(/Content-Length: *(\\d+)/i.exec(buf.subarray(0, h).toString())[1]);
  if (buf.length < h + 4 + len) return; const msg = JSON.parse(buf.subarray(h + 4, h + 4 + len).toString()); buf = buf.subarray(h + 4 + len);
  if (msg.method === 'exit') process.exit(0);
  if (msg.id === undefined) continue;
  fs.appendFileSync(process.cwd() + '/own.log', msg.method + ' ' + JSON.stringify(msg.params?.command ?? '') + '\\n');
  send({ jsonrpc: '2.0', id: msg.id, result: msg.method === 'initialize' ? { capabilities: {} } : [] });
} });
`, { mode: 0o755 });
const ownLog = () => (fs.existsSync(path.join(tmp, 'own.log')) ? fs.readFileSync(path.join(tmp, 'own.log'), 'utf8') : '');

/** A slang extension whose activate() stays pending until `finish(api)` (the install prompt answered). */
function pendingExtension() {
  let finish;
  const promise = new Promise((r) => { finish = r; });
  const ext = { isActive: false, exports: undefined, packageJSON: { version: '0.3.3' }, activate: () => promise };
  ext.finish = (api) => { ext.isActive = true; ext.exports = api; finish(api); };
  return ext;
}
const extRequests = [];
const client = { isRunning: () => true, sendRequest: async (method, params) => { extRequests.push(params?.command ?? method); return []; } };
/** Settled state of `p`, plus `done`, which resolves when it settles either way. */
const watch = (p) => { const w = { state: 'pending' }; w.done = p.then((v) => { w.state = { ok: true, v }; }, (e) => { w.state = { ok: false, e }; }); return w; };
/** Waits for an event (a promise), with a generous hang guard that names the event. No tick counts and no timing
 *  checks: under load (tsc alongside, a busy Mac) a tick-count wait ran out first (1 in 26). */
async function event(p, what, ms = 60000) {
  let t; const guard = new Promise((_, rej) => { t = setTimeout(() => rej(new Error(`${what}: did not happen within ${ms} ms (hang)`)), ms); });
  try { return await Promise.race([p, guard]); } finally { clearTimeout(t); }
}
/** Lets queued promise callbacks run, for checks that something has NOT happened yet (no I/O involved). */
const ticks = async (n) => { for (let i = 0; i < n; i++) { await new Promise((r) => setImmediate(r)); } };

esbuild.build({ entryPoints: [path.join(__dirname, '../../src/cmux/link/slang.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error', plugins: [stub] }).then(async () => {
  const m = require(out);
  // the injected cap timer: records the ms asked for; fires only when the test says so
  let caps = [], capWaiters = [];
  (m.slangTimers ?? {}).after = (ms) => new Promise((r) => { caps.push({ ms, fire: r }); capWaiters.splice(0).forEach((f) => f()); });
  const capAsked = () => (caps.length ? Promise.resolve() : new Promise((r) => capWaiters.push(r)));
  const log = [], logWaiters = [];
  const say = (l) => { log.push(l); for (const w of logWaiters.slice()) { if (w.re.test(l)) { logWaiters.splice(logWaiters.indexOf(w), 1); w.r(); } } };
  const logged = (re) => (log.some((l) => re.test(l)) ? Promise.resolve() : new Promise((r) => logWaiters.push({ re, r })));
  const fireCap = async () => {
    await event(capAsked(), 'the link asks for the activation cap timer (none: the request waits on activate() with no cap)');
    assert.strictEqual(caps.length, 1, 'one activation cap timer'); assert.strictEqual(caps[0].ms, 5000); caps.shift().fire();
  };

  // 1. slangConnection "extension", activate() pending: no answer before the cap; at the cap, SlangUnavailable saying why
  S.ext = pendingExtension(); S.cfg = { slangConnection: 'extension' }; caps = [];
  let slang = new m.Slang(say);
  let w = watch(slang.command('slang.getScope', ''));
  await ticks(200);
  assert.strictEqual(w.state, 'pending', 'still waiting before the cap');
  await fireCap();
  await event(w.done, 'the link request answers');
  assert.ok(w.state !== 'pending', 'a link request while the slang extension is still activating answers at the cap (it hung)');
  assert.ok(!w.state.ok && w.state.e instanceof m.SlangUnavailable, `fails with SlangUnavailable, got ${w.state.ok ? JSON.stringify(w.state.v) : w.state.e}`);
  assert.match(w.state.e.message, /slang extension has not finished activating/i, w.state.e.message);
  assert.match(w.state.e.message, /slangConnection/);
  // the activation finishes (prompt answered): the next request uses the extension's client at once (no 60 s retry wait)
  S.ext.finish({ client });
  w = watch(slang.command('slang.getScope', ''));
  await event(w.done, 'the link request answers');
  assert.ok(w.state.ok, `after activation the link connects: ${w.state === 'pending' ? 'hung' : w.state.e}`);
  assert.strictEqual(slang.mode, 'extension');

  // 2. "auto", activate() pending, no own slang-server: answers at the cap with the same reason
  S.ext = pendingExtension(); S.cfg = { slangConnection: 'auto', slangServerPath: path.join(tmp, 'no-such-slang-server') }; caps = [];
  slang = new m.Slang(say);
  w = watch(slang.command('slang.getScope', ''));
  await fireCap();
  await event(w.done, 'the link request answers');
  assert.ok(w.state !== 'pending', 'auto: answers after the cap (it hung)');
  assert.ok(!w.state.ok && w.state.e instanceof m.SlangUnavailable, `auto: SlangUnavailable, got ${w.state.ok ? JSON.stringify(w.state.v) : w.state.e}`);
  assert.match(w.state.e.message, /has not finished activating/i, w.state.e.message);
  S.ext.finish({ client });

  // 3. "auto", activate() pending, our own slang-server works: it stands in; once the activation finishes, the next
  //    request goes to the extension (with the compilation set before the switch sent again) and ours is stopped
  S.ext = pendingExtension(); S.cfg = { slangConnection: 'auto', slangServerPath: fakeServer }; caps = []; extRequests.length = 0;
  slang = new m.Slang(say);
  w = watch(slang.setTopLevel('/w/top.sv'));
  await fireCap();
  await event(w.done, 'the link request answers (fake slang-server process)');
  assert.ok(w.state.ok, `auto fallback: our own slang-server answers: ${w.state === 'pending' ? 'hung' : w.state.e}`);
  assert.strictEqual(slang.mode, 'own');
  assert.match(ownLog(), /slang\.setTopLevel/);
  S.ext.finish({ client });
  await event(logged(/finished activating/), 'the link logs the late activation');
  w = watch(slang.command('slang.getScope', 'top'));
  await event(w.done, 'the link request answers (fake slang-server process)');
  assert.ok(w.state.ok, `after the late activation: ${w.state === 'pending' ? 'hung' : w.state.e}`);
  assert.strictEqual(slang.mode, 'extension', 'the request after the late activation uses the slang extension');
  assert.deepStrictEqual(extRequests, ['slang.setTopLevel', 'slang.getScope'], 'the extension got the compilation again, then the request');
  assert.ok(log.some((l) => /switching from our own slang-server to the slang extension/.test(l)));

  // 4. an extension that activates before the cap connects through its client; the cap never fires
  S.ext = pendingExtension(); S.cfg = {}; caps = []; extRequests.length = 0;
  slang = new m.Slang(say);
  w = watch(slang.command('slang.getScope', ''));
  S.ext.finish({ client });
  await event(w.done, 'the link request answers');
  assert.ok(w.state.ok && slang.mode === 'extension', `normal activation: ${w.state === 'pending' ? 'hung' : w.state.ok ? slang.mode : w.state.e}`);

  slang.dispose();
  console.log('slang-activate-timeout: PASS');
  process.exit(0);
}).catch((e) => { console.error(e); process.exit(1); });
