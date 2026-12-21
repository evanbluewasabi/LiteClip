// Runs one test suite from the Release build and prints "GATE <suite> <name> PASS" only when the
// test process exits 0 and reports success. Benchmarks also save their raw output under docs/bench.
// Usage: node scripts/gates/run-test.mjs unit
//        node scripts/gates/run-test.mjs integration <test>
//        node scripts/gates/run-test.mjs e2e <scenario>
//        node scripts/gates/run-test.mjs bench <memory|gameplay|soak30>
import { existsSync, mkdirSync, writeFileSync, copyFileSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { root, buildDir, run } from './common.mjs';

const [suite, name] = process.argv.slice(2);
const label = name ? `${suite} ${name}` : suite;
const fail = (why) => { console.log(`GATE ${label} FAIL: ${why}`); process.exit(1); };

let exe, args, timeout;
switch (suite) {
  case 'unit': exe = 'liteclip_unit.exe'; args = []; timeout = 600e3; break;
  case 'integration': exe = 'liteclip_integration.exe'; args = [name]; timeout = 900e3; break;
  case 'e2e': exe = 'liteclip_e2e.exe'; args = [name]; timeout = 900e3; break;
  case 'bench': {
    exe = 'liteclip_e2e.exe';
    const map = { memory: ['bench_memory'], gameplay: ['bench_gameplay'], soak30: ['bench_soak', '--minutes', '30'] };
    if (!map[name]) fail('unknown benchmark');
    args = map[name];
    timeout = name === 'soak30' ? 2400e3 : 1200e3;
    break;
  }
  default: fail('unknown suite');
}
if ((suite === 'integration' || suite === 'e2e') && !name) fail('missing test name');
const path = join(buildDir, exe);
if (!existsSync(path)) fail(`${path} not built (run node scripts/gates/build-check.mjs)`);

function saveBench(out) {
  // Benchmarks are measurements: keep the raw output whether they pass or fail.
  const dir = join(root, 'docs', 'bench');
  mkdirSync(dir, { recursive: true });
  writeFileSync(join(dir, `${name}.txt`), out);
  const src = join(tmpdir(), 'liteclip-e2e', args[0]);
  for (const f of ['bench-memory.json', 'bench-gameplay.json', 'bench-soak.csv']) {
    if (existsSync(join(src, f))) copyFileSync(join(src, f), join(dir, f.replace('bench-soak', name).replace('bench-', '')));
  }
}

const started = Date.now();
const r = run(path, args, { timeout });
const seconds = ((Date.now() - started) / 1000).toFixed(1);
process.stdout.write(r.out.split(/\r?\n/).slice(-80).join('\n') + '\n');
console.log(`exit ${r.status} after ${seconds} s`);
if (suite === 'bench') saveBench(r.out);
if (r.error) fail(String(r.error.message ?? r.error));
if (r.status !== 0) fail(`exit code ${r.status}`);

if (suite === 'unit') {
  const m = r.out.match(/UNIT RESULT: (\d+) passed, (\d+) failed, (\d+) total/);
  if (!m) fail('no unit summary');
  if (Number(m[2]) !== 0) fail(`${m[2]} failed`);
  if (Number(m[1]) < 80) fail(`only ${m[1]} cases (need at least 80)`);
} else {
  if (!/^RESULT PASS/m.test(r.out) || /^RESULT FAIL/m.test(r.out)) fail('test reported failure');
}

console.log(`GATE ${label} PASS`);
