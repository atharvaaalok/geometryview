// The packages the person added (ADR 0023, decision 7): each a folder with a manifest,
// geometryview-extension.json (checked by Web/viewer/api/manifest.js, shared with the page), kept
// in ~/.geometryview/extensions/<id>/<version>/, or, for one the person is writing, used where it
// is ("linked"): a program's description, `geometryview programs add linter.json`, is a manifest
// with `outside` alone, linked where it is. extensions.json says which are installed and which
// enabled, beside the person's order of programs (order.mjs), which it keeps as it finds it.

import { randomBytes } from "node:crypto";
import { accessSync, closeSync, constants, fstatSync, lstatSync, mkdirSync, openSync, readFileSync, readSync, readdirSync,
         realpathSync, renameSync, rmSync, statSync, writeFileSync } from "node:fs";
import { basename, delimiter, dirname, isAbsolute, join, relative, resolve, sep } from "node:path";
import { shared } from "./shared.mjs";

const { checkManifest, kManifestFile, namedOnPath, outsideFor, platformKey } = await import(shared("api/manifest.js"));
const { catalogueAddress } = await import(shared("api/catalogue.js"));
export { kManifestFile };

const kMostFiles = 20_000;
const kMostBytes = 512 << 20; // a package, unpacked
const kMostRead = 12 << 20; // a file an extension reads from its package, as its messages carry it
const kSkipped = new Set([".git", ".DS_Store"]);

/// extensions.json in `home`: what is installed and enabled, and the order. Always an object.
export function readKept(home) {
  try {
    const kept = JSON.parse(readFileSync(join(home, "extensions.json"), "utf8"));
    if (kept && typeof kept === "object" && !Array.isArray(kept)) return kept;
  } catch {
    // none yet, or not readable
  }
  return {};
}

/// Writes extensions.json whole, or not at all, readable by its owner alone.
export function writeKept(home, kept) {
  mkdirSync(home, { recursive: true, mode: 0o700 });
  const path = join(home, "extensions.json");
  const temporary = `${path}.${process.pid}.${randomBytes(4).toString("hex")}.tmp`;
  writeFileSync(temporary, `${JSON.stringify(kept, null, 2)}\n`, { mode: 0o600 });
  renameSync(temporary, path);
}

// Each installed package, as extensions.json records it: { version, enabled, folder?, manifest? },
// a linked one's folder, and its manifest's name there if it isn't geometryview-extension.json.
/// Where a command named alone is on `path`, a PATH: the first runnable file by that name, as found
/// there (a link stays one, so what it points to after an upgrade runs), or null.
export function onPath(name, path, { platform = process.platform, extensions = process.env.PATHEXT } = {}) {
  const names = platform === "win32"
    ? [name, ...(extensions ?? ".COM;.EXE;.BAT;.CMD").split(";").filter(Boolean).map((e) => name + e.toLowerCase())]
    : [name];
  for (const folder of String(path ?? "").split(delimiter)) {
    if (!folder || !isAbsolute(folder)) continue; // "." and the like would mean wherever it starts
    for (const each of names) {
      const candidate = join(folder, each);
      try {
        if (!statSync(candidate).isFile()) continue;
        if (platform !== "win32") accessSync(candidate, constants.X_OK);
        return candidate;
      } catch {
        // not here
      }
    }
  }
  return null;
}

function installedOf(kept) {
  const installed = kept.installed && typeof kept.installed === "object" && !Array.isArray(kept.installed)
    ? kept.installed : {};
  return Object.fromEntries(Object.entries(installed).filter(([, entry]) =>
    entry && typeof entry === "object" && typeof entry.version === "string"));
}

// Where each package from a catalogue was installed from: `{ id: { catalogue, key } }`.
function pinsOf(kept) {
  const pins = kept.pins && typeof kept.pins === "object" && !Array.isArray(kept.pins) ? kept.pins : {};
  return Object.fromEntries(Object.entries(pins).filter(([, pin]) =>
    pin && typeof pin === "object" && typeof pin.catalogue === "string" && (pin.key === null || typeof pin.key === "string"))
    .map(([id, pin]) => [id, { ...pin, catalogue: catalogueAddress(pin.catalogue) }]));
}

