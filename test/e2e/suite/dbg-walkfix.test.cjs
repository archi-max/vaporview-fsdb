// vscode-port (from a fresh-user walkthrough of Debug mode). FSDB then WCZ (E2E_FORMAT).
// 1. Alt+F7 (line breakpoint in any instance) after "Remove All Breakpoints" did nothing: the toggle remembered the line
//    as marked, so the next press removed a breakpoint that was no longer there.
// 2. Evaluate of a known signal with no value: hover showed nothing ("error"), watch / repl said "has no value" without
//    the reason. Now the hover shows "no value (reason)" and watch / repl "cannot evaluate: <path> has no value
//    (reason)"; a name that is not a signal stays silent in the hover. With no design set up the reason says so and
//    points at Set up tracing, instead of "the design model could not evaluate it"; a background read never shows the
//    "Choose the design first" warning mid-session.
// 3. After a signal breakpoint's stop VS Code focused no frame (Call Stack without a selected row; Locals / Watch "not
//    available" until a click), unlike a step's stop.
const path = require('path');
const { vscode, assert, until } = require('./helpers.cjs');
const fmt = require('./helpers.cjs').format;
const D = require('./dbg-helpers.cjs');

const ev = (expression, context) => D.custom('evaluate', { expression, frameId: 1, context }).then((r) => ({ ok: true, result: r.result }), (e) => ({ ok: false, message: String(e && e.message || e) }));
const cont = () => D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.continue'), 'stop after continue');
async function verified(command, n) {
  return until(async () => {
    const r = [...D.sent].reverse().find((m) => m.type === 'response' && m.command === command);
    return r && r.body.breakpoints.length === n && r.body.breakpoints.every((b) => b.verified) ? r.body.breakpoints : null;
  }, `${command} verified x${n}`);
}
/** The frame VS Code focuses (Call Stack's selected row): the top frame of the active session, or why not. */
function focused() {
  const it = vscode.debug.activeStackItem, s = vscode.debug.activeDebugSession;
  return it && s && it.session && it.session.id === s.id && typeof it.frameId === 'number' ? { frameId: it.frameId } : { none: it ? Object.keys(it).join(',') : 'undefined' };
}
const lineBps = (uri, line) => vscode.debug.breakpoints.filter((b) => b instanceof vscode.SourceBreakpoint && b.location.uri.toString() === uri && b.location.range.start.line === line);

