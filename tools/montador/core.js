/* OutRunners DS builder: places the player's own ROM inside the .nds slot. */
const SLOT_MAGIC = [0x4F,0x52,0x44,0x53,0x5F,0x52,0x4F,0x4D,0x53,0x4C,0x4F,0x54,0x5F,0x76,0x31,0x00]; /* "ORDS_ROMSLOT_v1\0" */
const SLOT_HDR = 32, ROM_MAX = 0x200000;

function asciiAt(d, off, n) { let s = ''; for (let i = 0; i < n && off + i < d.length; i++) s += String.fromCharCode(d[off + i]); return s; }

/* .smd: 512-byte header, then 16 KB blocks with odd bytes first, even bytes second */
function smdDeinterleave(d) {
  const n = (d.length - 512) >> 14, out = new Uint8Array(n << 14);
  for (let b = 0; b < n; b++) {
    const src = 512 + (b << 14), dst = b << 14;
    for (let i = 0; i < 8192; i++) { out[dst + i * 2] = d[src + 8192 + i]; out[dst + i * 2 + 1] = d[src + i]; }
  }
  return out;
}

/* Returns {bin, format, checks:[{ok,text}], fatal, serialOk} */
function prepareRom(d) {
  const r = { bin: null, format: '', checks: [], fatal: '', serialOk: false };
  let bin = d;
  if (d.length % 16384 === 512 && asciiAt(d, 0x100, 4) !== 'SEGA') {
    if (asciiAt(d, 0x300, 4) === 'SEGA') { bin = d.subarray(512); r.format = '.bin com cabeçalho de copiadora (removido)'; }
    else { bin = smdDeinterleave(d); r.format = '.smd intercalado (convertido)'; }
  } else r.format = '.bin / .md / .gen';
  if (bin.length > ROM_MAX) { r.fatal = 'Arquivo grande demais para ser o OutRunners (' + (bin.length / 1048576).toFixed(2) + ' MB).'; return r; }
  const sega = asciiAt(bin, 0x100, 4) === 'SEGA';
  r.checks.push({ ok: sega, text: sega ? 'Cabeçalho de Mega Drive encontrado' : 'Não parece uma ROM de Mega Drive' });
  if (!sega) { r.fatal = 'Este arquivo não parece uma ROM de Mega Drive.'; return r; }
  const serial = asciiAt(bin, 0x180, 14).trim();
  r.serialOk = serial.startsWith('GM G-4119');
  r.checks.push({ ok: r.serialOk, text: r.serialOk ? 'Versão japonesa (G-4119), a que o port usa' : 'Série ' + serial + ': não é a versão japonesa G-4119' });
  const full = bin.length === ROM_MAX;
  r.checks.push({ ok: full, text: full ? 'Tamanho certo (2 MB)' : 'Tamanho diferente do esperado (' + Math.round(bin.length / 1024) + ' KB)' });
  r.bin = bin;
  return r;
}

function findSlot(nds) {
  outer: for (let i = 0; i + SLOT_MAGIC.length <= nds.length; i += 4) {
    for (let j = 0; j < SLOT_MAGIC.length; j++) if (nds[i + j] !== SLOT_MAGIC[j]) continue outer;
    return i;
  }
  return -1;
}

/* base: complete .nds with an empty slot of slotLen bytes at slotOff */
function buildNds(base, slotOff, slotLen, bin) {
  if (bin.length > slotLen - SLOT_HDR) throw new Error('ROM maior que o espaço reservado');
  const out = new Uint8Array(base);
  out.fill(0, slotOff + SLOT_HDR, slotOff + slotLen);
  out.set(SLOT_MAGIC, slotOff);
  const n = bin.length;
  out[slotOff + 16] = n & 255; out[slotOff + 17] = (n >> 8) & 255; out[slotOff + 18] = (n >> 16) & 255; out[slotOff + 19] = (n >>> 24) & 255;
  out.set(bin, slotOff + SLOT_HDR);
  return out;
}

