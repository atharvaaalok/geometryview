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

const { allowedUrl, catalogueAddress, checkCatalogue, kCatalogueBytes, kDefaultCatalogue, listedOnly, pickVersion,
        searchCatalogues } = await import(shared("api/catalogue.js"));
const { outsideFor } = await import(shared("api/manifest.js"));
const { unzip } = await import(shared("api/zip.js"));
const { checkPackage, isUpdate, sheetFacts } = await import(shared("api/install.js"));

const kFreshMs = 10 * 60_000; // a catalogue is fetched again after this, or when asked
const kPreparedMs = 15 * 60_000; // a prepared package waits this long for the person
const kCatalogues = 32;
const kTimeoutMs = 30_000;

/// Reads `url` whole, `most` bytes at most, following up to five redirects, each checked before it
/// is followed: to https alone. Throws with why.
export async function fetchBytes(url, most, { fetch = globalThis.fetch, timeoutMs = kTimeoutMs } = {}) {
  if (!allowedUrl(url)) throw new Error(`${url} isn't https, or http on this computer.`);
  const signal = AbortSignal.timeout(timeoutMs);
  let at = url;
  let answer;
  for (let hop = 0; ; ++hop) {
    answer = await fetch(at, { redirect: "manual", signal, headers: { accept: "application/json, application/zip, */*" } });
    if (answer.status < 300 || answer.status >= 400 || answer.status === 304) break;
    const next = answer.headers.get("location");
    await answer.body?.cancel();
    if (!next) throw new Error(`${at} answered ${answer.status} with nowhere to go.`);
    const target = new URL(next, at).href;
    if (!allowedUrl(target)) throw new Error(`${url} sent it on to ${target}, which isn't https.`);
    if (hop >= 4) throw new Error(`${url} sent it on more than five times.`);
    at = target;
  }
  if (!answer.ok) throw new Error(`${at} answered ${answer.status}.`);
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
  #prepared = new Map(); // ticket to { bytes, id, version, catalogue, publisherKey, fresh, at }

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
  async add(given) {
    if (!allowedUrl(given)) throw new Error("A catalogue is at an https URL, or http on this computer.");
    const url = catalogueAddress(given); // GeometryView's own, by the address it had, is already the person's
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
      listed: listedOnly(catalogue.checked, entry.publisher),
      version: pick?.version ?? entry.versions[0].version, runs: Boolean(pick),
      why: pick ? "" : `No version of it runs here: GeometryView ${this.#version} on ${this.#platform}.`,
      permissions: pick?.permissions ?? entry.versions[0].permissions,
      installed: installed?.version ?? null,
      update: Boolean(pick && installed?.catalogue === catalogue.url && isUpdate(pick.version, installed.version)),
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
      if (pick && isUpdate(pick.version, installed.version)) {
        out.push({ id: installed.id, name: entry.name, installed: installed.version, version: pick.version,
                   catalogue: installed.catalogue });
      }
    }
    return out;
  }

  /// Downloads `id` from the catalogue at `catalogue` (or the first that lists it), checks it
  /// (Web/viewer/api/install.js) and keeps it to wait for the person, unpacked only at Install.
  /// Returns what the install sheet shows: a `ticket` and `sheetFacts`'s. Throws with why.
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
    const installed = this.#packages.get(id);
    const checked = await checkPackage({
      entry, pick, catalogue: url, version: this.#version, platform: this.#platform, wanted: version, installed,
      pin: this.#packages.pin(id),
      fetchBytes: (at, most) => fetchBytes(at, most, { fetch: this.#fetch, timeoutMs: 5 * 60_000 }),
      inflate,
    });
    // Kept as downloaded, and unpacked only once the person chooses Install.
    const ticket = randomBytes(12).toString("hex");
    this.#prepared.set(ticket, { bytes: checked.bytes, id, version: checked.manifest.version, catalogue: url,
                                 publisherKey: checked.publisherKey, fresh: checked.fresh, at: Date.now() });
    return {
      ticket,
      ...sheetFacts(checked, { catalogue: { url, name: this.#fetched.get(url)?.name || url, checked: this.checked(url) },
                               platform: this.#platform, installed }),
    };
  }

  /// Installs what `prepare` got under `ticket`, as the person chose: unpacked then, each file only
  /// its owner's, a program still runnable. One installed before from elsewhere starts again, what
  /// it kept cleared. Returns its entry.
  async install(ticket) {
    this.#expire();
    const prepared = this.#prepared.get(ticket);
    if (!prepared) throw new Error("That package isn't waiting to be installed: it was installed, cancelled, or waited too long.");
    this.#prepared.delete(ticket);
    const files = await unzip(prepared.bytes, { inflate, root: kManifestFile });
    const folder = join(this.#home, "extensions", `.incoming-${randomBytes(12).toString("hex")}`);
    try {
      for (const file of files) {
        const path = join(folder, ...file.path.split("/"));
        mkdirSync(dirname(path), { recursive: true, mode: 0o700 });
        writeFileSync(path, file.bytes, { mode: file.mode & 0o111 ? 0o700 : 0o600 });
      }
      const entry = this.#packages.add(folder, { from: { catalogue: prepared.catalogue, publisherKey: prepared.publisherKey } });
      if (prepared.fresh) rmSync(join(this.#home, "storage", `${prepared.id}.json`), { force: true });
      return entry;
    } finally {
      rmSync(folder, { recursive: true, force: true });
    }
  }

  /// Forgets what `prepare` got under `ticket`, as the person cancelled.
  cancel(ticket) {
    this.#prepared.delete(ticket);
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
    listed: Boolean(entry.catalogue) && listedOnly(catalogues.checked(entry.catalogue), manifest?.publisher),
    signed: Boolean(entry.publisherKey), permissions: manifest?.permissions ?? { network: [] },
    runs: { inside: Boolean(manifest?.inside), outside: (() => {
      const outside = manifest && outsideFor(manifest, platform);
      return outside ? { command: entry.paths?.[outside.command] ?? outside.command, args: outside.args ?? [],
                         start: outside.start ?? "enabled" } : false;
    })() },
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
    "extensions.install": async (params) => ({ installed: summary(await catalogues.install(String(params.ticket ?? ""))) }),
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
    // Its program, started or stopped as the person asks: answered once it has.
    "extensions.start": async (params) => {
      if (!runner) throw new Error("Programs run where the launcher does.");
      await runner.start(id(params));
      return { installed: summary(packages.get(params.id)) };
    },
    "extensions.stop": async (params) => {
      if (!runner) throw new Error("Programs run where the launcher does.");
      await runner.stop(id(params));
      return { installed: summary(packages.get(params.id)) };
    },
  };
}
