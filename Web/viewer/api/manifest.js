// A package's manifest, geometryview-extension.json (ADR 0023, decision 7; the schema is
// Docs/api/manifest-1.schema.json): checked alike by the launcher, which adds packages from
// folders, and by the page, which keeps inside ones where there is no launcher. A manifest with a
// problem is refused whole: nothing of it runs.

import { kFileKinds } from "./kinds.js";

export const kManifestFile = "geometryview-extension.json";
export const kManifestSchema = "geometryview.extension/1";
export const kStyleSchema = "geometryview.style/1";
/// Where an outside program may run: a platform and processor, as Node names them, or any.
export const kPlatforms = ["darwin-arm64", "darwin-x64", "linux-x64", "linux-arm64", "win32-x64", "any"];
/// When the launcher starts an outside program: once enabled, once a model is open, or when asked.
export const kStarts = ["enabled", "model", "asked"];
export const kHookPoints = ["hover", "click", "card"];

const kId = /^[a-z0-9-]+(\.[a-z0-9-]+){1,7}$/;
const kVersion = /^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?$/;
const kItemId = /^[A-Za-z0-9._-]{1,64}$/;
const kPath = /^(?!\/)(?!.*(^|\/)\.\.(\/|$))[A-Za-z0-9._/-]{1,256}$/;
const kOrigin = /^https:\/\/[a-z0-9.-]+(:[0-9]{1,5})?$|^http:\/\/(localhost|127\.0\.0\.1|\[::1\])(:[0-9]{1,5})?$/;
const kKey = /^(shift\+)?[a-z]$|^[0-9]$/;

/// A version's numbers, or null: major, minor, patch, and its prerelease, if any.
export function parseVersion(text) {
  const match = kVersion.exec(typeof text === "string" ? text.trim() : "");
  return match ? { numbers: [Number(match[1]), Number(match[2]), Number(match[3])], pre: match[4]?.slice(1) ?? "" }
    : null;
}

/// Negative, zero or positive as `a` comes before, with or after `b`. A prerelease comes before its
/// release.
export function compareVersions(a, b) {
  const x = typeof a === "string" ? parseVersion(a) : a;
  const y = typeof b === "string" ? parseVersion(b) : b;
  for (let i = 0; i < 3; ++i) if (x.numbers[i] !== y.numbers[i]) return x.numbers[i] - y.numbers[i];
  if (x.pre === y.pre) return 0;
  if (!x.pre) return 1;
  if (!y.pre) return -1;
  return x.pre < y.pre ? -1 : 1;
}

// A comparator's version, which may leave numbers out: 1.2 is 1.2.0, and says which it gave.
function partial(text) {
  const match = /^(0|[1-9][0-9]*)(?:\.(0|[1-9][0-9]*|x|\*))?(?:\.(0|[1-9][0-9]*|x|\*))?(-[0-9A-Za-z.-]+)?$/
    .exec(text);
  if (!match) return null;
  const given = [match[1], match[2], match[3]].filter((n) => n !== undefined && n !== "x" && n !== "*").length;
  const numbers = [match[1], match[2], match[3]].map((n) => (n === undefined || n === "x" || n === "*" ? 0 : Number(n)));
  return { numbers, pre: match[4]?.slice(1) ?? "", given };
}

const bump = (numbers, at) => numbers.map((n, i) => (i < at ? n : i === at ? n + 1 : 0));

// One comparator as tests on a version: [op, version] pairs, all of which must hold.
function comparator(text) {
  if (text === "*" || text === "x" || text === "") return [];
  const match = /^(>=|<=|>|<|=|\^|~)?(.+)$/.exec(text);
  const op = match[1] ?? "";
  const v = partial(match[2]);
  if (!v) return null;
  const at = { numbers: v.numbers, pre: v.pre };
  if (op === "^") {
    const first = v.numbers.findIndex((n) => n !== 0);
    const place = first < 0 || first >= v.given ? Math.max(0, v.given - 1) : first;
    return [[">=", at], ["<", { numbers: bump(v.numbers, place), pre: "0" }]];
  }
  if (op === "~") return [[">=", at], ["<", { numbers: bump(v.numbers, Math.min(1, Math.max(0, v.given - 1))), pre: "0" }]];
  if (op === "" || op === "=") {
    if (v.given === 3) return [["=", at]];
    return [[">=", at], ["<", { numbers: bump(v.numbers, v.given - 1), pre: "0" }]];
  }
  return [[op, at]];
}

