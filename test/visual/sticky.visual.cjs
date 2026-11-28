// vscode-port: red repro for the sticky-scroll inline-values race. The Mac dbg-step shot showed a
// different inline value in the sticky-scroll header between runs (the header is a copy of the scope lines drawn by
// VS Code's sticky widget). Linux never showed a header (its window is tall enough for the whole file), so this
// scenario scrolls the SV editor so that line 44 is on top: the header then holds `module dbg_top;`,
// `always_ff @(posedge clk) begin` and `case (phase[1:0])`, which carry inline values under debug.inlineValues=all.
// Per step (the stop reveals the paused line 1, so line 44 is put back on top each time): the header's scope lines must
// carry painted values once the scroll settles, and the painted rows and the screen 250 ms and 2 s after the scroll must
// be identical (a result that depends on repaint timing is the race). Sticky scroll is on only in this scenario.
// No baseline shots; with E2E_FILTER=sticky it also saves sticky-<step>.png for review.
const t = require('../e2e/suite/helpers.cjs');
const { vscode, assert, until, query, sleep } = t;
const D = require('../e2e/suite/dbg-helpers.cjs');
const crypto = require('crypto');

const ROWS = ['dbg_top.clk', 'dbg_top.c0', 'dbg_top.c1', 'dbg_top.instr'];
const STEPS = Number(process.env.E2E_STICKY_STEPS || 4);
const TOP = Number(process.env.E2E_STICKY_TOP || 44) - 1; // 0-based line put at the top of the editor
const MODE = process.env.E2E_STICKY_MODE || 'all';
const HEADER = [37, 39]; // the sticky header's scope lines with signals when line 44 is on top (always_ff, case; module dbg_top has none)
const step = () => D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'));

// The visual settings file sets editor.stickyScroll.enabled false; restoring with `undefined` would delete that user
// setting and leave VS Code's default (true) on for every later scenario (trace-editor / driver-highlight scrolled
// differently in the 0.1.1 sweep). So each value set here is put back to what it was.
const saved = [];
let STICKY_BEFORE;
async function setCfg(section, key, value) {
  const c = vscode.workspace.getConfiguration(section);
  saved.push([section, key, (c.inspect(key) || {}).globalValue]);
  await c.update(key, value, vscode.ConfigurationTarget.Global);
}
async function restoreCfg() {
  while (saved.length) { const [section, key, v] = saved.pop(); await vscode.workspace.getConfiguration(section).update(key, v, vscode.ConfigurationTarget.Global); }
}
async function top(ed, line) {
  ed.revealRange(new vscode.Range(line, 0, line, 0), vscode.TextEditorRevealType.AtTop);
  await until(async () => (ed.visibleRanges[0] || {}).start && ed.visibleRanges[0].start.line === line ? true : null, `editor top line ${line + 1}`, 5000).catch(() => {});
}

module.exports = {
  'sticky: the sticky-scroll header lines carry inline values, the same 250 ms and 2 s after a scroll ': async () => {
    const fails = [];
    STICKY_BEFORE = vscode.workspace.getConfiguration('editor').get('stickyScroll.enabled');
    const review = /sticky/.test(process.env.E2E_FILTER || '');
    const paintedLines = async () => {
      const p = (await D.e2e({ kind: 'inlinePainted' })) || {};
      return ((p.rows || {})[String(D.SV())] || []).map((x) => `${x.line + 1}:${x.text}`).sort();
    };
    const screen = async () => crypto.createHash('sha1').update(Buffer.from((await t.grab()).rgba)).digest('hex').slice(0, 12);
    try {
      await setCfg('editor', 'stickyScroll.enabled', true);
      await setCfg('vaporview.debug', 'inlineValues', MODE);
      const { uri } = await D.start();
      for (const p of ROWS) { await vscode.commands.executeCommand('waveformViewer.addVariable', { uri, instancePath: p }); }
      await until(async () => (await query({ kind: 'texts', selector: '.waveform-label' })).length >= ROWS.length, 'debug rows');
      const ed = await vscode.window.showTextDocument(D.SV(), { preview: false, viewColumn: vscode.ViewColumn.Beside });
      await t.pinWindow(); await t.hover(1300, 12);
      for (let i = 1; i <= STEPS; i++) {
        const r = await step();
        await D.markerAt(uri, r.s.time);
        await vscode.commands.executeCommand('workbench.action.focusSecondEditorGroup');
        await vscode.commands.executeCommand('notifications.clearAll');
        const t0 = Date.now(); await top(ed, TOP);
        while (Date.now() - t0 < 250) { await sleep(20); }
        const p1 = await paintedLines(); const s1 = await screen();
        while (Date.now() - t0 < 2000) { await sleep(50); }
        const p2 = await paintedLines(); const s2 = await screen();
        const lines = p2.map((x) => Number(x.split(':')[0]));
        const missing = HEADER.filter((h) => !lines.includes(h));
        const vr = ed.visibleRanges[0];
        console.log(`STICKY step ${i} t=${r.s.time} visible ${vr.start.line + 1}-${vr.end.line + 1} header-missing [${missing}] painted-same ${JSON.stringify(p1) === JSON.stringify(p2)} screen ${s1}/${s2}`);
        if (missing.length) { fails.push(`step ${i}: header lines ${missing} have no inline value`); }
        if (JSON.stringify(p1) !== JSON.stringify(p2)) { fails.push(`step ${i}: painted rows differ 250 ms vs 2 s`); }
        if (s1 !== s2) { fails.push(`step ${i}: screen differs 250 ms vs 2 s`); }
        if (review) { await t.screenshot(`sticky-${i}`, { settle: 300, view: [0, 100], noPin: true, idle: false }); }
      }
    } finally {
      console.log(`STICKY SUMMARY ${fails.length ? 'RED' : 'GREEN'} ${fails.length} (mode ${MODE}, top ${TOP + 1}, ${STEPS} steps)`);
      await D.stopAll();
      await restoreCfg();
      assert.strictEqual(vscode.workspace.getConfiguration('editor').get('stickyScroll.enabled'), STICKY_BEFORE, 'sticky scroll restored');
    }
    assert.deepStrictEqual(fails, []);
  },
};
