// vscode-port: the strict region check of test/visual/diff.mjs (tolerance.json "regions").
// A shot whose toolbar codicons did not load (codicon.css not served) differed by ~250 px, under the 0.1% ratio, and passed;
// a toolbar that moved out of the fixed band would leave it plain background and pass the pixel limit too.
// Run: node test/unit/visual-regions.mjs
import assert from 'node:assert';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { readPng, compare, regionFails } from '../visual/diff.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const tol = JSON.parse(fs.readFileSync(path.join(here, '../visual/tolerance.json'), 'utf8'));
const mac = tol.regions.mac;
const band = mac[0];
const clone = (img) => ({ w: img.w, h: img.h, rgba: Buffer.from(img.rgba) });
function paint(img, x0, y0, x1, y1, [r, g, b]) {
  for (let y = y0; y <= y1; y++) { for (let x = x0; x <= x1; x++) { const o = (y * img.w + x) * 4; img.rgba[o] = r; img.rgba[o + 1] = g; img.rgba[o + 2] = b; } }
}
const at = (img, x, y) => { const o = (y * img.w + x) * 4; return [img.rgba[o], img.rgba[o + 1], img.rgba[o + 2]]; };
const check = (shot, base, name) => regionFails(compare(shot, base, tol.default.channel).image, shot, mac, name, tol.default.channel);

const base = readPng(fs.readFileSync(path.join(here, '../visual/baseline-mac/zoom-all-dark.png')));
const bg = at(base, 400, 300); // empty waveform area: the dark background

// 1. The baseline against itself: no region failure.
assert.deepStrictEqual(check(base, base, 'zoom-all-dark'), [], 'baseline vs itself');

// 2. Planted missing icons: blank the four codicon boxes of the Mac zoom-all toolbar (zoom-out, zoom-in, arrow-left,
//    arrow-right; 16x16 each) with the toolbar background, as an unloaded codicon.css draws them. Under the whole-image
//    ratio (that passes it), over the band's pixel limit.
const icons = clone(base);
const tb = at(base, 300, 80);
for (const x of [91, 117, 527, 553]) { paint(icons, x, 72, x + 15, 87, tb); }
const ratio = compare(icons, base, tol.default.channel).ratio;
assert.ok(ratio <= tol.default.maxRatio, `planted missing icons stay under maxRatio (${ratio})`);
const f2 = check(icons, base, 'zoom-all-dark');
assert.strictEqual(f2.length, 1, 'missing icons: one region failure');
assert.match(f2[0].why, /px differ > 12 px/);

// 3. The toolbar is not in the band (planted: band painted plain background in BOTH images, so no pixel differs):
//    minInk fails it.
const emptyShot = clone(base), emptyBase = clone(base);
paint(emptyShot, band.x0, band.y0, band.x1, band.y1, bg); paint(emptyBase, band.x0, band.y0, band.x1, band.y1, bg);
const f3 = check(emptyShot, emptyBase, 'zoom-all-dark');
assert.strictEqual(f3.length, 1, 'uniform band: one region failure');
assert.match(f3[0].why, /ink px < 500/);

// 4. Excepted names (editor-only shots) are not checked.
assert.deepStrictEqual(check(icons, base, 'link-hover-dark'), [], 'link-hover-* is excepted');
assert.deepStrictEqual(check(emptyShot, emptyBase, 'driver-highlight-light'), [], 'driver-highlight-* is excepted');

// 5. Linux (regions.linux, 1600x1000 Xvfb): the baseline against itself passes; the same four codicons blanked
//    (zoom-out, zoom-in, arrow-left, arrow-right at the Linux positions) stay under maxRatio and fail the band.
const lin = tol.regions.linux;
const lbase = readPng(fs.readFileSync(path.join(here, '../visual/baseline/zoom-all-dark.png')));
const lcheck = (shot, name) => regionFails(compare(shot, lbase, tol.default.channel).image, shot, lin, name, tol.default.channel);
assert.deepStrictEqual(lcheck(lbase, 'zoom-all-dark'), [], 'linux baseline vs itself');
const licons = clone(lbase);
const ltb = at(lbase, 300, 80);
for (const x of [66, 117, 558, 584]) { paint(licons, x, 71, x + 15, 86, ltb); }
const lratio = compare(licons, lbase, tol.default.channel).ratio;
assert.ok(lratio <= tol.default.maxRatio, `linux planted missing icons stay under maxRatio (${lratio})`);
const f5 = lcheck(licons, 'zoom-all-dark');
assert.strictEqual(f5.length, 1, 'linux missing icons: one region failure');
assert.match(f5[0].why, /px differ > 12 px/);

console.log('visual-regions: 5 cases PASS');
