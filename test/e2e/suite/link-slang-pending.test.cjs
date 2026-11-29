// vscode-port: the slang extension's activate() never settles (0.3.3 awaits its "install slang-server?"
// prompt inside activate(), and nobody answers it). Then:
//  1. opening a waveform and showing values does not wait on slang;
//  2. a link request answers once the 5 s activation cap is up, saying why (slangConnection "extension");
//  3. with "auto", our own slang-server stands in (needs slang-server on PATH; else that test prints NOT RUN).
// Runs only as its own invocation, with the stand-in extension test/e2e/slang-pending in a fresh extensions dir:
//   X=$(mktemp -d); cp -R test/e2e/slang-pending/. "$X"; E2E_SLANG_PENDING=1 E2E_EXTENSIONS_DIR="$X" E2E_FILTER=link-slang-pending node test/e2e/run.mjs
// (tools/linux-test.sh forwards E2E_EXTENSIONS_DIR.) In the normal suite it prints NOT RUN.
// SPDX-License-Identifier: GPL-3.0-or-later
const { vscode, assert, until, open, activate, root } = require('./helpers.cjs');
const path = require('path');
const cp = require('child_process');

const ID = 'hudson-river-trading.vscode-slang';
const dut = vscode.Uri.file(path.join(root, 'test/e2e/fixtures/link/dut.sv'));
const on = () => process.env.E2E_SLANG_PENDING === '1';
const notRun = (t) => console.log(`NOT RUN link-slang-pending ${t}: its own invocation (E2E_SLANG_PENDING=1, see the file header)`);
const cfg = () => vscode.workspace.getConfiguration('vaporview.sourceLink');
let waveUri;

function pendingExtension() {
  const ext = vscode.extensions.getExtension(ID);
  assert.ok(ext, `${ID} (the stand-in) is installed: E2E_EXTENSIONS_DIR must hold test/e2e/slang-pending`);
  assert.strictEqual(ext.packageJSON.vvPending, true, 'it is the stand-in, not the real slang extension');
  assert.strictEqual(ext.isActive, false, 'its activate() has not settled');
  return ext;
}
async function addOnState() {
  waveUri = String(await open('link/fsm.vcd')); // (the runner closes all editors after each test)
  const doc = await vscode.workspace.openTextDocument(dut);
  const line = doc.getText().split('\n').findIndex((l) => /state <= next_state/.test(l));
  const character = doc.lineAt(line).text.indexOf('state') + 1;
  const t0 = Date.now();
  const r = await vscode.commands.executeCommand('vaporview.sourceLink.addSignal', { uri: dut.toString(), line, character, waveformUri: waveUri });
  return { r, ms: Date.now() - t0 };
}

module.exports = {
  'slang activating forever: a waveform opens and shows values without waiting on slang': async () => {
    if (!on()) { return notRun('open'); }
    await activate();
    pendingExtension();
    await cfg().update('slangConnection', 'extension', vscode.ConfigurationTarget.Global);
    const t0 = Date.now();
    waveUri = String(await open('link/fsm.vcd'));
    const openMs = Date.now() - t0;
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri: waveUri, instancePath: 'tb.dut.go' });
    const v = await until(async () => {
      const r = await vscode.commands.executeCommand('waveformViewer.getValuesAtTime', { uri: waveUri, time: 0, instancePaths: ['tb.dut.go'] });
      return Array.isArray(r) && r.length ? r : null;
    }, 'a value for tb.dut.go', 10000, 100);
    const shownMs = Date.now() - t0;
    console.log(`SLANG-PENDING open=${openMs}ms value=${shownMs}ms (${JSON.stringify(v).slice(0, 80)})`);
    pendingExtension(); // still pending: the open above could not have waited for it
    assert.ok(shownMs < 5000, `the waveform opened and showed a value in ${shownMs} ms, under the 5 s slang activation cap`);
  },

  'slangConnection "extension": a link request answers after the 5 s cap with the reason': async () => {
    if (!on()) { return notRun('extension'); }
    pendingExtension();
    const hung = new Promise((res) => setTimeout(() => res({ r: undefined, ms: 20000 }), 20000));
    const { r, ms } = await Promise.race([addOnState(), hung]);
    console.log(`SLANG-PENDING extension addSignal ${ms}ms ${JSON.stringify(r)}`);
    assert.ok(ms < 12000, `answered in ${ms} ms (5 s cap)`);
    assert.ok(r && r.added.length === 0, 'nothing added without slang');
    assert.ok(r.messages.some((m) => /slang extension has not finished activating/i.test(m)), `the message says why: ${JSON.stringify(r.messages)}`);
    const st = await vscode.commands.executeCommand('vaporview.sourceLink.status');
    assert.strictEqual(st.slang, undefined, 'no slang route');
  },

  'slangConnection "auto": our own slang-server stands in while the extension is activating': async () => {
    if (!on()) { return notRun('auto'); }
    try { cp.execFileSync('slang-server', ['--version'], { stdio: 'ignore', timeout: 10000 }); }
    catch { console.log('NOT RUN link-slang-pending auto: no slang-server on PATH'); return; }
    pendingExtension();
    await cfg().update('slangConnection', 'auto', vscode.ConfigurationTarget.Global); // (a settings change resets the link's connection)
    try {
      const st = await until(async () => {
        await addOnState();
        const s = await vscode.commands.executeCommand('vaporview.sourceLink.status');
        return s.slang ? s : null;
      }, 'a slang route', 60000, 1000);
      console.log(`SLANG-PENDING auto route=${st.slang}`);
      assert.strictEqual(st.slang, 'own', 'our own slang-server stands in');
      pendingExtension();
    } finally {
      await cfg().update('slangConnection', undefined, vscode.ConfigurationTarget.Global);
      await vscode.commands.executeCommand('workbench.action.closeAllEditors');
    }
  },
};