/// Whether `version` is in `range`, as npm reads one: comparators (>=, >, <=, <, =, ^, ~, and
/// partial versions such as 1.2 or 1.x), all of which must hold, in sets separated by ||, any of
/// which may. A range it can't read holds for none.
export function satisfies(version, range) {
  const v = parseVersion(version);
  if (!v || typeof range !== "string") return false;
  return range.split("||").some((set) => {
    const tests = set.trim().split(/\s+/).map(comparator);
    if (tests.some((t) => t === null)) return false;
    return tests.flat().every(([op, at]) => {
      const c = compareVersions(v, at);
      return op === ">=" ? c >= 0 : op === ">" ? c > 0 : op === "<=" ? c <= 0 : op === "<" ? c < 0 : c === 0;
    });
  });
}

/// The platform's name, as an outside program's commands are keyed: darwin-arm64, linux-x64…
export function platformKey(platform, arch) {
  return `${platform}-${arch}`;
}

/// Checks a manifest's JSON (parsed). Returns `{ manifest, problems }`: the manifest with its
/// defaults filled in, and what is wrong with it, each a sentence. `version`, the viewer's, is
/// checked against its `engines.geometryview`.
export function checkManifest(json, { version = null } = {}) {
  const problems = [];
  const say = (text) => problems.push(text);
  if (json === null || typeof json !== "object" || Array.isArray(json)) {
    return { manifest: null, problems: ["A manifest is a JSON object."] };
  }
  const known = (object, keys, where) => {
    for (const key of Object.keys(object)) if (!keys.includes(key)) say(`${where} has ${key}, which a manifest doesn't.`);
  };
  const text = (value, most, what, { needed = false } = {}) => {
    if (value === undefined && !needed) return undefined;
    if (typeof value !== "string" || (needed && value.length === 0) || value.length > most) {
      say(`${what} is ${needed ? "needed: " : ""}text of ${most} characters at most.`);
      return undefined;
    }
    return value;
  };
  const path = (value, what) => {
    if (value === undefined) return undefined;
    if (typeof value !== "string" || !kPath.test(value)) {
      say(`${what} is a path inside the package: relative, with / between folders, and no "..".`);
      return undefined;
    }
    return value;
  };
  const list = (value, what, most) => {
    if (value === undefined) return [];
    if (!Array.isArray(value) || value.length > most) {
      say(`${what} is a list of ${most} at most.`);
      return [];
    }
    return value;
  };

  known(json, ["schema", "id", "name", "publisher", "version", "description", "icon", "readme", "homepage",
               "license", "engines", "inside", "outside", "permissions", "contributes"], "The manifest");
  if (json.schema !== kManifestSchema) say(`schema is "${kManifestSchema}".`);
  if (typeof json.id !== "string" || json.id.length > 128 || !kId.test(json.id)) {
    say("id is reverse-DNS, in lower case: com.example.linter.");
  }
  const manifest = {
    schema: kManifestSchema,
    id: json.id,
    name: text(json.name, 64, "name", { needed: true }),
    publisher: text(json.publisher, 64, "publisher", { needed: true }),
    version: json.version,
    description: text(json.description, 512, "description") ?? "",
    icon: path(json.icon, "icon"),
    readme: path(json.readme, "readme"),
    homepage: json.homepage,
    license: text(json.license, 64, "license"),
    engines: { geometryview: "*", api: [2] },
    inside: null,
    outside: null,
    permissions: { network: [] },
    contributes: { commands: [], hooks: [], panels: [], styles: [], settings: [] },
  };
  if (!parseVersion(json.version)) say("version is a semantic version: 1.2.3, or 1.2.3-beta.1.");
  if (json.homepage !== undefined && (typeof json.homepage !== "string" || !/^https:\/\/\S{1,500}$/.test(json.homepage))) {
    say("homepage is an https address.");
  }

  const engines = json.engines;
  if (!engines || typeof engines !== "object" || Array.isArray(engines) || typeof engines.geometryview !== "string" ||
      engines.geometryview.length > 64) {
    say("engines.geometryview is needed: the viewer versions it works with, as >=0.11.0.");
  } else {
    known(engines, ["geometryview", "api"], "engines");
    manifest.engines.geometryview = engines.geometryview;
    if (engines.api !== undefined) {
      const api = list(engines.api, "engines.api", 2);
      if (api.length === 0 || !api.every((n) => n === 1 || n === 2)) say("engines.api lists protocol versions: 1, 2.");
      else manifest.engines.api = [...new Set(api)];
    }
    if (version && parseVersion(version) && !satisfies(version, engines.geometryview)) {
      say(`It needs GeometryView ${engines.geometryview}; this is ${version}.`);
    }
  }

  const styles = json.contributes?.styles;
  if (json.inside === undefined && json.outside === undefined && !(Array.isArray(styles) && styles.length > 0)) {
    say("It adds nothing: a manifest has inside, outside, or styles in contributes.");
  }
  if (json.inside !== undefined) {
    const inside = json.inside;
    if (!inside || typeof inside !== "object" || Array.isArray(inside)) {
      say("inside is an object: { module }.");
    } else {
      known(inside, ["module"], "inside");
      const module = path(inside.module, "inside.module");
      if (inside.module === undefined) say("inside.module is needed: the ES module run in the viewer.");
      manifest.inside = { module };
    }
  }
  if (json.outside !== undefined) {
    const outside = json.outside;
    if (!outside || typeof outside !== "object" || Array.isArray(outside) || Object.keys(outside).length === 0) {
      say(`outside is an object keyed by platform: ${kPlatforms.join(", ")}.`);
    } else {
      manifest.outside = {};
      for (const [platform, program] of Object.entries(outside)) {
        const where = `outside["${platform}"]`;
        if (!kPlatforms.includes(platform)) {
          say(`${where}: the platforms are ${kPlatforms.join(", ")}.`);
          continue;
        }
        if (!program || typeof program !== "object" || Array.isArray(program)) {
          say(`${where} is { command, args, start }.`);
          continue;
        }
        known(program, ["command", "args", "start"], where);
        const command = text(program.command, 256, `${where}.command`, { needed: true });
        if (command !== undefined && (command.includes("..") || command.startsWith("/") || command.includes("\\"))) {
          say(`${where}.command is a file in the package, or a command such as node or python3: no absolute path or "..".`);
        }
        const args = list(program.args, `${where}.args`, 32);
        if (!args.every((a) => typeof a === "string" && a.length <= 1024)) say(`${where}.args are text.`);
        if (program.start !== undefined && !kStarts.includes(program.start)) say(`${where}.start is ${kStarts.join(", ")}.`);
        manifest.outside[platform] = { command, args, start: program.start ?? "enabled" };
      }
    }
  }

  const permissions = json.permissions;
  if (permissions !== undefined) {
    if (!permissions || typeof permissions !== "object" || Array.isArray(permissions)) {
      say("permissions is an object: { network, files }.");
    } else {
      known(permissions, ["network", "files"], "permissions");
      // The files the person opens in the viewer, which files.read gives it (0.12).
      if (permissions.files !== undefined) {
        const files = list(permissions.files, "permissions.files", 1);
        if (files.some((f) => f !== "open")) say("permissions.files is [\"open\"]: the files the person opens in the viewer.");
        else if (files.length > 0) manifest.permissions.files = ["open"];
      }
      const network = list(permissions.network, "permissions.network", 16);
      for (const origin of network) {
        if (typeof origin !== "string" || !kOrigin.test(origin)) {
          say(`permissions.network: ${origin} is not an origin: https://host, or http://localhost while developing.`);
        }
      }
      manifest.permissions.network = [...new Set(network.filter((o) => typeof o === "string"))];
    }
  }

  const contributes = json.contributes;
  if (contributes !== undefined) {
    if (!contributes || typeof contributes !== "object" || Array.isArray(contributes)) {
      say("contributes is an object: { commands, hooks, panels, styles, settings }.");
    } else {
      known(contributes, ["commands", "hooks", "panels", "styles", "settings"], "contributes");
      // HTML panels, shown by id by its code inside or its program outside (ADR 0023, decision 5).
      const ids = new Set();
      for (const [i, panel] of list(contributes.panels, "contributes.panels", 4).entries()) {
        const where = `contributes.panels[${i}]`;
        if (!panel || typeof panel !== "object") {
          say(`${where} is { id, title, page, where }.`);
          continue;
        }
        known(panel, ["id", "title", "page", "where"], where);
        if (typeof panel.id !== "string" || !kItemId.test(panel.id) || ids.has(panel.id)) {
          say(`${where}.id is 1 to 64 letters, digits and . _ -, once each.`);
        }
        ids.add(panel.id);
        const page = path(panel.page, `${where}.page`);
        if (panel.page === undefined) say(`${where}.page is needed: the panel's HTML, in the package.`);
        if (panel.where !== undefined && panel.where !== "side" && panel.where !== "sheet") say(`${where}.where is side or sheet.`);
        manifest.contributes.panels.push({ id: panel.id, title: text(panel.title, 120, `${where}.title`) ?? "", page,
                                           where: panel.where ?? "side" });
      }
      for (const [i, command] of list(contributes.commands, "contributes.commands", 32).entries()) {
        const where = `contributes.commands[${i}]`;
        if (!command || typeof command !== "object" || typeof command.id !== "string" || !kItemId.test(command.id)) {
          say(`${where} is { id, title, key, toolbar, when }, its id 1 to 64 letters, digits and . _ -.`);
          continue;
        }
        known(command, ["id", "title", "key", "toolbar", "when"], where);
        if (command.key !== undefined && (typeof command.key !== "string" || !kKey.test(command.key))) {
          say(`${where}.key is a letter, shift and a letter, or a digit.`);
        }
        // Shown only while a file of these kinds is open (0.12).
        let when;
        if (command.when !== undefined) {
          const kinds = command.when && typeof command.when === "object" && !Array.isArray(command.when)
            ? (known(command.when, ["files"], `${where}.when`), list(command.when.files, `${where}.when.files`, kFileKinds.length))
            : null;
          if (!kinds || kinds.length === 0 || !kinds.every((kind) => kFileKinds.includes(kind))) {
            say(`${where}.when is { files }: the kinds of file it is for, of ${kFileKinds.join(" and ")}.`);
          } else {
            when = { files: [...new Set(kinds)] };
          }
        }
        manifest.contributes.commands.push({ id: command.id, title: text(command.title, 120, `${where}.title`) ?? command.id,
                                             key: command.key, toolbar: text(command.toolbar, 32, `${where}.toolbar`),
                                             ...(when ? { when } : {}) });
      }
      const hooks = list(contributes.hooks, "contributes.hooks", kHookPoints.length);
      for (const point of hooks) if (!kHookPoints.includes(point)) say(`contributes.hooks: the points are ${kHookPoints.join(", ")}.`);
      manifest.contributes.hooks = [...new Set(hooks.filter((p) => kHookPoints.includes(p)))];
      manifest.contributes.styles = list(contributes.styles, "contributes.styles", 8)
        .map((style, i) => path(style, `contributes.styles[${i}]`)).filter(Boolean);
      for (const [i, setting] of list(contributes.settings, "contributes.settings", 32).entries()) {
        const where = `contributes.settings[${i}]`;
        if (!setting || typeof setting !== "object" || typeof setting.id !== "string" || !kItemId.test(setting.id) ||
            !["toggle", "choice", "text", "number"].includes(setting.type)) {
          say(`${where} is { id, label, type, options, default }: type toggle, choice, text or number.`);
          continue;
        }
        known(setting, ["id", "label", "type", "options", "default"], where);
        const options = list(setting.options, `${where}.options`, 8);
        if (setting.type === "choice" && (options.length < 2 || !options.every((o) => typeof o === "string" && o.length <= 120))) {
          say(`${where}.options are 2 to 8 choices, as text.`);
        }
        manifest.contributes.settings.push({ id: setting.id, label: text(setting.label, 120, `${where}.label`) ?? setting.id,
                                             type: setting.type, ...(setting.type === "choice" ? { options } : {}),
                                             default: setting.default });
      }
    }
  }
  return { manifest: problems.length === 0 ? manifest : null, problems };
}

