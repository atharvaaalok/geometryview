// The person's catalogues, and installing from them (ADR 0023, decision 8; Docs/api/catalogues.md).
// A catalogue is one JSON file at a URL (Web/viewer/api/catalogue.js reads it, shared with the
// page); GeometryView's own is always listed, and the person may add others, each marked "Not
// checked by GeometryView". Installing takes two steps, so the person decides on what they will
// run: `prepare` downloads a package, checks its size, SHA-256 and signature, unpacks it safely
// and reads its manifest, for the install sheet; `install` adds it, once the person chose to.

import { randomBytes } from "node:crypto";
import { mkdirSync, readFileSync, readdirSync, renameSync, rmSync, statSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { inflateRawSync } from "node:zlib";
import { kManifestFile } from "./packages.mjs";
import { shared } from "./shared.mjs";

const { allowedUrl, checkCatalogue, kCatalogueBytes, kDefaultCatalogue, keyFingerprint, pickVersion,
        searchCatalogues, sha256Hex, verifySignature } = await import(shared("api/catalogue.js"));
const { checkManifest, outsideFor } = await import(shared("api/manifest.js"));
const { unzip } = await import(shared("api/zip.js"));

const kFreshMs = 10 * 60_000; // a catalogue is fetched again after this, or when asked
const kPreparedMs = 15 * 60_000; // a prepared package waits this long for the person
const kCatalogues = 32;
const kTimeoutMs = 30_000;

/// Reads `url` whole, `most` bytes at most, following redirects to https alone. Throws with why.
export async function fetchBytes(url, most, { fetch = globalThis.fetch, timeoutMs = kTimeoutMs } = {}) {
  if (!allowedUrl(url)) throw new Error(`${url} isn't https, or http on this computer.`);
  const answer = await fetch(url, { redirect: "follow", signal: AbortSignal.timeout(timeoutMs),
                                    headers: { accept: "application/json, application/zip, */*" } });
  if (!allowedUrl(answer.url || url)) throw new Error(`${url} sent it on to ${answer.url}, which isn't https.`);
  if (!answer.ok) throw new Error(`${url} answered ${answer.status}.`);
  const declared = Number(answer.headers.get("content-length"));
  if (declared > most) throw new Error(`${url} is ${declared} bytes, more than ${most}.`);
  const parts = [];
  let length = 0;
  for await (const part of answer.body) {
    length += part.length;
    if (length > most) throw new Error(`${url} is more than ${most} bytes.`);
    parts.push(part);
  }
  return new Uint8Array(Buffer.concat(parts));
}

const inflate = async (bytes, size) => new Uint8Array(inflateRawSync(bytes, { maxOutputLength: Math.max(size, 1) }));

export class Catalogues {
  #home;
  #packages;
  #version;
  #platform;
  #fetch;
  #default;
  #fetched = new Map(); // url to { at, name, catalogue, problems, left, error }
  #prepared = new Map(); // ticket to { folder, id, version, catalogue, publisherKey, at }

  /// `packages` is the launcher's Packages; `version` GeometryView's; `platform` this computer's,
  /// as manifests name them. `defaultCatalogue` is GeometryView's own, or null for none, as in
  /// tests, which must not reach the network.
  constructor({ home, packages, version, platform, fetch = globalThis.fetch, defaultCatalogue = kDefaultCatalogue }) {
    this.#home = home;
    this.#packages = packages;
    this.#version = version;
    this.#platform = platform;
    this.#fetch = fetch;
    this.#default = defaultCatalogue || null;
    // What a launcher that stopped left waiting goes, once it is surely not waiting still.
    try {
      const folder = join(home, "extensions");
      for (const name of readdirSync(folder)) {
        const path = join(folder, name);
        if (name.startsWith(".incoming-") && Date.now() - statSync(path).mtimeMs > kPreparedMs) {
          rmSync(path, { recursive: true, force: true });
        }
      }
    } catch {
      // none yet
    }
  }

  #keptPath() {
    return join(this.#home, "catalogues.json");
  }

  // The URLs the person added, in the order they did.
  #added() {
    try {
      const kept = JSON.parse(readFileSync(this.#keptPath(), "utf8"));
      return Array.isArray(kept?.catalogues) ? kept.catalogues.filter((url) => allowedUrl(url)).slice(0, kCatalogues) : [];
    } catch {
      return [];
    }
  }

  #writeAdded(urls) {
    mkdirSync(this.#home, { recursive: true, mode: 0o700 });
    const path = this.#keptPath();
    const temporary = `${path}.${process.pid}.${randomBytes(4).toString("hex")}.tmp`;
    writeFileSync(temporary, `${JSON.stringify({ catalogues: urls }, null, 2)}\n`, { mode: 0o600 });
    renameSync(temporary, path);
  }

  /// The catalogues' URLs: GeometryView's own first, then the person's.
  urls() {
    return [...(this.#default ? [this.#default] : []), ...this.#added().filter((url) => url !== this.#default)];
  }

  /// Whether GeometryView checked a catalogue: its own alone.
  checked(url) {
    return url === this.#default;
  }

  // A catalogue, fetched unless it was lately; never throws: what went wrong is its `error`.
  async #source(url, { fresh = false } = {}) {
    const known = this.#fetched.get(url);
    if (known && !fresh && Date.now() - known.at < kFreshMs) return known;
    let source;
    try {
      const bytes = await fetchBytes(url, kCatalogueBytes, { fetch: this.#fetch });
      const { catalogue, problems, left } = checkCatalogue(JSON.parse(new TextDecoder().decode(bytes)));
      source = catalogue ? { at: Date.now(), name: catalogue.name, catalogue, problems, left, error: "" }
        : { at: Date.now(), name: "", catalogue: null, problems, left: 0, error: problems[0] };
    } catch (error) {
      // One read before stays in use while this one can't be, as when offline.
      if (known?.catalogue) return { ...known, error: `Not read again: ${error.message}` };
      source = { at: Date.now(), name: "", catalogue: null, problems: [], left: 0,
                 error: error instanceof SyntaxError ? "It isn't JSON." : error.message };
    }
    this.#fetched.set(url, source);
    return source;
  }

  /// Each catalogue: `{ url, name, checked, count, left, problems, error }`. `fresh` fetches each
  /// again.
  async list({ fresh = false } = {}) {
    const urls = this.urls();
    const sources = await Promise.all(urls.map((url) => this.#source(url, { fresh })));
    return urls.map((url, i) => ({ url, name: sources[i].name || url, checked: this.checked(url),
                                   count: sources[i].catalogue?.extensions.length ?? 0, left: sources[i].left,
                                   problems: sources[i].problems.slice(0, 20), error: sources[i].error }));
  }

  /// Adds a catalogue the person gives, once it reads as one. Returns its entry in list().
  async add(url) {
    if (!allowedUrl(url)) throw new Error("A catalogue is at an https URL, or http on this computer.");
    const source = await this.#source(url, { fresh: true });
    if (!source.catalogue) throw new Error(`${url} can't be added: ${source.error}`);
    const added = this.#added().filter((u) => u !== url);
    if (url !== this.#default) {
      if (added.length >= kCatalogues) throw new Error(`The person keeps ${kCatalogues} catalogues at most.`);
      this.#writeAdded([...added, url]);
    }
    return (await this.list()).find((c) => c.url === url);
  }

  /// Takes a catalogue away; GeometryView's own stays. Packages installed from it stay too.
  remove(url) {
    if (url === this.#default) throw new Error("GeometryView's own catalogue stays.");
    const added = this.#added();
    if (!added.includes(url)) return false;
    this.#writeAdded(added.filter((u) => u !== url));
    this.#fetched.delete(url);
    return true;
  }

  /// Packages across the catalogues matching `query`, best first, each with what the install
  /// sheet and the list need: the newest version that runs here, if any, and the one installed.
  async search(query = "") {
    const urls = this.urls();
    const sources = await Promise.all(urls.map((url) => this.#source(url)));
    const found = searchCatalogues(urls.map((url, i) => ({ url, name: sources[i].name || url, checked: this.checked(url),
                                                           catalogue: sources[i].catalogue })), query);
    return found.slice(0, 200).map(({ entry, catalogue }) => this.#summary(entry, catalogue));
  }

  #summary(entry, catalogue) {
    const pick = pickVersion(entry, { version: this.#version, platform: this.#platform });
    const installed = this.#packages.get(entry.id);
    return {
      id: entry.id, name: entry.name, publisher: entry.publisher, description: entry.description,
      keywords: entry.keywords, icon: entry.icon, homepage: entry.homepage, catalogue,
      version: pick?.version ?? entry.versions[0].version, runs: Boolean(pick),
      why: pick ? "" : `No version of it runs here: GeometryView ${this.#version} on ${this.#platform}.`,
      permissions: pick?.permissions ?? entry.versions[0].permissions,
      installed: installed?.version ?? null,
      update: Boolean(installed && pick && installed.catalogue === catalogue.url && installed.version !== pick.version),
    };
  }

  /// Updates for packages installed from a catalogue: `[{ id, name, installed, version, catalogue }]`.
  async updates() {
    const out = [];
    for (const installed of this.#packages.list()) {
      if (!installed.catalogue || installed.linked) continue;
      const source = await this.#source(installed.catalogue);
      const entry = source.catalogue?.extensions.find((e) => e.id === installed.id);
      const pick = entry && pickVersion(entry, { version: this.#version, platform: this.#platform });
      if (pick && pick.version !== installed.version) {
        out.push({ id: installed.id, name: entry.name, installed: installed.version, version: pick.version,
                   catalogue: installed.catalogue });
      }
    }
    return out;
  }

  /// Downloads `id` from the catalogue at `catalogue` (or the first that lists it), checks it and
  /// unpacks it to wait for the person. Returns what the install sheet shows: `{ ticket, id, name,
  /// publisher, version, description, catalogue, checked, permissions, runs: { inside, outside },
  /// contributes, signed, installed }`, the permissions the manifest's own. Throws with why.
  async prepare({ id, catalogue = null, version = null }) {
    this.#expire();
    let url = catalogue;
    let entry = null;
    for (const candidate of catalogue ? [catalogue] : this.urls()) {
      if (catalogue && !this.urls().includes(catalogue)) throw new Error(`${catalogue} isn't one of the person's catalogues.`);
      const source = await this.#source(candidate);
      entry = source.catalogue?.extensions.find((e) => e.id === id) ?? null;
      if (entry) {
        url = candidate;
        break;
      }
      if (catalogue && source.error) throw new Error(`${candidate} can't be read: ${source.error}`);
    }
    if (!entry) throw new Error(`No catalogue lists ${id}.`);
    const pick = pickVersion(entry, { version: this.#version, platform: this.#platform, wanted: version });
    if (!pick) {
      throw new Error(`No version of ${entry.name}${version ? ` ${version}` : ""} runs here: GeometryView ` +
                      `${this.#version} on ${this.#platform}.`);
    }
    const zip = pick.zip;
    const bytes = await fetchBytes(zip.url, zip.size, { fetch: this.#fetch, timeoutMs: 5 * 60_000 });
    if (bytes.length !== zip.size) throw new Error(`${entry.name}'s package is ${bytes.length} bytes; its catalogue says ${zip.size}.`);
    if ((await sha256Hex(bytes)) !== zip.sha256) {
      throw new Error(`${entry.name}'s package isn't the one its catalogue lists: its SHA-256 doesn't match.`);
    }
    // A signature, where there is one, is checked; a package signed before is signed by the same
    // key again.
    const before = this.#packages.get(id);
    let signed = null;
    if (zip.signature) {
      const signature = new TextDecoder().decode(await fetchBytes(zip.signature.url, 4096, { fetch: this.#fetch }));
      if (!(await verifySignature(bytes, signature, zip.signature.publisherKey))) {
        throw new Error(`${entry.name}'s package isn't signed by the key its catalogue gives.`);
      }
      signed = { publisher: entry.publisher, key: await keyFingerprint(zip.signature.publisherKey) };
    }
    if (before?.publisherKey && before.publisherKey !== zip.signature?.publisherKey) {
      throw new Error(`${entry.name} was signed by ${await keyFingerprint(before.publisherKey)} when it was installed; ` +
                      `this version is ${zip.signature ? `signed by ${signed.key}` : "not signed"}. It is not installed.`);
    }
    const files = await unzip(bytes, { inflate, root: kManifestFile });
    const manifestFile = files.find((file) => file.path === kManifestFile);
    if (!manifestFile) throw new Error(`${entry.name}'s package has no ${kManifestFile} at its root.`);
    let json;
    try {
      json = JSON.parse(new TextDecoder().decode(manifestFile.bytes));
    } catch {
      throw new Error(`${entry.name}'s ${kManifestFile} isn't JSON.`);
    }
    const { manifest, problems } = checkManifest(json, { version: this.#version });
    if (!manifest) throw new Error(`${entry.name}'s manifest can't be used:\n  ${problems.join("\n  ")}`);
    if (manifest.id !== id || manifest.version !== pick.version) {
      throw new Error(`The package is ${manifest.id} ${manifest.version}; its catalogue says ${id} ${pick.version}.`);
    }
    const ticket = randomBytes(12).toString("hex");
    const folder = join(this.#home, "extensions", `.incoming-${ticket}`);
    try {
      for (const file of files) {
        const path = join(folder, ...file.path.split("/"));
        mkdirSync(dirname(path), { recursive: true, mode: 0o700 });
        writeFileSync(path, file.bytes, { mode: 0o600 });
      }
    } catch (error) {
      rmSync(folder, { recursive: true, force: true });
      throw error;
    }
    this.#prepared.set(ticket, { folder, id, version: manifest.version, catalogue: url,
                                 publisherKey: zip.signature?.publisherKey ?? null, at: Date.now() });
    return {
      ticket, id, name: manifest.name, publisher: manifest.publisher, version: manifest.version,
      description: manifest.description, homepage: manifest.homepage ?? "", license: manifest.license ?? "",
      catalogue: { url, name: this.#fetched.get(url)?.name || url, checked: this.checked(url) },
      permissions: manifest.permissions,
      runs: { inside: Boolean(manifest.inside), outside: Boolean(manifest.outside) },
      contributes: { commands: manifest.contributes.commands.length, panels: manifest.contributes.panels.length,
                     styles: manifest.contributes.styles.length, hooks: manifest.contributes.hooks },
      signed, installed: before?.version ?? null, bytes: bytes.length,
    };
  }

  /// Installs what `prepare` got under `ticket`, as the person chose. Returns its entry.
  install(ticket) {
    this.#expire();
    const prepared = this.#prepared.get(ticket);
    if (!prepared) throw new Error("That package isn't waiting to be installed: it was installed, cancelled, or waited too long.");
    this.#prepared.delete(ticket);
    try {
      return this.#packages.add(prepared.folder, { from: { catalogue: prepared.catalogue, publisherKey: prepared.publisherKey } });
    } finally {
      rmSync(prepared.folder, { recursive: true, force: true });
    }
  }

  /// Forgets what `prepare` got under `ticket`, as the person cancelled.
  cancel(ticket) {
    const prepared = this.#prepared.get(ticket);
    this.#prepared.delete(ticket);
    if (prepared) rmSync(prepared.folder, { recursive: true, force: true });
  }

  #expire() {
    for (const [ticket, prepared] of this.#prepared) {
      if (Date.now() - prepared.at > kPreparedMs) this.cancel(ticket);
    }
  }

  /// Forgets everything waiting, as the launcher stops.
  close() {
    for (const ticket of [...this.#prepared.keys()]) this.cancel(ticket);
  }
}

/// What the Extensions page shows of an installed package.
export function installedSummary(entry, { catalogues, runner = null, platform }) {
  const manifest = entry.manifest;
  const program = runner?.list().find((p) => p.id === entry.id) ?? null;
  return {
    id: entry.id, name: manifest?.name ?? entry.id, publisher: manifest?.publisher ?? "", version: entry.version,
    description: manifest?.description ?? "", homepage: manifest?.homepage ?? "", enabled: entry.enabled,
    linked: entry.linked, problems: entry.problems,
    catalogue: entry.catalogue ? { url: entry.catalogue, checked: catalogues.checked(entry.catalogue) } : null,
    signed: Boolean(entry.publisherKey), permissions: manifest?.permissions ?? { network: [] },
    runs: { inside: Boolean(manifest?.inside), outside: Boolean(manifest && outsideFor(manifest, platform)) },
    contributes: manifest ? { commands: manifest.contributes.commands.length, panels: manifest.contributes.panels.length,
                              styles: manifest.contributes.styles.length, hooks: manifest.contributes.hooks } : null,
    program: program ? { state: program.state, why: program.why } : null,
  };
}

/// The calls a viewer's Extensions page makes on the launcher (bridge.mjs, `oncall`): the
/// person's own interface, which alone installs. `{ method: (params) => result }`.
export function extensionCalls({ packages, catalogues, runner = null, platform }) {
  const summary = (entry) => installedSummary(entry, { catalogues, runner, platform });
  const id = (params) => {
    if (typeof params.id !== "string" || params.id.length === 0) throw new Error("Which package: its id.");
    return params.id;
  };
  return {
    "extensions.list": async () => ({ installed: packages.list().map(summary), updates: await catalogues.updates() }),
    "extensions.catalogues": async (params) => ({ catalogues: await catalogues.list({ fresh: params.fresh === true }) }),
    "extensions.addCatalogue": async (params) => ({ catalogue: await catalogues.add(String(params.url ?? "")) }),
    "extensions.removeCatalogue": (params) => ({ removed: catalogues.remove(String(params.url ?? "")) }),
    "extensions.search": async (params) => ({ results: await catalogues.search(String(params.query ?? "")) }),
    "extensions.prepare": (params) => catalogues.prepare({
      id: id(params), catalogue: typeof params.catalogue === "string" ? params.catalogue : null,
      version: typeof params.version === "string" ? params.version : null,
    }),
    "extensions.install": (params) => ({ installed: summary(catalogues.install(String(params.ticket ?? ""))) }),
    "extensions.cancel": (params) => {
      catalogues.cancel(String(params.ticket ?? ""));
      return {};
    },
    "extensions.enable": (params) => {
      if (!packages.enable(id(params), params.enabled !== false)) throw new Error(`There is no ${params.id} installed.`);
      return {};
    },
    "extensions.remove": (params) => {
      if (!packages.remove(id(params))) throw new Error(`There is no ${params.id} installed.`);
      return {};
    },
  };
}
