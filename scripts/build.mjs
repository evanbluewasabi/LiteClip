// Builds LiteClip with the Visual Studio C++ toolchain located through vswhere.
// Usage: node scripts/build.mjs [release|debug] [--clean]
import { spawnSync } from 'node:child_process';
import { existsSync, rmSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const preset = process.argv.find((a) => a === 'release' || a === 'debug') ?? 'release';
const clean = process.argv.includes('--clean');

export function findVsDevCmd() {
  const vswhere = join(process.env['ProgramFiles(x86)'] ?? 'C:\\Program Files (x86)',
    'Microsoft Visual Studio', 'Installer', 'vswhere.exe');
  if (!existsSync(vswhere)) throw new Error('vswhere.exe not found: install Visual Studio Build Tools with the C++ workload');
  const r = spawnSync(vswhere, ['-latest', '-products', '*', '-requires',
    'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'], { encoding: 'utf8' });
  const path = r.stdout.trim().split(/\r?\n/)[0];
  if (!path) throw new Error('No Visual Studio installation with the MSVC x64 tools was found');
  const devcmd = join(path, 'Common7', 'Tools', 'VsDevCmd.bat');
  if (!existsSync(devcmd)) throw new Error(`VsDevCmd.bat missing at ${devcmd}`);
  return devcmd;
}

export function runInDevShell(command, opts = {}) {
  const devcmd = findVsDevCmd();
  const full = `call "${devcmd}" -arch=x64 -host_arch=x64 -no_logo && ${command}`;
  return spawnSync('cmd.exe', ['/d', '/s', '/c', `"${full}"`], {
    cwd: root, encoding: 'utf8', windowsVerbatimArguments: true, maxBuffer: 64 * 1024 * 1024, ...opts,
  });
}

if (process.argv[1] && fileURLToPath(import.meta.url) === process.argv[1]) {
  if (clean) rmSync(join(root, 'build', preset), { recursive: true, force: true });
  const r = runInDevShell(`cmake --preset ${preset} && cmake --build --preset ${preset}`, { stdio: 'inherit' });
  process.exit(r.status ?? 1);
}
