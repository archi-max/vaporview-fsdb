// vscode-port: the cold-start reopen (src/extension_core/cold_open.ts) acts in every window session.
// A second cold `code run.fsdb` in the same folder (same workspace state) must reopen it in the viewer again: nothing
// from an earlier session may keep it text. Also: dirty tabs, non-dump files and files mapped to the text editor in
// workbench.editorAssociations are left alone.
// Run: node test/unit/cold-open-session.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-cold-open-' + process.pid + '.cjs');

// a minimal vscode: tab groups with text tabs, vscode.openWith recorded, tabGroups.close, editorAssociations. The
// classes live here (globalThis) so the bundled module's instanceof checks see the same ones.
class TabInputText { constructor(uri) { this.uri = uri; } }
const fileUri = (p) => ({ scheme: 'file', fsPath: p, toString: () => 'file://' + p });
const S = globalThis.__vvCold = { tabs: [], opened: [], closed: [], assoc: {}, TabInputText };
const stubSrc = `
const S = globalThis.__vvCold;
const group = () => ({ viewColumn: 1, isActive: true, tabs: S.tabs });
module.exports = {
  TabInputText: S.TabInputText,
  window: { tabGroups: { get all() { return [group()]; }, close: async (t) => { S.closed.push(t.input.uri.fsPath); S.tabs = S.tabs.filter((x) => x !== t); return true; } } },
  commands: { executeCommand: async (cmd, uri, view) => { if (cmd === 'vscode.openWith') { S.opened.push([uri.fsPath, view]); } } },
  workspace: { getConfiguration: () => ({ get: (k) => (k === 'editorAssociations' ? S.assoc : undefined) }) },
};`;
const stub = { name: 'vscode-stub', setup(b) {
  b.onResolve({ filter: /^vscode$/ }, () => ({ path: 'vscode', namespace: 'stub' }));
  b.onLoad({ filter: /.*/, namespace: 'stub' }, () => ({ contents: stubSrc, loader: 'js' }));
} };

// one workspace state shared by the window sessions of the same folder (what VS Code keeps between sessions)
const store = new Map();
const context = () => ({ workspaceState: { get: (k, d) => (store.has(k) ? store.get(k) : d), update: async (k, v) => { store.set(k, v); } } });

esbuild.build({ entryPoints: [path.join(__dirname, '../../src/extension_core/cold_open.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error', plugins: [stub] }).then(async () => {
  const m = require(out);
  const text = (p, extra = {}) => ({ input: new TabInputText(fileUri(p)), isActive: false, isDirty: false, ...extra });
  const session = async (tabs) => { S.tabs = tabs; S.opened = []; S.closed = []; return m.reopenStartupDumpTabs(context()); };

  // 1. first cold start: the startup text tab of run.fsdb is reopened in the viewer and the text tab closed
  let done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, ['/w/run.fsdb'], 'session 1 reopens run.fsdb');
  assert.deepStrictEqual(S.opened, [['/w/run.fsdb', 'vaporview.waveformViewer']]);
  assert.deepStrictEqual(S.closed, ['/w/run.fsdb']);
  // 2. the next cold start of the same folder (same workspace state): reopened again
  done = await session([text('/w/run.fsdb', { isActive: true })]);
  assert.deepStrictEqual(done, ['/w/run.fsdb'], 'session 2 (same folder, same workspace state) reopens run.fsdb too');
  assert.deepStrictEqual(store.size, 0, `nothing kept in workspace state: ${JSON.stringify([...store])}`);
  // 3. left alone: a dirty tab, a non-dump file, a file mapped to the text editor
  S.assoc = { '*.vcd': 'default' };
  done = await session([text('/w/a.wcz', { isDirty: true }), text('/w/notes.txt'), text('/w/b.vcd'), text('/w/c.fst')]);
  assert.deepStrictEqual(done, ['/w/c.fst'], 'only c.fst: dirty, non-dump and editorAssociations-default tabs stay text');
  console.log('cold-open-session: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
