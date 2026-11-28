// vscode-port: Trace Driver through a for loop with a constant bound (CVA6 issue_read_operands:
// `for (int unsigned i = 0; i < NrIssuePorts; i++) ... alu_valid_n[i] = 1'b1;` answered with the whole loop, "not
// re-executed", approximate). The loop is unrolled: the step is the assignment inside it, with its branch and inputs,
// exact; the driver highlight marks that line. FSDB then WCZ (E2E_FORMAT): the twins converted from the fixture's VCD.
const path = require('path');
const { vscode, assert, open, until, root } = require('./helpers.cjs');
const { sameTwin, FORMAT } = require('./format.cjs');
const { useHelper } = require('./wisp-common.cjs');

const dir = path.join(root, 'test/e2e/fixtures/trace');
const trace = (uri, p, time) => vscode.commands.executeCommand('vaporview.traceDriver', { uri, path: p, time });
const hl = (a) => vscode.commands.executeCommand('vaporview.e2e.driverHighlight', a);

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'Trace Driver in a for loop (always_comb, parameter bound): the assignment inside the loop with its branch and inputs, exact; the highlight marks that line': async () => {
    const cfg = vscode.workspace.getConfiguration('vaporview');
    await cfg.update('trace.designArgs', ['-f', 'l.f'], vscode.ConfigurationTarget.Global);
    await cfg.update('trace.designRoot', dir, vscode.ConfigurationTarget.Global);
    await vscode.commands.executeCommand('vaporview.e2e.traceReset');
    if (FORMAT) { assert.ok(await useHelper('for loop on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
    await vscode.commands.executeCommand('workbench.action.closeAllEditors');
    const uri = String(await open(vscode.Uri.file(sameTwin(path.join(dir, 'l.vcd')))));
    const st = await trace(uri, 'tb_l.dut.v', 10);
    const brief = st && { error: st.error, src: st.stmt && st.stmt.src, line: st.stmt && st.stmt.loc && st.stmt.loc.line, trust: st.trust,
      decisions: (st.decisions || []).map((d) => [d.src, d.taken]), inputs: (st.fanin || st.inputs || []).map((f) => f.signal || f.path).sort(),
      names: (st.fanin || []).map((f) => [f.name, f.value]).sort(), iteration: st.iteration, earlier: st.earlierIterations };
    console.log(`  DIAGNOSTIC for loop (${FORMAT}): ${JSON.stringify(brief)}`);
    assert.ok(st && !st.error, 'traced: ' + JSON.stringify(st).slice(0, 400));
    assert.strictEqual(brief.src, "v[i] = 1'b1;", 'the assignment inside the loop, not the loop: ' + JSON.stringify(brief));
    assert.strictEqual(brief.line, 11, JSON.stringify(brief));
    assert.strictEqual(brief.trust, 'exact', JSON.stringify(brief));
    // Only the iteration that wrote (i = 1): its branch, the earlier one counted, never listed; its inputs by element.
    assert.deepStrictEqual(brief.decisions, [['en[i] && c[i]', 'then']], 'the writing iteration\'s branch only: ' + JSON.stringify(brief));
    assert.deepStrictEqual(brief.iteration, [{ name: 'i', value: 1 }], JSON.stringify(brief));
    assert.strictEqual(brief.earlier, 1, JSON.stringify(brief));
    assert.deepStrictEqual(brief.names, [['c[1]', '1'], ['en[1]', '1']], 'inputs named by the element that iteration read: ' + JSON.stringify(brief.names));
    assert.deepStrictEqual(brief.inputs, ['tb_l.dut.c', 'tb_l.dut.en'], 'the inputs (no loop variable): ' + JSON.stringify(brief.inputs));
    // (at 20 nothing in the loop writes: the default above it, line 8)
    const st20 = await trace(uri, 'tb_l.dut.v', 20);
    assert.ok(st20 && !st20.error && st20.stmt && st20.stmt.loc.line === 8, 'at 20, v = 0 (line 8): ' + JSON.stringify(st20 && st20.stmt).slice(0, 300));
    // The highlight: the line inside the loop is the active one.
    await hl({ quietMarker: 10, uri });
    await hl({ fire: true, uri, path: 'tb_l.dut.v' });
    const h = await until(async () => { const x = await hl(); return x && !x.pending && x.signal === 'tb_l.dut.v' && x.time === 10 && x.all ? x : null; }, 'highlight of v', 120000, 50);
    assert.ok(h.active && h.active.line === 11 && h.active.endLine === 11, 'active line 11: ' + JSON.stringify(h));
  },
});
