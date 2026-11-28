// vscode-port: an alt marker click is not the user moving the debug cycle. The viewer's marker event
// fired for both markers with no markerType, so the debug session took an alt marker move as the user's marker move
// (session.markerSetByViewer: new time, the stop invalidated). FSDB then WCZ (E2E_FORMAT); fixture fixtures/dbg.
const { vscode, assert, sleep } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');

module.exports = D.suite({
  'Debug: setting the alt marker leaves the debug cycle and the marker where they are': async () => {
    const { uri, s } = await D.start();
    assert.strictEqual(s.time, 5, 'entry stop at 5: ' + JSON.stringify(s));
    await D.markerAt(uri, 5);
    const stopsBefore = D.stops().length;
    const invalidBefore = D.sent.filter((m) => m.type === 'event' && m.event === 'invalidated').length;
    await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: 95, markerType: 1 });
    await sleep(1500);
    const s2 = await D.session();
    const st = await vscode.commands.executeCommand('waveformViewer.getViewerState', { uri });
    const invalidAfter = D.sent.filter((m) => m.type === 'event' && m.event === 'invalidated').length;
    console.log(`  DIAGNOSTIC alt-marker dbg: session time ${s2 && s2.time} cycle ${s2 && s2.cycle}; viewer marker ${st.markerTime} alt ${st.altMarkerTime}; stops +${D.stops().length - stopsBefore} invalidated +${invalidAfter - invalidBefore}`);
    assert.strictEqual(st.altMarkerTime, 95, 'the alt marker is at 95');
    assert.strictEqual(st.markerTime, 5, 'the viewer marker stays at 5');
    assert.strictEqual(s2.time, 5, 'the debug session stays at 5: ' + JSON.stringify(s2));
    assert.strictEqual(s2.cycle, s.cycle, 'the debug cycle stays ' + s.cycle);
    assert.strictEqual(invalidAfter, invalidBefore, 'no invalidated event from an alt marker move');
  },
});