module.exports = D.suite({
  'dbg walkthrough: Alt+F7 after Remove All Breakpoints adds the any-instance breakpoint again': async () => {
    const uri = String(D.SV());
    const line = 15;
    vscode.debug.removeBreakpoints(vscode.debug.breakpoints);
    const first = await vscode.commands.executeCommand('vaporview.debugger.toggleLineBreakpointAnyInstance', { uri, line });
    assert.strictEqual(first, true, 'the first press adds it');
    assert.strictEqual(lineBps(uri, line).length, 1, 'one breakpoint after the first press');
    vscode.debug.removeBreakpoints(vscode.debug.breakpoints); // (Remove All Breakpoints)
    await new Promise((r) => setTimeout(r, 300));
    assert.strictEqual(lineBps(uri, line).length, 0, 'none after Remove All');
    const second = await vscode.commands.executeCommand('vaporview.debugger.toggleLineBreakpointAnyInstance', { uri, line });
    console.log(`  DIAGNOSTIC walkfix Alt+F7: first ${first}, second ${second}, breakpoints after ${lineBps(uri, line).length}`);
    assert.strictEqual(second, true, 'the press after Remove All adds it again');
    assert.strictEqual(lineBps(uri, line).length, 1, 'one breakpoint after the second press');
    const third = await vscode.commands.executeCommand('vaporview.debugger.toggleLineBreakpointAnyInstance', { uri, line });
    assert.strictEqual(third, false, 'the next press removes it');
    assert.strictEqual(lineBps(uri, line).length, 0, 'none after the third press');
  },

  'dbg walkthrough: evaluate of a signal with no value gives the reason (hover, watch, repl); a non-signal hover stays silent; no design says so': async () => {
    if (fmt === 'vcd') { console.log('NOT RUN dbg-walkfix evaluate: FSDB / WCZ only (the VCD dumps every port copy)'); return; }
    // (no design set up: the e2e workspace has none for dbg/). Count warnings the session shows: a background read
    // must not ask for the design (the e2e host skips the dialog itself, so the offer is counted too)
    await vscode.commands.executeCommand('vaporview.e2e.traceReset');
    const warn0 = vscode.window.showWarningMessage; let warnings = 0;
    try { vscode.window.showWarningMessage = (...a) => { warnings++; return warn0.apply(vscode.window, a); }; } catch { /* (read-only API object: the offer check below still holds) */ }
    try {
    await D.start({}, 'dbg/dbg.vcd', { outsideWrites: 'unset' });
    let p = null;
    for (const c of ['dbg_top.u0.wrap', 'dbg_top.u0.next', 'dbg_top.u1.en', 'dbg_top.w0', 'dbg_top.u1.wrap']) { if (!(await D.e2e({ kind: 'dumpHas', path: c }))) { p = c; break; } }
    if (!p) { console.log(`SKIP dbg-walkfix evaluate: every candidate port copy is in the ${fmt} dump`); return; }
    const hover = await ev(p, 'hover'), watch = await ev(p, 'watch'), repl = await ev(p, 'repl');
    const nosuch = await ev('nosuch_sig', 'hover'), kw = await ev('posedge', 'hover');
    console.log(`  DIAGNOSTIC walkfix evaluate ${fmt} ${p}: hover ${JSON.stringify(hover)} watch ${JSON.stringify(watch)} repl ${JSON.stringify(repl)} nosuch ${JSON.stringify(nosuch)} keyword ${JSON.stringify(kw)}`);
    const reason = /no value \((not in the dump|not computable: .+)\)/;
    assert.ok(hover.ok && reason.test(hover.result), 'hover of a known signal with no value shows "no value (reason)": ' + JSON.stringify(hover));
    for (const [what, r] of [['watch', watch], ['repl', repl]]) {
      assert.ok(!r.ok, `${what} is an error`);
      assert.match(r.message, new RegExp(`^cannot evaluate: ${p.replace(/\./g, '\\.')} has no value \\((not in the dump|not computable: .+)\\)$`), `${what} carries the reason`);
    }
    // no design set up: the reason names it and points at Set up tracing (never "the design model could not evaluate it")
    for (const t of [hover.result, watch.message, repl.message]) {
      assert.ok(!/the design model could not evaluate it/.test(t), 'no design is not a model failure: ' + t);
      if (/not computable/.test(t)) { assert.match(t, /no design is set up.*Set up tracing/, t); }
    }
    // a name that is not a signal: the hover stays silent (an error without text), as before
    for (const [what, r] of [['unknown name', nosuch], ['keyword', kw]]) {
      assert.ok(!r.ok, `${what} hover fails`);
      assert.ok(!/no value|cannot evaluate/.test(r.message), `${what} hover is silent: ${r.message}`);
    }
    const offer = ((await vscode.commands.executeCommand('vaporview.e2e.traceState')) || {}).noDesignOffer;
    console.log(`  DIAGNOSTIC walkfix no-design session: warnings ${warnings}, design offer ${JSON.stringify(offer)}`);
    assert.strictEqual(warnings, 0, 'no warning during a no-design Debug session');
    assert.strictEqual(offer, null, 'no "Choose the design first" offer from a background read');
    } finally { try { vscode.window.showWarningMessage = warn0; } catch { /* */ } }
  },

  'dbg walkthrough: after a signal breakpoint stop VS Code focuses the top frame (as after a step), with and without a design': async () => {
    const cfg = vscode.workspace.getConfiguration('vaporview'), G = vscode.ConfigurationTarget.Global;
    const sv = D.SV().fsPath;
    for (const design of [true, false]) {
      await cfg.update('trace.designArgs', design ? [path.basename(sv), '--top', 'dbg_top'] : undefined, G);
      await cfg.update('trace.designRoot', design ? path.dirname(sv) : undefined, G);
      await vscode.commands.executeCommand('vaporview.e2e.traceReset');
      try {
        await D.start();
        await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'), 'step');
        const afterStep = await until(async () => focused().frameId !== undefined ? focused() : null, 'a focused frame after a step', 10000).catch(() => focused());
        vscode.debug.addBreakpoints([new vscode.FunctionBreakpoint('dbg_top.u1.cnt changes', true)]);
        await verified('setFunctionBreakpoints', 1);
        const r = await cont();
        assert.strictEqual(r.ev.body.reason, 'breakpoint');
        await until(async () => { const w = await D.e2e({ kind: 'stopLocation' }); return w && w.loc !== undefined ? w : null; }, 'stop location answered', 60000);
        await new Promise((res) => setTimeout(res, 1500)); // (the frame's late source: any refresh it causes)
        const afterBp = focused();
        const w = await D.custom('evaluate', { expression: 'dbg_top.u1.cnt', frameId: afterBp.frameId, context: 'watch' }).then((x) => x.result, (e) => 'ERR ' + e.message);
        console.log(`  DIAGNOSTIC walkfix focus (design ${design}): after step ${JSON.stringify(afterStep)}, after breakpoint ${JSON.stringify(afterBp)}, watch ${w}`);
        assert.ok(afterStep.frameId !== undefined, 'a step focuses the frame: ' + JSON.stringify(afterStep));
        assert.ok(afterBp.frameId !== undefined, 'a breakpoint stop focuses the top frame: ' + JSON.stringify(afterBp));
        assert.ok(/^\d+'h/.test(w), 'the watch evaluates in the focused frame without a click: ' + w);
      } finally {
        await D.stopAll();
        vscode.debug.removeBreakpoints(vscode.debug.breakpoints);
        await cfg.update('trace.designArgs', undefined, G);
        await cfg.update('trace.designRoot', undefined, G);
        await vscode.commands.executeCommand('vaporview.e2e.traceReset');
      }
    }
  },
});
