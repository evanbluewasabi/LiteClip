// Runs a command inside the Visual Studio developer environment and prints the tail of its output.
// Usage: node scripts/dev.mjs "<command>" [tailChars]
import { runInDevShell } from './build.mjs';
const cmd = process.argv[2];
const tail = Number(process.argv[3] ?? 6000);
const r = runInDevShell(cmd);
const out = (r.stdout ?? '') + (r.stderr ?? '');
const filtered = out.split(/\r?\n/).filter((l) => !/vswhere\.exe' is not recognized|operable program or batch file/.test(l)).join('\n');
console.log(filtered.slice(-tail));
console.log('EXIT', r.status);
process.exit(r.status ?? 1);
