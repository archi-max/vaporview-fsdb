// vscode-port: helper WCZ 00fcf097 client-visible changes.
//  - {"event":"signalRefused","signalId":S,"error":...,"code":"signalRefused"} reaches the handler as an event (not a
//    reply), is parsed to the row's "no value (refused by the file check: ...)" reason once per signal, and the value
//    panel tags it "refused" (not "not computable");
//  - the x86-64-v3 helper's exit 3 + one stderr line on an older CPU is the message, not "stopped (exit 3)".
// Run: node test/unit/wisp-signal-refused.cjs
const path = require('path'), os = require('os'), fs = require('fs'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'vv-sigref-'));
const entry = path.join(tmp, 'entry.ts');
const src = path.join(__dirname, '../../src');
fs.writeFileSync(entry, [
  `export * from ${JSON.stringify(path.join(src, 'cmux/wisp/signal_refused'))};`,
  `export { WispHelperProcess, cpuRefusal } from ${JSON.stringify(path.join(src, 'cmux/wisp/helper_process'))};`,
  `export { noValueTag, NO_VALUE_ENTRY } from ${JSON.stringify(path.join(src, 'cmux/shared/value_format'))};`,
].join('\n'));
const out = path.join(tmp, 'm.cjs');
// a fake helper: node <script> <mode>; replies on fd 3 like wisp-helper
const fake = path.join(tmp, 'fake-helper.cjs');
fs.writeFileSync(fake, `
const fs = require('fs'); const mode = process.argv[2];
const put = (o) => fs.writeSync(3, JSON.stringify(o) + '\\n');
if (mode === 'oldcpu') { process.stderr.write('wisp-helper: this build needs an x86-64 CPU with AVX2, BMI2 and FMA (x86-64-v3: Intel Haswell, AMD Excavator or newer); this CPU lacks some of them.\\n'); process.exit(3); }
if (mode === 'crash') { process.stderr.write('something else\\n'); process.exit(3); }
put({id: 0, ready: true});
let buf = '';
process.stdin.on('data', (d) => { buf += d; let i; while ((i = buf.indexOf('\\n')) >= 0) { const q = JSON.parse(buf.slice(0, i)); buf = buf.slice(i + 1);
  if (q.cmd === 'close') { process.exit(0); }
  // an unverified answer for signals 7 and 8, then the check refuses 7
  put({id: q.id, result: {signals: [{signalId: 7}, {signalId: 8}]}, verified: false});
  put({event: 'signalRefused', signalId: 7, error: 'XOR8 checksum mismatch in a value block', code: 'signalRefused'});
} });
`);
let fails = 0;
const t = async (name, fn) => { try { await fn(); console.log('PASS ' + name); } catch (e) { fails++; console.log('FAIL ' + name + ': ' + e.message); } };
esbuild.build({ entryPoints: [entry], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(async () => {
  const m = require(out);
  await t('parse the helper line', () => {
    const r = m.parseSignalRefused({event: 'signalRefused', signalId: 12, error: 'XOR8 checksum mismatch', code: 'signalRefused'});
    assert.deepStrictEqual(r, {signalId: 12, reason: 'refused by the file check: XOR8 checksum mismatch', error: 'XOR8 checksum mismatch'});
    assert.strictEqual(m.parseSignalRefused({event: 'fileRefused', error: 'x', code: 'fileRefused'}), null);
    assert.strictEqual(m.parseSignalRefused({event: 'signalRefused', error: 'x'}), null); // no id: not a signal
    assert.strictEqual(m.parseSignalRefused({event: 'signalRefused', signalId: 3}).reason, 'refused by the file check: the reader refused this signal');
  });
  await t('once per signal per open', () => {
    const rs = new m.RefusedSignals();
    assert.ok(rs.note(5, 'a')); assert.ok(!rs.note(5, 'b')); assert.strictEqual(rs.reason(5), 'a'); assert.strictEqual(rs.reason(6), undefined);
    rs.clear(); assert.strictEqual(rs.size, 0);
  });
  await t('value panel tag', () => {
    assert.strictEqual(m.noValueTag('refused by the file check: XOR8 checksum mismatch'), 'refused');
    assert.strictEqual(m.noValueTag('no value (not computable: no single driver)'), 'not computable');
    assert.ok(m.NO_VALUE_ENTRY.test('top.a = no value (refused)'));
  });
  await t('the event reaches onEvent after the answer it withdraws; the answer is not an error', async () => {
    const events = [];
    const h = new m.WispHelperProcess({helperPath: process.execPath, args: [fake, 'ok'], env: process.env, log: () => {}, onEvent: (e) => events.push(e)});
    const r = await h.request({cmd: 'window', signals: [{signalId: 7}, {signalId: 8}]});
    assert.ok(!r.line.error && r.line.verified === false, JSON.stringify(r.line));
    for (let i = 0; i < 50 && !events.length; i++) { await new Promise((res) => setTimeout(res, 20)); }
    assert.strictEqual(events.length, 1); assert.strictEqual(events[0].event, 'signalRefused'); assert.strictEqual(events[0].signalId, 7);
    h.close();
  });
  await t('exit 3 on an older CPU: the helper line is the message', async () => {
    const h = new m.WispHelperProcess({helperPath: process.execPath, args: [fake, 'oldcpu'], env: process.env, log: () => {}, onEvent: () => {}});
    const r = await h.request({cmd: 'open', file: '/x.fsdb'});
    assert.match(String(r.line.error), /^wisp-helper: this build needs an x86-64 CPU with AVX2/);
    assert.ok(!/stopped \(exit 3\)/.test(r.line.error), r.line.error);
    assert.strictEqual(h.cpuRefused, r.line.error);
  });
  await t('another exit 3: the generic message', async () => {
    const h = new m.WispHelperProcess({helperPath: process.execPath, args: [fake, 'crash'], env: process.env, log: () => {}, onEvent: () => {}});
    const r = await h.request({cmd: 'open', file: '/x.fsdb'});
    assert.match(String(r.line.error), /wisp-helper stopped \(exit 3\): something else/);
    assert.strictEqual(h.cpuRefused, null);
    assert.strictEqual(m.cpuRefusal(1, 'x86-64 CPU'), null);
  });
  fs.rmSync(tmp, {recursive: true, force: true});
  console.log(fails ? `wisp-signal-refused: ${fails} FAIL` : 'wisp-signal-refused PASS'); process.exit(fails ? 1 : 0);
});
