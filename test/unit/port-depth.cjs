// vscode-port: the port resolver (src/cmux/shared/port_resolve.ts) follows up to
// MAX_PORT_DEPTH = 10 connections (CVA6's tag SRAM tc_sram.wdata_i is 8 deep to stored signals). A chain within the
// limit resolves; one past it says why, "no value (not computable: more than 10 connections deep)", never a bare
// "no value".
// Run: node test/unit/port-depth.cjs
const path = require('path'), os = require('os'), assert = require('assert');
const esbuild = require(path.join(__dirname, '../../node_modules/esbuild'));
const out = path.join(os.tmpdir(), 'vv-port-depth-' + process.pid + '.cjs');

esbuild.build({ entryPoints: [path.join(__dirname, '../../src/cmux/shared/port_resolve.ts')], bundle: true, platform: 'node', format: 'cjs', outfile: out, logLevel: 'error' }).then(async () => {
  const { PortResolver, MAX_PORT_DEPTH, noValueText } = require(out);
  assert.strictEqual(MAX_PORT_DEPTH, 10, 'depth limit ');
  // a chain p0 <- p1 <- ... <- p(n-1) <- a stored value: each hop's value is the next one's (as the engine reads a
  // missing input through the resolver)
  const chain = (n) => {
    let r;
    const connectionOf = async (p) => {
      const i = Number(p.slice(1));
      if (i === n - 1) { return { value: "8'h3f", kind: 'portIn', via: 'stored', inputsNoValue: false, multiDriven: false }; }
      const next = await r.resolvePortValue('p' + (i + 1), 0);
      return next.noValue ? { value: undefined, kind: 'portIn', via: 'p' + (i + 1), inputsNoValue: true, multiDriven: false }
        : { value: next.value, kind: 'portIn', via: 'p' + (i + 1), inputsNoValue: false, multiDriven: false };
    };
    r = new PortResolver(connectionOf);
    return r;
  };
  // 8 deep (the CVA6 tag SRAM): a value
  let v = await chain(8).resolvePortValue('p0', 0);
  assert.ok(!v.noValue && v.value === "8'h3f", '8 connections: resolves ' + JSON.stringify(v));
  // 10 deep: still within the limit
  v = await chain(10).resolvePortValue('p0', 0);
  assert.ok(!v.noValue && v.value === "8'h3f", '10 connections: resolves ' + JSON.stringify(v));
  // 11 deep: the resolution at the limit says why; the port at the top depends on it
  const r = chain(11);
  v = await r.resolvePortValue('p0', 0);
  assert.ok(v.noValue, '11 connections: no value ' + JSON.stringify(v));
  const deep = r.noValues.get('p10');
  assert.ok(deep && deep.why === 'depth', 'the hop past the limit: depth ' + JSON.stringify([...r.noValues]));
  assert.strictEqual(noValueText(deep), 'no value (not computable: more than 10 connections deep)');
  // and the port at the top (what inline values show) says the same, not "depends on a signal with no value"
  assert.strictEqual(v.why, 'depth', 'top: depth ' + JSON.stringify(v));
  assert.strictEqual(noValueText(v), 'no value (not computable: more than 10 connections deep)');
  // a chain that ends in a real no value (not the limit) keeps dependsOnNoValue
  const r2 = new PortResolver(async (p) => (p === 'q0' ? ((await r2.resolvePortValue('q1', 0)).noValue ? { value: undefined, kind: 'portIn', via: 'q1', inputsNoValue: true, multiDriven: false } : null) : undefined));
  const q = await r2.resolvePortValue('q0', 0);
  assert.ok(q.noValue && q.why === 'dependsOnNoValue', 'real no value below: dependsOnNoValue ' + JSON.stringify(q));
  console.log('port-depth: PASS');
}).catch((e) => { console.error(e); process.exit(1); });
