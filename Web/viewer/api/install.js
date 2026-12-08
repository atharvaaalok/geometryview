// Installing a package from a catalogue (ADR 0023, decision 8; Docs/api/catalogues.md): what it
// passes before the person sees its install sheet, and what the sheet says. One copy, for both
// stores: the launcher's (Launcher/src/catalogues.mjs) and the page's own where there is none
// (Web/viewer/extensions-store.js).
//
// - Its download is the size and SHA-256 its catalogue gives, and signed by the key it gives, if any.
// - A package installed signed stays signed by the same key; one installed before, from another
//   catalogue or key, starts again: what it kept is cleared, and the sheet says so.
// - An update never goes back: an older version is installed only when asked for by name.
// - A package from a catalogue reaches no address on this computer or its network: only one the
//   person adds from a folder of their own may.

import { catalogueAddress, keyFingerprint, sha256Hex, verifySignature } from "./catalogue.js";
import { checkManifest, compareVersions, kManifestFile, namedOnPath, outsideFor } from "./manifest.js";
import { unzip } from "./zip.js";

/// Whether `origin` is on this computer or a private network: loopback, link-local, the private
/// ranges, `.local` and `.localhost` names. Anything unreadable counts as local.
export function localOrigin(origin) {
  let host;
  try {
    host = new URL(origin).hostname.toLowerCase().replace(/^\[|\]$/g, "");
  } catch {
    return true;
  }
  if (host === "localhost" || host.endsWith(".localhost") || host.endsWith(".local") || host === "0.0.0.0") return true;
  if (/^\d+\.\d+\.\d+\.\d+$/.test(host)) {
    const [a, b] = host.split(".").map(Number);
    return a === 0 || a === 10 || a === 127 || (a === 169 && b === 254) || (a === 172 && b >= 16 && b <= 31) ||
           (a === 192 && b === 168) || (a === 100 && b >= 64 && b <= 127);
  }
  if (host.includes(":")) {
    return host === "::" || host === "::1" || /^f[cd]/.test(host) || /^fe[89ab]/.test(host) || host.startsWith("::ffff:");
  }
  return false;
}

/// Whether `version` would update `installed`: newer, never older or the same.
export const isUpdate = (version, installed) => Boolean(installed) && compareVersions(version, installed) > 0;

/// Downloads the version `pick` of `entry` from the catalogue at `catalogue`, and checks it.
/// - `fetchBytes(url, most)` reads a URL whole; `inflate(bytes, size)` unpacks a deflated file.
/// - `version` is GeometryView's, for the manifest's `engines`; `platform` this computer's, as
///   manifests name them, where a launcher runs its program, or null.
/// - `installed` is the package installed now, `{ version, catalogue, publisherKey }`, or null;
///   `pin` what last installed it from a catalogue, `{ catalogue, key }`, kept after it is removed.
/// - `wanted` is a version asked for by name, which may go back.
/// Returns `{ bytes, files, manifest, signed, publisherKey, changes, fresh }`: its files with their
/// modes, `signed` as `{ key }` (the key's fingerprint) or null, `changes` what the sheet says has
/// changed since it was installed before, and `fresh` whether what it kept is to be cleared.
/// Throws with why.
export async function checkPackage({ entry, pick, catalogue, fetchBytes, inflate, version, platform = null,
                                     installed = null, pin = null, wanted = null }) {
  if (installed && !wanted && compareVersions(pick.version, installed.version) < 0) {
    throw new Error(`${entry.name} ${installed.version} is installed: newer than ${pick.version}, the newest its ` +
                    `catalogue offers here. Ask for ${pick.version} by name to go back to it.`);
  }
  const zip = pick.zip;
  const bytes = await fetchBytes(zip.url, zip.size);
  if (bytes.length !== zip.size) throw new Error(`${entry.name}'s package is ${bytes.length} bytes; its catalogue says ${zip.size}.`);
  if ((await sha256Hex(bytes)) !== zip.sha256) {
    throw new Error(`${entry.name}'s package isn't the one its catalogue lists: its SHA-256 doesn't match.`);
  }
  const publisherKey = zip.signature?.publisherKey ?? null;
  let signed = null;
  if (zip.signature) {
    const signature = new TextDecoder().decode(await fetchBytes(zip.signature.url, 4096));
    if (!(await verifySignature(bytes, signature, publisherKey))) {
      throw new Error(`${entry.name}'s package isn't signed by the key its catalogue gives.`);
    }
    signed = { key: await keyFingerprint(publisherKey) };
  }
  // What is installed signed is updated only by the same key.
  if (installed?.publisherKey && installed.publisherKey !== publisherKey) {
    throw new Error(`${entry.name} was signed by key ${await keyFingerprint(installed.publisherKey)} when it was ` +
                    `installed; this version is ${signed ? `signed by key ${signed.key}` : "not signed"}. It is not installed.`);
  }

  const files = await unzip(bytes, { inflate, root: kManifestFile });
  const byPath = new Map(files.map((file) => [file.path, file]));
  let json;
  try {
    json = JSON.parse(new TextDecoder().decode(byPath.get(kManifestFile)?.bytes));
  } catch {
    throw new Error(`${entry.name}'s package has no ${kManifestFile} at its root that reads as JSON.`);
  }
  const { manifest, problems } = checkManifest(json, { version });
  if (!manifest) throw new Error(`${entry.name}'s manifest can't be used:\n  ${problems.join("\n  ")}`);
  if (manifest.id !== entry.id || manifest.version !== pick.version) {
    throw new Error(`The package is ${manifest.id} ${manifest.version}; its catalogue says ${entry.id} ${pick.version}.`);
  }
  for (const path of [manifest.inside?.module, ...manifest.contributes.panels.map((p) => p.page),
                      ...manifest.contributes.styles, manifest.icon, manifest.readme].filter(Boolean)) {
    if (!byPath.has(path)) throw new Error(`${manifest.name}'s manifest names ${path}, which its package doesn't have.`);
  }
  // A name on the PATH is whatever the person's computer has by it: a package from a catalogue
  // runs what it holds, or node.
  const named = Object.values(manifest.outside ?? {}).find((outside) => namedOnPath(outside.command));
  if (named) {
    throw new Error(`${manifest.name} runs ${named.command} from the PATH: only a package you add from a folder of ` +
                    "your own may. One from a catalogue runs a file it holds, or node.");
  }
  // The program that runs here is a file it holds, marked as one, so it is refused now, not only
  // as it starts. Windows marks no file so.
  const program = platform ? outsideFor(manifest, platform) : null;
  if (program && program.command !== "node") {
    const file = byPath.get(program.command.split("/").filter((part) => part && part !== ".").join("/"));
    if (!file) throw new Error(`${manifest.name} runs ${program.command}, which its package doesn't have.`);
    if (!platform.startsWith("win32") && (file.mode & 0o111) === 0) {
      throw new Error(`${manifest.name} runs ${program.command}, which its package doesn't mark as a program: its ` +
                      "publisher marks it runnable (chmod +x) before packing.");
    }
  }
  const local = manifest.permissions.network.filter(localOrigin);
  if (local.length > 0) {
    throw new Error(`${manifest.name} asks to reach ${local.join(", ")}, on this computer or its network: only a ` +
                    "package you add from a folder of your own may.");
  }

  // Installed before, from elsewhere or by another key: it starts again.
  const before = pin ?? (installed ? { catalogue: installed.catalogue, key: installed.publisherKey } : null);
  const changes = [];
  if (before && before.catalogue && catalogueAddress(before.catalogue) !== catalogueAddress(catalogue)) {
    changes.push(`It was installed before from ${before.catalogue}, not this catalogue.`);
  }
  if (before?.key && before.key !== publisherKey) {
    changes.push(`It was signed before by key ${await keyFingerprint(before.key)}; this is ` +
                 `${signed ? `signed by key ${signed.key}` : "not signed"}.`);
  }
  return { bytes, files, manifest, signed, publisherKey, changes, fresh: changes.length > 0 || !before };
}

