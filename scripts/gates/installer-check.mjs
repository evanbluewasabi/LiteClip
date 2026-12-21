// Installer check: builds dist/LiteClip-<version>-Setup.exe, installs it silently into a fresh
// temporary folder, checks the installed files, the uninstall entry and the Start menu shortcut,
// then uninstalls and checks everything is gone. /TESTMODE=1 keeps Setup from closing a running
// LiteClip or touching the user's startup entry and data. Prints "INSTALLER-CHECK PASS".
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { join, dirname } from 'node:path';
import { tmpdir } from 'node:os';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

const root = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const version = readFileSync(join(root, 'CMakeLists.txt'), 'utf8').match(/VERSION (\d+\.\d+\.\d+)/)[1];
const uninstKey = 'HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{6A69C9DC-120A-4007-9F79-4CAECE1E19E5}_is1';
const shortcut = join(process.env.APPDATA, 'Microsoft', 'Windows', 'Start Menu', 'Programs', 'LiteClip.lnk');
const userConfig = join(process.env.LOCALAPPDATA, 'LiteClip', 'config.json');
const sha = (p) => createHash('sha256').update(readFileSync(p)).digest('hex');
const sleep = (ms) => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
const regQuery = (value) => {
  const r = spawnSync('reg', ['query', uninstKey, '/v', value], { encoding: 'utf8' });
  return r.status === 0 ? (r.stdout.match(new RegExp(`${value}\\s+REG_\\w+\\s+(.*)`)) ?? [])[1]?.trim() : undefined;
};
const running = () => /LiteClip\.exe/i.test(spawnSync('tasklist', ['/FI', 'IMAGENAME eq LiteClip.exe'], { encoding: 'utf8' }).stdout);

const failures = [];
const check = (ok, what) => { console.log(`  [${ok ? 'ok' : 'FAIL'}] ${what}`); if (!ok) failures.push(what); };

if (regQuery('DisplayName') !== undefined) {
  console.log('INSTALLER-CHECK SKIPPED: LiteClip is installed on this PC; the check would replace that install');
  process.exit(1);
}
const build = spawnSync(process.execPath, [join(root, 'scripts', 'installer.mjs')], { encoding: 'utf8' });
const setup = (build.stdout.match(/installer (.+\.exe)/) ?? [])[1];
check(build.status === 0 && setup && existsSync(setup), `installer built (${setup ?? build.stderr.trim()})`);
if (failures.length) { console.log('INSTALLER-CHECK FAIL'); process.exit(1); }

const wasRunning = running();
const configBefore = existsSync(userConfig) ? sha(userConfig) : null;
const shortcutBefore = existsSync(shortcut);
const dir = mkdtempSync(join(tmpdir(), 'liteclip-setup-'));
const app = join(dir, 'app');
const t0 = Date.now();
const inst = spawnSync(setup, ['/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TESTMODE=1', `/DIR=${app}`, `/LOG=${join(dir, 'install.log')}`]);
check(inst.status === 0, `silent install exit code ${inst.status} (${((Date.now() - t0) / 1000).toFixed(1)} s)`);
const exe = join(app, 'LiteClip.exe');
check(existsSync(exe) && sha(exe) === sha(join(root, 'build', 'release', 'LiteClip.exe')), 'LiteClip.exe installed, identical to the release build');
check(['README.md', 'LICENSE.txt', 'docs\\LIMITATIONS.md', 'docs\\THIRD_PARTY_NOTICES.md', 'unins000.exe'].every((f) => existsSync(join(app, f))), 'readme, docs and uninstaller installed');
check(regQuery('DisplayName') === 'LiteClip' && regQuery('DisplayVersion') === version, `uninstall entry in Settings > Apps (LiteClip ${version})`);
check((regQuery('InstallLocation') ?? '').toLowerCase().startsWith(app.toLowerCase()), 'uninstall entry points at the install folder');
check(existsSync(shortcut), 'Start menu shortcut created');
check(running() === wasRunning, 'a running LiteClip was left alone (test mode)');

const unins = spawnSync(join(app, 'unins000.exe'), ['/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TESTMODE=1']);
check(unins.status === 0, `silent uninstall exit code ${unins.status}`);
// The uninstaller finishes from a temporary copy of itself: wait for the files to go.
const leftovers = () => existsSync(exe) || existsSync(join(app, 'unins000.exe')) || regQuery('DisplayName') !== undefined;
for (let i = 0; i < 150 && leftovers(); i++) sleep(200);
check(!existsSync(exe) && !existsSync(join(app, 'unins000.exe')), `program files removed${existsSync(exe) ? ' (LiteClip.exe left)' : ''}${existsSync(join(app, 'unins000.exe')) ? ' (unins000.exe left)' : ''}`);
check(regQuery('DisplayName') === undefined, 'uninstall entry removed');
check(existsSync(shortcut) === shortcutBefore, 'Start menu shortcut removed');
check((existsSync(userConfig) ? sha(userConfig) : null) === configBefore, "the user's LiteClip settings were not touched");
check(running() === wasRunning, 'a running LiteClip still running');
rmSync(dir, { recursive: true, force: true });

if (failures.length) { console.log('INSTALLER-CHECK FAIL: ' + failures.join('; ')); process.exit(1); }
console.log('INSTALLER-CHECK PASS');
