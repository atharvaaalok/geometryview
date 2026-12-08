// Catalogues of packages (ADR 0023, decision 8; the schema is Docs/api/catalogue-1.schema.json):
// one JSON file at a URL listing packages, their versions and, per platform, a zip's URL, SHA-256
// and size. Read alike by the launcher and by the page, which keeps packages itself where there is
// no launcher. A catalogue the person adds is theirs to trust: only the default one is checked by
// GeometryView, and every other, and each of its entries, is marked so.

import { compareVersions, kPlatforms, parseVersion, satisfies } from "./manifest.js";

export const kCatalogueSchema = "geometryview.catalogue/1";
/// GeometryView's own, checked by it: its examples, and others it has looked at
/// (github.com/geometryview/catalogue).
export const kDefaultCatalogue = "https://raw.githubusercontent.com/geometryview/catalogue/main/catalogue.json";
/// The publisher GeometryView's own packages name.
export const kOwnPublisher = "GeometryView";
/// What GeometryView says of another publisher's entry in its own catalogue: it lists it, and checks
/// its files as an install does, but hasn't reviewed its code. A mark, and the words for a sheet.
export const kListed = "Listed by GeometryView, code not reviewed";
export const kListedWhy = "Listed by GeometryView: its files are checked, its code isn't reviewed";
/// Whether an entry of GeometryView's own catalogue (`checked`) is another publisher's.
export const listedOnly = (checked, publisher) => Boolean(checked) && publisher !== kOwnPublisher;
/// Where GeometryView's own was before 0.13.1, kept in step with it for the viewers that read it.
const kFormerDefaults = ["https://raw.githubusercontent.com/atharvaaalok/geometryview/main/geometryview-catalogue.json"];

/// A catalogue's address as an install or a pin keeps it: GeometryView's own, by any address it
/// had, is its address now, so what was installed from it is updated from it, and is still its.
export function catalogueAddress(url) {
  return kFormerDefaults.includes(url) ? kDefaultCatalogue : url;
}
/// A catalogue's file at most, and its entries.
export const kCatalogueBytes = 4 << 20;
const kEntries = 10000;
const kVersions = 64;
const kPackageBytes = 512 << 20;

