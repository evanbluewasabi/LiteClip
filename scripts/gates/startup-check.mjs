// Every way LiteClip and its Setup can start ends in something visible (startup-check.ps1), on a
// hidden desktop. Usage: node scripts/gates/startup-check.mjs [LiteClip.exe]. Prints "STARTUP-CHECK PASS".
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { spawnSync } from 'node:child_process';
import { root } from './common.mjs';

const version = readFileSync(join(root, 'CMakeLists.txt'), 'utf8').match(/VERSION (\d+\.\d+\.\d+)/)[1];
const exe = process.argv[2] ?? join(root, 'build', 'release', 'LiteClip.exe');
const setup = join(root, 'dist', `LiteClip-${version}-Setup.exe`);
if (!existsSync(setup)) { console.log(`STARTUP-CHECK FAIL: ${setup} missing (node scripts/installer.mjs)`); process.exit(1); }
const work = mkdtempSync(join(tmpdir(), 'liteclip-startup-'));
const r = spawnSync('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(root, 'scripts', 'gates', 'startup-check.ps1'),
  '-Exe', exe, '-Setup', setup, '-Work', work], { encoding: 'utf8', timeout: 90e3 });
process.stdout.write((r.stdout ?? '') + (r.stderr ?? ''));
const ok = r.status === 0 && (r.stdout.match(/\[ok\]/g) ?? []).length === 6;
rmSync(work, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
console.log(ok ? 'STARTUP-CHECK PASS' : 'STARTUP-CHECK FAIL');
process.exit(ok ? 0 : 1);
