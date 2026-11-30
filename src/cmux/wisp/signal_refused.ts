// SPDX-License-Identifier: GPL-3.0-or-later
// vscode-port: one signal refused by the helper's background whole-file check (WCZ 00fcf097 on).
// The helper sends {"event":"signalRefused","signalId":S,"error":"<message>","code":"signalRefused"} when the check
// refuses a stream whose rows it already served (a window read checks only the records it reads). The line withdraws
// S's rows in every answer sent before it, and later requests for S get the message; other signals are not affected.
// Handled like fileRefused, for one signal: its rows and values are dropped and the rows say "no value (<reason>)".
// No vscode import: unit-tested by test/unit/wisp-signal-refused.cjs.

/** The row's "no value (...)" reason for a refused signal. */
export function signalRefusedReason(error: unknown): string {
  const e = String(error ?? '').trim();
  return 'refused by the file check: ' + (e || 'the reader refused this signal');
}

/** {signalId, reason} for a signalRefused event line, or null for any other line. */
export function parseSignalRefused(e: any): { signalId: number; reason: string; error: string } | null {
  if (!e || e.event !== 'signalRefused') { return null; }
  const id = Number(e.signalId);
  if (e.signalId === null || e.signalId === undefined || !Number.isFinite(id)) { return null; }
  return { signalId: id, reason: signalRefusedReason(e.error), error: String(e.error ?? '') };
}

/** The signals refused in this open (cleared on reload/unload). note() is true the first time a signal is refused. */
export class RefusedSignals {
  private map = new Map<number, string>();
  get size(): number { return this.map.size; }
  note(signalId: number, reason: string): boolean {
    if (this.map.has(signalId)) { return false; }
    this.map.set(signalId, reason);
    return true;
  }
  reason(signalId: number): string | undefined { return this.map.get(signalId); }
  clear(): void { this.map.clear(); }
}