const kId = /^[a-z0-9-]+(\.[a-z0-9-]+){1,7}$/;
const kSha256 = /^[0-9a-f]{64}$/;
// https anywhere, or http on this computer, for developing a catalogue.
const kUrl = /^https:\/\/[^\s/?#]+[^\s]*$|^http:\/\/(localhost|127\.0\.0\.1|\[::1\])(:[0-9]{1,5})?(\/[^\s]*)?$/;

/// Whether `url` may be a catalogue's or a package's: https, or http on this computer.
export function allowedUrl(url) {
  return typeof url === "string" && url.length <= 2048 && kUrl.test(url);
}

/// Checks a catalogue's JSON (parsed). Returns `{ catalogue, problems, left }`: the catalogue,
/// its entries' text trimmed to what it may hold, or null if it isn't one; what is wrong with it;
/// and how many entries were left out for a problem of their own, which `problems` says.
export function checkCatalogue(json) {
  if (json === null || typeof json !== "object" || Array.isArray(json)) {
    return { catalogue: null, problems: ["A catalogue is a JSON object."], left: 0 };
  }
  if (json.schema !== kCatalogueSchema) {
    return { catalogue: null, problems: [`schema is "${kCatalogueSchema}".`], left: 0 };
  }
  const text = (value, most) => (typeof value === "string" && value.length > 0 && value.length <= most ? value : null);
  const name = text(json.name, 64);
  if (!name) return { catalogue: null, problems: ["name is needed: text of 64 characters at most."], left: 0 };
  if (!Array.isArray(json.extensions) || json.extensions.length > kEntries) {
    return { catalogue: null, problems: [`extensions is a list of ${kEntries} at most.`], left: 0 };
  }
  const problems = [];
  const seen = new Set();
  const extensions = [];
  for (const [index, given] of json.extensions.entries()) {
    const why = [];
    const entry = readEntry(given, why);
    if (entry && seen.has(entry.id)) why.push(`${entry.id} is listed twice.`);
    if (why.length > 0) {
      problems.push(`extensions[${index}]${typeof given?.id === "string" ? ` (${given.id.slice(0, 128)})` : ""}: ${why[0]}`);
      continue;
    }
    seen.add(entry.id);
    extensions.push(entry);
  }
  return {
    catalogue: { schema: kCatalogueSchema, name, owner: text(json.owner, 64) ?? "",
                 homepage: allowedUrl(json.homepage) ? json.homepage : "", extensions },
    problems, left: json.extensions.length - extensions.length,
  };
}

// One entry, or null with why in `why`.
function readEntry(given, why) {
  if (given === null || typeof given !== "object" || Array.isArray(given)) {
    why.push("An entry is a JSON object.");
    return null;
  }
  const text = (value, most, what, needed = true) => {
    if (value === undefined && !needed) return "";
    if (typeof value === "string" && value.length <= most && (!needed || value.length > 0)) return value;
    why.push(`${what} is${needed ? " needed:" : ""} text of ${most} characters at most.`);
    return "";
  };
  if (typeof given.id !== "string" || !kId.test(given.id) || given.id.length > 128) {
    why.push("id is reverse-DNS: lowercase words between dots, such as com.example.heat.");
  }
  const entry = {
    id: given.id,
    name: text(given.name, 64, "name"),
    publisher: text(given.publisher, 64, "publisher"),
    description: text(given.description, 512, "description"),
    keywords: Array.isArray(given.keywords)
      ? given.keywords.filter((k) => typeof k === "string" && k.length > 0 && k.length <= 32).slice(0, 16) : [],
    icon: allowedUrl(given.icon) ? given.icon : "",
    homepage: allowedUrl(given.homepage) ? given.homepage : "",
    versions: [],
  };
  if (!Array.isArray(given.versions) || given.versions.length === 0 || given.versions.length > kVersions) {
    why.push(`versions is a list of 1 to ${kVersions}.`);
    return null;
  }
  for (const version of given.versions) {
    const read = readVersion(version, why);
    if (!read) return null;
    entry.versions.push(read);
  }
  entry.versions.sort((a, b) => compareVersions(b.version, a.version));
  return why.length === 0 ? entry : null;
}

function readVersion(given, why) {
  if (given === null || typeof given !== "object" || Array.isArray(given)) {
    why.push("A version is a JSON object.");
    return null;
  }
  if (!parseVersion(given.version)) {
    why.push("version is semver: 1.2.3, or 1.2.3-beta.1.");
    return null;
  }
  const range = given.engines?.geometryview;
  if (typeof range !== "string" || range.length === 0 || range.length > 64) {
    why.push(`${given.version}: engines.geometryview is the versions it works with, as npm writes a range.`);
    return null;
  }
  const network = Array.isArray(given.permissions?.network)
    ? given.permissions.network.filter((o) => typeof o === "string" && o.length <= 256).slice(0, 64) : [];
  const packages = {};
  const offered = given.packages && typeof given.packages === "object" && !Array.isArray(given.packages)
    ? Object.entries(given.packages) : [];
  for (const [platform, zip] of offered) {
    if (!kPlatforms.includes(platform)) {
      why.push(`${given.version}: packages has ${platform}, which is no platform: ${kPlatforms.join(", ")}.`);
      return null;
    }
    if (!zip || !allowedUrl(zip.url) || typeof zip.sha256 !== "string" || !kSha256.test(zip.sha256) ||
        !Number.isInteger(zip.size) || zip.size < 1 || zip.size > kPackageBytes) {
      why.push(`${given.version}: packages.${platform} is { url, sha256, size }: an https URL, its SHA-256 in hex, ` +
               `and its bytes, ${kPackageBytes >> 20} MB at most.`);
      return null;
    }
    // A signature that can't be read leaves the version out: it isn't taken as unsigned.
    const signature = zip.signature === undefined ? null : zip.signature;
    if (signature !== null && (typeof signature !== "object" || !allowedUrl(signature.url) ||
                               typeof signature.publisherKey !== "string" || signature.publisherKey.length === 0 ||
                               signature.publisherKey.length > 256)) {
      why.push(`${given.version}: packages.${platform}.signature is { url, publisherKey }: where the signature is, ` +
               "and the publisher's Ed25519 key in base64.");
      return null;
    }
    packages[platform] = { url: zip.url, sha256: zip.sha256, size: zip.size,
                           ...(signature ? { signature: { url: signature.url, publisherKey: signature.publisherKey } } : {}) };
  }
  if (Object.keys(packages).length === 0) {
    why.push(`${given.version}: packages names at least one platform's zip, or "any".`);
    return null;
  }
  return { version: given.version, engines: { geometryview: range }, permissions: { network }, packages };
}

/// The newest version of `entry` this viewer can install, and its zip: one whose engines range
/// holds `version`, with a zip for `platform` or "any" (only "any" where `platform` is null, as on
/// the hosted site, which runs packages inside alone). Null if none.
export function pickVersion(entry, { version, platform = null, wanted = null }) {
  for (const candidate of entry.versions) {
    if (wanted && candidate.version !== wanted) continue;
    if (version && !satisfies(version, candidate.engines.geometryview)) continue;
    const zip = (platform && candidate.packages[platform]) || candidate.packages.any;
    if (zip) return { ...candidate, zip, platform: candidate.packages[platform] ? platform : "any" };
  }
  return null;
}

/// Entries across `catalogues` (each `{ url, name, checked, catalogue }`) that match `query`,
/// best first: each word of it found in the name, id, keywords, publisher or description, the
/// name counting most. An empty query lists all, by name.
export function searchCatalogues(catalogues, query) {
  const words = String(query ?? "").toLowerCase().split(/\s+/).filter(Boolean).slice(0, 8);
  const found = [];
  for (const source of catalogues) {
    for (const entry of source.catalogue?.extensions ?? []) {
      let score = 0;
      for (const word of words) {
        const in_ = (value, weight) => (value.toLowerCase().includes(word) ? weight : 0);
        const best = Math.max(in_(entry.name, 8), in_(entry.id, 4), Math.max(0, ...entry.keywords.map((k) => in_(k, 4))),
                              in_(entry.publisher, 2), in_(entry.description, 1));
        if (best === 0) {
          score = -1;
          break;
        }
        score += best;
      }
      if (score < 0) continue;
      found.push({ entry, catalogue: { url: source.url, name: source.name, checked: source.checked }, score });
    }
  }
  return found.sort((a, b) => b.score - a.score || a.entry.name.localeCompare(b.entry.name) ||
                              Number(b.catalogue.checked) - Number(a.catalogue.checked));
}

/// SHA-256 of `bytes`, in hex.
export async function sha256Hex(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return [...digest].map((b) => b.toString(16).padStart(2, "0")).join("");
}

/// Whether `signature` (base64, 64 bytes) is `publisherKey`'s (base64, a raw Ed25519 key) over
/// `bytes`. False for anything that isn't.
export async function verifySignature(bytes, signature, publisherKey) {
  try {
    const raw = (text) => Uint8Array.from(atob(text.trim()), (c) => c.charCodeAt(0));
    const key = await crypto.subtle.importKey("raw", raw(publisherKey), { name: "Ed25519" }, false, ["verify"]);
    return await crypto.subtle.verify({ name: "Ed25519" }, key, raw(signature), bytes);
  } catch {
    return false;
  }
}

/// A readable name for a publisher's key: its SHA-256's first 32 hex digits (128 bits), in fours.
export async function keyFingerprint(publisherKey) {
  const hex = await sha256Hex(new TextEncoder().encode(publisherKey.trim()));
  return hex.slice(0, 32).match(/.{4}/g).join(" ");
}
