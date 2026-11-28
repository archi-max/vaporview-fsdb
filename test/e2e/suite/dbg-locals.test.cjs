// vscode-port (0.1.1, lead 11-26): the Variables view's first touch on a big FSDB (CVA6: the first Locals list took
// 9-13 s under outsideWrites none, ~1.4 s unset, while the Locals read itself was 0.02-3 s). On the small fixture, with
// e2e hooks standing in for a big dump's slow reads:
//   - Locals never wait behind the stopped line's slow first read (the gate made them wait up to 15 s);
//   - two Locals requests for the same stop read the dump once;
//   - an instance with more signals than the threshold is an "expensive" scope: VS Code doesn't fetch it until the
//     user expands it.
// SPDX-License-Identifier: GPL-3.0-or-later
const { vscode, assert, sleep, until } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');

const fmt = require('./helpers.cjs').format;
async function stoppedWithSource() {
  await D.start();
  // (the cursor on dbg_top.sv:16, `else if (en) cnt <= next;`: the stop's frame is there, so its line has values to read)
  const sel = new vscode.Selection(15, 0, 15, 0);
  await vscode.window.showTextDocument(D.SV(), { viewColumn: vscode.ViewColumn.Beside, preserveFocus: true, preview: false, selection: sel });
  await vscode.commands.executeCommand('workbench.view.debug');
}
const ds = () => vscode.debug.activeDebugSession;

module.exports = D.suite(fmt === 'vcd' ? {} : {
  'dbg 0.1.1: Locals do not wait behind the stopped line\'s slow first read': async () => {
    await stoppedWithSource();
    await D.e2e({ kind: 'inlineReadDelay', ms: 5000 });
    try {
      await D.e2e({ kind: 'readsReset' });
      await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'));
      await sleep(400); // (VS Code asks for the stack: the frame starts the stopped line's read)
      const t0 = Date.now();
      const sc = await ds().customRequest('scopes', { frameId: 1 });
      const v = await ds().customRequest('variables', { variablesReference: sc.scopes[0].variablesReference });
      const tDone = Date.now(), ms = tDone - t0;
      // (not vacuous: the stopped line's read was still pending when Locals answered)
      const line = await until(async () => ((await D.e2e({ kind: 'readLog' })) || []).find((r) => /inlineValues/.test(r.caller)), 'the stopped line\'s read', 12000, 100).catch(() => null);
      console.log(`DBGLOCALS ungated: ${ms} ms, ${v.variables.length} variables; stopped line read at +${line ? line.at - tDone : '?'} ms after Locals`);
      assert.ok(line, 'the stopped line read its values (the 5 s delay applied)');
      assert.ok(line.at >= tDone - 50, 'the stopped line\'s slow read was still pending when Locals answered');
      assert.ok(v.variables.length > 0, 'Locals has variables');
      assert.ok(ms < 2500, `Locals waited ${ms} ms behind a 5 s stopped-line read`);
    } finally { await D.e2e({ kind: 'inlineReadDelay', ms: 0 }); }
  },
  'dbg 0.1.1: two Locals requests for one stop read the dump once': async () => {
    await stoppedWithSource();
    await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'));
    await sleep(1500); // (VS Code's own scopes / variables after the stop)
    await D.e2e({ kind: 'readsReset' });
    const sc = await ds().customRequest('scopes', { frameId: 1 });
    const ref = sc.scopes[0].variablesReference;
    const [a, b] = await Promise.all([ds().customRequest('variables', { variablesReference: ref }), ds().customRequest('variables', { variablesReference: ref })]);
    const log = (await D.e2e({ kind: 'readLog' })) || [];
    const reads = log.filter((r) => /variables/.test(r.caller));
    console.log(`DBGLOCALS dedupe: ${reads.length} Locals reads for 2 requests (+ VS Code's); ${JSON.stringify(log)}`);
    assert.deepStrictEqual(a.variables.map((x) => x.value), b.variables.map((x) => x.value));
    // (0 when VS Code's own request already read them, else 1: never one per request)
    assert.ok(reads.length <= 1, `two Locals requests for one stop read the dump ${reads.length} times`);
  },
  'dbg 0.1.1: an instance with more signals than the threshold is an expensive scope VS Code does not fetch by itself': async () => {
    await stoppedWithSource();
    await D.e2e({ kind: 'localsExpensiveAt', n: 1 });
    try {
      const sc = await ds().customRequest('scopes', { frameId: 1 });
      assert.strictEqual(sc.scopes[0].expensive, true, JSON.stringify(sc));
      const n0 = D.received.length;
      await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'));
      await sleep(2500);
      const got = D.received.slice(n0).filter((m) => m.type === 'request').map((m) => m.command);
      console.log(`DBGLOCALS expensive: VS Code requests after a step: ${got.join(',')}`);
      assert.ok(got.includes('scopes'), 'VS Code asks for the scopes');
      assert.ok(!got.includes('variables'), 'VS Code does not fetch an expensive Locals by itself: ' + got.join(','));
    } finally { await D.e2e({ kind: 'localsExpensiveAt', n: 100 }); }
  },
});
