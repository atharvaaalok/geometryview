// The page's own packages, where no launcher keeps them: the hosted site, the iPhone, and a page
// opened without one (ADR 0023, decision 8). Packages that run inside the viewer alone, kept in
// this browser's IndexedDB, apart from the person's models and library, with their catalogues and
// each extension's storage. It answers the Extensions page's calls as the launcher does
// (Launcher/src/catalogues.mjs), with the same checks: size, SHA-256, signature, a safe unzip and
// the manifest. A package with a program outside can't run here, and isn't installed.
//
// A page with nothing installed opens nothing: a count in localStorage says whether to.

import { allowedUrl, checkCatalogue, kCatalogueBytes, kDefaultCatalogue, keyFingerprint, pickVersion,
         searchCatalogues, sha256Hex, verifySignature } from "./api/catalogue.js";
import { checkManifest, kManifestFile } from "./api/manifest.js";
import { inflateInBrowser, unzip } from "./api/zip.js";

const kDatabase = "geometryview-extensions";
const kInstalledKey = "geometryview.extensions.installed";
// For developing a catalogue: the page's default in its place. Set from this origin alone.
const kDefaultKey = "geometryview.extensions.defaultCatalogue";
const kFreshMs = 10 * 60_000;
const kPreparedMs = 15 * 60_000;
const kCatalogues = 32;
const kStorageBytes = 1 << 20;

/// Whether this browser keeps any package: if not, nothing here need open.
export function anyInstalled() {
  try {
    return Number(localStorage.getItem(kInstalledKey)) > 0;
  } catch {
    return false;
  }
}

function defaultCatalogue() {
  try {
    return localStorage.getItem(kDefaultKey) || kDefaultCatalogue;
  } catch {
    return kDefaultCatalogue;
  }
}

let opened = null;
function database() {
  opened ??= new Promise((resolve, reject) => {
    const request = indexedDB.open(kDatabase, 1);
    request.onupgradeneeded = () => {
      const db = request.result;
      db.createObjectStore("packages", { keyPath: "id" });
      db.createObjectStore("kept");
      db.createObjectStore("storage");
    };
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error ?? new Error("This browser keeps no extensions here."));
  });
  return opened;
}

async function inStore(name, mode, work) {
  const db = await database();
  return new Promise((resolve, reject) => {
    const transaction = db.transaction(name, mode);
    const store = transaction.objectStore(name);
    let result;
    const request = work(store);
    if (request) request.onsuccess = () => { result = request.result; };
    transaction.oncomplete = () => resolve(result);
    transaction.onerror = () => reject(transaction.error);
    transaction.onabort = () => reject(transaction.error ?? new Error("Not kept: the browser's storage is full."));
  });
}

const allPackages = () => inStore("packages", "readonly", (s) => s.getAll()).then((all) => all ?? []);
const getPackage = (id) => inStore("packages", "readonly", (s) => s.get(id));

async function countInstalled() {
  const count = (await allPackages()).length;
  try {
    localStorage.setItem(kInstalledKey, String(count));
  } catch {
    // remembered next time it can be
  }
}

/// Reads `url` whole, `most` bytes at most, without the person's cookies. Throws with why.
async function fetchBytes(url, most) {
  if (!allowedUrl(url)) throw new Error(`${url} isn't https, or http on this computer.`);
  let answer;
  try {
    answer = await fetch(url, { redirect: "follow", credentials: "omit", referrerPolicy: "no-referrer",
                                signal: AbortSignal.timeout(5 * 60_000) });
  } catch {
    throw new Error(`${url} can't be reached from this page: it may be offline, or not let pages read it (CORS).`);
  }
  if (!allowedUrl(answer.url || url)) throw new Error(`${url} sent it on to ${answer.url}, which isn't https.`);
  if (!answer.ok) throw new Error(`${url} answered ${answer.status}.`);
  if (Number(answer.headers.get("content-length")) > most) throw new Error(`${url} is more than ${most} bytes.`);
  const reader = answer.body.getReader();
  const parts = [];
  let length = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    length += value.length;
    if (length > most) {
      await reader.cancel();
      throw new Error(`${url} is more than ${most} bytes.`);
    }
    parts.push(value);
  }
  const bytes = new Uint8Array(length);
  let at = 0;
  for (const part of parts) {
    bytes.set(part, at);
    at += part.length;
  }
  return bytes;
}

