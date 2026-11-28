// SPDX-License-Identifier: GPL-3.0-or-later
// vscode-port: the lines a sticky-scroll header can show for a viewport starting at `top`. The
// header hides up to `max` of the first visible lines, so the scopes of each of the first max+1 lines count: by
// indentation (VS Code's fallback model: each nearer line with less indentation opens a scope) and, when a folding
// provider answers, every folding range that starts above `top` and contains such a line. Lines at or below `top` are
// left out (visibleRanges already has them). Extra lines are harmless: a value on a line out of view is never drawn.
export function scopeLinesAbove(lines: string[], top: number, max: number, folds: Array<{ start: number; end: number }> = []): number[] {
  const out = new Set<number>();
  const indent = (s: string) => (/^\s*/.exec(s) as RegExpExecArray)[0].replace(/\t/g, '  ').length;
  for (let l0 = top; l0 <= Math.min(top + max, lines.length - 1); l0++) {
    let l = l0;
    while (l < lines.length && !lines[l].trim()) { l++; }
    if (l >= lines.length) { break; }
    let ind = indent(lines[l]);
    for (let k = l - 1; k >= 0 && ind > 0; k--) {
      if (!lines[k].trim() || indent(lines[k]) >= ind) { continue; }
      ind = indent(lines[k]);
      if (k < top) { out.add(k); }
    }
    for (const f of folds) { if (f.start < top && f.end >= l0) { out.add(f.start); } }
  }
  return [...out].sort((a, b) => a - b);
}
