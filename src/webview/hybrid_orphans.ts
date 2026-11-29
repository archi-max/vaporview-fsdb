// vscode-port: a signal no longer shown in any row stops its hybrid whole load at once, instead of
// keeping the reader busy with a signal nobody shows (its windows are still freed after 5 s, as before). The load's
// estimate is given back and the signal goes back to 'unknown', so a re-add counts and loads it again from the start.
// SPDX-License-Identifier: GPL-3.0-or-later
export type HybridState = 'unknown' | 'asking' | 'known' | 'loading' | 'local' | 'windowed';
export interface HybridLoad {
  signalId: number;
  hybrid: HybridState;
  loadQueryId: number | null;
  hybridTries: number;
  hybridRetryAt: number;
}
export interface OrphanOps<S> {
  unpend(s: S): void;              // give back the load's estimate (bytes)
  cancelQuery(id: number): void;   // the host stops the request; a late reply is dropped
}

// Returns how many loads were stopped (pending or running).
export function cancelOrphanLoads<S extends HybridLoad>(signals: Iterable<S>, shown: Set<number>, ops: OrphanOps<S>): number {
  let n = 0;
  for (const s of signals) {
    if (shown.has(s.signalId) || (s.hybrid !== 'known' && s.hybrid !== 'loading')) {continue;}
    const id = s.hybrid === 'loading' ? s.loadQueryId : null;
    ops.unpend(s);
    s.hybrid = 'unknown'; // before the cancel, so the load's rejection handler sees it is no longer loading
    s.hybridTries = 0; s.hybridRetryAt = 0;
    s.loadQueryId = null;
    if (id !== null) {ops.cancelQuery(id);}
    n++;
  }
  return n;
}
