// vscode-port: quick stepping on the big demo design (E2E_DEMO_BIG, CVA6 FSDB).
// Two steps back to back: the first stop's driver-bar read (every var of the stopped instance, at two times) is still
// running when the second stop comes. Measured for the second stop: its stopped-line values painted (the inline reads
// of the stop, from the engine read log) and its bar reads done; and the names the first stop's bars read. n pairs.
// SPDX-License-Identifier: GPL-3.0-or-later
const fs = require('fs'), path = require('path');
const { vscode, assert, until } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');
const w = require('./wisp-common.cjs');

const DIR = process.env.E2E_DEMO_BIG || '';
const SIG = process.env.E2E_DEMO_SIG || 'ariane_tb.dut.i_ariane.i_cva6.pc_id_ex';
const SRC = process.env.E2E_DEMO_SRC || 'cva6/core/cva6.sv';
const PAIRS = Number(process.env.E2E_HOL_PAIRS || 3);
const LEAF = SIG.split('.').pop();
const step = (what) => D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'), what, 120000);
const log = async () => (await D.e2e({ kind: 'readLog' })) || [];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function settled(ms = 180000) { // every read in the log done
  await until(async () => (await log()).every((e) => e.ms >= 0) || null, 'reads done', ms, 200);
}

function onFile(name) {
  return async () => {
    const f = path.join(DIR, name);
    assert.ok(fs.existsSync(f), 'no ' + f);
    assert.ok(await w.useHelper('demo ' + name), 'wisp-helper');
    const cfg = vscode.workspace.getConfiguration('vaporview'), G = vscode.ConfigurationTarget.Global;
    await cfg.update('wisp.outsideWrites', 'none', G);
    const uri = vscode.Uri.file(f), u = String(uri);
    await vscode.commands.executeCommand('vscode.openWith', uri, 'vaporview.waveformViewer');
    await until(async () => { const s = await w.wispState(u); return s && s.source ? s : null; }, 'wisp state', 300000, 100);
    await D.start({}, uri);
    vscode.debug.addBreakpoints([new vscode.FunctionBreakpoint(`${SIG} changes`)]);
    await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.continue'), 'break', 300000);
    vscode.debug.removeBreakpoints(vscode.debug.breakpoints);
    const src = vscode.Uri.file(path.join(DIR, SRC));
    await vscode.window.showTextDocument(src, { viewColumn: vscode.ViewColumn.Beside, preserveFocus: true });
    const srcText = (await vscode.workspace.openTextDocument(src)).getText().split('\n');
    const atLine = srcText.findIndex((l) => new RegExp('\\b' + LEAF + '\\b').test(l));
    const ed = vscode.window.visibleTextEditors.find((e) => String(e.document.uri) === String(src));
    if (ed && atLine >= 0) { ed.selection = new vscode.Selection(atLine, 0, atLine, 0); }
    await step('warm-up stop'); await settled();
    const rows = [];
    for (let p = 0; p < PAIRS; p++) {
      await settled();
      await D.e2e({ kind: 'readsReset' });
      const a = await step('stop A');
      const tB = Date.now();                                  // step B issued: the origin for stop B's numbers
      const b = await step('stop B');                         // at once: stop A's bar reads are running
      const sA = a.s.time, sB = b.s.time;
      await settled();
      const L = (await log()).filter((e) => e.at >= tB - 5);
      const end = (xs) => (xs.length ? Math.max(...xs.map((e) => e.at + e.ms)) - tB : null);
      const inlineB = L.filter((e) => /inlineValues/.test(e.caller) && e.t === sB);
      const bars = L.filter((e) => /changedIn/.test(e.caller));
      console.log(`  DIAGNOSTIC hol reads pair ${p + 1} (sA ${sA}, sB ${sB}): ` + L.map((e) => `${e.caller}:t${e.t}:n${e.n}:${e.ms}ms@+${e.at - tB}`).join(' | '));
      rows.push({ pair: p + 1, sA, sB, stopBPaintMs: end(inlineB), allBarsDoneMs: end(bars), barNamesAfterB: bars.reduce((x, e) => x + e.n, 0), inlineReadsB: inlineB.length, stepMs: Date.now() - tB });
    }
    for (const r of rows) {
      console.log(`  DIAGNOSTIC hol ${name} pair ${r.pair}: t ${r.sA}->${r.sB}: stop B stopped-line paint ${r.stopBPaintMs} ms (${r.inlineReadsB} reads), all bar reads done ${r.allBarsDoneMs} ms, bar names read after step B ${r.barNamesAfterB}`);
    }
    assert.ok(rows.some((r) => r.stopBPaintMs !== null), 'no inline read logged for any stop B: ' + JSON.stringify(rows));
  };
}

const dumps = DIR && fs.existsSync(DIR) ? fs.readdirSync(DIR).filter((f) => /\.fsdb$/.test(f)).sort() : [];
module.exports = DIR ? D.suite(Object.fromEntries(dumps.map((f) => [`demo big hol ${f}: back-to-back steps`, onFile(f)]))) : {};
