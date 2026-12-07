// A package's zip, read safely (ADR 0023, decision 8): its files and nothing else. It comes from
// whoever published the package, so the reader refuses what could reach outside the folder it is
// unpacked into, or pass for something it isn't: links, absolute paths, "..", names that differ
// only in case, encryption, sizes that don't match, and more than the limits. Shared by the
// launcher and the page; each gives its own inflate.

const kFiles = 20000;
const kBytes = 512 << 20;
const kNameBytes = 256;

let crcTable = null;
function crc32(bytes) {
  if (!crcTable) {
    crcTable = new Uint32Array(256);
    for (let n = 0; n < 256; ++n) {
      let c = n;
      for (let k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
      crcTable[n] = c >>> 0;
    }
  }
  let crc = 0xffffffff;
  for (let i = 0; i < bytes.length; ++i) crc = crcTable[(crc ^ bytes[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}

/// Why a name in a zip can't be a file's path in a package, or null if it can.
export function pathProblem(name) {
  if (name.length === 0 || new TextEncoder().encode(name).length > kNameBytes) return "its name is empty or too long";
  if (/[\u0000-\u001f\u007f\\:]/.test(name)) return "its name has a control character, \\ or :";
  if (name.startsWith("/")) return "its path is absolute";
  const parts = name.replace(/\/$/, "").split("/");
  if (parts.some((part) => part === "" || part === "." || part === "..")) return "its path has an empty part, . or ..";
  return null;
}

/// The files in `bytes`, a zip: `[{ path, bytes, mode }]`, folders left out; `mode` is the Unix
/// permissions a zip made on Unix records, so a program stays runnable, else 0. `inflate(bytes,
/// size)` resolves with deflated `bytes` inflated, `size` bytes at most. Throws an Error saying why
/// for a zip it refuses. Where every file is in one folder and the manifest (`root`) is in that
/// folder, as in GitHub's archives, paths are taken from inside it.
export async function unzip(bytes, { inflate, files = kFiles, most = kBytes, root = null }) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const refuse = (why) => {
    throw new Error(`The package's zip can't be used: ${why}.`);
  };
  // The end of the central directory: within the last 64 KB and 22 bytes.
  let end = -1;
  for (let at = bytes.length - 22; at >= Math.max(0, bytes.length - 22 - 0xffff); --at) {
    if (view.getUint32(at, true) === 0x06054b50) {
      end = at;
      break;
    }
  }
  if (end < 0) refuse("it isn't a zip");
  const count = view.getUint16(end + 10, true);
  const size = view.getUint32(end + 12, true);
  const start = view.getUint32(end + 16, true);
  if (view.getUint16(end + 4, true) !== 0 || view.getUint16(end + 6, true) !== 0 ||
      view.getUint16(end + 8, true) !== count) {
    refuse("it is split across disks");
  }
  if (count === 0xffff || start === 0xffffffff || size === 0xffffffff) refuse("it is a ZIP64 archive");
  if (count > files) refuse(`it has more than ${files} files`);
  if (start + size > end) refuse("its directory is out of place");

  const decoder = new TextDecoder("utf-8", { fatal: true });
  const entries = [];
  const seen = new Set();
  let total = 0;
  for (let at = start, i = 0; i < count; ++i) {
    if (at + 46 > end || view.getUint32(at, true) !== 0x02014b50) refuse("its directory is damaged");
    const madeBy = view.getUint16(at + 4, true) >> 8;
    const flags = view.getUint16(at + 8, true);
    const method = view.getUint16(at + 10, true);
    const crc = view.getUint32(at + 16, true);
    const packed = view.getUint32(at + 20, true);
    const unpacked = view.getUint32(at + 24, true);
    const nameLength = view.getUint16(at + 28, true);
    const extraLength = view.getUint16(at + 30, true);
    const commentLength = view.getUint16(at + 32, true);
    const external = view.getUint32(at + 38, true);
    const local = view.getUint32(at + 42, true);
    let name;
    try {
      name = decoder.decode(bytes.subarray(at + 46, at + 46 + nameLength));
    } catch {
      refuse("a file's name isn't UTF-8");
    }
    at += 46 + nameLength + extraLength + commentLength;
    if (flags & 0x1) refuse(`${name} is encrypted`);
    const mode = madeBy === 3 ? external >>> 16 : 0;
    const kind = mode & 0o170000;
    if (kind === 0o120000) refuse(`${name} is a link`);
    const folder = name.endsWith("/") || kind === 0o040000;
    const why = pathProblem(name);
    if (why) refuse(`${name}: ${why}`);
    if (kind !== 0 && kind !== 0o100000 && kind !== 0o040000) refuse(`${name} is no file`);
    const key = name.replace(/\/$/, "").toLowerCase();
    if (seen.has(key)) refuse(`${name} is in it twice, or as names that differ only in case`);
    seen.add(key);
    if (folder) continue;
    if (method !== 0 && method !== 8) refuse(`${name} is compressed in a way GeometryView doesn't read`);
    total += unpacked;
    if (total > most) refuse(`it unpacks to more than ${most >> 20} MB`);
    entries.push({ name, method, crc, packed, unpacked, local, mode: mode & 0o777 });
  }

  const out = [];
  for (const entry of entries) {
    const at = entry.local;
    if (at + 30 > start || view.getUint32(at, true) !== 0x04034b50) refuse(`${entry.name}'s header is damaged`);
    const data = at + 30 + view.getUint16(at + 26, true) + view.getUint16(at + 28, true);
    if (data + entry.packed > start) refuse(`${entry.name} runs past its end`);
    const packed = bytes.subarray(data, data + entry.packed);
    let content;
    if (entry.method === 0) {
      if (entry.packed !== entry.unpacked) refuse(`${entry.name}'s sizes don't match`);
      content = packed;
    } else {
      try {
        content = await inflate(packed, entry.unpacked);
      } catch {
        refuse(`${entry.name} can't be inflated`);
      }
    }
    if (content.length !== entry.unpacked) refuse(`${entry.name} isn't the size its zip says`);
    if (crc32(content) !== entry.crc) refuse(`${entry.name} is damaged: its checksum doesn't match`);
    out.push({ path: entry.name, bytes: content, mode: entry.mode });
  }

  // GitHub's archives hold one folder: the package is inside it.
  if (root && !out.some((file) => file.path === root)) {
    const top = out[0]?.path.split("/")[0];
    if (top && out.every((file) => file.path.startsWith(`${top}/`)) && out.some((file) => file.path === `${top}/${root}`)) {
      return out.map((file) => ({ ...file, path: file.path.slice(top.length + 1) }));
    }
  }
  return out;
}

/// Inflates with the browser's DecompressionStream, stopping past `size` bytes.
export async function inflateInBrowser(bytes, size) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
  const reader = stream.getReader();
  const parts = [];
  let length = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    length += value.length;
    if (length > size) {
      await reader.cancel();
      throw new Error("larger than it says");
    }
    parts.push(value);
  }
  const out = new Uint8Array(length);
  let at = 0;
  for (const part of parts) {
    out.set(part, at);
    at += part.length;
  }
  return out;
}
