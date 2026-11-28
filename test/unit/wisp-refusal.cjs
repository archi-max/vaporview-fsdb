// vscode-port: the plan-size refusal names vaporview.wisp.planBudgetMB, never the helper's own variable.
// From snapshot 15.15 the helper appends "; on this helper RUN_PLAN_BUDGET_MB=N ..." (texts below are the helper's
// real replies). Run: node test/unit/wisp-refusal.cjs   (WISP_REFUSAL_TS=<file> runs it on another module)
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-refusal-' + process.pid + '.cjs');
const src = process.env.WISP_REFUSAL_TS || path.join(__dirname, '../../src/cmux/wisp/refusal.ts');
esbuild.build({ entryPoints: [src], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(() => {
  const { refusalMessage } = require(out);
  const pre = 'this FSDB file cannot be read directly: ';
  const cases = [
    // 15.15, a byte cap set in wisp.env (the e2e case): no size known
    [pre + 'plan byte limit (cap 1 bytes from RUN_PLAN_MAX_PLAN_BYTES; RUN_PLAN_MAX_PLAN_BYTES raises it); on this helper RUN_PLAN_BUDGET_MB of at least the plan size in MiB (up to 32768) with FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES unset (a byte count replaces the budget\'s cap) raises both the planner\'s and the reader\'s cap',
      '4096', /Set "vaporview\.wisp\.planBudgetMB" \(up to 32768\) \(now 4096 MiB\)/, /Remove FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES from "vaporview\.wisp\.env"/],
    // 15.15, size known
    [pre + 'plan byte limit (plan needs 7340032000 bytes, cap 4294967296); on this helper RUN_PLAN_BUDGET_MB=7000 raises both the planner\'s and the reader\'s cap',
      undefined, /Set "vaporview\.wisp\.planBudgetMB" to at least 7000 \(now the helper default\)/, null],
    // 15.15, over the largest budget
    [pre + 'plan byte limit (plan needs 40000000000 bytes, cap 34359738368); on this helper the plan is over the largest RUN_PLAN_BUDGET_MB (32768); FPLAN_MAX_PLAN_BYTES and RUN_PLAN_MAX_PLAN_BYTES both set to at least 40000000000 raise the two caps',
      '32768', /more than the largest "vaporview\.wisp\.planBudgetMB" \(32768 MiB\).*both at least 40000000000/, null],
    // 0.1.0 helper (no hint): unchanged meaning
    [pre + 'plan byte limit (cap 1 bytes from RUN_PLAN_MAX_PLAN_BYTES; RUN_PLAN_MAX_PLAN_BYTES raises it)',
      '4096', /"vaporview\.wisp\.planBudgetMB"/, null],
  ];
  let fails = 0;
  for (const [err, budget, want, want2] of cases) {
    const m = refusalMessage('x.fsdb', err, budget);
    try {
      assert.ok(/size limit, not a damaged file/.test(m) && /plan byte limit/.test(m), 'base: ' + m);
      assert.ok(!/RUN_PLAN_BUDGET_MB/.test(m) && !/on this helper/.test(m), 'never the helper variable: ' + m);
      assert.ok(want.test(m), want + ': ' + m);
      if (want2) assert.ok(want2.test(m), want2 + ': ' + m);
      console.log('PASS ' + err.slice(pre.length, pre.length + 60));
    } catch (e) { fails++; console.log('FAIL ' + e.message); }
  }
  assert.ok(/could not be read: wisp-helper refused it \(not a WCZ file\)/.test(refusalMessage('x', 'not a WCZ file', undefined)));
  console.log(fails ? `wisp-refusal: ${fails} FAIL` : 'wisp-refusal PASS'); process.exit(fails ? 1 : 0);
});
