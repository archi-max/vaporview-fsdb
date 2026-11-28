// vscode-port: Trace on a signal the dump names through an interface modport. It was "not a signal
// of the design" in 0.1.0 (the demo row master[6].Slave.w_data). FSDB then WCZ (E2E_FORMAT): the twins converted from the fixture's VCD
// (m.vcd, hand-written with the dump's names: Icarus does not elaborate interfaces).
const path = require('path');
const { vscode, assert, open, root } = require('./helpers.cjs');
const { sameTwin, FORMAT } = require('./format.cjs');
const { useHelper } = require('./wisp-common.cjs');

const dir = path.join(root, 'test/e2e/fixtures/trace');
const trace = (uri, p, time) => vscode.commands.executeCommand('vaporview.traceDriver', { uri, path: p, time });
const brief = (s) => JSON.stringify(s).slice(0, 500);

async function openM() {
  const cfg = vscode.workspace.getConfiguration('vaporview');
  await cfg.update('trace.designArgs', ['-f', 'm.f'], vscode.ConfigurationTarget.Global);
  await cfg.update('trace.designRoot', dir, vscode.ConfigurationTarget.Global);
  await vscode.commands.executeCommand('vaporview.e2e.traceReset');
  if (FORMAT) { assert.ok(await useHelper('arrmod on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
  await vscode.commands.executeCommand('workbench.action.closeAllEditors');
  return String(await open(vscode.Uri.file(sameTwin(path.join(dir, 'm.vcd')))));
}

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'Trace on a signal named through an interface modport (master[1].Slave.w_data) traces the interface signal: its driver through the Master modport': async () => {
    const uri = await openM();
    const plain = await trace(uri, 'tb_m.dut.master[1].w_data', 30);
    assert.ok(plain && !plain.error && plain.driver, 'the interface signal traces: ' + brief(plain));
    for (const mp of ['Slave', 'Master']) {
      const s = await trace(uri, `tb_m.dut.master[1].${mp}.w_data`, 30);
      assert.ok(s && !s.error && s.driver, mp + ': ' + brief(s));
      assert.strictEqual(String(s.signal).replace(/^.*\.dut\./, ''), 'master[1].w_data', mp + ' resolved to ' + s.signal);
      assert.strictEqual(JSON.stringify(s.driver), JSON.stringify(plain.driver), mp + ': the same driver as the interface signal');
      assert.strictEqual(s.value, plain.value, mp + ': the same value');
    }
    // (a name under a modport that the interface does not have stays not in the design)
    const none = await trace(uri, 'tb_m.dut.master[1].Slave.nope', 30);
    assert.strictEqual(none && none.error, 'notInDesign', brief(none));
  },
});