/// The packages to run and styles to list, as the page starts or they change:
/// `{ packages: [{ id, name, version, module, permissions }], styles: [{ key, json }] }`.
export async function running() {
  const decoder = new TextDecoder();
  const packages = [];
  const styles = [];
  for (const kept of await allPackages()) {
    if (!kept.enabled) continue;
    const { manifest } = kept;
    if (manifest.inside) {
      packages.push({ id: manifest.id, name: manifest.name, version: manifest.version,
                      module: decoder.decode(kept.files[manifest.inside.module]), permissions: manifest.permissions });
    }
    for (const path of manifest.contributes.styles) {
      if (kept.files[path]) styles.push({ key: `${manifest.id}/${path}`, json: decoder.decode(kept.files[path]) });
    }
  }
  return { packages, styles };
}

/// A file of an enabled package here, for `package.read` and its panels' pages.
export async function readFile(id, path) {
  const kept = await getPackage(id);
  const bytes = kept?.enabled ? kept.files[path] : undefined;
  if (!bytes) throw new Error(`${path} is not in the package.`);
  return bytes;
}

/// An extension's storage here, by its id: `read(id)` and `write(id, values)`.
export const storage = {
  read: async (id) => (await inStore("storage", "readonly", (s) => s.get(id))) ?? {},
  write: async (id, values) => {
    if (new TextEncoder().encode(JSON.stringify(values)).length > kStorageBytes) {
      throw new Error("An extension keeps 1 MB at most.");
    }
    await inStore("storage", "readwrite", (s) => s.put(values, id));
  },
};

/// The manifests of the enabled packages here, by id, for the hub's `of(id)`.
export async function manifests() {
  return new Map((await allPackages()).filter((p) => p.enabled).map((p) => [p.id, p.manifest]));
}

