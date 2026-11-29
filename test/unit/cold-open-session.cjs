// vscode-port: the cold-start reopen (src/extension_core/cold_open.ts) acts in
// every window session. A cold `code run.fsdb` in a folder reopens it in the viewer, however many sessions came before.
// The only thing kept between sessions (workspaceState) is the set of dumps the user explicitly switched to text and
// still has open: such a tab, restored as text by a window reload, stays text. An entry is forgotten when the tab
// closes, entries whose tab is gone at activation are dropped, and at most 50 are kept (oldest dropped).
// Why the intent changed from "nothing kept between sessions" (cacba2b): the extension API cannot tell a text tab that
// a reload restored from one that a launch (`code run.fsdb`) opened: both exist as TabInputText before activation, and
// no API exposes the launch's file arguments. Without the user's own recorded choice, a reload turns their text tab
// back into the viewer (0.1.1 known issue). The bounds keep this to choices the user made and can still see.
// Why there is no e2e for the reload: extension-test windows (@vscode/test-electron, test/e2e/run.mjs) do not persist
// workspace storage (state.vscdb has no ItemTable after a session), so a second session restores no editors; the
// restore path needs a real (non-test) window, which this unit test stands in for.
// Also: dirty tabs, non-dump files and files mapped to the text editor in workbench.editorAssociations are left alone.
// Run: node test/unit/cold-open-session.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-cold-open-' + process.pid + '.cjs');

// a minimal vscode: tab groups with text tabs, vscode.openWith recorded, tabGroups.close, editorAssociations. The
// classes live here (globalThis) so the bundled module's instanceof checks see the same ones.
class TabInputText { constructor(uri) { this.uri = uri; } }
const fileUri = (p) => ({ scheme: 'file', fsPath: p, toString: () => 'file://' + p });
const S = globalThis.__vvCold = { tabs: [], opened: [], closed: [], assoc: {}, TabInputText, listeners: [] };
const stubSrc = `
const S = globalThis.__vvCold;
const group = () => ({ viewColumn: 1, isActive: true, tabs: S.tabs });
module.exports = {
  TabInputText: S.TabInputText,
  window: { tabGroups: { get all() { return [group()]; }, close: async (t) => { S.closed.push(t.input.uri.fsPath); S.tabs = S.tabs.filter((x) => x !== t); return true; },
    onDidChangeTabs: (fn) => { S.listeners.push(fn); return { dispose: () => { S.listeners = S.listeners.filter((x) => x !== fn); } }; } } },
  commands: { executeCommand: async (cmd, uri, view) => { if (cmd === 'vscode.openWith') { S.opened.push([uri.fsPath, view]); } } },
  workspace: { getConfiguration: () => ({ get: (k) => (k === 'editorAssociations' ? S.assoc : undefined) }) },
};`;
const stub = { name: 'vscode-stub', setup(b) {
  b.onResolve({ filter: /^vscode$/ }, () => ({ path: 'vscode', namespace: 'stub' }));
  b.onLoad({ filter: /.*/, namespace: 'stub' }, () => ({ contents: stubSrc, loader: 'js' }));
} };

// one workspace state shared by the window sessions of the same folder (what VS Code keeps between sessions)
const store = new Map();
const context = () => ({ subscriptions: [], workspaceState: { get: (k, d) => (store.has(k) ? store.get(k) : d), update: async (k, v) => { if (v === undefined) { store.delete(k); } else { store.set(k, v); } } } });
const kept = () => [...store.values()].flat();