// Names only a network of one's own answers: special-use (RFC 6761, 6762 and 8375), ICANN's
// .internal for private use, and the suffixes home and office networks commonly give themselves.
const kLocalSuffixes = ["localhost", "local", "localdomain", "internal", "intranet", "lan", "home", "home.arpa",
                        "corp", "private", "test", "invalid"];

/// Whether `origin` is on this computer or a network of its own rather than the internet: a name
/// of one label, or under a suffix such networks use (`.local`, `.internal`, `.home.arpa`, `.lan`
/// and the like); an IPv4 address that is this network, loopback, private, shared, link-local,
/// for documentation or benchmarking, multicast, reserved or broadcast; an IPv6 address that is
/// unspecified, loopback, unique-local, link-local, site-local, multicast or for documentation, or
/// holds one of those IPv4 addresses. A trailing dot counts for nothing. Anything unreadable
/// counts as local.
export function localOrigin(origin) {
  try {
    return localHost(new URL(origin).hostname);
  } catch {
    return true;
  }
}

/// As `localOrigin`, for a host as a URL's hostname gives it.
export function localHost(given) {
  const host = String(given).toLowerCase().replace(/^\[|\]$/g, "").replace(/\.+$/, "");
  if (host.includes(":")) return localIPv6(host);
  const address = ipv4(host);
  if (address) return localIPv4(address);
  if (!host.includes(".")) return true;
  return kLocalSuffixes.some((suffix) => host === suffix || host.endsWith(`.${suffix}`));
}

