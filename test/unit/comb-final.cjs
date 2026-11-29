// vscode-port: the trace engine's combFinal (media/cmux/trace/cmux-trace.js), the rule that
// lets the port resolver read a port through an always_comb that builds its value in parts (CVA6 sram.sv p_align:
// `wdata_aligned = '0; wdata_aligned[DATA_WIDTH-1:0] = wdata_i;`, a tag SRAM's 45 of 64 bits).
// The whole value is exact only when every bit has a last writer in the run (complete) and each of those last
// writers read nothing the dump lacks (known). What the block's other statements read does not count: CVA6's tag SRAM
// be_aligned is exact while wdata_aligned's own input has no value. Negative cases: (a) a bit whose last writer read a
// missing value, (b) a bit no write reaches: both leave the value not exact ("no value" at the port).
// Run: node test/unit/comb-final.cjs
const path = require('path'), assert = require('assert');
require(path.join(__dirname, '../../media/cmux/trace/cmux-expr.js'));
require(path.join(__dirname, '../../media/cmux/trace/cmux-trace.js'));
const { combFinal } = globalThis.cmuxTrace;

// a write record as the engine keeps it: bits [lsb, lsb+width), taint = what its right side read without a value
const w = (lsb, width, taint = []) => ({ lsb, width, taint: new Set(taint) });

// 1. p_align on a tag SRAM: a whole-value '0, then the low 45 bits from a dumped input: complete and known
let r = combFinal([w(0, 64), w(0, 45)], 64);
assert.ok(r.complete && r.known, 'zero then low part write: exact ' + JSON.stringify(r));
assert.strictEqual(r.last[44], 1, 'bit 44: the part write');
assert.strictEqual(r.last[45], 0, "bit 45: the '0");
// 2. the data bank (the slice is the whole value): exact as before
r = combFinal([w(0, 64), w(0, 64)], 64);
assert.ok(r.complete && r.known, 'zero then whole write: exact');
// 3. (a) the part write read an input the dump lacks: not exact, and the missing input is named
r = combFinal([w(0, 64), w(0, 45, ['top.u.wdata_i'])], 64);
assert.ok(r.complete && !r.known, '(a) last writer read a missing value: not exact');
assert.deepStrictEqual(r.missing, ['top.u.wdata_i']);
// 4. a missing input read by a write that a later write fully overrides does not count (no bit's last writer)
r = combFinal([w(0, 8, ['top.u.old']), w(0, 8)], 8);
assert.ok(r.complete && r.known, 'an overridden write: its reads do not count');
// 5. (a) a high-bits writer read a missing value, the low bits are fine: still not exact (a bit depends on it)
r = combFinal([w(0, 16), w(8, 8, ['top.u.hi'])], 16);
assert.ok(r.complete && !r.known, '(a) one bit range from a missing value: not exact');
// 6. (b) a bit no write reaches: not complete, not exact
r = combFinal([w(0, 8)], 16);
assert.ok(!r.complete && !r.known, '(b) bits 15:8 unwritten: not exact');
assert.strictEqual(r.last[15], -1);
r = combFinal([w(0, 4), w(8, 8)], 16);
assert.ok(!r.complete && !r.known, '(b) a gap at bits 7:4: not exact');
// 7. a write the engine could not track (an x-propagation merge, or no taint record): not exact
r = combFinal([{ lsb: 0, width: 8, merged: [], taint: new Set() }], 8);
assert.ok(r.complete && !r.known, 'merged write: not exact');
r = combFinal([{ lsb: 0, width: 8 }], 8);
assert.ok(r.complete && !r.known, 'untracked write: not exact');
// 8. no writes / zero width: not exact
assert.ok(!combFinal([], 8).complete && !combFinal([w(0, 8)], 0).complete, 'nothing written / no width');
console.log('comb-final: PASS');