/// The Extensions page's backend here: `{ call(method, params) }`, as the launcher answers.
/// `version` is GeometryView's; `onChange()` hears that what runs or is listed changed.
export async function pageBackend({ version = null, onChange = () => {} } = {}) {
  const fetched = new Map(); // url to { at, name, catalogue, problems, left, error }
  const prepared = new Map(); // ticket to { manifest, files, catalogue, publisherKey, at }
  const theDefault = defaultCatalogue();
  const checked = (url) => url === theDefault;

  const added = async () => {
    const urls = await inStore("kept", "readonly", (s) => s.get("catalogues"));
    return Array.isArray(urls) ? urls.filter(allowedUrl).slice(0, kCatalogues) : [];
  };
  const urls = async () => [theDefault, ...(await added()).filter((u) => u !== theDefault)];
  const source = async (url, { fresh = false } = {}) => {
    const known = fetched.get(url);
    if (known && !fresh && Date.now() - known.at < kFreshMs) return known;
    let read;
    try {
      const bytes = await fetchBytes(url, kCatalogueBytes);
      const { catalogue, problems, left } = checkCatalogue(JSON.parse(new TextDecoder().decode(bytes)));
      read = catalogue ? { at: Date.now(), name: catalogue.name, catalogue, problems, left, error: "" }
        : { at: Date.now(), name: "", catalogue: null, problems, left: 0, error: problems[0] };
    } catch (error) {
      if (known?.catalogue) return { ...known, error: `Not read again: ${error.message}` };
      read = { at: Date.now(), name: "", catalogue: null, problems: [], left: 0,
               error: error instanceof SyntaxError ? "It isn't JSON." : error.message };
    }
    fetched.set(url, read);
    return read;
  };
  const list = async ({ fresh = false } = {}) => {
    const all = await urls();
    const sources = await Promise.all(all.map((url) => source(url, { fresh })));
    return all.map((url, i) => ({ url, name: sources[i].name || url, checked: checked(url),
                                  count: sources[i].catalogue?.extensions.length ?? 0, left: sources[i].left,
                                  problems: sources[i].problems.slice(0, 20), error: sources[i].error }));
  };
  const summary = (kept) => {
    const { manifest } = kept;
    return {
      id: kept.id, name: manifest.name, publisher: manifest.publisher, version: manifest.version,
      description: manifest.description ?? "", homepage: manifest.homepage ?? "", enabled: kept.enabled, linked: false,
      problems: [], catalogue: kept.catalogue ? { url: kept.catalogue, checked: checked(kept.catalogue) } : null,
      signed: Boolean(kept.publisherKey), permissions: manifest.permissions,
      runs: { inside: Boolean(manifest.inside), outside: false },
      contributes: { commands: manifest.contributes.commands.length, panels: manifest.contributes.panels.length,
                     styles: manifest.contributes.styles.length, hooks: manifest.contributes.hooks },
      program: null,
    };
  };
  const updates = async () => {
    const out = [];
    for (const kept of await allPackages()) {
      if (!kept.catalogue) continue;
      const entry = (await source(kept.catalogue)).catalogue?.extensions.find((e) => e.id === kept.id);
      const pick = entry && pickVersion(entry, { version, platform: null });
      if (pick && pick.version !== kept.manifest.version) {
        out.push({ id: kept.id, name: entry.name, installed: kept.manifest.version, version: pick.version, catalogue: kept.catalogue });
      }
    }
    return out;
  };
  const changed = async () => {
    await countInstalled();
    onChange();
  };

  const calls = {
    "extensions.list": async () => ({ installed: (await allPackages()).map(summary), updates: await updates() }),
    "extensions.catalogues": async ({ fresh }) => ({ catalogues: await list({ fresh: fresh === true }) }),
    "extensions.addCatalogue": async ({ url }) => {
      if (!allowedUrl(url)) throw new Error("A catalogue is at an https URL, or http on this computer.");
      const read = await source(url, { fresh: true });
      if (!read.catalogue) throw new Error(`${url} can't be added: ${read.error}`);
      const kept = (await added()).filter((u) => u !== url);
      if (url !== theDefault) {
        if (kept.length >= kCatalogues) throw new Error(`The person keeps ${kCatalogues} catalogues at most.`);
        await inStore("kept", "readwrite", (s) => s.put([...kept, url], "catalogues"));
      }
      return { catalogue: (await list()).find((c) => c.url === url) };
    },
    "extensions.removeCatalogue": async ({ url }) => {
      if (url === theDefault) throw new Error("GeometryView's own catalogue stays.");
      const kept = await added();
      await inStore("kept", "readwrite", (s) => s.put(kept.filter((u) => u !== url), "catalogues"));
      fetched.delete(url);
      return { removed: kept.includes(url) };
    },
    "extensions.search": async ({ query }) => {
      const all = await urls();
      const sources = await Promise.all(all.map((url) => source(url)));
      const installed = new Map((await allPackages()).map((p) => [p.id, p]));
      const found = searchCatalogues(all.map((url, i) => ({ url, name: sources[i].name || url, checked: checked(url),
                                                            catalogue: sources[i].catalogue })), String(query ?? ""));
      return {
        results: found.slice(0, 200).map(({ entry, catalogue }) => {
          const pick = pickVersion(entry, { version, platform: null });
          const kept = installed.get(entry.id);
          return {
            id: entry.id, name: entry.name, publisher: entry.publisher, description: entry.description,
            keywords: entry.keywords, icon: entry.icon, homepage: entry.homepage, catalogue,
            version: pick?.version ?? entry.versions[0].version, runs: Boolean(pick),
            why: pick ? "" : "No version of it runs in a browser: it needs GeometryView's launcher on a computer.",
            permissions: pick?.permissions ?? entry.versions[0].permissions,
            installed: kept?.manifest.version ?? null,
            update: Boolean(kept && pick && kept.catalogue === catalogue.url && kept.manifest.version !== pick.version),
          };
        }),
      };
    },
    "extensions.prepare": async ({ id, catalogue = null, version: wanted = null }) => {
      for (const [ticket, waiting] of prepared) if (Date.now() - waiting.at > kPreparedMs) prepared.delete(ticket);
      let url = catalogue;
      let entry = null;
      for (const candidate of catalogue ? [catalogue] : await urls()) {
        if (catalogue && !(await urls()).includes(catalogue)) throw new Error(`${catalogue} isn't one of your catalogues.`);
        const read = await source(candidate);
        entry = read.catalogue?.extensions.find((e) => e.id === id) ?? null;
        if (entry) {
          url = candidate;
          break;
        }
        if (catalogue && read.error) throw new Error(`${candidate} can't be read: ${read.error}`);
      }
      if (!entry) throw new Error(`No catalogue lists ${id}.`);
      const pick = pickVersion(entry, { version, platform: null, wanted });
      if (!pick) throw new Error(`No version of ${entry.name} runs in a browser: it needs GeometryView's launcher on a computer.`);
      const zip = pick.zip;
      const bytes = await fetchBytes(zip.url, zip.size);
      if (bytes.length !== zip.size) throw new Error(`${entry.name}'s package is ${bytes.length} bytes; its catalogue says ${zip.size}.`);
      if ((await sha256Hex(bytes)) !== zip.sha256) {
        throw new Error(`${entry.name}'s package isn't the one its catalogue lists: its SHA-256 doesn't match.`);
      }
      const before = await getPackage(id);
      let signed = null;
      if (zip.signature) {
        const signature = new TextDecoder().decode(await fetchBytes(zip.signature.url, 4096));
        if (!(await verifySignature(bytes, signature, zip.signature.publisherKey))) {
          throw new Error(`${entry.name}'s package isn't signed by the key its catalogue gives.`);
        }
        signed = { publisher: entry.publisher, key: await keyFingerprint(zip.signature.publisherKey) };
      }
      if (before?.publisherKey && before.publisherKey !== zip.signature?.publisherKey) {
        throw new Error(`${entry.name} was signed by ${await keyFingerprint(before.publisherKey)} when it was installed; ` +
                        `this version is ${zip.signature ? `signed by ${signed.key}` : "not signed"}. It is not installed.`);
      }
      const files = await unzip(bytes, { inflate: inflateInBrowser, root: kManifestFile });
      const byPath = Object.fromEntries(files.map((file) => [file.path, file.bytes]));
      let json;
      try {
        json = JSON.parse(new TextDecoder().decode(byPath[kManifestFile]));
      } catch {
        throw new Error(`${entry.name}'s package has no ${kManifestFile} at its root that reads as JSON.`);
      }
      const { manifest, problems } = checkManifest(json, { version });
      if (!manifest) throw new Error(`${entry.name}'s manifest can't be used:\n  ${problems.join("\n  ")}`);
      if (manifest.id !== id || manifest.version !== pick.version) {
        throw new Error(`The package is ${manifest.id} ${manifest.version}; its catalogue says ${id} ${pick.version}.`);
      }
      if (!manifest.inside && manifest.contributes.styles.length === 0) {
        throw new Error(`${manifest.name} runs a program on a computer: it needs GeometryView's launcher there.`);
      }
      for (const path of [manifest.inside?.module, ...manifest.contributes.panels.map((p) => p.page),
                          ...manifest.contributes.styles].filter(Boolean)) {
        if (!byPath[path]) throw new Error(`${manifest.name}'s manifest names ${path}, which its package doesn't have.`);
      }
      const ticket = [...crypto.getRandomValues(new Uint8Array(12))].map((b) => b.toString(16).padStart(2, "0")).join("");
      prepared.set(ticket, { manifest, files: byPath, catalogue: url, publisherKey: zip.signature?.publisherKey ?? null,
                             at: Date.now() });
      return {
        ticket, id, name: manifest.name, publisher: manifest.publisher, version: manifest.version,
        description: manifest.description, homepage: manifest.homepage ?? "", license: manifest.license ?? "",
        catalogue: { url, name: fetched.get(url)?.name || url, checked: checked(url) }, permissions: manifest.permissions,
        runs: { inside: Boolean(manifest.inside), outside: false },
        contributes: { commands: manifest.contributes.commands.length, panels: manifest.contributes.panels.length,
                       styles: manifest.contributes.styles.length, hooks: manifest.contributes.hooks },
        signed, installed: before?.manifest.version ?? null, bytes: bytes.length,
      };
    },
    "extensions.install": async ({ ticket }) => {
      const waiting = prepared.get(ticket);
      if (!waiting) throw new Error("That package isn't waiting to be installed: it was installed, cancelled, or waited too long.");
      prepared.delete(ticket);
      const before = await getPackage(waiting.manifest.id);
      const kept = { id: waiting.manifest.id, manifest: waiting.manifest, files: waiting.files,
                     enabled: before ? before.enabled : true, catalogue: waiting.catalogue, publisherKey: waiting.publisherKey };
      await inStore("packages", "readwrite", (s) => s.put(kept));
      await changed();
      return { installed: summary(kept) };
    },
    "extensions.cancel": async ({ ticket }) => {
      prepared.delete(ticket);
      return {};
    },
    "extensions.enable": async ({ id, enabled }) => {
      const kept = await getPackage(id);
      if (!kept) throw new Error(`There is no ${id} installed.`);
      await inStore("packages", "readwrite", (s) => s.put({ ...kept, enabled: enabled !== false }));
      await changed();
      return {};
    },
    "extensions.remove": async ({ id }) => {
      if (!(await getPackage(id))) throw new Error(`There is no ${id} installed.`);
      await inStore("packages", "readwrite", (s) => s.delete(id));
      await changed();
      return {};
    },
  };
  return {
    call: async (method, params = {}) => {
      if (!Object.hasOwn(calls, method)) throw new Error(`This page does not know ${method}.`);
      return calls[method](params ?? {});
    },
  };
}
