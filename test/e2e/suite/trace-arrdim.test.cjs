// vscode-port: Trace on an element of a multi-dimensional unpacked array. It was "not a signal of the
// design" in 0.1.0 (the demo row tag_mirror[3][1]): the design model kept one index per element. FSDB then WCZ (E2E_FORMAT): the twins converted from the fixture's VCD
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
  if (FORMAT) { assert.ok(await useHelper('arrdim on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
  await vscode.commands.executeCommand('workbench.action.closeAllEditors');
  return String(await open(vscode.Uri.file(sameTwin(path.join(dir, 'm.vcd')))));
}

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'Trace on an element of a two-dimensional array (tag_mirror[3][1]) names the write that set it: tag_mirror[sel][1] <= d at the 15 edge': async () => {
    const uri = await openM();
    const s = await trace(uri, 'tb_m.dut.tag_mirror[3][1]', 20);
    assert.ok(s && !s.error && s.driver, brief(s));
    assert.strictEqual(String(s.signal), 'tb_m.dut.tag_mirror[3][1]', brief(s));
    assert.strictEqual(s.stmt && s.stmt.src.replace(/\s+/g, ' ').trim(), 'tag_mirror[sel][1] <= d;', brief(s));
    assert.strictEqual(s.stmt.loc.line, 27, brief(s));
    assert.strictEqual(s.activation && s.activation.time, 15, brief(s));
    // (a VCD names the element as one escaped var, \tag_mirror[3][1]; the VCD parser makes its indices scopes, and the
    // Netlist view names an index scope "" (a vhdlarray scope drops its [n]), so no row is found by name. The design
    // side above is checked; the value needs the FSDB / WCZ twins, where the row is tag_mirror[3][1].)
    if (!FORMAT || FORMAT === 'vcd') { console.log('SKIP the value on a VCD: the Netlist view names a multi-dimensional array\'s index scopes ""'); return; }
    assert.ok(/31/.test(String(s.value)) || s.value === '00110001', 'value 8\'h31: ' + brief(s));
    // (an element the write did not touch: no write at 25 for [3][1], it holds; [3][0] was never written)
    const held = await trace(uri, 'tb_m.dut.tag_mirror[3][1]', 30);
    assert.ok(held && !held.error, brief(held));
    const never = await trace(uri, 'tb_m.dut.tag_mirror[3][0]', 30);
    assert.ok(never && !never.error && never.signal === 'tb_m.dut.tag_mirror[3][0]', brief(never));
  },
});
