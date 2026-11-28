// vscode-port: no marker event without a time. Applying a session (load, restore, undo / redo) sets
// both markers from it, and a session with no alt marker (altMarkerTime null, the usual case) set marker 1 to null:
// row_handler.applyState let null through (only undefined was skipped) and handleMarkerSet does not reject it (null is
// neither > timeStop nor < 0), so onDidSetMarker fired with time null, a few ms after the real one. Extensions that
// follow the marker (the driver highlight) then lost the marker time. FSDB, then WCZ (E2E_FORMAT).
const fs = require('fs'), os = require('os'), path = require('path');
const { vscode, assert, until, open, closeAll, activate } = require('./helpers.cjs');
const { page, pageReady } = require('./bridge-helpers.cjs');

async function rowsOf(uri) {
  const s = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
  const out = [];
  const walk = (l) => (l || []).forEach((d) => { if (d.netlistId !== undefined) { out.push(d.netlistId); } walk(d.children); });
  walk(s && s.displayedSignals);
  return out;
}
const settle = () => new Promise((r) => setTimeout(r, 600));
// Marker lines on the overlay canvas: groups of adjacent pixel columns with any paint (the marker and the alt marker
// are dashed vertical lines; nothing else draws there in this test)
const canvasLines = () => page(() => {
  const c = document.getElementById('viewport-overlay'); if (!c || !c.width || !c.height) { return -1; }
  const d = c.getContext('2d').getImageData(0, 0, c.width, Math.min(c.height, 40)).data;
  const col = new Array(c.width).fill(false);
  for (let y = 0; y < Math.min(c.height, 40); y++) { for (let x = 0; x < c.width; x++) { if (d[(y * c.width + x) * 4 + 3] > 0) { col[x] = true; } } }
  let n = 0; for (let x = 0; x < c.width; x++) { if (col[x] && (x === 0 || !col[x - 1])) { n++; } }
  return n;
});
const altLabel = () => page(() => { const el = document.getElementById('alt-marker-label'); return el ? el.style.display : 'missing'; });

module.exports = {
  'applying a session with no alt marker (load, then undo) fires no marker event without a time': async () => {
    await closeAll();
    const ext = await activate();
    const uri = String(await open('counter.vcd'));
    await pageReady();
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri, instancePath: 'top.cnt' });
    await until(async () => (await rowsOf(uri)).length === 1, 'one row');
    const events = [];
    const sub = ext.exports.onDidSetMarker((e) => { if (String(e.uri) === uri) { events.push(e.time); } });
    try {
      // a session with marker 60 and no alt marker
      const state = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
      const sessionFile = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'vv-nullmk-')), 'session.json');
      fs.writeFileSync(sessionFile, JSON.stringify(Object.assign({}, state, { markerTime: 60, altMarkerTime: null })));
      await vscode.commands.executeCommand('waveformViewer.loadViewerState', { documentUri: uri, sessionFileUri: vscode.Uri.file(sessionFile).toString() });
      await until(async () => (await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri })).markerTime === 60, 'marker 60 from the session');
      await settle();
      console.log(`  DIAGNOSTIC null-marker: onDidSetMarker after the session load ${JSON.stringify(events)}`);
      assert.ok(events.includes(60), 'the session marker fires: ' + JSON.stringify(events));
      assert.ok(events.every((t) => typeof t === 'number' && Number.isFinite(t)), 'every marker event has a time: ' + JSON.stringify(events));
      // a user marker move, then undo back to the session state (applySessionState again)
      await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 40 });
      await until(async () => (await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri })).markerTime === 40, 'marker 40');
      // an alt marker, so the undo below goes back to a state with no alt marker
      await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 30, markerType: 1 });
      await until(async () => (await altLabel()) === 'block', 'alt marker label shown');
      events.length = 0;
      await vscode.commands.executeCommand('undo'); // back to marker 40, no alt marker
      await settle();
      const st = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
      console.log(`  DIAGNOSTIC null-marker: after undo of the alt marker: events ${JSON.stringify(events)}, alt label ${await altLabel()}, state markerTime ${st.markerTime} altMarkerTime ${st.altMarkerTime}`);
      assert.strictEqual(await altLabel(), 'none', 'after undo to a state with no alt marker, the alt marker is hidden');
      // ... and gone: no alt time in the viewer's state, no alt line on the canvas, none in a saved session
      assert.strictEqual(st.altMarkerTime, null, 'after undo to a state with no alt marker, the viewer state has no alt marker');
      const lines = await canvasLines();
      console.log(`  DIAGNOSTIC null-marker: marker lines on the canvas after undo ${lines}`);
      assert.strictEqual(lines, 1, 'one marker line on the canvas (the marker), no alt marker line');
      await vscode.commands.executeCommand('workbench.action.files.save');
      await until(() => JSON.parse(fs.readFileSync(sessionFile, 'utf8')).markerTime === 40, 'the saved session (marker 40)', 10000, 200);
      const saved = JSON.parse(fs.readFileSync(sessionFile, 'utf8'));
      assert.ok(saved.altMarkerTime === null || saved.altMarkerTime === undefined, 'the saved session has no alt marker: ' + saved.altMarkerTime);
      assert.ok(events.every((t) => typeof t === 'number' && Number.isFinite(t)), 'every marker event after undo has a time: ' + JSON.stringify(events));
      events.length = 0;
      await vscode.commands.executeCommand('undo'); // back to the session state (marker 60, no alt marker)
      await settle();
      console.log(`  DIAGNOSTIC null-marker: onDidSetMarker after undo to the session ${JSON.stringify(events)}`);
      assert.strictEqual(await altLabel(), 'none', 'the session state has no alt marker: hidden');
      assert.ok(events.every((t) => typeof t === 'number' && Number.isFinite(t)), 'every marker event after undo has a time: ' + JSON.stringify(events));
    } finally { sub.dispose(); }
    await closeAll();
  },
};