// The files of a package's folder, checked: regular files and folders alone, no links, nothing
// past the limits. Returns their paths, relative, with / between folders.
function filesOf(folder) {
  const files = [];
  let bytes = 0;
  const walk = (at) => {
    for (const name of readdirSync(join(folder, at)).sort()) {
      if (kSkipped.has(name)) continue;
      const path = at ? `${at}/${name}` : name;
      if (/[\u0000-\u001f\\:]/.test(name)) throw new Error(`${path}: a package's file names are plain.`);
      const info = lstatSync(join(folder, path));
      if (info.isSymbolicLink()) throw new Error(`${path} is a link: a package holds its files itself.`);
      if (info.isDirectory()) {
        walk(path);
      } else if (info.isFile()) {
        files.push(path);
        bytes += info.size;
        if (files.length > kMostFiles) throw new Error(`A package has ${kMostFiles} files at most.`);
        if (bytes > kMostBytes) throw new Error(`A package is ${kMostBytes >> 20} MB at most.`);
      } else {
        throw new Error(`${path} is not a file or a folder.`);
      }
    }
  };
  walk("");
  return files;
}

/// A package's manifest, read from its folder and checked: `{ manifest, problems }`.
export function readManifest(folder, version, file = kManifestFile) {
  let json;
  try {
    json = JSON.parse(readFileSync(join(folder, file), "utf8"));
  } catch (error) {
    return { manifest: null, problems: [error.code === "ENOENT" ? `There is no ${file} in ${folder}.`
      : `${file} is not JSON: ${error.message}`] };
  }
  return checkManifest(json, { version });
}

export class Packages {
  #home;
  #version;

  /// `home` is the launcher's folder (run-file.mjs); `version` the viewer's, which a package's
  /// manifest must allow.
  #path;
  #platform;

  /// `path` is the PATH a program's command named alone is looked for on as it is added: the
  /// person's, as the CLI has it.
  constructor(home, { version, path = process.env.PATH ?? "", platform = platformKey(process.platform, process.arch) }) {
    this.#home = home;
    this.#version = version;
    this.#path = path;
    this.#platform = platform;
  }

  /// Where copied packages are kept.
  get folder() {
    return join(this.#home, "extensions");
  }

  // A package's folder: where it is linked from, or its copy.
  #folderOf(id, entry) {
    return entry.folder ?? join(this.folder, id, entry.version);
  }

