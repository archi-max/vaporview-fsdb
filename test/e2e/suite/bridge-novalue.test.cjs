// vscode-port: a declared variable the file holds no values for (FSDB/WCZ: signalId -1 with a
// reason, e.g. a port copy whose values are not linked while outsideWrites is unknown) is addable. Its row says
// "no value (<reason>)" across the waveform and "no value" in the value column; it is never drawn or read as x, and no
// signal data is requested for it. Fixture: cc_cdc_fifo_gray.gate.fsdb / .gate.pl15.wcz in E2E_FSDB_DIR (internal, never committed).
// SPDX-License-Identifier: GPL-3.0-or-later
const fs = require('fs'), path = require('path');
const { vscode, assert, until, open, closeAll, format, query } = require('./helpers.cjs');
const { page, pageReady } = require('./bridge-helpers.cjs');

const DIR = process.env.E2E_FSDB_DIR || '';

async function rows(uri) {
  const s = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
  const all = [];
  const walk = (xs) => (xs || []).forEach((x) => { all.push(x); walk(x.children); });
  walk(s && s.displayedSignals);
  return all.filter((x) => x.dataType === 'netlist-variable');
}

module.exports = {
  'a variable with no values adds as a "no value (<reason>)" row, never x (FSDB, then WCZ)': async () => {
    if (format === 'vcd') { console.log('SKIP no-value rows: FSDB/WCZ only (E2E_FORMAT=vcd)'); return; }
    // WCZ: the pl15 conversion keeps the port copies as declared-without-values (the plain .wcz computes them)
    const file = path.join(DIR, format === 'wcz' ? 'cc_cdc_fifo_gray.gate.pl15.wcz' : 'cc_cdc_fifo_gray.gate.fsdb');
    if (!DIR || !fs.existsSync(file)) { console.log(`SKIP no-value rows: no ${path.basename(file)} (E2E_FSDB_DIR=${DIR || 'unset'})`); return; }
    await closeAll();
    const uri = String(await open(vscode.Uri.file(file)));
    await pageReady();
    const nl = await vscode.commands.executeCommand('vaporview.e2e.netlist', uri);
    const un = nl.vars.filter((v) => v.unavailable);
    const ok = nl.vars.find((v) => !v.unavailable && v.signalId >= 0 && v.width > 1);
    assert.ok(un.length > 0 && ok, `the fixture declares vars without values (${un.length}) and one with values`);
    const target = un[0];
    // one stored row first, then the no-value row by path (the palette / API route)
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri, instancePath: ok.path });
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri, instancePath: target.path });
    await until(async () => (await rows(uri)).some((r) => r.name === target.path), 'a row for ' + target.path, 15000);
    const r = (await rows(uri)).find((x) => x.name === target.path);
    // the value column: "no value", never a 4-state x
    const end = Number((await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri })).timeEnd) || 0;
    for (const t of [0, Math.floor(end / 2)]) {
      await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: t });
      const vals = await until(async () => { const v = (await query({ kind: 'texts', selector: '.value-display-item' })).map((s) => s.trim()); return v.length >= 2 ? v : null; }, 'value column');
      // (the shared tag, never a bare "no value")
      assert.ok(/^no value \((port copy|not in dump|memory|not computable)\)$/.test(vals[1]), `the no-value row's value at ${t} is "no value (<tag>)", never x: ${JSON.stringify(vals)}`);
    }
    // the page row knows its reason and draws it; no data was asked for its (missing) signal id
    const pr = await page((cmux, a) => {
      return window.__vaporviewRowState ? window.__vaporviewRowState(a.netlistId) : null;
    }, { netlistId: r.netlistId });
    assert.ok(pr && pr.noValue && pr.noValue.includes(target.unavailable.reason), 'the row carries its reason: ' + JSON.stringify(pr));
    assert.strictEqual(pr.drawnText, 'no value (' + target.unavailable.reason + ')', 'drawn across the row');
    assert.strictEqual(pr.requested, false, 'no signal data requested for it');
    console.log(`  ${format}: ${target.path} added as "no value (${target.unavailable.reason})"; ${un.length} vars without values`);
    await closeAll();
  },
};