// An IPv4 address's four numbers, or null.
function ipv4(text) {
  if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(text)) return null;
  const parts = text.split(".").map(Number);
  return parts.every((part) => part <= 255) ? parts : null;
}

function localIPv4([a, b, c]) {
  return a === 0 || a === 10 || a === 127 || a >= 224 || // this network, private, loopback; multicast, reserved, broadcast
         (a === 100 && b >= 64 && b <= 127) || (a === 169 && b === 254) || (a === 172 && b >= 16 && b <= 31) ||
         (a === 192 && b === 168) || (a === 192 && b === 0 && (c === 0 || c === 2)) || (a === 192 && b === 88 && c === 99) ||
         (a === 198 && (b === 18 || b === 19)) || (a === 198 && b === 51 && c === 100) || (a === 203 && b === 0 && c === 113);
}

// An IPv6 address's eight groups, or null.
function ipv6(text) {
  let host = text.split("%")[0];
  const tail = /(\d+\.\d+\.\d+\.\d+)$/.exec(host);
  if (tail) {
    const parts = ipv4(tail[1]);
    if (!parts) return null;
    host = `${host.slice(0, -tail[1].length)}${((parts[0] << 8) | parts[1]).toString(16)}:${((parts[2] << 8) | parts[3]).toString(16)}`;
  }
  const halves = host.split("::");
  if (halves.length > 2) return null;
  const groups = (half) => (half ? half.split(":") : []);
  const head = groups(halves[0]);
  const rest = halves.length === 2 ? groups(halves[1]) : [];
  const all = halves.length === 2 ? [...head, ...Array(Math.max(0, 8 - head.length - rest.length)).fill("0"), ...rest] : head;
  return all.length === 8 && all.every((group) => /^[0-9a-f]{1,4}$/.test(group)) ? all.map((group) => parseInt(group, 16)) : null;
}

