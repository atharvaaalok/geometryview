#!/usr/bin/env node
// GeometryView's own catalogue (ADR 0023, decision 8; Docs/api/catalogues.md): the examples, each
// a zip in catalogue/, listed in geometryview-catalogue.json at the repository's root, which the
// viewer reads from GitHub's raw files (readable from any page, as the hosted site and the iPhone
// need).
//
//   node Tools/catalogue.mjs           packs any example whose version is new, and writes the list
//   node Tools/catalogue.mjs --check   says whether both are in step with the examples, and
//                                      downloads each listed package to check it; exits 1 if not
//
// A version once packed is never packed again: an example changed under the same version is
// refused, as its zip's SHA-256 is what viewers checked. Zips store their files uncompressed, with
// no times, so the same files make the same bytes on any computer and any Node.
//
// Other publishers' extensions are listed after the examples, as catalogue/listed.json gives them:
// a JSON array of catalogue entries (Docs/api/catalogue-1.schema.json's `extensions`), each
// package hosted by its publisher. Each is checked as the catalogue's schema says; --check
// downloads every version's package for every platform it lists, and checks it as an install
// would: its size and SHA-256, its signature if it has one, and its manifest.

import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, readdirSync, statSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { inflateRawSync } from "node:zlib";
import { checkCatalogue } from "../Web/viewer/api/catalogue.js";
import { checkPackage } from "../Web/viewer/api/install.js";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
const kRaw = "https://raw.githubusercontent.com/atharvaaalok/geometryview/main";
const kExamples = ["Docs/api/examples/extensions/styles", "Docs/api/examples/extensions/simulation"];
const kKeywords = {
  "com.aalok.geometryview.styles": ["style", "theme", "example"],
  "com.aalok.geometryview.simulation": ["simulation", "colour map", "heat", "example"],
};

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

/// `files` ([{ path, bytes }], in order) as a zip that stores them: the same bytes every time.
export function storedZip(files) {
  const parts = [];
  const central = [];
  let offset = 0;
  for (const { path, bytes } of files) {
    const name = Buffer.from(path);
    const crc = crc32(bytes);
    const header = (size, signature) => {
      const b = Buffer.alloc(size);
      b.writeUInt32LE(signature, 0);
      return b;
    };
    const local = header(30, 0x04034b50);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(0x800, 6); // names in UTF-8
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(bytes.length, 18);
    local.writeUInt32LE(bytes.length, 22);
    local.writeUInt16LE(name.length, 26);
    parts.push(local, name, bytes);
    const entry = header(46, 0x02014b50);
    entry.writeUInt16LE((3 << 8) | 20, 4);
    entry.writeUInt16LE(20, 6);
    entry.writeUInt16LE(0x800, 8);
    entry.writeUInt32LE(crc, 16);
    entry.writeUInt32LE(bytes.length, 20);
    entry.writeUInt32LE(bytes.length, 24);
    entry.writeUInt16LE(name.length, 28);
    entry.writeUInt32LE((0o100644 << 16) >>> 0, 38);
    entry.writeUInt32LE(offset, 42);
    central.push(entry, name);
    offset += 30 + name.length + bytes.length;
  }
  const directory = Buffer.concat(central);
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50, 0);
  end.writeUInt16LE(files.length, 8);
  end.writeUInt16LE(files.length, 10);
  end.writeUInt32LE(directory.length, 12);
  end.writeUInt32LE(offset, 16);
  return Buffer.concat([...parts, directory, end]);
}

// A folder's files, by path, sorted: what its zip holds. Hidden files are left out.
function folderFiles(folder) {
  const files = [];
  const walk = (at) => {
    for (const name of readdirSync(join(folder, at)).sort()) {
      if (name.startsWith(".")) continue;
      const path = at ? `${at}/${name}` : name;
      if (statSync(join(folder, path)).isDirectory()) walk(path);
      else files.push({ path, bytes: readFileSync(join(folder, path)) });
    }
  };
  walk("");
  return files;
}

/// The catalogue as the examples make it now: `{ json, zips: [{ file, bytes, fresh }], problems }`,
/// `fresh` for a version not yet packed. `problems` lists examples changed under a packed version.
export function build(at = root) {
  const problems = [];
  const zips = [];
  const extensions = [];
  for (const example of kExamples) {
    const folder = join(at, example);
    const manifest = JSON.parse(readFileSync(join(folder, "geometryview-extension.json"), "utf8"));
    const file = `${manifest.id}-${manifest.version}.zip`;
    const bytes = storedZip(folderFiles(folder));
    const kept = join(at, "catalogue", file);
    if (existsSync(kept) && !readFileSync(kept).equals(bytes)) {
      problems.push(`${example} changed, but its version is still ${manifest.version}, which is packed in ` +
                    `catalogue/${file}: give it a new version.`);
    }
    zips.push({ file, bytes, fresh: !existsSync(kept) });
    // Every version packed, newest first: those before this one are read from their zips' manifests.
    const versions = [{ manifest, file, bytes }];
    for (const older of existsSync(join(at, "catalogue")) ? readdirSync(join(at, "catalogue")).sort() : []) {
      if (!older.startsWith(`${manifest.id}-`) || !older.endsWith(".zip") || older === file) continue;
      const olderBytes = readFileSync(join(at, "catalogue", older));
      versions.push({ manifest: manifestIn(olderBytes), file: older, bytes: olderBytes });
    }
    versions.sort((a, b) => compare(b.manifest.version, a.manifest.version));
    extensions.push({
      id: manifest.id, name: manifest.name, publisher: manifest.publisher, description: manifest.description,
      keywords: kKeywords[manifest.id] ?? [], homepage: manifest.homepage,
      versions: versions.map((v) => ({
        version: v.manifest.version,
        engines: { geometryview: v.manifest.engines.geometryview },
        permissions: { network: v.manifest.permissions?.network ?? [],
                       ...(v.manifest.permissions?.files ? { files: v.manifest.permissions.files } : {}) },
        packages: { any: { url: `${kRaw}/catalogue/${v.file}`, size: v.bytes.length,
                           sha256: createHash("sha256").update(v.bytes).digest("hex") } },
      })),
    });
  }
  // Others' extensions, after the examples, as listed.json gives them.
  const listed = listedEntries(at, problems);
  for (const entry of listed) {
    if (extensions.some((e) => e.id === entry.id)) problems.push(`catalogue/listed.json lists ${entry.id} twice, or an example's id.`);
    else extensions.push(entry);
  }
  const json = {
    schema: "geometryview.catalogue/1",
    name: "GeometryView",
    owner: "GeometryView",
    homepage: "https://github.com/atharvaaalok/geometryview",
    extensions,
  };
  return { json: `${JSON.stringify(json, null, 2)}\n`, zips, problems, listed };
}

