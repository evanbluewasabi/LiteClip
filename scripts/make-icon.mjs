// Generates res/LiteClip.ico (16-256 px). The artwork is drawn procedurally so the icon is
// reproducible from source: a dark rounded tile with a circular "replay" arrow around a red
// record dot. Sizes up to 64 px are stored as 32-bit BMP, 256 px as PNG (both standard ICO
// payloads on Windows Vista and later).
import { writeFileSync } from 'node:fs';
import { deflateSync } from 'node:zlib';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function draw(size) {
  const px = new Float64Array(size * size * 4); // straight RGBA 0..1
  const S = 4; // supersampling per axis
  const tile = [0x1b / 255, 0x1f / 255, 0x27 / 255];
  const white = [0.93, 0.94, 0.95];
  const red = [0.94, 0.33, 0.33];
  const u = (v) => v * size;
  const radius = u(0.22);
  const cx = u(0.5), cy = u(0.5);
  const ringR = u(0.29), ringW = Math.max(1.2, u(0.075));
  const dotR = u(0.13);
  // Arrow head at the arc's open end (angle -60deg, pointing clockwise).
  const gapStart = (-100 * Math.PI) / 180, gapEnd = (-55 * Math.PI) / 180;
  const head = (() => {
    const a = gapEnd;
    const ex = cx + ringR * Math.cos(a), ey = cy + ringR * Math.sin(a);
    const tx = -Math.sin(a), ty = Math.cos(a); // tangent (clockwise direction reversed)
    const nx = Math.cos(a), ny = Math.sin(a);
    const L = u(0.13), W = u(0.11);
    return [
      [ex - tx * L, ey - ty * L],
      [ex + nx * W + tx * u(0.02), ey + ny * W + ty * u(0.02)],
      [ex - nx * W + tx * u(0.02), ey - ny * W + ty * u(0.02)],
    ];
  })();
  const inTri = (x, y, [a, b, c]) => {
    const s = (p, q, r) => (p[0] - r[0]) * (q[1] - r[1]) - (q[0] - r[0]) * (p[1] - r[1]);
    const p = [x, y];
    const d1 = s(p, a, b), d2 = s(p, b, c), d3 = s(p, c, a);
    return !((d1 < 0 || d2 < 0 || d3 < 0) && (d1 > 0 || d2 > 0 || d3 > 0));
  };
  const inTile = (x, y) => {
    const m = u(0.04);
    const x0 = m + radius, x1 = size - m - radius, y0 = m + radius, y1 = size - m - radius;
    const dx = x < x0 ? x0 - x : x > x1 ? x - x1 : 0;
    const dy = y < y0 ? y0 - y : y > y1 ? y - y1 : 0;
    return dx * dx + dy * dy <= radius * radius && x >= m && x <= size - m && y >= m && y <= size - m;
  };
  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      let r = 0, g = 0, b = 0, a = 0;
      for (let sy = 0; sy < S; sy++) {
        for (let sx = 0; sx < S; sx++) {
          const fx = x + (sx + 0.5) / S, fy = y + (sy + 0.5) / S;
          if (!inTile(fx, fy)) continue;
          let c = tile;
          const dx = fx - cx, dy = fy - cy, d = Math.hypot(dx, dy);
          const ang = Math.atan2(dy, dx);
          const inGap = ang > gapStart && ang < gapEnd;
          if (d <= dotR) c = red;
          else if (Math.abs(d - ringR) <= ringW / 2 && !inGap) c = white;
          else if (inTri(fx, fy, head)) c = white;
          r += c[0]; g += c[1]; b += c[2]; a += 1;
        }
      }
      const n = S * S, i = (y * size + x) * 4;
      if (a > 0) { px[i] = r / a; px[i + 1] = g / a; px[i + 2] = b / a; }
      px[i + 3] = a / n;
    }
  }
  return px;
}

function bmpEntry(size) {
  const px = draw(size);
  const header = Buffer.alloc(40);
  header.writeUInt32LE(40, 0);
  header.writeInt32LE(size, 4);
  header.writeInt32LE(size * 2, 8); // color + mask
  header.writeUInt16LE(1, 12);
  header.writeUInt16LE(32, 14);
  const color = Buffer.alloc(size * size * 4);
  for (let y = 0; y < size; y++) {
    const srcRow = size - 1 - y; // bottom-up
    for (let x = 0; x < size; x++) {
      const s = (srcRow * size + x) * 4, d = (y * size + x) * 4;
      color[d] = Math.round(px[s + 2] * 255);
      color[d + 1] = Math.round(px[s + 1] * 255);
      color[d + 2] = Math.round(px[s] * 255);
      color[d + 3] = Math.round(px[s + 3] * 255);
    }
  }
  const maskRow = Math.ceil(size / 32) * 4;
  const mask = Buffer.alloc(maskRow * size); // all zero: alpha channel decides
  return Buffer.concat([header, color, mask]);
}

const crcTable = new Uint32Array(256).map((_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});
function crc32(buf) {
  let c = 0xffffffff;
  for (const b of buf) c = crcTable[(c ^ b) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}
function chunk(type, data) {
  const len = Buffer.alloc(4); len.writeUInt32BE(data.length);
  const td = Buffer.concat([Buffer.from(type, 'ascii'), data]);
  const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(td));
  return Buffer.concat([len, td, crc]);
}
function pngEntry(size) {
  const px = draw(size);
  const raw = Buffer.alloc((size * 4 + 1) * size);
  for (let y = 0; y < size; y++) {
    raw[y * (size * 4 + 1)] = 0;
    for (let x = 0; x < size; x++) {
      const s = (y * size + x) * 4, d = y * (size * 4 + 1) + 1 + x * 4;
      for (let k = 0; k < 4; k++) raw[d + k] = Math.round(px[s + k] * 255);
    }
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(size, 0); ihdr.writeUInt32BE(size, 4);
  ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk('IHDR', ihdr), chunk('IDAT', deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0)),
  ]);
}

const sizes = [16, 20, 24, 32, 40, 48, 64, 256];
const images = sizes.map((s) => (s >= 256 ? pngEntry(s) : bmpEntry(s)));
const dir = Buffer.alloc(6 + 16 * sizes.length);
dir.writeUInt16LE(0, 0); dir.writeUInt16LE(1, 2); dir.writeUInt16LE(sizes.length, 4);
let offset = dir.length;
sizes.forEach((s, i) => {
  const e = 6 + i * 16;
  dir[e] = s >= 256 ? 0 : s; dir[e + 1] = s >= 256 ? 0 : s; dir[e + 2] = 0; dir[e + 3] = 0;
  dir.writeUInt16LE(1, e + 4); dir.writeUInt16LE(32, e + 6);
  dir.writeUInt32LE(images[i].length, e + 8); dir.writeUInt32LE(offset, e + 12);
  offset += images[i].length;
});
const out = path.join(root, 'res', 'LiteClip.ico');
writeFileSync(out, Buffer.concat([dir, ...images]));
console.log(`wrote ${out} (${offset} bytes, sizes ${sizes.join(', ')})`);