function localIPv6(text) {
  const g = ipv6(text);
  if (!g) return true;
  const holds = (hi, lo) => localIPv4([g[hi] >> 8, g[hi] & 0xff, g[lo] >> 8, g[lo] & 0xff]);
  const zero = (from, to) => g.slice(from, to).every((group) => group === 0);
  if (zero(0, 6)) return true; // unspecified, loopback, and IPv4-compatible
  if (zero(0, 5) && g[5] === 0xffff) return holds(6, 7); // IPv4-mapped
  if (g[0] === 0x64 && g[1] === 0xff9b) return zero(2, 6) ? holds(6, 7) : g[2] === 1; // NAT64, and its local use
  if (g[0] === 0x2002) return holds(1, 2); // 6to4
  if (g[0] === 0x100 && zero(1, 4)) return true; // discard
  if (g[0] === 0x2001 && (g[1] === 0xdb8 || (g[1] === 2 && g[2] === 0))) return true; // documentation, benchmarking
  if (g[0] === 0x3fff && g[1] < 0x1000) return true; // documentation
  return (g[0] & 0xfe00) === 0xfc00 || (g[0] & 0xffc0) === 0xfe80 || (g[0] & 0xffc0) === 0xfec0 ||
         (g[0] & 0xff00) === 0xff00; // unique-local, link-local, site-local, multicast
}

/// The outside program for a platform: its own entry, else `any`'s, else null.
export function outsideFor(manifest, platform) {
  return manifest?.outside?.[platform] ?? manifest?.outside?.any ?? null;
}

/// Whether an outside program's command is a name looked for on the PATH: not `node`, the
/// launcher's own, nor a path to a file in the package.
export function namedOnPath(command) {
  return typeof command === "string" && command !== "node" && !command.includes("/") && !command.includes("\\");
}
