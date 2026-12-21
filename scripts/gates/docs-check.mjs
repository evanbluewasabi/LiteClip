// G17: the documentation set exists, covers the required topics, has no unfinished markers, and
// every benchmark figure file it cites exists. Prints "DOCS-CHECK PASS".
import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { root } from './common.mjs';

const failures = [];
const need = {
  'README.md': [/## Install/i, /## Use/i, /## Build/i, /## Requirements/i],
  'docs/ARCHITECTURE.md': [/state machine/i, /## Threads/i, /Replay buffer/i, /Export/i, /Game detection/i],
  'docs/DECISIONS.md': [/## D1\./, /## D5\./],
  'docs/LIMITATIONS.md': [/exclusive fullscreen/i, /Per-game audio/i, /not verified/i],
  'docs/TESTING.md': [/Unit tests/i, /Integration tests/i, /End-to-end/i, /Benchmarks/i],
  'docs/BENCHMARKS.md': [/memory/i, /gameplay/i, /soak/i, /reference machine/i],
  'docs/THIRD_PARTY_NOTICES.md': [/C\+\+\/WinRT/, /MIT/],
};
for (const [file, patterns] of Object.entries(need)) {
  const p = join(root, file);
  if (!existsSync(p)) { failures.push(`${file} missing`); continue; }
  const text = readFileSync(p, 'utf8');
  for (const re of patterns) if (!re.test(text)) failures.push(`${file} lacks ${re}`);
  const unfinished = text.match(/\b(TODO|TBD|FIXME|XXX)\b|lorem ipsum|\[fill in\]/i);
  if (unfinished) failures.push(`${file} contains "${unfinished[0]}"`);
  for (const m of text.matchAll(/\]\(([^)#]+\.(?:md|txt|json|csv))\)/g)) {
    const target = join(p, '..', m[1]);
    if (!existsSync(target)) failures.push(`${file} links to missing ${m[1]}`);
  }
}
// Benchmarks must cite their raw measurements.
const bench = existsSync(join(root, 'docs/BENCHMARKS.md')) ? readFileSync(join(root, 'docs/BENCHMARKS.md'), 'utf8') : '';
for (const raw of ['bench/memory.txt', 'bench/gameplay.txt', 'bench/soak30.txt']) {
  if (!bench.includes(raw)) failures.push(`BENCHMARKS.md does not cite ${raw}`);
}
if (failures.length) { console.log('DOCS-CHECK FAIL:\n  ' + failures.join('\n  ')); process.exit(1); }
console.log('DOCS-CHECK PASS');
