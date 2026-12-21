// G18: build the portable zip, extract it into a fresh folder, check its contents, then start the
// packaged LiteClip.exe with an isolated data folder and close it. Prints "PACKAGE-CHECK PASS".
import { existsSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { spawnSync } from 'node:child_process';
import { root } from './common.mjs';

const failures = [];
const ps = (cmd) => spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', cmd], { encoding: 'utf8', timeout: 120e3 });
const sha = (p) => createHash('sha256').update(readFileSync(p)).digest('hex');

const pkg = spawnSync(process.execPath, [join(root, 'scripts', 'package.mjs')], { encoding: 'utf8' });
process.stdout.write(pkg.stdout + pkg.stderr);
const zip = (pkg.stdout.match(/packaged (.+\.zip)/) ?? [])[1];
if (pkg.status !== 0 || !zip || !existsSync(zip)) { console.log('PACKAGE-CHECK FAIL: packaging failed'); process.exit(1); }
console.log(`zip size ${(statSync(zip).size / 1048576).toFixed(2)} MB`);

const dir = mkdtempSync(join(tmpdir(), 'liteclip-pkg-'));
try {
  const x = ps(`Expand-Archive -LiteralPath '${zip}' -DestinationPath '${dir}\\app' -Force`);
  if (x.status !== 0) failures.push('extract failed: ' + x.stderr);
  const app = join(dir, 'app');
  const required = ['LiteClip.exe', 'README.md', 'docs/ARCHITECTURE.md', 'docs/DECISIONS.md', 'docs/LIMITATIONS.md',
    'docs/BENCHMARKS.md', 'docs/TESTING.md', 'docs/THIRD_PARTY_NOTICES.md'];
  for (const f of required) if (!existsSync(join(app, f))) failures.push(`missing ${f}`);
  const files = readdirSync(app, { recursive: true }).map(String);
  console.log(`contents: ${files.join(', ')}`);
  const exe = join(app, 'LiteClip.exe');
  if (existsSync(exe) && sha(exe) !== sha(join(root, 'build', 'release', 'LiteClip.exe'))) failures.push('packaged exe differs from the build');

  // Start from the fresh folder with an isolated data directory, wait for it to be ready, close it.
  const data = join(dir, 'data');
  const run = ps(`$p = Start-Process -FilePath '${exe}' -ArgumentList '--config-dir','"${data}"' -PassThru;` +
    `$log = '${data}\\logs\\liteclip.log'; $ok = $false;` +
    `for ($i = 0; $i -lt 100 -and -not $ok; $i++) { Start-Sleep -Milliseconds 200; $p.Refresh();` +
    `  if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'STATE WAITING_FOR_GAME|STATE BUFFERING' -Quiet) -and $p.MainWindowHandle -ne 0) { $ok = $true } }` +
    `if (-not $ok) { Write-Output 'NOT-READY'; Stop-Process -Id $p.Id -Force; exit 1 }` +
    // The window's X only hides LiteClip (D29): quit with the tray menu's Exit command (WM_COMMAND
    // ID_TRAY_EXIT = 2005) sent to this process's own main window.
    `Add-Type -Namespace Lc -Name U -MemberDefinition '[DllImport("user32.dll")] public static extern bool PostMessageW(System.IntPtr h, uint m, System.IntPtr w, System.IntPtr l);';` +
    `[void][Lc.U]::PostMessageW($p.MainWindowHandle, 0x0111, [System.IntPtr]2005, [System.IntPtr]::Zero); if (-not $p.WaitForExit(20000)) { Write-Output 'NO-EXIT'; Stop-Process -Id $p.Id -Force; exit 1 }` +
    `Write-Output ('EXIT ' + $p.ExitCode)`);
  process.stdout.write(run.stdout + run.stderr);
  if (!/EXIT 0/.test(run.stdout)) failures.push('packaged exe did not start and exit cleanly');
  const log = join(data, 'logs', 'liteclip.log');
  if (!existsSync(log) || !/LiteClip exited/.test(readFileSync(log, 'utf8'))) failures.push('log has no clean-exit line');
  if (existsSync(log)) console.log(readFileSync(log, 'utf8').split(/\r?\n/).filter((l) => /starting|hotkey|STATE|exited/.test(l)).join('\n'));
} finally {
  rmSync(dir, { recursive: true, force: true });
}
if (failures.length) { console.log('PACKAGE-CHECK FAIL: ' + failures.join('; ')); process.exit(1); }
console.log('PACKAGE-CHECK PASS');
