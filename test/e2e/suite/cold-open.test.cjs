// vscode-port: a dump named on the VS Code command line (`code run.fsdb`, README Quickstart) opens
// in the waveform viewer, not in the text editor. VS Code resolves those tabs while the window starts, before the
// extension activates (onStartupFinished), and puts them in its text editor ("binary or unsupported encoding"; a VCD
// as text). Fresh-user check 2026-11-27: FSDB, WCZ and VCD all opened as text on a cold start, 0.1.0 and upstream alike.
// Own invocation (the files go on the launch command line):
//   E2E_OPEN_FILES=@twin:test/e2e/fixtures/counter.vcd tools/linux-test.sh fmt cold-open      (FSDB then WCZ)
//   E2E_OPEN_FILES=test/e2e/fixtures/counter.vcd E2E_FORMAT=vcd tools/linux-test.sh cold-open (VCD)
// Across window sessions of one folder: test/unit/cold-open-session.cjs (a test window never writes its workspace
// storage to disk, so two e2e runs on one E2E_USER_DATA profile cannot show it).
// SPDX-License-Identifier: GPL-3.0-or-later
const { vscode, assert, until, sleep, activate, format } = require('./helpers.cjs');

const files = (process.env.E2E_OPEN_FILES || '').split(',').filter(Boolean);
const same = (u, f) => u && u.scheme === 'file' && u.fsPath === f;
function tabsFor(f) {
  const out = [];
  for (const g of vscode.window.tabGroups.all) {
    for (const t of g.tabs) {
      const i = t.input;
      if (i && same(i.uri, f)) { out.push(i instanceof vscode.TabInputCustom ? `custom:${i.viewType}` : i instanceof vscode.TabInputText ? 'text' : (i.constructor && i.constructor.name) || 'other'); }
    }
  }
  return out;
}

module.exports = {
  'a dump on the command line opens in the waveform viewer (cold start), never as text': async () => {
    if (!files.length) { console.log('NOT RUN cold-open: own invocation, E2E_OPEN_FILES=@twin:test/e2e/fixtures/counter.vcd tools/linux-test.sh fmt cold-open'); return; }
    await activate();
    for (const f of files) {
      const t0 = Date.now();
      const tabs = await until(async () => { const t = tabsFor(f); return t.length && t.every((k) => k === 'custom:vaporview.waveformViewer') ? t : null; },
        `${f} in the waveform viewer only`, 20000, 250).catch(() => tabsFor(f));
      console.log(`  COLD ${format} ${f.split('/').pop()}: tabs ${JSON.stringify(tabs)} after ${Date.now() - t0} ms`);
      assert.deepStrictEqual(tabs, ['custom:vaporview.waveformViewer'], `${f}: one waveform-viewer tab, no text tab: ${JSON.stringify(tabs)}`);
      // the viewer holds the document (opened, not only a tab)
      await until(async () => {
        const d = await vscode.commands.executeCommand('waveformViewer.getOpenDocuments');
        return (Array.isArray(d) ? d : (d && d.documents) || []).map(String).includes(String(vscode.Uri.file(f)));
      }, `${f} open in the viewer`, 30000);
    }
  },
  'after the cold reopen, the user\'s "Reopen Editor With… Text Editor" stays text': async () => {
    if (!files.length) { console.log('NOT RUN cold-open: own invocation (E2E_OPEN_FILES)'); return; }
    await activate();
    for (const f of files) {
      const uri = vscode.Uri.file(f);
      await vscode.commands.executeCommand('vscode.openWith', uri, 'vaporview.waveformViewer', { preview: false });
      await until(async () => { const g = vscode.window.tabGroups.activeTabGroup.activeTab; return g && g.input instanceof vscode.TabInputCustom && same(g.input.uri, f); }, `${f} viewer tab active`, 10000);
      await vscode.commands.executeCommand('workbench.action.reopenTextEditor');
      await until(async () => tabsFor(f).includes('text'), `${f} reopened as text`, 10000, 100);
      const seen = [];
      for (let t = 0; t < 5500; t += 250) { seen.push(tabsFor(f).join('+')); await sleep(250); }
      console.log(`  COLD ${format} ${f.split('/').pop()}: after Reopen With text, tabs over 5.5 s ${JSON.stringify([...new Set(seen)])}`);
      assert.ok(seen.every((x) => x.split('+').includes('text')), `${f}: the user's text tab stays text for 5 s: ${JSON.stringify([...new Set(seen)])}`);
    }
    // the second window session of this profile (E2E_USER_DATA) starts with only its command-line tabs
    await vscode.commands.executeCommand('workbench.action.closeAllEditors');
    await sleep(1500);
  },
};
