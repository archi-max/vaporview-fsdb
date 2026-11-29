// vscode-port: CVA6 FSDB inline values on tc_sram's input ports (addr_i / wdata_i / be_i) under the
// default outsideWrites (unknown). The simulator lists these port copies without values; each reads through the parent's
// connection (the actual in tc_sram_wrapper), so inline shows a value "via ...", never "no value".
// Runs only in its own invocation, with the CVA6 sources as the workspace and the dumps present (NOT RUN otherwise):
//   E2E_WORKSPACE=<dir with cva6.f + cva6/> E2E_CVA6_DIR=<dir with cva6-coremark.fsdb / .wcz> tools/linux-test.sh fmt link-cva6-sram
// SPDX-License-Identifier: GPL-3.0-or-later
const { vscode, assert, until, open, activate, format } = require('./helpers.cjs');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { keepDesign } = require('./link-design-guard.cjs');

const MEM = 'ariane_tb.dut.i_ariane.i_cva6.gen_cache_wt.i_cache_subsystem.i_wt_dcache.i_wt_dcache_mem';
const SRAM = '.genblk1.data_sram.gen_cut[0].i_tc_sram_wrapper.i_tc_sram';
// (0.1.2, #14) gen_tag_srams[4] at 3870: the demo sweep of 11-25 (before 7425e8c) reported "no value" where the dump
// has one around this tag SRAM; regression case next to the data bank's
const CASES = [
  { label: 'data bank 0', inst: MEM + '.gen_data_banks[0].i_data_sram' + SRAM, T: 7114890 },
  // (expected: the values the WCZ of the same run shows there, stored or through the wrapper's port connection)
  { label: 'tag sram 4', inst: MEM + '.gen_tag_srams[4].i_tag_sram' + SRAM, T: 3870, expect: { addr_i: "8'hba", wdata_i: "64'h0000000000000000", be_i: "8'h3f" } },
];
const PORTS = ['addr_i', 'wdata_i', 'be_i'];
const status = () => vscode.commands.executeCommand('vaporview.sourceLink.profileStatus');

async function sramCase({ label, inst: INST, T, expect }) {
  {
    if (format !== 'fsdb' && format !== 'wcz') { console.log(`NOT RUN link-cva6-sram: FSDB / WCZ only (E2E_FORMAT=${format})`); return; }
    const ws = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath ?? '';
    const buildFile = path.join(ws, 'cva6.f');
    const dump = path.join(process.env.E2E_CVA6_DIR || path.join(os.homedir(), 'vaporview-demo/cva6'), 'cva6-coremark.' + format);
    const sv = path.join(ws, 'cva6/vendor/pulp-platform/tech_cells_generic/src/rtl/tc_sram.sv');
    if (!fs.existsSync(buildFile) || !fs.existsSync(sv) || !fs.existsSync(dump)) {
      console.log(`NOT RUN link-cva6-sram: needs E2E_WORKSPACE = the CVA6 sources (cva6.f: ${fs.existsSync(buildFile)}) and ${dump} (${fs.existsSync(dump)})`);
      return;
    }
    await activate();
    await vscode.workspace.getConfiguration('vaporview.sourceLink').update('inlineValues', 'all', vscode.ConfigurationTarget.Global);
    try {
      assert.ok(await vscode.commands.executeCommand('vaporview.sourceLink.useAsBuildFile', vscode.Uri.file(buildFile)), 'use cva6.f as the build file');
      await until(async () => (await status())?.compilation?.target?.kind === 'buildFile', 'cva6.f compiles', 180000, 1000);
      const uri = String(await open(vscode.Uri.file(dump)));
      const doc = await vscode.workspace.openTextDocument(sv);
      await vscode.window.showTextDocument(doc, { viewColumn: vscode.ViewColumn.Beside });
      // (inline values are computed for the visible lines: the port declarations, lines ~72-79)
      const portLine = doc.getText().split('\n').findIndex((l) => /\baddr_i,/.test(l) && /input/.test(l));
      assert.ok(portLine >= 0, 'addr_i declaration');
      vscode.window.activeTextEditor.revealRange(new vscode.Range(portLine, 0, portLine, 0), vscode.TextEditorRevealType.InCenter);
      const r = await vscode.commands.executeCommand('vaporview.sourceLink.showValuesFor', { module: 'tc_sram', instance: INST });
      assert.strictEqual(r && r.chosen, INST, JSON.stringify(r));
      await vscode.commands.executeCommand('waveformViewer.setMarker', { uri, time: T });
      const pick = (vs, n) => (vs || []).filter((x) => x.name === n && x.dumpPath === INST + '.' + n);
      const all = await until(async () => {
        const vs = await vscode.commands.executeCommand('vaporview.sourceLink.getInlineValues', { uri: doc.uri.toString() });
        return PORTS.every((n) => pick(vs, n).length) ? vs : null;
      }, `inline ${PORTS.join(' / ')} at ${T}`, 240000, 1000).catch(async (e) => {
        const vs = await vscode.commands.executeCommand('vaporview.sourceLink.getInlineValues', { uri: doc.uri.toString() });
        throw new Error(`${e.message}; inline: ${JSON.stringify((vs || []).filter((x) => PORTS.includes(x.name)))}`);
      });
      const show = (x) => `${x.name} = ${x.noValue ? 'no value (' + x.reason + ')' : x.value + (x.reason ? ' (' + x.reason + ')' : ' (stored)')}`;
      console.log(`  SRAMPORTS ${format} ${label} @${T}: ${PORTS.map((n) => show(pick(all, n)[0])).join('; ')}`);
      for (const n of PORTS) {
        for (const x of pick(all, n)) {
          assert.ok(!x.noValue && x.value, `${n}: a value through the parent connection, not "${x.value}" (${x.reason}): ${JSON.stringify(x)}`);
          if (expect) { assert.strictEqual(x.value, expect[n], `${n} @${T}: the same value as the WCZ of the run (${x.reason || 'stored'})`); }
        }
      }
    } finally { await vscode.workspace.getConfiguration('vaporview.sourceLink').update('inlineValues', undefined, vscode.ConfigurationTarget.Global); }
  }
}

module.exports = keepDesign({
  'Inline values , CVA6 FSDB: tc_sram addr_i / wdata_i / be_i read through the parent connection, never "no value"': () => sramCase(CASES[0]),
  'Inline values (0.1.2, #14), CVA6 FSDB: gen_tag_srams[4] tc_sram addr_i / wdata_i / be_i at 3870, never "no value"': () => sramCase(CASES[1]),
});
