// Shared helpers for the gate scripts: repo paths and the Visual Studio developer shell.
import { spawnSync } from 'node:child_process';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { runInDevShell } from '../build.mjs';

export const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
export const buildDir = join(root, 'build', 'release');
export { runInDevShell };

// Runs an executable directly (no shell), streaming nothing; returns { status, out }.
export function run(exe, args, opts = {}) {
  const r = spawnSync(exe, args, { cwd: root, encoding: 'utf8', maxBuffer: 256 * 1024 * 1024, ...opts });
  return { status: r.status, out: (r.stdout ?? '') + (r.stderr ?? ''), error: r.error };
}
