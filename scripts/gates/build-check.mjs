// G1: configure and build the Release preset, then inspect LiteClip.exe with dumpbin.
// Prints "BUILD-CHECK PASS" only when every check holds.
import { existsSync } from 'node:fs';
import { join } from 'node:path';
import { root, buildDir, runInDevShell } from './common.mjs';

const failures = [];
const build = runInDevShell('cmake --preset release >NUL && cmake --build --preset release');
const buildOut = (build.stdout ?? '') + (build.stderr ?? '');
const errorLines = buildOut.split(/\r?\n/).filter((l) => /\berror\s+[A-Z]+\d+/.test(l) || /: fatal error/.test(l));
const warningLines = buildOut.split(/\r?\n/).filter((l) => /\bwarning\s+[A-Z]+\d+/.test(l));
console.log(`build exit ${build.status}, ${errorLines.length} error lines, ${warningLines.length} warning lines`);
for (const l of errorLines.slice(0, 20)) console.log('  ' + l.trim());
for (const l of warningLines.slice(0, 20)) console.log('  ' + l.trim());
if (build.status !== 0) failures.push('build failed');
if (errorLines.length) failures.push('compiler errors');
if (warningLines.length) failures.push('compiler warnings (the project builds warning-free)');

const exe = join(buildDir, 'LiteClip.exe');
if (!existsSync(exe)) failures.push('LiteClip.exe missing');
else {
  const headers = runInDevShell(`dumpbin /nologo /headers "${exe}"`).stdout ?? '';
  const deps = runInDevShell(`dumpbin /nologo /dependents "${exe}"`).stdout ?? '';
  const imports = [...deps.matchAll(/^\s+(\S+\.dll)\s*$/gim)].map((m) => m[1].toLowerCase());
  console.log(`machine: ${/machine \(x64\)/i.test(headers) ? 'x64' : 'NOT x64'}`);
  console.log(`imports (${imports.length}): ${imports.join(', ')}`);
  if (!/machine \(x64\)/i.test(headers)) failures.push('not an x64 image');
  if (!/Dynamic base/i.test(headers) || !/NX compatible/i.test(headers)) failures.push('ASLR/NX not enabled');
  if (!/Control Flow Guard/i.test(headers)) failures.push('Control Flow Guard not enabled');
  const crt = imports.filter((d) => /^(vcruntime|msvcp|concrt|ucrtbase|api-ms-win-crt-)/.test(d));
  if (crt.length) failures.push(`dynamic CRT imports: ${crt.join(', ')}`);
  const net = imports.filter((d) => /^(ws2_32|wsock32|winhttp|wininet|urlmon|wsnmp32|dnsapi|iphlpapi|mswsock|webio|httpapi)\.dll$/.test(d));
  if (net.length) failures.push(`networking imports: ${net.join(', ')}`);
  // Positive control: the inspection must actually see imports (a broken dumpbin would list none).
  if (!imports.includes('kernel32.dll') || !imports.includes('d3d11.dll')) failures.push('import listing incomplete (expected kernel32.dll and d3d11.dll)');
}

if (failures.length) {
  console.log('BUILD-CHECK FAIL: ' + failures.join('; '));
  process.exit(1);
}
console.log('BUILD-CHECK PASS');