/// What the install sheet shows of a package `checkPackage` passed: the catalogue it came from
/// (`{ url, name, checked }`), what is installed of it now, and, where a launcher runs it, the
/// program it would start on `platform`.
export function sheetFacts(checked, { catalogue, platform = null, installed = null }) {
  const { manifest } = checked;
  const outside = platform ? outsideFor(manifest, platform) : null;
  return {
    id: manifest.id, name: manifest.name, publisher: manifest.publisher, version: manifest.version,
    description: manifest.description, homepage: manifest.homepage ?? "", license: manifest.license ?? "",
    catalogue, permissions: manifest.permissions,
    runs: {
      inside: Boolean(manifest.inside),
      outside: outside ? { command: outside.command, args: outside.args ?? [], start: outside.start ?? "enabled" } : false,
    },
    contributes: { commands: manifest.contributes.commands.length, panels: manifest.contributes.panels.length,
                   styles: manifest.contributes.styles.length, hooks: manifest.contributes.hooks },
    signed: checked.signed, changes: checked.changes, installed: installed?.version ?? null,
    bytes: checked.bytes.length,
  };
}

/// What a package does, as lines for the person, from `sheetFacts`: the same on the Extensions page
/// and in a terminal. Nothing is said to be safer than it is: a program on this computer runs as the
/// person's own programs run; code in the viewer sees the models opened there, their shapes, names
/// and pictures, and, where it may reach an address, may send them there and load more code from it.
export function sheetLines({ runs, permissions, contributes, changes = [], notes = [] }) {
  const lines = [];
  const network = permissions?.network ?? [];
  const reads = permissions?.files?.includes("open");
  if (runs?.inside) {
    lines.push(`Runs inside the viewer, sandboxed: it sees the models you open, their shapes, names and pictures, ${
      reads ? "and reads their files; none of your other files" : "and none of your other files"}`);
    lines.push(network.length > 0
      ? `Its code in the viewer may send what it sees to ${network.join(", ")}, and load more code from there`
      : "Its code in the viewer reaches nothing on the network");
  }
  if (runs?.outside) {
    const { command, args = [], start = "enabled" } = typeof runs.outside === "object" ? runs.outside : {};
    lines.push(command ? `Runs a program on this computer: ${[command, ...args].join(" ")}` : "Runs a program on this computer");
    lines.push("The program can read and change your files and reach the network, as your own programs can");
    if (reads) lines.push("It is given the files you open in the viewer, wherever they came from");
    lines.push(start === "asked" ? "It starts when you start it" : start === "model" ? "It starts once a model is open"
                                                                     : "It starts while it is enabled");
  }
  if (!runs?.inside && !runs?.outside) lines.push("Runs no code");
  // What doesn't run where the package is kept, as a program where no launcher is.
  lines.push(...(Array.isArray(notes) ? notes.filter((note) => typeof note === "string") : []));
  if (contributes) {
    const count = (n, what) => (n > 0 ? `${n} ${what}${n === 1 ? "" : "s"}` : "");
    const adds = [count(contributes.commands, "command"), count(contributes.panels, "panel"),
                  count(contributes.styles, "style")].filter(Boolean);
    if (adds.length > 0) lines.push(`Adds ${adds.join(", ")}`);
    if (contributes.hooks?.length > 0) lines.push(`May answer, in place of the viewer: ${contributes.hooks.join(", ")}`);
  }
  if (changes.length > 0) lines.push(...changes, "What it kept before is cleared.");
  return lines;
}
