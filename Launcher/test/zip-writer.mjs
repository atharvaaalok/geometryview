// A zip, written as a test needs it, faults and all: packages for catalogue tests
// (catalogues.test.mjs, page.test.mjs), and archives the reader must refuse.
import { readFileSync, readdirSync, statSync } from "node:fs";
import { join } from "node:path";
import { deflateRawSync } from "node:zlib";

let crcTable;
function crc32(bytes) {
  crcTable ??= Array.from({ length: 256 }, (_, n) => {
    let c = n;
    for (let k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    return c >>> 0;
  });
  let crc = 0xffffffff;
  for (const b of bytes) crc = crcTable[(crc ^ b) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}

/// `files`: [{ path, text | bytes, mode?, stored?, flags?, crc?, size? }], as the zip says them.
export function zip(files) {
  const locals = [];
  const central = [];
  let offset = 0;
  for (const file of files) {
    const content = file.bytes ?? Buffer.from(file.text ?? "");
    const packed = file.stored ? content : deflateRawSync(content);
    const name = Buffer.from(file.path);
    const crc = file.crc ?? crc32(content);
    const size = file.size ?? content.length;
    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(file.flags ?? 0x800, 6);
    local.writeUInt16LE(file.stored ? 0 : 8, 8);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(packed.length, 18);
    local.writeUInt32LE(size, 22);
    local.writeUInt16LE(name.length, 26);
    locals.push(local, name, packed);
    const entry = Buffer.alloc(46);
    entry.writeUInt32LE(0x02014b50, 0);
    entry.writeUInt16LE((3 << 8) | 20, 4);
    entry.writeUInt16LE(20, 6);
    entry.writeUInt16LE(file.flags ?? 0x800, 8);
    entry.writeUInt16LE(file.stored ? 0 : 8, 10);
    entry.writeUInt32LE(crc, 16);
    entry.writeUInt32LE(packed.length, 20);
    entry.writeUInt32LE(size, 24);
    entry.writeUInt16LE(name.length, 28);
    entry.writeUInt32LE(((file.mode ?? 0o100644) << 16) >>> 0, 38);
    entry.writeUInt32LE(offset, 42);
    central.push(entry, name);
    offset += 30 + name.length + packed.length;
  }
  const directory = Buffer.concat(central);
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50, 0);
  end.writeUInt16LE(files.length, 8);
  end.writeUInt16LE(files.length, 10);
  end.writeUInt32LE(directory.length, 12);
  end.writeUInt32LE(offset, 16);
  return new Uint8Array(Buffer.concat([...locals, directory, end]));
}


/// A folder's files, zipped, paths relative to it.
export function zipFolder(folder) {
  const files = [];
  const walk = (at) => {
    for (const name of readdirSync(join(folder, at)).sort()) {
      const path = at ? `${at}/${name}` : name;
      if (statSync(join(folder, path)).isDirectory()) walk(path);
      else files.push({ path, bytes: readFileSync(join(folder, path)) });
    }
  };
  walk("");
  return zip(files);
}