esbuild.build({ entryPoints: [path.join(__dirname, '../../src/extension_core/cold_open.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error', plugins: [stub] }).then(async () => {
  const m = require(out);
  const text = (p, extra = {}) => ({ input: new TabInputText(fileUri(p)), isActive: false, isDirty: false, ...extra });

  const tick = () => new Promise((r) => setTimeout(r, 0));
  let ctx;
  // a window session: the tabs that exist at activation, then activation (the old session's listeners are gone)
  const session = async (tabs) => { S.listeners = []; S.tabs = tabs; S.opened = []; S.closed = []; ctx = context(); return m.reopenStartupDumpTabs(ctx); };
  // the user, after activation: Reopen Editor With… Text Editor (the viewer tab goes, a text tab comes) / closes a tab
  const userText = async (p) => { const t = text(p, { isActive: true }); S.tabs = [...S.tabs, t]; for (const f of S.listeners) { f({ opened: [t], closed: [], changed: [] }); } await tick(); return t; };
  const userClose = async (t) => { S.tabs = S.tabs.filter((x) => x !== t); for (const f of S.listeners) { f({ opened: [], closed: [t], changed: [] }); } await tick(); };

  // 1. first cold start: the startup text tab of run.fsdb is reopened in the viewer and the text tab closed
  let done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, ['/w/run.fsdb'], 'session 1 reopens run.fsdb');
  assert.deepStrictEqual(S.opened, [['/w/run.fsdb', 'vaporview.waveformViewer']]);
  assert.deepStrictEqual(S.closed, ['/w/run.fsdb']);
  // 2. the next cold start of the same folder (same workspace state): reopened again; nothing kept
  done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, ['/w/run.fsdb'], 'session 2 (same folder, same workspace state) reopens run.fsdb too');
  assert.deepStrictEqual(kept(), [], 'no user choice made: nothing kept');
  // 3. the user switches run.fsdb to text; a reload restores that text tab: it stays text and the choice is kept
  await userText('/w/run.fsdb');
  assert.deepStrictEqual(kept(), ['file:///w/run.fsdb'], 'the explicit text choice is recorded');
  done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, [], 'reload: the user-chosen text tab of run.fsdb stays text');
  assert.deepStrictEqual(S.opened, []);
  assert.deepStrictEqual(kept(), ['file:///w/run.fsdb'], 'still open: still kept');
  // 4. the user closes it: forgotten, so the next cold `code run.fsdb` opens the viewer again
  await userClose(S.tabs[0]);
  assert.deepStrictEqual(kept(), [], 'closed: forgotten');
  done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, ['/w/run.fsdb'], 'after close: reopened in the viewer');
  // 5. a kept choice whose tab is not there at activation (closed while the extension was not running) is dropped
  await userText('/w/x.vcd');
  assert.deepStrictEqual(kept(), ['file:///w/x.vcd']);
  done = await session([]);
  assert.deepStrictEqual(kept(), [], 'no tab at activation: dropped');
  // 6. a text tab of a non-dump opened by the user is not recorded; a second text tab of the same dump keeps it until both close
  await userText('/w/notes.txt');
  const a1 = await userText('/w/a.fst'); const a2 = await userText('/w/a.fst');
  assert.deepStrictEqual(kept(), ['file:///w/a.fst'], 'only the dump, once');
  await userClose(a1);
  assert.deepStrictEqual(kept(), ['file:///w/a.fst'], 'one text tab of a.fst still open: kept');
  await userClose(a2);
  assert.deepStrictEqual(kept(), [], 'last text tab closed: forgotten');
  // 7. cap: 60 choices keep the newest 50
  for (let i = 0; i < 60; i++) { await userText(`/w/d${i}.wcz`); }
  assert.strictEqual(kept().length, 50, 'capped at 50');
  assert.strictEqual(kept()[0], 'file:///w/d10.wcz', 'oldest dropped first');
  assert.strictEqual(kept()[49], 'file:///w/d59.wcz');
  // 8. left alone: a dirty tab, a non-dump file, a file mapped to the text editor
  S.assoc = { '*.vcd': 'default' };
  done = await session([text('/w/a.wcz', { isDirty: true }), text('/w/notes.txt'), text('/w/b.vcd'), text('/w/c.fst')]);
  assert.deepStrictEqual(done, ['/w/c.fst'], 'only c.fst: dirty, non-dump and editorAssociations-default tabs stay text');
  console.log('cold-open-session: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
