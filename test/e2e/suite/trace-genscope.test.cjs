// vscode-port: a module's port named through the generate scope that reads it. Inline values and
// the debugger name a word inside `if (...) begin : gen_a ... end` as gen_a.<word>; SystemVerilog resolves it upward
// to the module's own signal, and so does Trace (CVA6: rr_arb_tree.gen_arbiter.gen_int_rr.gen_fair_arb.flush_i was
// "not a signal of the design"). FSDB then WCZ (E2E_FORMAT): the twins converted from the fixture's VCD.
const path = require('path');
const { vscode, assert, open, root } = require('./helpers.cjs');
const { sameTwin, FORMAT } = require('./format.cjs');
const { useHelper } = require('./wisp-common.cjs');

const dir = path.join(root, 'test/e2e/fixtures/trace');
const trace = (uri, p, time) => vscode.commands.executeCommand('vaporview.traceDriver', { uri, path: p, time });

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'Trace resolves a port named through nested generate scopes upward to the module signal (if- and for-generate); a name no scope declares stays not in the design': async () => {
    const cfg = vscode.workspace.getConfiguration('vaporview');
    await cfg.update('trace.designArgs', ['-f', 'g.f'], vscode.ConfigurationTarget.Global);
    await cfg.update('trace.designRoot', dir, vscode.ConfigurationTarget.Global);
    await vscode.commands.executeCommand('vaporview.e2e.traceReset');
    if (FORMAT) { assert.ok(await useHelper('genscope on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
    await vscode.commands.executeCommand('workbench.action.closeAllEditors');
    const uri = String(await open(vscode.Uri.file(sameTwin(path.join(dir, 'g.vcd')))));
    const plain = await trace(uri, 'tb_g.dut.flush_i', 30);
    assert.ok(plain && !plain.error && plain.driver, 'the plain port traces: ' + JSON.stringify(plain).slice(0, 400));
    for (const p of ['tb_g.dut.gen_arbiter.gen_int_rr.flush_i', 'tb_g.dut.gen_arbiter.flush_i', 'tb_g.dut.gen_lane[0].data_i']) {
      const s = await trace(uri, p, 30);
      assert.ok(s && !s.error && s.driver, p + ' traces as the module signal: ' + JSON.stringify(s).slice(0, 400));
      const leaf = p.split('.').pop();
      assert.strictEqual(String(s.signal).replace(/^.*\.dut\./, ''), leaf, p + ' resolved to ' + s.signal);
      assert.strictEqual(JSON.stringify(s.driver), JSON.stringify((leaf === 'flush_i' ? plain : await trace(uri, 'tb_g.dut.data_i', 30)).driver), p + ': the same driver as the module signal');
    }
    // (the generate block's own signal is still its own)
    const r = await trace(uri, 'tb_g.dut.gen_arbiter.gen_int_rr.r', 30);
    assert.ok(r && !r.error && /gen_int_rr\.r$/.test(String(r.signal)), 'gen_int_rr.r: ' + JSON.stringify(r).slice(0, 300));
    const none = await trace(uri, 'tb_g.dut.gen_arbiter.nope', 30);
    assert.strictEqual(none && none.error, 'notInDesign', 'a name no scope declares: ' + JSON.stringify(none).slice(0, 300));
  },
});
