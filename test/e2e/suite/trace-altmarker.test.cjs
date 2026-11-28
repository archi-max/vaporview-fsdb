// vscode-port: the alt marker must not move the driver highlight. The viewer's marker event
// (onDidSetMarker / MarkerSetEvent) carries only uri, time and units, and fires for both markers, so the highlight (and
// every other listener that follows "the marker") took the alt marker's time as the marker's. Red until the event says
// which marker moved. The same for the editor link's inline values (here) and the debug session (dbg-altmarker). FSDB then WCZ (E2E_FORMAT): the twins converted from the fixtures' VCDs.
const path = require('path');
const { vscode, assert, until, open, root } = require('./helpers.cjs');
const { sameTwin, FORMAT } = require('./format.cjs');
const { useHelper } = require('./wisp-common.cjs');

const dir = path.join(root, 'test/e2e/fixtures/trace');
const hl = (a) => vscode.commands.executeCommand('vaporview.e2e.driverHighlight', a);
const state = (uri) => vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
const settle = (ms) => new Promise((r) => setTimeout(r, ms));

async function useDesign(f) {
  const cfg = vscode.workspace.getConfiguration('vaporview');
  await cfg.update('trace.designArgs', ['-f', f], vscode.ConfigurationTarget.Global);
  await cfg.update('trace.designRoot', dir, vscode.ConfigurationTarget.Global);
  await vscode.commands.executeCommand('vaporview.e2e.traceReset');
}

module.exports = require('./trace-settings-guard.cjs').keepTraceSettings({
  'Driver highlight: setting the alt marker leaves the highlight at the marker (dout, line 34 at 60; 33 would be 15)': async () => {
    await useDesign('a.f');
    if (FORMAT) { assert.ok(await useHelper('alt marker on ' + FORMAT), 'wisp-helper for E2E_FORMAT=' + FORMAT); }
    const uri = String(await open(vscode.Uri.file(sameTwin(path.join(dir, 'a.vcd')))));
    assert.ok(await hl({ quietMarker: 60, uri }), 'quiet marker: no viewer for ' + uri);
    await until(async () => (await state(uri)).markerTime === 60, 'marker at 60', 10000);
    await hl({ fire: true, uri, path: 'tb_a.dut.dout' });
    const h = await until(async () => { const x = await hl(); return x && !x.pending && x.active && x.time === 60 ? x : null; }, 'highlight at 60', 180000, 50);
    assert.strictEqual(h.active.line, 34, JSON.stringify(h));
    // the alt marker at 15 (where the reset branch, line 33, drives dout): the marker stays at 60. The editor link's inline
    // values follow the marker too: an alt marker move is not a marker event for them (sourceLink.status markerEvents).
    const linkEvents = async () => ((await vscode.commands.executeCommand('vaporview.sourceLink.status')) || {}).markerEvents.length;
    const before = await linkEvents();
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 15, markerType: 1 });
    await until(async () => (await state(uri)).altMarkerTime === 15, 'alt marker at 15', 10000);
    await settle(1500);
    const st = await state(uri);
    const after = await hl();
    console.log(`  DIAGNOSTIC alt-marker ${FORMAT || 'vcd'}: marker ${st.markerTime} alt ${st.altMarkerTime}; highlight time ${after && after.time} active ${after && after.active && after.active.line}`);
    const linkAfter = await linkEvents();
    console.log(`  DIAGNOSTIC alt-marker ${FORMAT || 'vcd'}: editor-link marker events ${before} -> ${linkAfter}`);
    assert.strictEqual(st.markerTime, 60, 'the viewer marker stays at 60');
    assert.strictEqual(linkAfter, before, 'the editor link (inline values) takes no marker event from the alt marker');
    assert.ok(after && after.time === 60 && after.active && after.active.line === 34, 'the highlight stays at the marker (60, line 34): ' + JSON.stringify(after));
  },
});
