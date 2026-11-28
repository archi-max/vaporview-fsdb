// vscode-port: the netlist's own add routes and variables the file holds no values for (FSDB/WCZ
// signalId -1 with a reason; netlist item 'netlistVarUnavailable'):
//  - a single add (vaporview.addVariable on the item: netlist click / inline "+") adds it as a no-value row (it did
//    nothing: filterAddSignalsInNetlist kept only 'netlistVar');
//  - a bulk add (Add All in Scope) skips it, and says how many it skipped (it was silent);
//  - the row's value column reads "no value (<tag>)" (shared noValueTag: never a bare "no value"), the full reason
//    in its title.
// Fixture: cc_cdc_fifo_gray.gate.fsdb / .gate.pl15.wcz in E2E_FSDB_DIR (internal, never committed), as bridge-novalue.
// SPDX-License-Identifier: GPL-3.0-or-later
const fs = require('fs'), path = require('path');
const { vscode, assert, until, open, closeAll, format, query } = require('./helpers.cjs');
const { pageReady } = require('./bridge-helpers.cjs');

const DIR = process.env.E2E_FSDB_DIR || '';
const TAGS = /^no value \((port copy|not in dump|memory|not computable)\)$/;

async function rows(uri) {
  const s = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
  const all = [];
  const walk = (xs) => (xs || []).forEach((x) => { all.push(x); walk(x.children); });
  walk(s && s.displayedSignals);
  return all.filter((x) => x.dataType === 'netlist-variable');
}
const scopeOf = (p) => p.slice(0, p.lastIndexOf('.'));

module.exports = {
  'no-value vars: single netlist add adds the row, bulk Add All in Scope skips and says so (FSDB, then WCZ)': async () => {
    if (format !== 'fsdb' && format !== 'wcz') { console.log(`NOT RUN link-novalue-add: FSDB / WCZ only (E2E_FORMAT=${format}; )`); return; }
    const file = path.join(DIR, format === 'wcz' ? 'cc_cdc_fifo_gray.gate.pl15.wcz' : 'cc_cdc_fifo_gray.gate.fsdb');
    if (!DIR || !fs.existsSync(file)) { console.log(`SKIP link-novalue-add: no ${path.basename(file)} (E2E_FSDB_DIR=${DIR || 'unset'})`); return; }
    await closeAll();
    const uri = String(await open(vscode.Uri.file(file)));
    await pageReady();
    const nl = await vscode.commands.executeCommand('vaporview.e2e.netlist', uri);
    // a scope holding both kinds (for Add All in Scope) and one var without values in it
    const un = nl.vars.filter((v) => v.unavailable);
    const scope = [...new Set(un.map((v) => scopeOf(v.path)))].find((s) => nl.vars.some((v) => !v.unavailable && scopeOf(v.path) === s && v.signalId >= 0));
    assert.ok(scope, `a scope with vars with and without values (${un.length} without)`);
    const inScope = nl.vars.filter((v) => scopeOf(v.path) === scope);
    const target = inScope.find((v) => v.unavailable);
    const items = await vscode.commands.executeCommand('vaporview.e2e.netlistItems', uri, [scope, target.path]);
    assert.ok(items[scope] && items[target.path], 'netlist items: ' + Object.keys(items || {}));

    // (1) bulk: Add All in Scope adds the vars with values, skips the ones without, and says how many it skipped
    await vscode.commands.executeCommand('vaporview.addAllInScopeShallow', items[scope]);
    const withValues = inScope.filter((v) => !v.unavailable && v.contextValue === 'netlistVar').length;
    const r1 = await until(async () => { const r = await rows(uri); return r.length >= Math.min(withValues, 128) ? r : null; }, `Add All in Scope rows (${withValues})`, 20000)
      .catch(async (e) => { throw new Error(`${e.message}: ${JSON.stringify((await rows(uri)).map((r) => r.name))}`); });
    assert.ok(!r1.some((r) => inScope.find((v) => v.unavailable && v.path === r.name)), 'bulk add skips vars without values: ' + JSON.stringify(r1.map((r) => r.name)));
    const skipped = inScope.filter((v) => v.unavailable).length;
    const st = await vscode.commands.executeCommand('vaporview.e2e.wispState', uri);
    const note = ((st && st.messages) || []).find((m) => /without values|no values/i.test(m) && m.includes(String(skipped)));
    assert.ok(note, `bulk add says it skipped ${skipped}: ${JSON.stringify(st && st.messages)}`);

    // (2) single: the netlist's own add on the greyed item adds a no-value row
    await vscode.commands.executeCommand('vaporview.addVariable', items[target.path]);
    await until(async () => (await rows(uri)).some((r) => r.name === target.path), 'a no-value row for ' + target.path + ' (netlist add)', 15000);

    // (3) its value column: "no value (<tag>)", the reason in the title
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 0 });
    const vals = await until(async () => { const v = (await query({ kind: 'texts', selector: '.value-display-item' })).map((s) => s.trim()); return v.length > r1.length ? v : null; }, 'value column');
    const last = vals[vals.length - 1];
    assert.ok(TAGS.test(last), `the no-value row reads "no value (<tag>)": ${JSON.stringify(last)}`);
    console.log(`  NOVALUEADD ${format}: scope ${scope}: bulk added ${r1.length}, skipped ${skipped} ("${note}"); single add ${target.path} -> "${last}" (${target.unavailable.reason})`);
    await closeAll();
  },
};