/* ---- tiny ZIP writer (stored, no compression) ---- */
const CRC_TABLE = (() => { const t = new Uint32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; } return t; })();
function crc32(d) { let c = 0xFFFFFFFF; for (let i = 0; i < d.length; i++) c = CRC_TABLE[(c ^ d[i]) & 255] ^ (c >>> 8); return (c ^ 0xFFFFFFFF) >>> 0; }
function zipStore(name, data) {
  const nm = new TextEncoder().encode(name), crc = crc32(data), n = data.length;
  const lh = new DataView(new ArrayBuffer(30)), ch = new DataView(new ArrayBuffer(46)), eo = new DataView(new ArrayBuffer(22));
  const now = new Date(), dt = ((now.getFullYear() - 1980) << 9) | ((now.getMonth() + 1) << 5) | now.getDate(), tm = (now.getHours() << 11) | (now.getMinutes() << 5);
  lh.setUint32(0, 0x04034b50, true); lh.setUint16(4, 10, true); lh.setUint16(6, 0x0800, true); lh.setUint16(8, 0, true);
  lh.setUint16(10, tm, true); lh.setUint16(12, dt, true); lh.setUint32(14, crc, true); lh.setUint32(18, n, true); lh.setUint32(22, n, true);
  lh.setUint16(26, nm.length, true); lh.setUint16(28, 0, true);
  ch.setUint32(0, 0x02014b50, true); ch.setUint16(4, 20, true); ch.setUint16(6, 10, true); ch.setUint16(8, 0x0800, true); ch.setUint16(10, 0, true);
  ch.setUint16(12, tm, true); ch.setUint16(14, dt, true); ch.setUint32(16, crc, true); ch.setUint32(20, n, true); ch.setUint32(24, n, true);
  ch.setUint16(28, nm.length, true); ch.setUint32(42, 0, true);
  const cdOff = 30 + nm.length + n, cdLen = 46 + nm.length;
  eo.setUint32(0, 0x06054b50, true); eo.setUint16(8, 1, true); eo.setUint16(10, 1, true); eo.setUint32(12, cdLen, true); eo.setUint32(16, cdOff, true);
  return new Blob([lh.buffer, nm, data, ch.buffer, nm, eo.buffer]);
}

/* ---- read a ROM out of a .zip the player picked (stored or deflate) ---- */
async function romFromZip(d) {
  const v = new DataView(d.buffer, d.byteOffset, d.byteLength);
  let e = -1;
  for (let i = d.length - 22; i >= Math.max(0, d.length - 65557); i--) if (v.getUint32(i, true) === 0x06054b50) { e = i; break; }
  if (e < 0) throw new Error('zip inválido');
  const count = v.getUint16(e + 10, true); let p = v.getUint32(e + 16, true), pick = null;
  for (let k = 0; k < count; k++) {
    const method = v.getUint16(p + 10, true), csize = v.getUint32(p + 20, true), nlen = v.getUint16(p + 28, true),
      xlen = v.getUint16(p + 30, true), clen = v.getUint16(p + 32, true), loff = v.getUint32(p + 42, true);
    const name = new TextDecoder().decode(d.subarray(p + 46, p + 46 + nlen));
    if (/\.(smd|bin|md|gen)$/i.test(name) && !pick) pick = { method, csize, loff, name };
    p += 46 + nlen + xlen + clen;
  }
  if (!pick) throw new Error('nenhuma ROM (.smd, .bin, .md, .gen) dentro do zip');
  const lo = pick.loff, start = lo + 30 + v.getUint16(lo + 26, true) + v.getUint16(lo + 28, true);
  const raw = d.subarray(start, start + pick.csize);
  if (pick.method === 0) return { data: raw.slice(), name: pick.name };
  if (pick.method !== 8) throw new Error('compressão do zip não suportada');
  if (typeof DecompressionStream === 'undefined') throw new Error('este navegador não abre zip; extraia a ROM antes');
  const ds = new Blob([raw]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
  return { data: new Uint8Array(await new Response(ds).arrayBuffer()), name: pick.name };
}

if (typeof module !== 'undefined') module.exports = { prepareRom, findSlot, buildNds, zipStore, romFromZip, crc32, SLOT_HDR };
