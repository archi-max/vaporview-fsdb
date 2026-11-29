// vscode-port: how valueAt reads reach the helper. The helper answers requests in arrival order,
// so one big read (a debugger stop's driver bars: every var of an instance, 276 on CVA6) held a later small read
// (the stopped line's values) for its whole decode: 13-20 s on CVA6 FSDB at load 10.
// Now: a read of more than FOREGROUND_MAX ids goes in requests of LANE_CHUNK ids, one background request in flight per
// document at a time (background reads take turns chunk by chunk); a small read goes at once, so it waits for at most
// the one chunk the helper is on. The request format is the helper's own (each chunk is a plain valueAt), and the
// answer is merged back index by index.
import type { HelperReply } from './helper_process';

export const LANE_CHUNK = 16;        // ids per background request
export const FOREGROUND_MAX = 4;     // reads of this many ids or fewer never wait for background reads

export type Ask = (req: Record<string, any>) => Promise<HelperReply>;

const CANCELLED: HelperReply = { line: { error: 'cancelled', code: 'cancelled' }, bin: null };

export class ValueAtLane {
  /** Requests sent so far (the unit test counts chunks). */
  sent = 0;
  private turn: Promise<void> = Promise.resolve();

  async run(req: Record<string, any>, ask: Ask, isCancelled?: () => boolean): Promise<HelperReply> {
    const ids: unknown[] = Array.isArray(req.signalIds) ? req.signalIds : [];
    if (ids.length <= FOREGROUND_MAX) { this.sent++; return ask(req); }
    const replies: HelperReply[] = [];
    for (let i = 0; i < ids.length; i += LANE_CHUNK) {
      const before = this.turn;
      let done!: () => void;
      this.turn = new Promise<void>((r) => { done = r; });
      try {
        await before;
        if (isCancelled && isCancelled()) { return CANCELLED; }
        this.sent++;
        const r = await ask({ ...req, signalIds: ids.slice(i, i + LANE_CHUNK) });
        if (!r || !r.line || r.line.error || r.line.cancelled || !r.line.result) { return r; }
        replies.push(r);
      } finally { done(); }
    }
    return mergeValueAt(replies, ids.length);
  }
}

/** One valueAt answer from the chunks' answers: per-id arrays joined in order, the rest from the first chunk. */
export function mergeValueAt(replies: HelperReply[], n: number): HelperReply {
  if (replies.length === 1) { return replies[0]; }
  const first = replies[0];
  const result: Record<string, unknown> = { ...first.line.result };
  for (const key of Object.keys(first.line.result)) {
    const parts = replies.map((r) => r.line.result[key]);
    if (parts.every((p) => Array.isArray(p))) {
      const joined = ([] as unknown[]).concat(...(parts as unknown[][]));
      if (joined.length === n) { result[key] = joined; }
    }
  }
  const line: Record<string, unknown> = { ...first.line, result };
  if (replies.some((r) => r.line.verified === false)) { line.verified = false; }
  return { line, bin: first.bin };
}
