// vscode-port: deleting a row during its hybrid whole load stops the load at once (cancel sent,
// nothing installed from a late reply); re-adding the row loads it again and its values show.
// The fake loader below keeps window_cache.ts loadWhole's guards: a reply installs only while the signal is still
// 'loading' with the same query id.
// Run: node test/riscv/run.cjs ../unit/hybrid-orphans.test.ts
// SPDX-License-Identifier: GPL-3.0-or-later
import * as assert from 'assert';
import { cancelOrphanLoads, type HybridLoad } from '../../src/webview/hybrid_orphans';

type Sig = HybridLoad & { est: number; values: string[] | null };
let pending = 0, nextId = 1;
const cancels: number[] = [];
const ops = { unpend: (s: Sig) => { pending -= s.est; s.est = 0; }, cancelQuery: (id: number) => { cancels.push(id); } };
const decide = (s: Sig) => { assert.strictEqual(s.hybrid, 'unknown'); s.hybrid = 'known'; s.est = 100; pending += s.est; };
const start = (s: Sig) => { assert.strictEqual(s.hybrid, 'known'); s.hybrid = 'loading'; s.loadQueryId = nextId++; return s.loadQueryId; };
const reply = (s: Sig, id: number, values: string[]) => { // loadWhole's reply guard, then install
  if (s.hybrid !== 'loading' || s.loadQueryId !== id) { return false; }
  ops.unpend(s); s.hybrid = 'local'; s.loadQueryId = null; s.values = values; return true;
};

const s: Sig = { signalId: 7, hybrid: 'unknown', loadQueryId: null, hybridTries: 3, hybridRetryAt: 99, est: 0, values: null };
const other: Sig = { signalId: 8, hybrid: 'unknown', loadQueryId: null, hybridTries: 0, hybridRetryAt: 0, est: 0, values: null };
decide(s); const id1 = start(s); decide(other); const idOther = start(other);
assert.strictEqual(pending, 200);

// delete signal 7's row during its load: cancel sent at once, estimate back, state reset for a re-add
assert.strictEqual(cancelOrphanLoads([s, other], new Set([8]), ops), 1);
assert.deepStrictEqual(cancels, [id1]);
assert.strictEqual(s.hybrid, 'unknown'); assert.strictEqual(s.loadQueryId, null);
assert.strictEqual(s.hybridTries, 0); assert.strictEqual(s.hybridRetryAt, 0);
assert.strictEqual(pending, 100, 'only the deleted signal gives its estimate back');
assert.strictEqual(other.hybrid, 'loading', 'a signal still shown keeps loading');

// the late reply of the stopped load installs nothing
assert.strictEqual(reply(s, id1, ['a']), false); assert.strictEqual(s.values, null);
// a second pass changes nothing (idempotent)
assert.strictEqual(cancelOrphanLoads([s, other], new Set([8]), ops), 0); assert.deepStrictEqual(cancels, [id1]);

// re-add: counted and loaded again; even then the old reply is ignored, the new one shows the values
decide(s); const id2 = start(s);
assert.notStrictEqual(id2, id1);
assert.strictEqual(reply(s, id1, ['stale']), false);
assert.strictEqual(reply(s, id2, ['00', '01']), true);
assert.deepStrictEqual(s.values, ['00', '01']); assert.strictEqual(s.hybrid, 'local');
assert.strictEqual(reply(other, idOther, ['x']), true);
assert.strictEqual(pending, 0);

// a decided but not yet started load ('known') is dropped too, without a cancel
const k: Sig = { signalId: 9, hybrid: 'unknown', loadQueryId: null, hybridTries: 0, hybridRetryAt: 0, est: 0, values: null };
decide(k);
assert.strictEqual(cancelOrphanLoads([k], new Set(), ops), 1);
assert.strictEqual(k.hybrid, 'unknown'); assert.strictEqual(pending, 0); assert.deepStrictEqual(cancels, [id1]);
// local / windowed signals are left alone
const loc: Sig = { signalId: 10, hybrid: 'local', loadQueryId: null, hybridTries: 0, hybridRetryAt: 0, est: 0, values: ['1'] };
assert.strictEqual(cancelOrphanLoads([loc], new Set(), ops), 0); assert.strictEqual(loc.hybrid, 'local');
console.log('PASS hybrid-orphans');