  /// Every installed package: `{ id, version, enabled, linked, folder, manifest, problems }`. One
  /// whose manifest has problems now (its folder changed since) has no manifest, and runs nothing.
  list() {
    return Object.entries(installedOf(readKept(this.#home))).map(([id, entry]) => this.#entry(id, entry));
  }

  /// One installed package, as list() gives it, or null.
  get(id) {
    const entry = installedOf(readKept(this.#home))[id];
    return entry ? this.#entry(id, entry) : null;
  }

  #entry(id, entry) {
    const folder = this.#folderOf(id, entry);
    const file = entry.folder && typeof entry.manifest === "string" && !entry.manifest.includes("/") ? entry.manifest
      : kManifestFile;
    const { manifest, problems } = readManifest(folder, this.#version, file);
    if (manifest && manifest.id !== id) problems.push(`Its manifest's id is now ${manifest.id}, not ${id}.`);
    const paths = entry.paths && typeof entry.paths === "object" && !Array.isArray(entry.paths)
      ? Object.fromEntries(Object.entries(entry.paths).filter(([, path]) => typeof path === "string" && isAbsolute(path))) : {};
    return { id, version: manifest?.version ?? entry.version, enabled: entry.enabled !== false,
             linked: typeof entry.folder === "string", folder, manifest: problems.length === 0 ? manifest : null,
             problems, catalogue: typeof entry.catalogue === "string" ? catalogueAddress(entry.catalogue) : null,
             publisherKey: typeof entry.publisherKey === "string" ? entry.publisherKey : null, paths };
  }

  /// Adds the package in `source`, a folder with a manifest, enabled: a copy, or with `link`, the
  /// folder itself, as one the person is writing is used. `source` may be a program's
  /// description instead, a manifest with `outside` alone, which is linked. Replaces an earlier
  /// version of it, enabled as it was. `from`, for one installed from a catalogue, is recorded:
  /// `{ catalogue, publisherKey }`. Returns its entry; throws with what is wrong, and changes
  /// nothing, if it can't.
  add(source, { link = false, outsideOnly = false, from: origin = null } = {}) {
    let from = realpathSync(resolve(source));
    let file = kManifestFile;
    if (statSync(from).isFile()) {
      file = basename(from);
      from = dirname(from);
      link = true;
    } else if (outsideOnly && !link) {
      link = true;
    }
    const { manifest, problems } = readManifest(from, this.#version, file);
    if (!manifest) throw Object.assign(new Error(`${join(from, file)} can't be added:\n  ${problems.join("\n  ")}`), { problems });
    if (outsideOnly && manifest.inside) {
      throw new Error(`${manifest.name} runs inside the viewer too: add it with geometryview extensions add.`);
    }
    if (file !== kManifestFile && manifest.inside) {
      throw new Error(`A program's description has outside alone; ${manifest.name} runs inside the viewer too, so ` +
                      `it is a package: a folder with ${kManifestFile}.`);
    }
    // Checked, linked or not: its files are what run. A description's folder isn't a package's,
    // and only what it names is.
    const files = file === kManifestFile ? filesOf(from) : null;
    for (const path of [manifest.inside?.module, ...manifest.contributes.panels.map((p) => p.page),
                        ...manifest.contributes.styles, manifest.icon, manifest.readme].filter(Boolean)) {
      const has = files ? files.includes(path) : statSync(join(from, path), { throwIfNoEntry: false })?.isFile();
      if (!has) throw new Error(`${from} can't be added: its manifest names ${path}, which it doesn't have.`);
    }
    // Its program's command, named alone: looked for on the PATH now, once, and run from where it
    // was found, whatever PATH the launcher has. A package from a catalogue runs what it holds.
    const named = Object.values(manifest.outside ?? {}).find((outside) => namedOnPath(outside.command));
    if (named && origin?.catalogue) {
      throw new Error(`${manifest.name} runs ${named.command} from the PATH: only a package you add from a folder ` +
                      "of your own may.");
    }
    const here = outsideFor(manifest, this.#platform);
    // Its program, a file it holds, marked as one, so it is refused now, not only as it starts.
    if (here && here.command !== "node" && !namedOnPath(here.command)) {
      const program = resolve(from, here.command);
      const real = statSync(program, { throwIfNoEntry: false })?.isFile() ? realpathSync(program) : null;
      if (!real || !real.startsWith(from + sep) || (files && !files.includes(relative(from, real).split(sep).join("/")))) {
        throw new Error(`${from} can't be added: its manifest runs ${here.command}, which it doesn't have.`);
      }
      try {
        accessSync(real, constants.X_OK);
      } catch {
        throw new Error(`${from} can't be added: ${here.command} isn't marked as a program: chmod +x it, and add it again.`);
      }
    }
    const paths = {};
    if (here && namedOnPath(here.command)) {
      const found = onPath(here.command, this.#path, { platform: this.#platform.split("-")[0] });
      if (!found) {
        throw new Error(`${manifest.name} runs ${here.command}, which isn't on your PATH: install it, or put its ` +
                        "folder on your PATH, and add it again.");
      }
      paths[here.command] = found;
    }
    const kept = readKept(this.#home);
    const installed = installedOf(kept);
    const was = installed[manifest.id];
    let entry;
    if (link) {
      entry = { version: manifest.version, enabled: true, folder: from,
                ...(file !== kManifestFile ? { manifest: file } : {}),
                ...(Object.keys(paths).length > 0 ? { paths } : {}) };
    } else {
      const target = join(this.folder, manifest.id, manifest.version);
      if (from === target || from.startsWith(join(this.folder, manifest.id) + sep)) {
        throw new Error(`${from} is the package's own copy already.`);
      }
      const partial = `${target}.${process.pid}.partial`;
      rmSync(partial, { recursive: true, force: true });
      mkdirSync(partial, { recursive: true, mode: 0o700 });
      try {
        for (const path of files) copyFile(join(from, path), join(partial, path));
        rmSync(target, { recursive: true, force: true });
        renameSync(partial, target);
      } catch (error) {
        rmSync(partial, { recursive: true, force: true });
        throw error;
      }
      entry = { version: manifest.version, enabled: origin && was ? was.enabled !== false : true,
                ...(origin?.catalogue ? { catalogue: origin.catalogue } : {}),
                ...(origin?.publisherKey ? { publisherKey: origin.publisherKey } : {}),
                ...(Object.keys(paths).length > 0 ? { paths } : {}) };
    }
    installed[manifest.id] = entry;
    // Where one from a catalogue came from, and its key, are kept after it is removed: installed
    // again from elsewhere, it starts again (catalogues.mjs).
    const pins = pinsOf(kept);
    if (origin?.catalogue) pins[manifest.id] = { catalogue: origin.catalogue, key: origin.publisherKey ?? null };
    writeKept(this.#home, { ...readKept(this.#home), installed, ...(Object.keys(pins).length > 0 ? { pins } : {}) });
    // Its other versions' copies go, once this one is the one installed.
    if (was && !was.folder && (link || was.version !== manifest.version)) {
      rmSync(join(this.folder, manifest.id, was.version), { recursive: true, force: true });
    }
    return this.#entry(manifest.id, entry);
  }

  /// Where the program `id` runs, its `command` named alone, is on the PATH, for one kept before
  /// 0.12, which recorded no place for it: looked for as add() looks, its relative folders left out,
  /// and kept, so it is looked for once. Returns the place, or null if it isn't there.
  locate(id, command) {
    const found = onPath(command, this.#path, { platform: this.#platform.split("-")[0] });
    const kept = readKept(this.#home);
    const installed = installedOf(kept);
    if (found && installed[id]) {
      const paths = installed[id].paths && typeof installed[id].paths === "object" && !Array.isArray(installed[id].paths)
        ? installed[id].paths : {};
      installed[id] = { ...installed[id], paths: { ...paths, [command]: found } };
      writeKept(this.#home, { ...kept, installed });
    }
    return found;
  }

  /// Where the package `id` was last installed from a catalogue, and by which key:
  /// `{ catalogue, key }`, kept after it is removed; or null.
  pin(id) {
    return pinsOf(readKept(this.#home))[id] ?? null;
  }

  /// Takes a package away: its copy, or, if linked, only its record; its storage stays, as the
  /// person's. Returns whether there was one.
  remove(id) {
    const kept = readKept(this.#home);
    const installed = installedOf(kept);
    const entry = installed[id];
    if (!entry) return false;
    delete installed[id];
    writeKept(this.#home, { ...kept, installed });
    if (!entry.folder && /^[a-z0-9.-]+$/.test(id)) rmSync(join(this.folder, id), { recursive: true, force: true });
    return true;
  }

  /// Enables or disables a package. Returns whether there was one.
  enable(id, enabled) {
    const kept = readKept(this.#home);
    const installed = installedOf(kept);
    if (!installed[id]) return false;
    installed[id] = { ...installed[id], enabled: Boolean(enabled) };
    writeKept(this.#home, { ...kept, installed });
    return true;
  }

  /// A file of an installed package, as bytes: its path as the manifest gives paths. Throws if
  /// there is none, or it reaches out of the package.
  read(id, path, most = kMostRead) {
    const entry = this.get(id);
    if (!entry?.manifest) throw new Error(`There is no package ${id} installed.`);
    if (typeof path !== "string" || !/^(?!\/)(?!.*(^|\/)\.\.(\/|$))[A-Za-z0-9._/-]{1,256}$/.test(path)) {
      throw new Error("A path in a package is relative, with / between folders, and no \"..\".");
    }
    const root = realpathSync(entry.folder);
    const file = realpathSync(join(root, path));
    if (!file.startsWith(root + sep)) throw new Error(`${path} is not in the package.`);
    const descriptor = openSync(file, "r");
    try {
      const info = fstatSync(descriptor);
      if (!info.isFile()) throw new Error(`${path} is not a file.`);
      if (info.size > most) throw new Error(`${path} is over ${most >> 20} MB: too large to read through the viewer.`);
      const bytes = Buffer.alloc(info.size);
      let at = 0;
      while (at < info.size) {
        const read = readSync(descriptor, bytes, at, info.size - at, at);
        if (read === 0) break;
        at += read;
      }
      return bytes.subarray(0, at);
    } finally {
      closeSync(descriptor);
    }
  }

  /// A path for messages: relative to the person's home folder where it is in it.
  static shown(path, home) {
    const inside = relative(home, path);
    return inside && !inside.startsWith("..") && !inside.startsWith(sep) ? `~/${inside}` : path;
  }
}

// Copies one file, made only its owner can change, keeping whether it runs.
function copyFile(from, to) {
  mkdirSync(dirname(to), { recursive: true, mode: 0o700 });
  const mode = lstatSync(from).mode & 0o755;
  writeFileSync(to, readFileSync(from), { mode: mode | 0o600 });
}
