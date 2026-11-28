// vscode-port: a port whose connection goes through an always_comb copy (design S, as CVA6's sram.sv
// p_align before the tc_sram wrappers). The port copies and the comb outputs are not in the dump (s.vcd; an FSDB with
// unlinked port copies stores none of them), so the value comes through the design: across the always_comb only when its
// step is exact, and labelled "via ..." (never as stored). A comb step that is not exact (a function call the evaluator
// does not run) leaves the value "no value". FSDB then WCZ (E2E_FORMAT): the twins converted from s.vcd.
const path = require('path');
const { vscode, assert, open, root } = require('./helpers.cjs');
const { sameTwin, FORMAT } = require('./format.cjs');
const { useHelper } = require('./wisp-common.cjs');

const dir = path.join(root, 'test/e2e/fixtures/trace');
const brief = (s) => JSON.stringify(s).slice(0, 600);
const P = 'tb_s.u_mid';

async function openS() {
  const cfg = vscode.workspace.getConfiguration('vaporview');
  await cfg.update('trace.designArgs', ['-f', 's.f'], vscode.ConfigurationTarget.Global);
  await cfg.update('trace.designRoot', dir, vscode.ConfigurationTarget.Global);
  await vscode.commands.executeCommand('vaporview.e2e.traceReset');
  await vscode.commands.executeCommand('vaporview.e2e.traceResolveMissing', true);
  if (FORMAT) { assert.ok(await useHelper('combhop on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
  await vscode.commands.executeCommand('workbench.action.closeAllEditors');
  return String(await open(vscode.Uri.file(sameTwin(path.join(dir, 's.vcd')))));
}
const resolve = (uri, designPath, time) => vscode.commands.executeCommand('vaporview.trace.resolvePortValue', { uri, designPath, time });
// (a value as bits, any radix the resolver gives: '01011010', "8'h5a", '5a')
const bits = (v, w) => {
  const s = String(v).replace(/_/g, '');
  const m = /^(?:\d+)?'([bhd])(.+)$/i.exec(s);
  const n = m ? parseInt(m[2], { b: 2, h: 16, d: 10 }[m[1].toLowerCase()]) : (/^[01]+$/.test(s) ? parseInt(s, 2) : NaN);
  return Number.isNaN(n) ? s : n.toString(2).padStart(w, '0');
};

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'A port wired from an always_comb copy (p_align) reads through it: exact comb step, labelled via the design, not stored': async () => {
    const uri = await openS();
    // (the dump does not have it: the viewer's value API gives no stored value; with the helper it gives the one read
    // through the design, labelled with its via, never as stored)
    const direct = await vscode.commands.executeCommand('waveformViewer.getValuesAtTime', { uri, time: 15, instancePaths: [`${P}.gen_cut[0].u_leaf.wdata_i`] }).catch(() => null);
    const d0 = Array.isArray(direct) && direct[0];
    const stored = d0 && Array.isArray(d0.value) && d0.value.length && !d0.via;
    assert.ok(!stored, 'u_leaf.wdata_i must not be stored in s.vcd / its twins: ' + JSON.stringify(direct));
    if (d0 && d0.via) { assert.ok(/wdata_aligned/.test(d0.via) && bits(d0.value[0], 8) === '01011010', 'viewer value via the design: ' + JSON.stringify(direct)); }
    const w0 = await resolve(uri, `${P}.gen_cut[0].u_leaf.wdata_i`, 15);
    assert.ok(w0 && !w0.noValue && w0.dumped === false, brief(w0));
    assert.strictEqual(bits(w0.value, 8), '01011010', brief(w0));
    assert.ok(/wdata_aligned/.test(w0.via), 'via the aligned copy: ' + brief(w0));
    const b0 = await resolve(uri, `${P}.gen_cut[0].u_leaf.be_i`, 15);
    assert.ok(b0 && !b0.noValue && b0.dumped === false && bits(b0.value, 1) === '1', brief(b0));
    // (bits 15:8, which p_align zeroes: gen_cut[1] gets 0, through the whole value of the comb, not its last part write)
    const w1 = await resolve(uri, `${P}.gen_cut[1].u_leaf.wdata_i`, 15);
    assert.ok(w1 && !w1.noValue && w1.dumped === false && bits(w1.value, 8) === '00000000', brief(w1));
    const b1 = await resolve(uri, `${P}.gen_cut[1].u_leaf.be_i`, 15);
    assert.ok(b1 && !b1.noValue && bits(b1.value, 1) === '0', brief(b1));
    // the comb output itself, at a later time: labelled as computed through the always_comb
    const al = await resolve(uri, `${P}.wdata_aligned`, 25);
    assert.ok(al && !al.noValue && al.dumped === false && bits(al.value, 16) === '0000000000111100', brief(al));
    assert.ok(/always_comb/.test(al.via), 'labelled as the always_comb: ' + brief(al));
  },
  'An always_comb that writes the high byte only on one path: a value when the run writes every bit, else "no value"': async () => {
    const uri = await openS();
    // at 15 be_i = 1: the run writes [7:0] and [15:8]
    const full = await resolve(uri, `${P}.part`, 15);
    assert.ok(full && !full.noValue && full.dumped === false && bits(full.value, 16) === '1111111101011010', brief(full));
    assert.ok(/always_comb/.test(full.via), brief(full));
    // at 25 be_i = 0: [15:8] keeps an old value the inputs then do not give
    const kept = await resolve(uri, `${P}.part`, 25);
    assert.ok(kept && kept.noValue === true && kept.reason === 'notComputable', brief(kept));
  },
  'A port wired from an always_comb whose step is not exact (a function call) stays "no value", never a guess': async () => {
    const uri = await openS();
    const scr = await resolve(uri, `${P}.scr`, 15);
    assert.ok(scr && scr.noValue === true && scr.reason === 'notComputable', brief(scr));
    const fn = await resolve(uri, `${P}.gen_cut[0].u_leaf.fn_i`, 15);
    assert.ok(fn && fn.noValue === true && fn.reason === 'notComputable', brief(fn));
  },
});
