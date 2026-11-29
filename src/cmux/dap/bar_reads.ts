// vscode-port: a stop's driver-bar reads (every var of the stopped instance, at two times) go in
// chunks of BAR_CHUNK names, and stop between chunks once a newer stop came: stepping quickly never leaves a stale
// stop's reads queued in front of the new stop's (the helper answers in arrival order).
export const BAR_CHUNK = 16;

export type ReadValues<V> = (vars: V[], t: number) => Promise<Array<string | undefined>>;

/** The values of `vars` at `t`, or null when `current()` turned false (a newer stop) before the read finished. */
export async function barValuesAt<V>(vars: V[], t: number, read: ReadValues<V>, current: () => boolean): Promise<Array<string | undefined> | null> {
  const out: Array<string | undefined> = [];
  for (let i = 0; i < vars.length; i += BAR_CHUNK) {
    if (!current()) { return null; }
    const part = await read(vars.slice(i, i + BAR_CHUNK), t);
    for (let k = 0; k < Math.min(BAR_CHUNK, vars.length - i); k++) { out.push(part[k]); }
  }
  return current() ? out : null;
}
