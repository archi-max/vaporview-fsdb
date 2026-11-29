// vscode-port: dumps named on the VS Code command line (`code run.fsdb`) open in the waveform viewer.
// VS Code resolves the tabs of a starting window before this extension activates (onStartupFinished) and puts those
// files in its text editor ("binary or unsupported encoding"; a VCD as text). At activation, each such text tab is
// reopened once with the viewer in its own group and the text tab closed.
// Scope: only tabs that exist when the extension activates (opened during start-up, before activation); never a tab
// opened later (so a user's own "Reopen Editor With… Text Editor" stays text); never a file the user mapped to the text
// editor (workbench.editorAssociations). Runs once per activation.
// Kept between window sessions , workspaceState only: the dumps the user explicitly switched to text
// (a dump text tab opened after activation, e.g. "Reopen Editor With… Text Editor") while that text tab stays open. A
// window reload restores such a tab as text before activation, exactly like `code run.fsdb` does, and no API tells the
// two apart, so this record is what keeps the user's choice. Forgotten when its last text tab closes; entries with no
// text tab at activation are dropped; at most 50 kept (oldest dropped).
// SPDX-License-Identifier: GPL-3.0-or-later
import * as vscode from 'vscode';
import * as path from 'path';

const VIEW_TYPE = 'vaporview.waveformViewer';
const DUMP_RE = /\.(vcd|fst|ghw|fsdb|wcz)$/i;
const TEXT_CHOICES_KEY = 'vaporview.coldOpen.textChoices';
const TEXT_CHOICES_MAX = 50;

const isDumpText = (input: unknown): input is vscode.TabInputText =>
  input instanceof vscode.TabInputText && input.uri.scheme === 'file' && DUMP_RE.test(input.uri.fsPath);

function textTabOpen(key: string): boolean {
  return vscode.window.tabGroups.all.some((g) => g.tabs.some((t) => isDumpText(t.input) && t.input.uri.toString() === key));
}

/** Records the dump text tabs the user opens from now on, and forgets each when its last text tab closes. */
function trackTextChoices(context: vscode.ExtensionContext, choices: string[]): void {
  let list = choices;
  const save = () => { void context.workspaceState.update(TEXT_CHOICES_KEY, list.length ? list : undefined); };
  const sub = vscode.window.tabGroups.onDidChangeTabs((e) => {
    let changed = false;
    for (const t of e.opened) {
      if (!isDumpText(t.input) || mappedToText(t.input.uri)) { continue; }
      const key = t.input.uri.toString();
      list = [...list.filter((x) => x !== key), key];
      if (list.length > TEXT_CHOICES_MAX) { list = list.slice(list.length - TEXT_CHOICES_MAX); }
      changed = true;
    }
    for (const t of e.closed) {
      if (!isDumpText(t.input)) { continue; }
      const key = t.input.uri.toString();
      if (list.includes(key) && !textTabOpen(key)) { list = list.filter((x) => x !== key); changed = true; }
    }
    if (changed) { save(); }
  });
  context.subscriptions?.push(sub);
}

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
export async function reopenStartupDumpTabs(context: vscode.ExtensionContext, log?: (s: string) => void): Promise<string[]> {
  // the user's text choices that still have a text tab now; the rest are dropped
  const stored = context.workspaceState.get<string[]>(TEXT_CHOICES_KEY, []);
  const choices = Array.isArray(stored) ? stored.filter((k) => typeof k === 'string' && textTabOpen(k)) : [];
  if (choices.length !== (Array.isArray(stored) ? stored.length : 0)) { await context.workspaceState.update(TEXT_CHOICES_KEY, choices.length ? choices : undefined); }
  const todo: { uri: vscode.Uri; group: vscode.TabGroup; active: boolean }[] = [];
  for (const group of vscode.window.tabGroups.all) {
    for (const tab of group.tabs) {
      const input = tab.input;
      if (!(input instanceof vscode.TabInputText)) { continue; }
      const uri = input.uri;
      if (uri.scheme !== 'file' || !DUMP_RE.test(uri.fsPath) || tab.isDirty) { continue; }
      if (mappedToText(uri)) { continue; }
      if (choices.includes(uri.toString())) { log?.(`cold open: ${uri.fsPath} stays text (the user switched it to text)`); continue; }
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
  // after the reopen (its own tab changes are not the user's), record the user's text choices
  trackTextChoices(context, choices);
  return done;
}
