// vscode-port: the waveform toolbar's codicons render. The webview loads codicon.css from the
// extension's node_modules/@vscode/codicons; the 0.1.0 and 0.1.1 rc1 VSIXes shipped without it, so an installed
// extension drew no zoom / arrow / more icons (dev-folder runs load it from the checkout and never saw it).
// With codicon.css an icon element is an inline-block glyph box (about 16 x 16 px at the toolbar's icon size); without
// it the empty <div> is a block with no height. Run against an installed or unpacked VSIX (run-installed.mjs, or
// E2E_EXT_PATH + E2E_EXT_ID) to check what ships.
const { vscode, assert, until, open, query } = require('./helpers.cjs');

const ICONS = ['codicon-zoom-in', 'codicon-zoom-out', 'codicon-arrow-left', 'codicon-arrow-right'];

module.exports = {
  'waveform toolbar codicons render as glyphs (codicon.css is packaged and loaded)': async () => {
    const uri = String(await open('counter.vcd'));
    await vscode.commands.executeCommand('waveformViewer.addVariable', { uri, instancePath: 'top.cnt' });
    await until(async () => (await query({ kind: 'count', selector: '.waveform-label' })) >= 1, 'a row');
    const bad = [];
    for (const icon of ICONS) {
      const rects = await until(async () => { const r = await query({ kind: 'rects', selector: `.codicon.${icon}` }); return r && r.length ? r : null; }, `${icon} element`);
      const r = rects[0];
      // a glyph box: some height, and narrow (a block-level empty div spans the toolbar cell instead)
      if (!(r.h >= 8 && r.w >= 8 && r.w <= 40)) { bad.push(`${icon} ${Math.round(r.w)}x${Math.round(r.h)}`); }
    }
    assert.deepStrictEqual(bad, [], `toolbar codicons without a glyph box (codicon.css not loaded?): ${bad.join(', ')}`);
  },
};
