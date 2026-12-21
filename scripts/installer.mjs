// Builds the installer: dist/LiteClip-<version>-Setup.exe from build/release/LiteClip.exe with
// Inno Setup 6 (installer/LiteClip.iss). Usage: node scripts/installer.mjs  (after a Release build)
import { existsSync, readFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const version = readFileSync(join(root, 'CMakeLists.txt'), 'utf8').match(/VERSION (\d+\.\d+\.\d+)/)[1];
const exe = join(root, 'build', 'release', 'LiteClip.exe');
if (!existsSync(exe)) { console.error('build/release/LiteClip.exe missing: run node scripts/build.mjs release'); process.exit(1); }

// ISCC.exe: per-user or machine-wide Inno Setup 6, or INNO_ISCC.
const candidates = [
  process.env.INNO_ISCC,
  join(process.env.LOCALAPPDATA ?? '', 'Programs', 'Inno Setup 6', 'ISCC.exe'),
  join(process.env['ProgramFiles(x86)'] ?? 'C:\\Program Files (x86)', 'Inno Setup 6', 'ISCC.exe'),
  join(process.env.ProgramFiles ?? 'C:\\Program Files', 'Inno Setup 6', 'ISCC.exe'),
].filter(Boolean);
const iscc = candidates.find((p) => existsSync(p));
if (!iscc) { console.error('Inno Setup 6 not found (winget install JRSoftware.InnoSetup), or set INNO_ISCC'); process.exit(1); }

// Wizard artwork from the app icon (installer/make-images.ps1), regenerated each build.
const images = spawnSync('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File',
  join(root, 'installer', 'make-images.ps1'), join(root, 'build', 'installer-images')], { encoding: 'utf8' });
const large = (images.stdout.match(/LARGE=(.+)/) ?? [])[1]?.trim();
const small = (images.stdout.match(/SMALL=(.+)/) ?? [])[1]?.trim();
if (images.status !== 0 || !large || !small) { console.error('wizard images failed:', images.stderr); process.exit(1); }

const r = spawnSync(iscc, [
  '/Q',
  `/DWizardLarge=${large}`,
  `/DWizardSmall=${small}`,
  `/DAppVersion=${version}`,
  `/DSourceExe=${exe}`,
  `/DOutputDir=${join(root, 'dist')}`,
  join(root, 'installer', 'LiteClip.iss'),
], { encoding: 'utf8' });
const out = join(root, 'dist', `LiteClip-${version}-Setup.exe`);
if (r.status !== 0 || !existsSync(out)) { console.error(r.stdout, r.stderr); process.exit(1); }
console.log(`installer ${out}`);
