// vscode-port: cva6-debug scenario, as it runs it (test/visual/readme.visual.cjs cva6Find):
// the workspace E2E_WORKSPACE (cva6-coremark.fsdb, cva6.f, cva6/...), outsideWrites none, cva6.f as the source link's
// build file (slang-server), a source-line breakpoint on issue_read_operands.sv `alu_valid_n[i] = 1'b1;` and continue
// right away. Reports what the breakpoint watches, when it was answered, and the stop (DIAGNOSTIC). Without
// E2E_DEMO_LINE_DUMP: no test.
// SPDX-License-Identifier: GPL-3.0-or-later
const path = require('path');
const { vscode, assert, until } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');

const DUMP = process.env.E2E_DEMO_LINE_DUMP || '';
const SRC = process.env.E2E_DEMO_LINE_SRC || 'cva6/core/issue_read_operands.sv';
const RE = /alu_valid_n\[i\] = 1'b1;/;
const ms = (t0) => Date.now() - t0;

module.exports = D.suite(DUMP ? {
  'demo line bp (CVA6 debug scenario): stops or says why': async () => {
    const ws = vscode.workspace.workspaceFolders[0].uri.fsPath;
    const file = (rel) => vscode.Uri.file(path.join(ws, rel));
    await vscode.workspace.getConfiguration('vaporview.wisp').update('outsideWrites', process.env.E2E_DEMO_LINE_OW === 'unset' ? undefined : 'none', vscode.ConfigurationTarget.Workspace); // (E2E_DEMO_LINE_OW=unset: the default)
    if (process.env.E2E_DEMO_LINE_SLANG !== '0') { await vscode.commands.executeCommand('vaporview.sourceLink.useAsBuildFile', file('cva6.f')); }
    const doc = await vscode.workspace.openTextDocument(file(SRC));
    let ln = -1; for (let i = 0; i < doc.lineCount; i++) { if (RE.test(doc.lineAt(i).text)) { ln = i; break; } }
    let t0 = Date.now();
    await D.start({}, file(DUMP));
    const tStart = ms(t0);
    const n0 = D.sent.length;
    await D.e2e({ kind: 'readsReset' }); // (0.1.1 first-touch measure: what the first stop reads)
    t0 = Date.now();
    vscode.debug.addBreakpoints([new vscode.SourceBreakpoint(new vscode.Location(doc.uri, new vscode.Position(ln, 0)), true)]);
    const nS = D.stops().length;
    // as a user does: continue right away, without waiting for the breakpoint to be answered
    await vscode.commands.executeCommand('workbench.action.debug.continue');
    const bp = await until(async () => { const m = D.sent.slice(n0).reverse().find((x) => x.type === 'response' && x.command === 'setBreakpoints' && x.body && x.body.breakpoints && x.body.breakpoints.length === 1); return m ? { b: m.body.breakpoints[0], at: ms(t0) } : null; }, 'line bp answered', 300000, 100).catch(() => null);
    const ev = await until(async () => D.stops()[nS], 'stop', 120000, 200).catch(() => null);
    const tStop = ms(t0);
    // 0.1.1 (lead 09:07Z): the first stop's read set: signals and time until the stopped line's values are painted
    if (ev) {
      const tp = Date.now();
      const painted = await until(async () => { const p = await D.e2e({ kind: 'inlinePainted' }); const rows = p && p.rows ? Object.entries(p.rows).filter(([u]) => u.endsWith(path.basename(SRC))) : []; return rows.length && rows.some(([, r]) => (r || []).length) ? rows : null; }, 'inline painted', 180000, 100).catch(() => null);
      const tPaint = ms(tp);
      const log = (await D.e2e({ kind: 'readLog' })) || [];
      const by = {}; for (const r of log) { const k = r.caller || '?'; by[k] = by[k] || { reads: 0, signals: 0, ms: 0 }; by[k].reads++; by[k].signals += r.n; by[k].ms += r.ms; }
      const notes = await D.e2e({ kind: 'readingNotes' });
      const reads = await D.e2e({ kind: 'reads' });
      // then Locals (VS Code's scopes + variables for the stopped frame) and inline values on every line ('all'), each
      // with its own read log (what a user with the Variables view open, or inlineValues all, waits for)
      const sumLog = (l) => ({ reads: l.length, signals: l.reduce((a, r) => a + r.n, 0), ms: l.reduce((a, r) => a + Math.max(0, r.ms), 0) });
      const ds = vscode.debug.activeDebugSession;
      let locals = null, all = null;
      try {
        await D.e2e({ kind: 'readsReset' });
        const tl = Date.now();
        const sc = await ds.customRequest('scopes', { frameId: 1 });
        const ref = sc && sc.scopes && sc.scopes[0] && sc.scopes[0].variablesReference;
        const vars = ref ? await ds.customRequest('variables', { variablesReference: ref }) : null;
        const wall = ms(tl);
        const ll = (await D.e2e({ kind: 'readLog' })) || [];
        locals = { scope: sc && sc.scopes && sc.scopes[0] && sc.scopes[0].name, vars: vars && vars.variables ? vars.variables.length : null, ...sumLog(ll), wall, log: ll, noValue: vars && vars.variables ? vars.variables.filter((v) => /no value/.test(String(v.value))).length : null, sample: vars && vars.variables ? vars.variables.slice(0, 6).map((v) => `${v.name}=${v.value}`) : null };
        // and the same request again (warm)
        const tw = Date.now(); await ds.customRequest('variables', { variablesReference: ref }); locals.warm = ms(tw);
      } catch (e) { locals = { error: String(e && e.message || e) }; }
      try {
        await D.e2e({ kind: 'readsReset' });
        const srcDoc = await vscode.workspace.openTextDocument(file(SRC));
        const ta = Date.now();
        const vals = await D.e2e({ kind: 'inline', uri: String(srcDoc.uri), first: 0, last: srcDoc.lineCount });
        all = { ms: ms(ta), lines: (vals || []).length, ...sumLog((await D.e2e({ kind: 'readLog' })) || []) };
      } catch (e) { all = { error: String(e && e.message || e) }; }
      console.log(`  DIAGNOSTIC demo-line first-stop Locals: ${JSON.stringify(locals)}; inline every line of ${path.basename(SRC)}: ${JSON.stringify(all)}`);
      console.log(`  DIAGNOSTIC demo-line first-stop reads: painted ${painted ? 'yes' : 'NO'} ${tPaint} ms after the stop event; ${log.length} reads, ${log.reduce((a, r) => a + r.n, 0)} signal reads, distinct ids ${reads ? reads.length : '?'}; by caller ${JSON.stringify(by)}; reading notes ${JSON.stringify(notes)}; log ${JSON.stringify(log.slice(0, 40))}`);
    }
    const evs = D.sent.slice(n0).filter((m) => m.type === 'event' && (m.event === 'continued' || m.event === 'output')).map((m) => m.event === 'output' ? m.body.output.trim().slice(0, 120) : 'continued').join(' | ');
    const s = await D.session();
    const note = await D.e2e({ kind: 'searchNote' });
    console.log(`  DIAGNOSTIC demo-line ${DUMP}:${ln + 1}: start ${tStart} ms; bp ${bp ? `answered at ${bp.at} ms, verified ${bp.b.verified} (${String(bp.b.message || '').slice(0, 300)})` : 'NOT answered in 300 s'}; ` +
      `${ev ? `stop ${ev.body.reason} "${ev.body.description || ''}" at ${s && s.time} after ${tStop} ms` : `NO STOP in ${tStop} ms (playing ${s && s.playing}, at ${s && s.time}; note "${note}")`}; events: ${evs.slice(0, 600)}`);
    // after the stop the waveform tab showed the dirty dot, and its group
    // showed the empty editor while the source took the other group
    await new Promise((r) => setTimeout(r, 2000));
    const groups = vscode.window.tabGroups.all.map((g) => ({ col: g.viewColumn, active: g.isActive, tabs: g.tabs.map((t) => ({ label: t.label, dirty: t.isDirty, active: t.isActive, kind: t.input && t.input.viewType ? t.input.viewType : (t.input && t.input.uri ? 'text' : typeof t.input) })) }));
    console.log(`  DIAGNOSTIC demo-line groups after stop: ${JSON.stringify(groups)}`);
    const wave = groups.flatMap((g) => g.tabs.map((t) => ({ ...t, col: g.col }))).filter((t) => t.label === path.basename(DUMP));
    vscode.debug.removeBreakpoints(vscode.debug.breakpoints);
    await D.stopAll();
    await vscode.workspace.getConfiguration('vaporview.wisp').update('outsideWrites', undefined, vscode.ConfigurationTarget.Workspace);
    // it stops at the line, or says the breakpoint is not resolved yet; never a silent run (play) without it
    assert.ok(ev && (ev.body.reason === 'breakpoint' || /isn't resolved yet/.test(String(ev.body.description || ''))), 'stop or say why: ' + JSON.stringify(ev && ev.body));
    assert.ok(wave.length && wave.every((t) => !t.dirty), 'the waveform tab is not dirty after the stop: ' + JSON.stringify(wave));
    assert.ok(wave.some((t) => t.active), 'the waveform tab is visible (active in its group) after the stop: ' + JSON.stringify(groups));
    assert.ok(groups.some((g) => g.tabs.some((t) => t.label === path.basename(SRC) && t.active)), 'the stopped line\'s source is visible too: ' + JSON.stringify(groups));
  },
} : {});
