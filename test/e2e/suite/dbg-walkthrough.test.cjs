// vscode-port: VIEWER.md "# Debug mode" as a user reads it, the claims the other dbg-* suites do not
// already cover (from the fresh-user walkthrough on the public 0.1.0 VSIX, 2026-11-27): Debug This Waveform starts at
// the marker's cycle and its first stop has no source line; F5 with no breakpoint plays (from the first cycle when the
// marker is on the last); Ctrl+F6 with none says so; Break When Text Matches reads the row's value format; the launch
// options clock / instance / rate. Fixture: fixtures/dbg (clock rises at 5, 15, ... 405 ns; u0.cnt = n at 5+10n ns).
const { vscode, assert, until, sleep, open } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');

const cmd = (c, a) => vscode.commands.executeCommand(c, a);

module.exports = D.suite({
  'walkthrough: Debug This Waveform stops at the marker\'s cycle; the first stop has no source line, a step has one': async () => {
    await D.start(); // tracks DAP messages (and opens the fixture); this test starts its own session the user's way
    await D.stopAll();
    const uri = String(await open('dbg/dbg.vcd'));
    await cmd('waveformViewer.setMarker', { uri, time: 105 });
    await D.markerAt(uri, 105); // the viewer has the marker (set once the viewer has loaded: 0.1.1 known issue)
    const { ev, s } = await D.stopAfter(() => cmd('vaporview.debugger.start'), 'entry stop');
    assert.strictEqual(ev.body.reason, 'entry');
    assert.strictEqual(s.time, 105, 'stops at the marker\'s cycle');
    let st = await D.custom('stackTrace', { threadId: 1 });
    assert.ok(!/\.sv$/.test((st.stackFrames[0].source || {}).path || ''), `first stop: no SystemVerilog line (${JSON.stringify(st.stackFrames[0])})`);
    // a breakpoint hit puts the frame on the source line (design from the fixture folder)
    vscode.debug.addBreakpoints([new vscode.SourceBreakpoint(new vscode.Location(D.SV(), new vscode.Position(15, 0)), true)]);
    await until(async () => D.sent.some((m) => m.type === 'response' && m.command === 'setBreakpoints' && m.body.breakpoints.length && m.body.breakpoints[0].verified), 'line bp verified');
    await D.stopAfter(() => cmd('workbench.action.debug.continue'), 'line hit');
    st = await D.custom('stackTrace', { threadId: 1 });
    assert.match(st.stackFrames[0].source.path, /dbg_top\.sv$/);
    assert.strictEqual(st.stackFrames[0].line, 16);
  },
  'walkthrough: F5 with no breakpoint plays (from the first cycle on the last one); Ctrl+F6 says none is enabled': async () => {
    const { uri } = await D.start({ rate: 20 });
    await D.stopAfter(() => cmd('vaporview.debugger.last'), 'last');
    assert.strictEqual((await D.session()).time, 405);
    const back = await D.stopAfter(() => cmd('workbench.action.debug.reverseContinue'), 'reverse, no breakpoint');
    assert.strictEqual(back.ev.body.description, 'No breakpoint is enabled');
    assert.strictEqual(back.s.time, 405, 'stays');
    await cmd('workbench.action.debug.continue');
    const playing = await until(async () => { const x = await D.session(); return x && x.playing && x.time < 405 ? x : null; }, 'F5 plays from the first cycle', 5000, 20);
    assert.ok(playing.time < 405, JSON.stringify(playing));
    const end = await D.stopAfter(async () => {}, 'play reaches the end', 15000);
    assert.strictEqual(end.s.time, 405);
    assert.ok(!end.s.playing);
    await D.markerAt(uri, 405);
  },
  'walkthrough: Break When Text Matches reads the row in its value format (hexadecimal: 10 is a)': async () => {
    await D.start();
    const name = await cmd('vaporview.debugger.breakWhenTextMatches', { path: 'dbg_top.u0.cnt', pattern: 'a$', format: 'hexadecimal' });
    assert.match(String(name), /dbg_top\.u0\.cnt ~ \/a\$\/i hexadecimal/);
    await D.stopAfter(() => cmd('vaporview.debugger.first'), 'first');
    const r = await D.stopAfter(() => cmd('workbench.action.debug.continue'), 'text hit');
    assert.strictEqual(r.ev.body.reason, 'breakpoint');
    assert.strictEqual(r.s.time, 105, 'u0.cnt = 10 (hex a) at 105 ns');
  },
  'walkthrough: launch options clock, instance and rate apply': async () => {
    const { s } = await D.start({ clock: 'dbg_top.clk', instance: 'dbg_top.u1', rate: 25 });
    assert.strictEqual(s.clock, 'dbg_top.clk');
    assert.strictEqual(s.rate, 25);
    const st = await D.custom('stackTrace', { threadId: 1 });
    const sc = await D.custom('scopes', { frameId: st.stackFrames[0].id });
    const vars = await D.custom('variables', { variablesReference: sc.scopes[0].variablesReference });
    const names = vars.variables.map((v) => v.name);
    assert.ok(names.includes('en') && names.includes('cnt') && !names.includes('u0'), `Locals = dbg_top.u1: ${names.join(' ')}`);
    await sleep(10);
  },
});
