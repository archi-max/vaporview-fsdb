// vscode-port: a marker set through the API while the viewer is still loading is applied once the
// viewer is ready, not dropped. Red before the fix: waveformViewer.setMarker right after the open posted to the last
// active webview (or none) and checked the time against metadata not loaded yet, so the marker never moved.
const path = require('path');
const { vscode, assert, until, open, query, root, closeAll, twin } = require('./helpers.cjs');
const view = () => query({ kind: 'view' }).catch(() => null);

module.exports = {
  'setMarker right after the open, before the viewer is ready, moves the marker once it is': async () => {
    await closeAll();
    const uri = String(await open(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/a.vcd'))));
    // no wait for the webview: the call races the load, as a script or another extension that opens a dump does
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 60 });
    const v = await until(async () => { const x = await view(); return x && x.marker === 60 ? x : null; }, 'marker 60 after the load', 20000).catch(() => null);
    assert.ok(v, 'marker set during the load was dropped: view ' + JSON.stringify(await view()));
  },
  // Red on rc3 (Mac VCD replay R5): vscode.openWith resolves before the document is in the collection, so the
  // uri was "not found" and the marker dropped. This is the 0.1.1 known issue.
  'setMarker right after vscode.openWith (fresh viewer) moves the marker once it loads': async () => {
    await closeAll();
    const u = twin(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/a.vcd')));
    await vscode.commands.executeCommand('vscode.openWith', u, 'vaporview.waveformViewer');
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri: String(u), time: 60 });
    const v = await until(async () => { const x = await view(); return x && x.marker === 60 ? x : null; }, 'marker 60', 20000).catch(() => null);
    assert.ok(v, 'marker set right after openWith was dropped: view ' + JSON.stringify(await view()));
  },
  // Red on rc3 (replay R1): the call races the open command itself (not awaited), before openCustomDocument runs.
  'setMarker sent with the open command, not after it, moves the marker once the viewer loads': async () => {
    await closeAll();
    const u = twin(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/a.vcd')));
    const t0 = Date.now();
    const opening = vscode.commands.executeCommand('vaporview.openFile', { uri: u });
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri: String(u), time: 60 });
    const tCmd = Date.now() - t0;
    await opening;
    const tOpen = Date.now() - t0;
    const v = await until(async () => { const x = await view(); return x && x.marker === 60 ? x : null; }, 'marker 60', 20000).catch(() => null);
    console.log('LAND R1 setMarker-returned=' + tCmd + 'ms open-returned=' + tOpen + 'ms marker60=' + (v ? (Date.now() - t0) + 'ms' : 'never (20 s)'));
    assert.ok(v, 'marker set with the open command was dropped: view ' + JSON.stringify(await view()));
  },
  // 0.1.0 walkthrough, case A (Linux test host FSDB/WCZ, public 0.1.0): openWith; getOpenDocuments lists it;
  // addVariable; setMarker 105 at once; getViewerState.markerTime stayed null for 10 s (debugger entry stop at 5).
  'walkthrough A: openWith, listed, addVariable, then setMarker 105: getViewerState reports 105': async () => {
    await closeAll();
    const u = twin(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/dbg/dbg.vcd')));
    const U = String(u);
    await vscode.commands.executeCommand('vscode.openWith', u, 'vaporview.waveformViewer');
    await until(async () => {
      const d = await vscode.commands.executeCommand('waveformViewer.getOpenDocuments');
      return (Array.isArray(d) ? d : (d && d.documents) || []).some((x) => String(x) === U);
    }, 'listed', 60000);
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri: U, instancePath: 'dbg_top.u0.cnt' });
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri: U, time: 105 });
    const markerOf = async () => { const v = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri: U }); return v ? v.markerTime : undefined; };
    const ok = await until(async () => (await markerOf()) === 105, 'markerTime 105', 10000).then(() => true, () => false);
    assert.ok(ok, 'getViewerState.markerTime after 10 s: ' + JSON.stringify(await markerOf()));
  },
  // Deterministic red: with h active, setMarker {uri: a} posted to the last active webview (h's; h ends at 60, so 60
  // is in bounds there) and checked bounds against h's metadata. The marker landed in the wrong viewer, a's stayed unset.
  'setMarker with a uri that is not the active viewer moves that viewer\'s marker, not the active one\'s': async () => {
    await closeAll();
    const a = String(await open(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/a.vcd'))));
    const h = String(await open(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/h.vcd'))));
    await until(async () => { const x = await view(); return x && x.width > 0 ? x : null; }, 'h ready', 20000);
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri: a, time: 60 });
    await new Promise((r) => setTimeout(r, 500));
    await vscode.commands.executeCommand('vaporview.openFile', { uri: vscode.Uri.parse(a) }); // focus a for the query
    const va = await until(async () => { const x = await view(); return x && x.marker === 60 ? x : null; }, 'a marker 60', 10000).catch(() => null);
    const gotA = await view();
    await vscode.commands.executeCommand('vaporview.openFile', { uri: vscode.Uri.parse(h) });
    await new Promise((r) => setTimeout(r, 500));
    const gotH = await view();
    assert.ok(va, 'a (the uri given) did not get the marker: a ' + JSON.stringify(gotA) + ' h ' + JSON.stringify(gotH));
    assert.ok(!gotH || gotH.marker !== 60, 'the marker went to the active viewer h instead: h ' + JSON.stringify(gotH));
  },
  'two setMarker calls during the load: the later one wins; the alt marker is kept apart': async () => {
    await closeAll();
    const uri = String(await open(vscode.Uri.file(path.join(root, 'test/e2e/fixtures/trace/a.vcd'))));
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 20 });
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 40 });
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 30, markerType: 1 });
    const v = await until(async () => { const x = await view(); return x && x.marker === 40 && x.altMarker === 30 ? x : null; }, 'marker 40, alt 30', 20000).catch(() => null);
    assert.ok(v, 'expected marker 40 and alt marker 30 after the load: view ' + JSON.stringify(await view()));
  },
};
