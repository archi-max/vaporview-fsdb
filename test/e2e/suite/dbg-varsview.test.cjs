// vscode-port (0.1.1 first touch, lead 09:36Z): does VS Code ask the adapter for variables (Locals) when the Variables
// view is not showing? The release notes tell users to collapse it to skip the first Locals read. DIAGNOSTIC counts of
// the scopes / variables requests VS Code sends on a step, with the Run and Debug view open, with its Variables pane
// collapsed, and with the side bar closed.
// SPDX-License-Identifier: GPL-3.0-or-later
const { vscode, sleep } = require('./helpers.cjs');
const D = require('./dbg-helpers.cjs');

async function stepCount(what) {
  const n0 = D.received.length, nS = D.stops().length;
  await D.stopAfter(() => vscode.commands.executeCommand('workbench.action.debug.stepOver'), 'stop');
  await sleep(2500); // (VS Code asks for the stack, scopes and variables after the stopped event)
  const got = D.received.slice(n0).filter((m) => m.type === 'request').map((m) => m.command);
  const count = (c) => got.filter((x) => x === c).length;
  const r = { what, stops: D.stops().length - nS, stackTrace: count('stackTrace'), scopes: count('scopes'), variables: count('variables') };
  console.log(`DBGVARSVIEW ${JSON.stringify(r)}`);
  return r;
}

module.exports = D.suite({
  'dbg 0.1.1: which Variables view states make VS Code ask for Locals (DIAGNOSTIC)': async () => {
    const cmds = (await vscode.commands.getCommands(true)).filter((c) => /variables/i.test(c) && /debug|view/i.test(c));
    console.log(`DBGVARSVIEW commands: ${cmds.join(' ')}`);
    await D.start();
    await vscode.commands.executeCommand('workbench.view.debug');
    await sleep(1000);
    await stepCount('debug view open, Variables expanded');
    // collapse the Variables pane (the view's title bar toggle): toggle its visibility of the body via the generic
    // "collapse/expand view" command on the focused view
    let collapsed = 'none';
    for (const c of ['workbench.debug.variablesView.focus']) { if (cmds.includes(c)) { await vscode.commands.executeCommand(c); } }
    for (const c of ['workbench.actions.view.toggleCollapsed', 'workbench.action.toggleViewCollapsed', 'vscode.toggleViewCollapsed']) {
      try { await vscode.commands.executeCommand(c); collapsed = c; break; } catch { /* next */ }
    }
    await sleep(800);
    await stepCount(`Variables pane collapsed (${collapsed})`);
    for (const c of ['workbench.action.closeSidebar']) { await vscode.commands.executeCommand(c); }
    await sleep(800);
    await stepCount('side bar closed');
    await vscode.commands.executeCommand('workbench.view.debug');
  },
});
