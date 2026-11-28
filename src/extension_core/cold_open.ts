// vscode-port: dumps named on the VS Code command line (`code run.fsdb`) open in the waveform viewer.
// VS Code resolves the tabs of a starting window before this extension activates (onStartupFinished) and puts those
// files in its text editor ("binary or unsupported encoding"; a VCD as text). At activation, each such text tab is
// reopened once with the viewer in its own group and the text tab closed.
// Scope: only tabs that exist when the extension activates (opened during start-up, before activation); never a tab
// opened later (so a user's own "Reopen Editor With… Text Editor" stays text); never a file the user mapped to the text
// editor (workbench.editorAssociations). Runs once per activation; nothing is kept between window sessions.
// SPDX-License-Identifier: GPL-3.0-or-later
import * as vscode from 'vscode';
import * as path from 'path';

const VIEW_TYPE = 'vaporview.waveformViewer';
const DUMP_RE = /\.(vcd|fst|ghw|fsdb|wcz)$/i;

/** The user's own editor association for this file, if it names the text editor ('default'). */
function mappedToText(uri: vscode.Uri): boolean {
  const assoc = vscode.workspace.getConfiguration('workbench', uri).get<Record<string, string>>('editorAssociations') || {};
  const base = path.basename(uri.fsPath);
  for (const [pattern, editor] of Object.entries(assoc)) {
    if (editor !== 'default') { continue; }
    // the patterns VS Code users write for this: "*.vcd", "**/*.vcd", or the file name
    const p = pattern.replace(/^\*\*\//, '');
    const re = new RegExp('^' + p.split('*').map((s) => s.replace(/[.+?^${}()|[\]\\]/g, '\\$&')).join('.*') + '$', 'i');
    if (re.test(base) || re.test(uri.fsPath)) { return true; }
  }
  return false;
}

/** Reopens the dump tabs VS Code put in its text editor before activation. Returns the files reopened. */
export async function reopenStartupDumpTabs(_context: vscode.ExtensionContext, log?: (s: string) => void): Promise<string[]> {
  const todo: { uri: vscode.Uri; group: vscode.TabGroup; active: boolean }[] = [];
  for (const group of vscode.window.tabGroups.all) {
    for (const tab of group.tabs) {
      const input = tab.input;
      if (!(input instanceof vscode.TabInputText)) { continue; }
      const uri = input.uri;
      if (uri.scheme !== 'file' || !DUMP_RE.test(uri.fsPath) || tab.isDirty) { continue; }
      if (mappedToText(uri)) { continue; }
      todo.push({ uri, group, active: tab.isActive && group.isActive });
    }
  }
  const done: string[] = [];
  for (const t of todo) {
    try {
      await vscode.commands.executeCommand('vscode.openWith', t.uri, VIEW_TYPE, { viewColumn: t.group.viewColumn, preview: false, preserveFocus: !t.active });
      // the text tab of this file in that group (the tab objects are snapshots: look it up again)
      const g = vscode.window.tabGroups.all.find((x) => x.viewColumn === t.group.viewColumn);
      const text = g?.tabs.find((x) => x.input instanceof vscode.TabInputText && x.input.uri.toString() === t.uri.toString());
      if (text) { await vscode.window.tabGroups.close(text, true); }
      done.push(t.uri.fsPath);
      log?.(`cold open: ${t.uri.fsPath} reopened in the waveform viewer (VS Code had opened it as text before activation)`);
    } catch (e) {
      log?.(`cold open: could not reopen ${t.uri.fsPath} in the waveform viewer: ${e}`);
    }
  }
  return done;
}
