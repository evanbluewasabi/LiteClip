// Builds the portable distribution: dist/LiteClip-<version>-win64.zip with LiteClip.exe and the
// user documentation. Usage: node scripts/package.mjs  (after a Release build)
import { existsSync, mkdirSync, rmSync, copyFileSync, readFileSync, readdirSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const version = readFileSync(join(root, 'CMakeLists.txt'), 'utf8').match(/VERSION (\d+\.\d+\.\d+)/)[1];
const exe = join(root, 'build', 'release', 'LiteClip.exe');
if (!existsSync(exe)) { console.error('build/release/LiteClip.exe missing: run node scripts/build.mjs release'); process.exit(1); }

const name = `LiteClip-${version}-win64`;
const stage = join(root, 'dist', name);
rmSync(stage, { recursive: true, force: true });
mkdirSync(join(stage, 'docs'), { recursive: true });
copyFileSync(exe, join(stage, 'LiteClip.exe'));
copyFileSync(join(root, 'README.md'), join(stage, 'README.md'));
copyFileSync(join(root, 'LICENSE'), join(stage, 'LICENSE.txt'));
for (const f of readdirSync(join(root, 'docs')).filter((f) => f.endsWith('.md'))) {
  copyFileSync(join(root, 'docs', f), join(stage, 'docs', f));
}
const zip = join(root, 'dist', `${name}.zip`);
rmSync(zip, { force: true });
const r = spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
  `Compress-Archive -Path '${stage}\\*' -DestinationPath '${zip}' -CompressionLevel Optimal`], { encoding: 'utf8' });
if (r.status !== 0 || !existsSync(zip)) { console.error(r.stderr); process.exit(1); }
console.log(`packaged ${zip}`);