// catalogue/listed.json's entries, as written, once the catalogue's checks take every one whole;
// what is wrong with any goes on `problems`.
function listedEntries(at, problems) {
  const file = join(at, "catalogue", "listed.json");
  if (!existsSync(file)) return [];
  let entries;
  try {
    entries = JSON.parse(readFileSync(file, "utf8"));
  } catch (error) {
    problems.push(`catalogue/listed.json can't be read: ${error.message}`);
    return [];
  }
  if (!Array.isArray(entries)) {
    problems.push("catalogue/listed.json is a list of catalogue entries.");
    return [];
  }
  const { catalogue, problems: wrong, left } = checkCatalogue({ schema: "geometryview.catalogue/1", name: "Listed",
                                                                 extensions: entries });
  problems.push(...wrong.map((p) => `catalogue/listed.json: ${p}`));
  if (!catalogue || left > 0) return [];
  return entries;
}

/// Downloads each listed entry's every package and checks it as an install would: its size, its
/// SHA-256, its signature if it has one, and its manifest. Resolves to what is wrong, if anything.
export async function checkListed(entries, { fetch = globalThis.fetch } = {}) {
  const problems = [];
  const fetchBytes = async (url, most) => {
    const response = await fetch(url, { redirect: "follow" });
    if (!response.ok) throw new Error(`${url} answered ${response.status}.`);
    const bytes = new Uint8Array(await response.arrayBuffer());
    if (bytes.length > most) throw new Error(`${url} is larger than its entry says.`);
    return bytes;
  };
  const inflate = async (bytes, size) => new Uint8Array(inflateRawSync(bytes, { maxOutputLength: Math.max(size, 1) }));
  for (const entry of entries) {
    for (const version of entry.versions) {
      for (const [platform, zip] of Object.entries(version.packages)) {
        try {
          await checkPackage({ entry, pick: { ...version, zip, platform }, catalogue: "listed", fetchBytes, inflate,
                               version: null });
        } catch (error) {
          problems.push(`${entry.id} ${version.version} (${platform}): ${error.message}`);
        }
      }
    }
  }
  return problems;
}

// The manifest in one of our stored zips.
function manifestIn(bytes) {
  for (let at = 0; bytes.readUInt32LE(at) === 0x04034b50;) {
    const size = bytes.readUInt32LE(at + 18);
    const nameLength = bytes.readUInt16LE(at + 26);
    const name = bytes.subarray(at + 30, at + 30 + nameLength).toString();
    const start = at + 30 + nameLength;
    if (name === "geometryview-extension.json") return JSON.parse(bytes.subarray(start, start + size).toString());
    at = start + size;
  }
  throw new Error("A zip in catalogue/ has no manifest.");
}

function compare(a, b) {
  const [x, y] = [a, b].map((v) => v.split(/[.-]/).slice(0, 3).map(Number));
  return x[0] - y[0] || x[1] - y[1] || x[2] - y[2];
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const { json, zips, problems } = build();
  const listed = join(root, "geometryview-catalogue.json");
  if (problems.length > 0) {
    console.error(problems.join("\n"));
    process.exit(1);
  }
  if (process.argv.includes("--check")) {
    const stale = zips.filter((z) => z.fresh).map((z) => `catalogue/${z.file} isn't packed`);
    if (!existsSync(listed) || readFileSync(listed, "utf8") !== json) stale.push("geometryview-catalogue.json is out of step");
    const wrong = await checkListed(build().listed);
    if (wrong.length > 0) {
      console.error(wrong.join("\n"));
      process.exit(1);
    }
    if (stale.length > 0) {
      console.error(`${stale.join("\n")}\nRun node Tools/catalogue.mjs.`);
      process.exit(1);
    }
    console.log("The catalogue is in step with the examples.");
  } else {
    mkdirSync(join(root, "catalogue"), { recursive: true });
    for (const zip of zips.filter((z) => z.fresh)) {
      writeFileSync(join(root, "catalogue", zip.file), zip.bytes);
      console.log(`packed catalogue/${zip.file}`);
    }
    writeFileSync(listed, json);
    console.log("wrote geometryview-catalogue.json");
  }
}
