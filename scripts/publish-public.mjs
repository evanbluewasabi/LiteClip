// Publishes the committed project to the public GitHub repository as a clean snapshot:
//   node scripts/publish-public.mjs [--dry-run]
// - Exports HEAD (committed files only) and replaces this PC's home folder and user name in text
//   files (test logs, benchmark output, the gate ledger) with neutral placeholders.
// - Refuses to publish if the user name, home folder or the local git e-mail still appear anywhere.
// - Commits in the public clone (../LiteClip-public) as the GitHub account's no-reply address, so
//   the private e-mail on local commits is never published, then pushes.
import { execFileSync, spawnSync } from 'node:child_process';
import { cpSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { homedir, tmpdir, userInfo } from 'node:os';
import { dirname, join, relative } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const dryRun = process.argv.includes('--dry-run');
const gh = [process.env.GH, 'C:\\Program Files\\GitHub CLI\\gh.exe', 'gh'].find((p) => p && (p === 'gh' || existsSync(p)));
const git = (args, cwd = root) => execFileSync('git', args, { cwd, encoding: 'utf8' }).trim();
const fail = (msg) => { console.error('PUBLISH FAIL: ' + msg); process.exit(1); };

if (git(['status', '--porcelain'])) fail('commit or stash local changes first (only committed files are published)');
const version = readFileSync(join(root, 'CMakeLists.txt'), 'utf8').match(/VERSION (\d+\.\d+\.\d+)/)[1];

// What must never be published.
const home = homedir();
const user = userInfo().username;
let localEmail = '';
try { localEmail = git(['config', 'user.email']); } catch { /* none set */ }
const secrets = [home, home.replaceAll('\\', '/'), user, localEmail].filter((s) => s && s.length >= 3);
const escape = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');

// 1. Export HEAD.
const stage = mkdtempSync(join(tmpdir(), 'liteclip-public-'));
const tar = join(stage, 'head.tar');
git(['archive', '--format=tar', '-o', tar, 'HEAD']);
const tree = join(stage, 'tree');
mkdirSync(tree);
execFileSync(join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', 'tar.exe'), ['-xf', tar, '-C', tree]);
rmSync(tar);

// 2. Scrub text files; check every file (text and binary) afterwards.
const files = [];
const walk = (d) => { for (const n of readdirSync(d)) { const p = join(d, n); statSync(p).isDirectory() ? walk(p) : files.push(p); } };
walk(tree);
const textExt = /\.(md|txt|json|csv|mjs|js|ps1|iss|cpp|h|rc|manifest|cmake|gitignore|gitattributes)$|CMakeLists\.txt$|LICENSE$/i;
let scrubbed = 0;
for (const f of files) {
  if (!textExt.test(f)) continue;
  const before = readFileSync(f, 'utf8');
  let after = before;
  for (const h of [home, home.replaceAll('\\', '/')]) after = after.replace(new RegExp(escape(h), 'gi'), '%USERPROFILE%');
  after = after.replace(new RegExp(`\\b${escape(user)}\\b`, 'gi'), 'user');
  if (localEmail) after = after.replace(new RegExp(escape(localEmail), 'gi'), '<e-mail>');
  if (after !== before) { writeFileSync(f, after); scrubbed++; console.log(`  scrubbed ${relative(tree, f)}`); }
}
const leaks = [];
for (const f of files) {
  const data = readFileSync(f);
  for (const s of secrets) {
    for (const enc of ['utf8', 'utf16le']) {
      if (data.includes(Buffer.from(s, enc)) || data.includes(Buffer.from(s.toLowerCase(), enc))) leaks.push(`${relative(tree, f)} (${enc})`);
    }
  }
}
if (leaks.length) fail('personal details still present in: ' + [...new Set(leaks)].join(', '));
console.log(`exported ${files.length} files, scrubbed ${scrubbed}, no personal details found`);

// 3. Commit in the public clone as the GitHub no-reply identity.
const login = execFileSync(gh, ['api', 'user', '--jq', '.login'], { encoding: 'utf8' }).trim();
const id = execFileSync(gh, ['api', 'user', '--jq', '.id'], { encoding: 'utf8' }).trim();
const noreply = `${id}+${login}@users.noreply.github.com`;
const pub = join(root, '..', 'LiteClip-public');
if (!existsSync(join(pub, '.git'))) {
  mkdirSync(pub, { recursive: true });
  git(['init', '-b', 'main'], pub);
  git(['remote', 'add', 'origin', `https://github.com/${login}/LiteClip.git`], pub);
}
for (const n of readdirSync(pub)) if (n !== '.git') rmSync(join(pub, n), { recursive: true, force: true });
cpSync(tree, pub, { recursive: true });
rmSync(stage, { recursive: true, force: true });
git(['add', '-A'], pub);
if (!git(['status', '--porcelain'], pub)) { console.log('public repository already up to date'); process.exit(0); }
const first = spawnSync('git', ['rev-parse', '--verify', 'HEAD'], { cwd: pub }).status !== 0;
const message = first ? `LiteClip ${version}` : `LiteClip ${version}: update`;
// Claude (Anthropic) is credited as co-author on every published commit.
const trailer = 'Co-Authored-By: Claude <noreply@anthropic.com>';
git(['-c', `user.name=${login}`, '-c', `user.email=${noreply}`, 'commit', '-q', '-m', message, '-m', trailer], pub);
console.log(`committed "${message}" as ${login} <${noreply}> in ${pub}`);
if (dryRun) { console.log('dry run: not pushed'); process.exit(0); }
git(['push', '-u', 'origin', 'main'], pub);
console.log('PUBLISH PASS');
