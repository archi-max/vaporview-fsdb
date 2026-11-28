// vscode-port: the scope lines a sticky-scroll header shows get inline values too.
// Run: node test/riscv/run.cjs ../unit/sticky-scope.test.ts
// SPDX-License-Identifier: GPL-3.0-or-later
import * as assert from 'assert';
import * as fs from 'fs';
import * as path from 'path';
import { scopeLinesAbove } from '../../src/cmux/dap/sticky-scope';

const sv = fs.readFileSync(path.join(__dirname, '../../test/e2e/fixtures/dbg/dbg_top.sv'), 'utf8').split(/\r?\n/);
const one = (ls: number[]) => ls.map((l) => l + 1); // 1-based for reading
// Viewport from line 39 (`case (phase[1:0])`), header up to 5 lines: module dbg_top (21) and always_ff (37) are above it.
assert.deepStrictEqual(one(scopeLinesAbove(sv, 38, 5)), [21, 37]);
// From line 42 (`2'd2: ...`): case (39) too.
assert.deepStrictEqual(one(scopeLinesAbove(sv, 41, 5)), [21, 37, 39]);
// Inside the counter module (line 16, `else if (en) ...`): by indentation the body's scope opens at `);` (11, as VS Code's
// indentation model has it: the port list ends the header's indentation) and always_ff (14).
assert.deepStrictEqual(one(scopeLinesAbove(sv, 15, 0)), [11, 14]);
// Top of the file: nothing above.
assert.deepStrictEqual(scopeLinesAbove(sv, 0, 5), []);
// A folding range (outline / language server) that starts above the viewport and contains it counts too.
assert.deepStrictEqual(one(scopeLinesAbove(sv, 38, 0, [{ start: 35, end: 44 }, { start: 46, end: 51 }])), [21, 36, 37]);
console.log('sticky-scope PASS');
