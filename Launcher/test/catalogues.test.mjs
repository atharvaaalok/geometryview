// Catalogues and installing from them (ADR 0023, decision 8; Docs/api/catalogues.md): a catalogue
// checked as its schema says, the version that runs here chosen, search; a package's zip read
// safely, refusing what could reach outside its folder; and installing from a catalogue end to
// end, from a server on this computer, its size, SHA-256 and signature checked.
import assert from "node:assert/strict";
import { createHash, generateKeyPairSync, sign } from "node:crypto";
import { cpSync, existsSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync, mkdirSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { inflateRawSync } from "node:zlib";
import { connect } from "../client/index.mjs";
import { validate } from "./json-schema.mjs";
import { zip } from "./zip-writer.mjs";
import { Catalogues, extensionCalls } from "../src/catalogues.mjs";
import { Packages } from "../src/packages.mjs";
import { shared } from "../src/shared.mjs";
import { startViewer } from "../src/web.mjs";

const { checkCatalogue, kDefaultCatalogue, pickVersion, searchCatalogues, sha256Hex } = await import(shared("api/catalogue.js"));
const { pathProblem, unzip } = await import(shared("api/zip.js"));
const { version: kVersion } = JSON.parse(readFileSync(new URL("../package.json", import.meta.url), "utf8"));

const inflate = async (bytes, size) => new Uint8Array(inflateRawSync(bytes, { maxOutputLength: Math.max(size, 1) }));
const manifestOf = (id, version, more = {}) => ({
  schema: "geometryview.extension/1", id, name: `Name of ${id}`, publisher: "Example", version,
  description: "A test package.", engines: { geometryview: ">=0.10.0", api: [2] }, ...more,
});
const style = JSON.stringify({ schema: "geometryview.style/1", name: "Dusk", base: "clay" });
const stylePackage = (id, version, extra = []) => zip([
  { path: "geometryview-extension.json", text: JSON.stringify(manifestOf(id, version, { contributes: { styles: ["dusk.json"] } })) },
  { path: "dusk.json", text: style }, ...extra,
]);

// ---- The catalogue ----------------------------------------------------------------------------

const entry = (id, more = {}) => ({
  id, name: `Name of ${id}`, publisher: "Example", description: "Does a thing.",
  versions: [{ version: "1.0.0", engines: { geometryview: ">=0.10.0" },
               packages: { any: { url: "https://example.com/a.zip", sha256: "0".repeat(64), size: 10 } } }],
  ...more,
});

test("a catalogue is checked as its schema says: a bad entry is left out, saying why; a bad catalogue is refused", () => {
  assert.deepEqual(checkCatalogue([]).problems, ["A catalogue is a JSON object."]);
  assert.match(checkCatalogue({ schema: "geometryview.catalogue/2", name: "x", extensions: [] }).problems[0], /schema is/);
  assert.match(checkCatalogue({ schema: "geometryview.catalogue/1", extensions: [] }).problems[0], /name is needed/);
  const { catalogue, problems, left } = checkCatalogue({
    schema: "geometryview.catalogue/1", name: "Mixed", extensions: [
      entry("com.example.good", { keywords: ["heat", 4, "x".repeat(40)] }),
      entry("Not An Id"),
      entry("com.example.http", { versions: [{ version: "1.0.0", engines: { geometryview: "*" },
                                               packages: { any: { url: "http://example.com/a.zip", sha256: "0".repeat(64), size: 1 } } }] }),
      entry("com.example.platform", { versions: [{ version: "1.0.0", engines: { geometryview: "*" },
                                                   packages: { amiga: { url: "https://e.com/a.zip", sha256: "0".repeat(64), size: 1 } } }] }),
      entry("com.example.good"),
      // A signature that can't be read isn't taken as none.
      entry("com.example.signed", { versions: [{ version: "1.0.0", engines: { geometryview: "*" }, packages: { any: {
        url: "https://e.com/a.zip", sha256: "0".repeat(64), size: 1, signature: { url: "https://e.com/a.sig" } } } }] }),
    ],
  });
  assert.deepEqual(catalogue.extensions.map((e) => e.id), ["com.example.good"]);
  assert.deepEqual(catalogue.extensions[0].keywords, ["heat"]);
  assert.equal(left, 5);
  assert.match(problems[4], /packages\.any\.signature is \{ url, publisherKey \}/);
  assert.match(problems[0], /^extensions\[1\] \(Not An Id\): id is reverse-DNS/);
  assert.match(problems[1], /packages\.any is \{ url, sha256, size \}/);
  assert.match(problems[2], /amiga, which is no platform/);
  assert.match(problems[3], /com\.example\.good is listed twice/);

  // The schema takes what the check takes, signed and per platform.
  const schema = JSON.parse(readFileSync(new URL("../../Docs/api/catalogue-1.schema.json", import.meta.url), "utf8"));
  const good = { schema: "geometryview.catalogue/1", name: "Good", owner: "Example", extensions: [
    entry("com.example.good", { keywords: ["heat"], homepage: "https://example.com", versions: [{
      version: "1.2.0", engines: { geometryview: ">=0.10.0" }, permissions: { network: ["https://example.com"] },
      packages: { "darwin-arm64": { url: "https://e.com/a.zip", sha256: "0".repeat(64), size: 10,
                                    signature: { url: "https://e.com/a.sig", publisherKey: "AAAA" } },
                  any: { url: "https://e.com/b.zip", sha256: "1".repeat(64), size: 10 } } }] }),
  ] };
  assert.deepEqual(checkCatalogue(good).problems, []);
  assert.deepEqual(validate(schema, good), [], "the schema takes what the check takes");

  // A catalogue in development, served on this computer, as the check takes it; http elsewhere isn't.
  const local = { schema: "geometryview.catalogue/1", name: "Local", extensions: [
    entry("com.example.dev", { homepage: "http://localhost:8000", versions: [{
      version: "0.1.0", engines: { geometryview: ">=0.10.0" },
      packages: { any: { url: "http://127.0.0.1:8000/dev.zip", sha256: "2".repeat(64), size: 10 } } }] }),
  ] };
  assert.deepEqual(checkCatalogue(local).problems, []);
  assert.deepEqual(validate(schema, local), []);
  local.extensions[0].versions[0].packages.any.url = "http://example.com/dev.zip";
  assert.notDeepEqual(checkCatalogue(local).problems, []);
  assert.notDeepEqual(validate(schema, local), []);
});

test("the version that runs here is the newest whose range and platform fit; search ranks the name first", () => {
  const zipAt = (name) => ({ url: `https://e.com/${name}.zip`, sha256: "a".repeat(64), size: 5 });
  const { catalogue } = checkCatalogue({ schema: "geometryview.catalogue/1", name: "One", extensions: [
    entry("com.example.heat", { name: "Heat viewer", description: "Temperature over a model.", versions: [
      { version: "1.0.0", engines: { geometryview: ">=0.10.0" }, packages: { any: zipAt("1") } },
      { version: "3.0.0", engines: { geometryview: ">=9.0.0" }, packages: { any: zipAt("3") } },
      { version: "2.0.0", engines: { geometryview: ">=0.10.0" }, packages: { "darwin-arm64": zipAt("2-mac") } },
    ] }),
    entry("com.example.lint", { name: "Linter", keywords: ["heat"], description: "Checks a model." }),
  ] });
  const heat = catalogue.extensions[0];
  assert.deepEqual(heat.versions.map((v) => v.version), ["3.0.0", "2.0.0", "1.0.0"], "newest first");
  assert.equal(pickVersion(heat, { version: "0.11.0", platform: "darwin-arm64" }).version, "2.0.0");
  assert.equal(pickVersion(heat, { version: "0.11.0", platform: "linux-x64" }).version, "1.0.0");
  assert.equal(pickVersion(heat, { version: "0.11.0", platform: null }).zip.url, "https://e.com/1.zip", "the hosted site: any alone");
  assert.equal(pickVersion(heat, { version: "0.9.0", platform: "linux-x64" }), null);
  assert.equal(pickVersion(heat, { version: "9.1.0", platform: "linux-x64", wanted: "3.0.0" }).version, "3.0.0");

  const sources = [{ url: "https://e.com/c.json", name: "One", checked: false, catalogue }];
  assert.deepEqual(searchCatalogues(sources, "heat").map((r) => r.entry.id), ["com.example.heat", "com.example.lint"]);
  assert.deepEqual(searchCatalogues(sources, "heat temperature checks").map((r) => r.entry.id), []);
  assert.deepEqual(searchCatalogues(sources, "").map((r) => r.entry.name), ["Heat viewer", "Linter"]);
  assert.equal(searchCatalogues(sources, "linter")[0].catalogue.checked, false);
});

// ---- The zip ----------------------------------------------------------------------------------

test("a package's zip is read safely: links, .., absolute paths, case twins, encryption and damage refused", async () => {
  const files = await unzip(zip([{ path: "a.txt", text: "hello" }, { path: "folder/", text: "", mode: 0o040755, stored: true },
                                 { path: "folder/b.bin", bytes: Buffer.alloc(5000, 7) }, { path: "c.txt", text: "same", stored: true }]),
                            { inflate });
  assert.deepEqual(files.map((f) => [f.path, f.bytes.length]), [["a.txt", 5], ["folder/b.bin", 5000], ["c.txt", 4]]);
  // GitHub's archives: one folder, the manifest in it.
  const wrapped = await unzip(zip([{ path: "repo-main/geometryview-extension.json", text: "{}" },
                                   { path: "repo-main/x.js", text: "1" }]), { inflate, root: "geometryview-extension.json" });
  assert.deepEqual(wrapped.map((f) => f.path), ["geometryview-extension.json", "x.js"]);

  const refused = async (files, why, options = {}) =>
    assert.rejects(unzip(zip(files), { inflate, ...options }), (error) => {
      assert.match(error.message, why);
      return true;
    });
  await refused([{ path: "link", text: "/etc/passwd", mode: 0o120777 }], /link is a link/);
  await refused([{ path: "../out.txt", text: "x" }], /an empty part, \. or \.\./);
  await refused([{ path: "a/../../out.txt", text: "x" }], /an empty part, \. or \.\./);
  await refused([{ path: "/etc/out.txt", text: "x" }], /absolute/);
  await refused([{ path: "C:\\out.txt", text: "x" }], /control character, \\ or :/);
  await refused([{ path: "Read.md", text: "x" }, { path: "read.md", text: "y" }], /differ only in case/);
  await refused([{ path: "secret", text: "x", flags: 0x801 }], /encrypted/);
  await refused([{ path: "a.txt", text: "hello", crc: 1 }], /checksum doesn't match/);
  await refused([{ path: "a.txt", text: "hello", size: 4 }], /size its zip says|can't be inflated/);
  await refused([{ path: "fifo", text: "", mode: 0o010644 }], /is no file/);
  await refused([{ path: "a", text: "x" }, { path: "b", text: "y" }], /more than 1 files/, { files: 1 });
  await refused([{ path: "big", bytes: Buffer.alloc(2 << 20) }], /more than 1 MB/, { most: 1 << 20 });
  await assert.rejects(unzip(new Uint8Array(100), { inflate }), /isn't a zip/);
});

// ---- Installing -------------------------------------------------------------------------------

// A server on this computer for catalogues and packages: `files` by path, changed as a test goes.
async function serve(files) {
  const server = createServer((request, response) => {
    const body = files[new URL(request.url, "http://x").pathname];
    if (body === undefined) return response.writeHead(404).end();
    response.writeHead(200, { "content-length": Buffer.byteLength(body) }).end(body);
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  return { url: `http://127.0.0.1:${server.address().port}`, close: () => new Promise((done) => server.close(done)) };
}

const catalogueOf = (base, packages) => JSON.stringify({
  schema: "geometryview.catalogue/1", name: "Local", extensions: packages.map(({ id, version, zip: bytes, signature,
                                                                                publisher = "Example" }) => ({
    id, name: `Name of ${id}`, publisher, description: "A test package.",
    versions: [{ version, engines: { geometryview: ">=0.10.0" }, packages: { any: {
      url: `${base}/${id}-${version}.zip`, sha256: createHash("sha256").update(bytes).digest("hex"), size: bytes.length,
      ...(signature ? { signature } : {}) } } }],
  })),
});

test("a program from a catalogue stays runnable; it never goes back, reaches no local address, and starts again from elsewhere", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-catalogues-"));
  const files = {};
  const server = await serve(files);
  try {
    const packages = new Packages(home, { version: kVersion });
    const catalogues = new Catalogues({ home, packages, version: kVersion, platform: "darwin-arm64",
                                        defaultCatalogue: `${server.url}/default.json` });
    const tool = (version, more = {}) => zip([
      { path: "geometryview-extension.json", text: JSON.stringify(manifestOf("com.example.tool", version, {
        outside: { "darwin-arm64": { command: "bin/tool", args: ["--serve"], start: "asked" } }, ...more })) },
      { path: "bin/tool", text: "#!/bin/sh\necho hello\n", mode: 0o100755 },
      { path: "notes.txt", text: "not a program" },
    ]);
    const offer = (url, version, bytes = tool(version)) => {
      files[`/com.example.tool-${version}.zip`] = Buffer.from(bytes);
      files[url] = catalogueOf(server.url, [{ id: "com.example.tool", version, zip: bytes }]);
    };

    // Its program keeps the mode its zip gives it, and the sheet says what it runs.
    offer("/default.json", "1.1.0");
    const sheet = await catalogues.prepare({ id: "com.example.tool" });
    assert.deepEqual(sheet.runs.outside, { command: "bin/tool", args: ["--serve"], start: "asked" });
    const lines = (await import(shared("api/install.js"))).sheetLines(sheet);
    assert.ok(lines.includes("Runs a program on this computer: bin/tool --serve"), lines.join("\n"));
    assert.ok(lines.some((line) => /read and change your files and reach the network/.test(line)));
    assert.ok(lines.includes("It starts when you start it"));
    const entry = await catalogues.install(sheet.ticket);
    assert.equal(statSync(join(entry.folder, "bin", "tool")).mode & 0o777, 0o700, "runnable, its owner's alone");
    assert.equal(statSync(join(entry.folder, "notes.txt")).mode & 0o777, 0o600);

    // An older version is never an update, nor installed unless asked for by name.
    offer("/default.json", "1.0.0");
    await catalogues.list({ fresh: true });
    assert.deepEqual(await catalogues.updates(), []);
    assert.equal((await catalogues.search("tool"))[0].update, false);
    await assert.rejects(catalogues.prepare({ id: "com.example.tool" }), /1\.1\.0 is installed: newer than 1\.0\.0/);
    catalogues.cancel((await catalogues.prepare({ id: "com.example.tool", version: "1.0.0" })).ticket);

    // A package from a catalogue may not reach this computer or its network.
    const { localOrigin } = await import(shared("api/install.js"));
    for (const origin of ["http://[::1]:8000", "https://[fd00::1]", "https://[fe80::1]", "https://10.0.0.1", "https://172.20.0.1",
                          "https://169.254.169.254", "https://printer.local", "https://app.localhost", "not a url",
                          // Names of one label, and the suffixes local networks use, a trailing dot or not.
                          "https://router", "https://foo.internal", "https://x.home.arpa", "https://localhost.",
                          "https://x.local.", "https://x.lan", "https://nas.home", "https://wiki.corp",
                          // Multicast, broadcast, reserved, benchmarking and documentation addresses.
                          "https://224.0.0.1", "https://255.255.255.255", "https://240.0.0.1", "https://198.18.0.1",
                          "https://192.0.2.5", "https://0x7f.1", "https://2130706433",
                          // IPv6: unspecified, multicast, documentation, and private IPv4 addresses within.
                          "https://[::]", "https://[ff02::1]", "https://[2001:db8::1]", "https://[fec0::1]",
                          "https://[::ffff:192.168.0.1]", "https://[::ffff:127.0.0.1]", "https://[64:ff9b::a00:1]",
                          "https://[2002:c0a8:101::1]"]) {
      assert.equal(localOrigin(origin), true, origin);
    }
    for (const origin of ["https://example.com", "https://example.com.", "https://fdexample.com", "https://172.32.0.1",
                          "https://8.8.8.8", "https://local.example.com", "https://[2606:4700::1111]",
                          "https://[::ffff:8.8.8.8]"]) {
      assert.equal(localOrigin(origin), false, origin);
    }
    for (const origin of ["http://127.0.0.1:9000", "http://localhost:47700", "https://192.168.1.4", "https://printer.local",
                          "https://router", "https://nas.lan.", "https://224.0.0.1"]) {
      offer("/default.json", "1.2.0", tool("1.2.0", { permissions: { network: [origin] } }));
      await catalogues.list({ fresh: true });
      await assert.rejects(catalogues.prepare({ id: "com.example.tool" }), /on this computer or its network/, origin);
    }
    // Nor run a name on the PATH, on any platform: only what it holds, or node.
    offer("/default.json", "1.2.0", tool("1.2.0", { outside: { "darwin-arm64": { command: "bin/tool" }, "linux-x64": { command: "python3" } } }));
    await catalogues.list({ fresh: true });
    await assert.rejects(catalogues.prepare({ id: "com.example.tool" }), /runs python3 from the PATH: only a package you add from a folder/);
    // Its program is a file it holds, marked runnable: else it is refused now, not only as it starts.
    const program = (mode) => zip([
      { path: "geometryview-extension.json", text: JSON.stringify(manifestOf("com.example.tool", "1.2.0", {
        outside: { "darwin-arm64": { command: "./bin/tool" } } })) },
      ...(mode ? [{ path: "bin/tool", text: "#!/bin/sh\n", mode }] : [{ path: "bin/other", text: "#!/bin/sh\n", mode: 0o100755 }]),
    ]);
    for (const [mode, refusal] of [[0, /runs \.\/bin\/tool, which its package doesn't have/],
                                   [0o100644, /runs \.\/bin\/tool, which its package doesn't mark as a program/]]) {
      offer("/default.json", "1.2.0", program(mode));
      await catalogues.list({ fresh: true });
      await assert.rejects(catalogues.prepare({ id: "com.example.tool" }), refusal);
    }

    // Removed, then installed again from another catalogue: it starts again, and the sheet says so.
    const stored = join(home, "storage", "com.example.tool.json");
    mkdirSync(join(home, "storage"), { recursive: true });
    writeFileSync(stored, JSON.stringify({ token: "kept" }));
    packages.remove("com.example.tool");
    offer("/default.json", "1.1.0");
    await catalogues.list({ fresh: true });
    const same = await catalogues.prepare({ id: "com.example.tool" });
    assert.deepEqual(same.changes, [], "the same catalogue: what it kept stays");
    await catalogues.install(same.ticket);
    assert.ok(existsSync(stored));
    packages.remove("com.example.tool");
    offer("/other.json", "1.1.0");
    await catalogues.add(`${server.url}/other.json`);
    const other = await catalogues.prepare({ id: "com.example.tool", catalogue: `${server.url}/other.json` });
    assert.match(other.changes[0], /installed before from .*default\.json, not this catalogue/);
    assert.ok((await import(shared("api/install.js"))).sheetLines(other).includes("What it kept before is cleared."));
    await catalogues.install(other.ticket);
    assert.equal(existsSync(stored), false, "what it kept went with the catalogue it came from");
    catalogues.close();
  } finally {
    server.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("a package is installed from a catalogue in two steps, its size, SHA-256 and signature checked", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-catalogues-"));
  const files = {};
  const server = await serve(files);
  try {
    const packages = new Packages(home, { version: kVersion });
    const catalogues = new Catalogues({ home, packages, version: kVersion, platform: "darwin-arm64",
                                        defaultCatalogue: `${server.url}/default.json` });
    const one = stylePackage("com.example.dusk", "1.0.0");
    files["/com.example.dusk-1.0.0.zip"] = Buffer.from(one);
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.0.0", zip: one }]);

    // Found, prepared, and nothing installed until the person chooses.
    const [found] = await catalogues.search("dusk");
    assert.equal(found.id, "com.example.dusk");
    assert.equal(found.catalogue.checked, true, "GeometryView's own");
    assert.equal(found.listed, true, "another publisher's, listed in GeometryView's own: its code not reviewed");
    assert.equal(found.installed, null);
    const sheet = await catalogues.prepare({ id: "com.example.dusk" });
    assert.equal(sheet.version, "1.0.0");
    assert.equal(sheet.publisher, "Example", "the entry's publisher, as the list shows it");
    assert.equal(sheet.listed, true);
    assert.deepEqual(sheet.runs, { inside: false, outside: false });
    assert.equal(sheet.contributes.styles, 1);
    assert.equal(sheet.signed, null);
    assert.equal(packages.get("com.example.dusk"), null);
    const entry = await catalogues.install(sheet.ticket);
    assert.equal(entry.version, "1.0.0");
    assert.equal(entry.catalogue, `${server.url}/default.json`);
    assert.equal(readFileSync(join(entry.folder, "dusk.json"), "utf8"), style);
    await assert.rejects(catalogues.install(sheet.ticket), /isn't waiting/);
    // Prepared, nothing is unpacked before the person chooses; cancelled, nothing is left.
    const again = await catalogues.prepare({ id: "com.example.dusk", version: "1.0.0" });
    assert.deepEqual(readdirSync(join(home, "extensions")).filter((name) => name.startsWith(".incoming-")), []);
    catalogues.cancel(again.ticket);
    await assert.rejects(catalogues.install(again.ticket), /isn't waiting/);

    // Another catalogue, not GeometryView's: marked so; a package that isn't what it lists, refused.
    const tampered = stylePackage("com.example.other", "1.0.0");
    files["/theirs.json"] = catalogueOf(server.url, [{ id: "com.example.other", version: "1.0.0", zip: tampered }]);
    files["/com.example.other-1.0.0.zip"] = Buffer.from(stylePackage("com.example.other", "1.0.0", [{ path: "evil.js", text: "x" }]));
    assert.equal((await catalogues.add(`${server.url}/theirs.json`)).checked, false);
    assert.deepEqual((await catalogues.search("other")).map((r) => [r.catalogue.checked, r.listed]), [[false, false]]);
    await assert.rejects(catalogues.prepare({ id: "com.example.other" }), /more than \d+|bytes; its catalogue says|SHA-256 doesn't match/);
    await assert.rejects(catalogues.add("http://example.com/c.json"), /https URL/);
    files["/notjson.json"] = "nope";
    await assert.rejects(catalogues.add(`${server.url}/notjson.json`), /isn't JSON/);

    // Signed: checked, and its key kept; an update signed by another key, or none, refused.
    const { publicKey, privateKey } = generateKeyPairSync("ed25519");
    const publisherKey = publicKey.export({ format: "der", type: "spki" }).subarray(-32).toString("base64");
    const signed = stylePackage("com.example.signed", "1.0.0");
    files["/com.example.signed-1.0.0.zip"] = Buffer.from(signed);
    files["/signed-1.sig"] = sign(null, signed, privateKey).toString("base64");
    const signature = { url: `${server.url}/signed-1.sig`, publisherKey };
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.signed", version: "1.0.0", zip: signed, signature }]);
    await catalogues.list({ fresh: true });
    const signedSheet = await catalogues.prepare({ id: "com.example.signed" });
    assert.match(signedSheet.signed.key, /^[0-9a-f]{4}( [0-9a-f]{4}){7}$/, "128 bits of the key's hash");
    assert.equal((await catalogues.install(signedSheet.ticket)).publisherKey, publisherKey);
    files["/signed-1.sig"] = sign(null, Buffer.from("other bytes"), privateKey).toString("base64");
    await assert.rejects(catalogues.prepare({ id: "com.example.signed" }), /isn't signed by the key/);
    const unsigned = stylePackage("com.example.signed", "1.1.0");
    files["/com.example.signed-1.1.0.zip"] = Buffer.from(unsigned);
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.signed", version: "1.1.0", zip: unsigned }]);
    await catalogues.list({ fresh: true });
    assert.deepEqual((await catalogues.updates()).map((u) => [u.id, u.installed, u.version]),
                     [["com.example.signed", "1.0.0", "1.1.0"]]);
    await assert.rejects(catalogues.prepare({ id: "com.example.signed" }), /was signed by .* this version is not signed/);

    // GeometryView's own, published by it: not marked. A package whose publisher isn't the entry's,
    // refused.
    const own = stylePackage("com.example.own", "1.0.0");
    const theirs = zip([{ path: "geometryview-extension.json", text: JSON.stringify(manifestOf("com.example.posing", "1.0.0", {
      publisher: "GeometryView", contributes: { styles: ["dusk.json"] } })) }, { path: "dusk.json", text: style }]);
    files["/com.example.own-1.0.0.zip"] = Buffer.from(own);
    files["/com.example.posing-1.0.0.zip"] = Buffer.from(theirs);
    files["/default.json"] = catalogueOf(server.url, [
      { id: "com.example.own", version: "1.0.0", zip: own, publisher: "GeometryView" },
      { id: "com.example.posing", version: "1.0.0", zip: theirs },
      { id: "com.example.signed", version: "1.1.0", zip: unsigned }]);
    await catalogues.list({ fresh: true });
    assert.deepEqual((await catalogues.search("own")).map((r) => [r.id, r.listed]), [["com.example.own", false]]);
    await assert.rejects(catalogues.prepare({ id: "com.example.own" }), /publisher is Example; its catalogue says GeometryView/);
    await assert.rejects(catalogues.prepare({ id: "com.example.posing" }), /publisher is GeometryView; its catalogue says Example/);

    // The Extensions page's calls: what is installed, with where it came from.
    const calls = extensionCalls({ packages, catalogues, platform: "darwin-arm64" });
    const { installed } = await calls["extensions.list"]({});
    assert.deepEqual(installed.map((p) => [p.id, p.catalogue?.checked, p.signed, p.listed]).sort(),
                     [["com.example.dusk", true, false, true], ["com.example.signed", true, true, true]]);
    await calls["extensions.enable"]({ id: "com.example.dusk", enabled: false });
    assert.equal(packages.get("com.example.dusk").enabled, false);
    await calls["extensions.remove"]({ id: "com.example.dusk" });
    assert.equal(packages.get("com.example.dusk"), null);
    assert.equal(catalogues.remove(`${server.url}/theirs.json`), true);
    assert.throws(() => catalogues.remove(`${server.url}/default.json`), /own catalogue stays/);
  } finally {
    await server.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("through the launcher: a viewer's Extensions page calls on it; the person's programs search, and propose", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-propose-"));
  const files = {};
  const server = await serve(files);
  const bytes = stylePackage("com.example.dusk", "1.0.0");
  files["/com.example.dusk-1.0.0.zip"] = Buffer.from(bytes);
  files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.0.0", zip: bytes }]);
  const viewer = await startViewer({ home, runFile: true, defaultCatalogue: `${server.url}/default.json` });
  try {
    // A viewer, which installs what is proposed once "the person" agrees.
    const sent = [];
    let proposed = null;
    const page = {
      send(text) {
        const message = JSON.parse(text);
        sent.push(message);
        if (message.method === "extensions.propose") proposed = message;
      },
      close() {},
    };
    viewer.bridge.attach(page);
    const call = (method, params) => new Promise((resolve, reject) => {
      const id = Math.random();
      const before = page.send;
      page.send = (text) => {
        const message = JSON.parse(text);
        if (message.reply === id) {
          page.send = before;
          if (message.error) reject(new Error(message.error));
          else resolve(message.result);
        } else before(text);
      };
      page.onmessage(JSON.stringify({ call: id, method, params }));
    });
    assert.equal((await call("extensions.catalogues", {})).catalogues[0].name, "Local");
    await assert.rejects(call("extensions.nothing", {}), /does not know/);

    // An AI app's tools, with the person's token: they find, and propose; the viewer is asked.
    const program = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "ai" } });
    try {
      const { results } = await program.request("extensions.search", { query: "dusk" });
      assert.deepEqual(results.map((r) => r.id), ["com.example.dusk"]);
      await assert.rejects(program.request("extensions.prepare", { id: "com.example.dusk" }), /offers no|does not know/);
      const answer = program.request("extensions.propose", { id: "com.example.dusk" });
      for (let i = 0; i < 100 && !proposed; ++i) await new Promise((done) => setTimeout(done, 20));
      assert.deepEqual(proposed.params, { id: "com.example.dusk" });
      const sheet = await call("extensions.prepare", proposed.params);
      const { installed } = await call("extensions.install", { ticket: sheet.ticket });
      page.onmessage(JSON.stringify({ id: proposed.id, result: { installed: true, version: installed.version } }));
      assert.deepEqual(await answer, { installed: true, version: "1.0.0" });
      assert.equal(viewer.packages.get("com.example.dusk").version, "1.0.0");
    } finally {
      program.close();
    }
  } finally {
    await viewer.close();
    await server.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("the MCP tools search the person's catalogues, propose an install the viewer asks about, and list programs",
     async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-mcp-"));
  const files = {};
  const server = await serve(files);
  const bytes = stylePackage("com.example.dusk", "1.0.0");
  files["/com.example.dusk-1.0.0.zip"] = Buffer.from(bytes);
  files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.0.0", zip: bytes }]);
  const saved = { home: process.env.GEOMETRYVIEW_HOME, catalogue: process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE };
  process.env.GEOMETRYVIEW_HOME = home;
  process.env.GEOMETRYVIEW_DEFAULT_CATALOGUE = `${server.url}/default.json`;
  const { tools } = await import("../src/tools.mjs");
  const tool = (name) => tools.find((t) => t.name === name);
  const text = (content) => content.map((c) => c.text).join("\n");
  let viewer;
  try {
    // No launcher runs: the search reads the catalogues itself, and no program runs.
    assert.match(text(await tool("search_extensions").call({ query: "dusk" })),
                 /- com\.example\.dusk 1\.0\.0: Name of com\.example\.dusk, by Example \(listed by GeometryView: its files are checked, its code isn't reviewed\)/);
    assert.match(text(await tool("list_programs").call()), /No extension the user installed runs a program here/);

    // A launcher and its viewer: the proposal shows there, and the person's choice is the answer.
    viewer = await startViewer({ home, runFile: true, defaultCatalogue: `${server.url}/default.json` });
    const page = {
      send(text) {
        const message = JSON.parse(text);
        if (message.method === "extensions.propose") {
          const chosen = message.params.id === "com.example.dusk";
          queueMicrotask(() => page.onmessage(JSON.stringify({ id: message.id, result: chosen ? { installed: true, version: "1.0.0" }
                                                                                               : { installed: false } })));
        }
      },
      close() {},
    };
    viewer.bridge.attach(page);
    assert.match(text(await tool("search_extensions").call({ query: "nothing like it" })), /No extension in the user's catalogues matches/);
    assert.equal(text(await tool("install_extension").call({ id: "com.example.dusk" })), "The user installed com.example.dusk 1.0.0.");
    assert.equal(text(await tool("install_extension").call({ id: "com.example.other" })), "The user chose not to install com.example.other.");
    assert.match(text(await tool("list_programs").call()), /No extension the user installed runs a program here/);
    await assert.rejects(tool("start_program").call({ id: "com.example.none" }), /There is no package com\.example\.none installed/);
  } finally {
    await viewer?.close();
    await server.close();
    for (const [key, value] of [["GEOMETRYVIEW_HOME", saved.home], ["GEOMETRYVIEW_DEFAULT_CATALOGUE", saved.catalogue]]) {
      if (value === undefined) delete process.env[key];
      else process.env[key] = value;
    }
    rmSync(home, { recursive: true, force: true });
  }
});

test("the CLI searches, shows the install sheet and asks; updates what came from a catalogue", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-cli-catalogues-"));
  const files = {};
  const server = await serve(files);
  const { command } = await import("../src/commands.mjs");
  const run = async (args, answer = false) => {
    let out = "";
    let err = "";
    const code = await command("extensions", args, {
      home, defaultCatalogue: `${server.url}/default.json`, platform: "linux-x64", ask: async () => answer,
      out: { write: (t) => { out += t; } }, err: { write: (t) => { err += t; } },
    });
    return { code, out, err };
  };
  try {
    const one = stylePackage("com.example.dusk", "1.0.0");
    files["/com.example.dusk-1.0.0.zip"] = Buffer.from(one);
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.0.0", zip: one }]);
    assert.match((await run(["search", "dusk"])).out, /^com\.example\.dusk {2}1\.0\.0 {2}Name of com\.example\.dusk, by Example {2}\(Listed by GeometryView, code not reviewed\)\n/);
    const declined = await run(["install", "com.example.dusk"]);
    assert.equal(declined.code, 1);
    assert.match(declined.out, /From Local \(Listed by GeometryView: its files are checked, its code isn't reviewed\)\n {2}Not signed\n {2}Runs no code\n {2}Adds 1 style\nNot installed\.\n$/);
    assert.equal(new Packages(home, { version: kVersion }).get("com.example.dusk"), null);
    assert.match((await run(["install", "com.example.dusk"], true)).out, /Installed Name of com\.example\.dusk 1\.0\.0\./);

    // Theirs, marked; an update, installed with the person's yes.
    files["/theirs.json"] = catalogueOf(server.url, []);
    assert.match((await run(["catalogue", "add", `${server.url}/theirs.json`])).out, /Not checked by GeometryView/);
    assert.match((await run(["catalogues"])).out, new RegExp(`Local {2}${server.url}/default\\.json {2}1 extensions\nLocal {2}` +
                                                             `${server.url}/theirs\\.json {2}Not checked by GeometryView {2}0 extensions`));
    const two = stylePackage("com.example.dusk", "1.1.0");
    files["/com.example.dusk-1.1.0.zip"] = Buffer.from(two);
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.1.0", zip: two }]);
    const updated = await run(["update", "--yes"]);
    assert.match(updated.out, /Replaces 1\.0\.0, installed now\nInstalled Name of com\.example\.dusk 1\.1\.0\./);
    assert.match((await run(["update"])).out, /up to date/);
    // An older version only by name.
    files["/default.json"] = catalogueOf(server.url, [{ id: "com.example.dusk", version: "1.0.0", zip: one }]);
    assert.match((await run(["update"])).out, /up to date/);
    assert.match((await run(["install", "com.example.dusk", "--yes"])).err, /1\.1\.0 is installed: newer than 1\.0\.0/);
    assert.match((await run(["install", "com.example.dusk", "1.0.0", "--yes"])).out, /Replaces 1\.1\.0, installed now\nInstalled Name of com\.example\.dusk 1\.0\.0\./);
    assert.match((await run(["catalogue", "remove", `${server.url}/theirs.json`])).out, /What you installed from it stays/);
  } finally {
    await server.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("SHA-256 in hex, as catalogues give it", async () => {
  assert.equal(await sha256Hex(new TextEncoder().encode("abc")),
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
});

test("any bytes unzip to safe paths or are refused with a reason; any JSON is a catalogue or refused", async () => {
  let seed = 20261206;
  const random = () => (seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 2 ** 32;
  const good = stylePackage("com.example.fuzz", "1.0.0", [{ path: "more/notes.txt", text: "x".repeat(300) }]);
  let read = 0;
  for (let i = 0; i < 3000; ++i) {
    let bytes = new Uint8Array(good);
    for (let flips = 1 + Math.floor(random() * 8); flips > 0; --flips) {
      bytes[Math.floor(random() * bytes.length)] = Math.floor(random() * 256);
    }
    if (random() < 0.2) bytes = bytes.subarray(0, Math.floor(random() * bytes.length));
    try {
      const files = await unzip(bytes, { inflate, root: "geometryview-extension.json" });
      for (const file of files) assert.equal(pathProblem(file.path) ?? null, null, file.path);
      ++read;
    } catch (error) {
      assert.ok(error instanceof Error && error.message.length > 0, String(error));
    }
  }
  assert.ok(read > 0, "some mutations leave a readable zip");

  const values = [null, true, 0, -1, 1e300, "", "x".repeat(70), "https://e.com/a.zip", "http://example.com", [], {}];
  const pick = () => values[Math.floor(random() * values.length)];
  const base = JSON.stringify({ schema: "geometryview.catalogue/1", name: "Fuzz", extensions: [entry("com.example.a")] });
  for (let i = 0; i < 3000; ++i) {
    const json = JSON.parse(base);
    // A value somewhere in it replaced.
    const paths = [];
    const walk = (value, path) => {
      paths.push(path);
      if (value && typeof value === "object") for (const key of Object.keys(value)) walk(value[key], [...path, key]);
    };
    walk(json, []);
    const path = paths[Math.floor(random() * paths.length)];
    if (path.length === 0) continue;
    let parent = json;
    for (const key of path.slice(0, -1)) parent = parent[key];
    parent[path.at(-1)] = pick();
    const { catalogue, problems } = checkCatalogue(json);
    assert.ok(catalogue !== null || problems.length > 0);
    for (const e of catalogue?.extensions ?? []) {
      assert.ok(e.versions.length > 0 && e.versions.every((v) => Object.keys(v.packages).length > 0));
    }
  }
});

test("GeometryView's own examples are packed, listed as published, and install from its catalogue", async () => {
  const repository = new URL("../../", import.meta.url);
  const { build } = await import(new URL("Tools/catalogue.mjs", repository));
  const { entries, zips, problems } = build();
  assert.deepEqual(problems, []);
  assert.deepEqual(zips.filter((z) => z.fresh).map((z) => z.file), [], "every example's version is packed: node Tools/catalogue.mjs");
  // The copy viewers before 0.13.1 read (.github/workflows/catalogue-mirror.yml) is the catalogue as
  // published, which lists each example as packed.
  const listed = readFileSync(new URL("geometryview-catalogue.json", repository), "utf8");
  const read = checkCatalogue(JSON.parse(listed));
  assert.deepEqual(read.problems, []);
  const published = new Map(JSON.parse(listed).extensions.map((e) => [e.id, e]));
  for (const entry of entries) {
    assert.deepEqual(published.get(entry.id), entry, `${entry.id}: node Tools/catalogue.mjs --into <github.com/geometryview/catalogue>`);
  }

  // The catalogue at its address, and the examples' zips at theirs, answered from this repository.
  const raw = "https://raw.githubusercontent.com/atharvaaalok/geometryview/main/";
  const fetch = async (url) => {
    const at = url === kDefaultCatalogue ? "geometryview-catalogue.json" : url.startsWith(raw) ? url.slice(raw.length) : null;
    if (!at) return new Response(null, { status: 404 });
    const bytes = readFileSync(new URL(at, repository));
    return new Response(bytes, { headers: { "content-length": String(bytes.length) } });
  };
  const home = mkdtempSync(join(tmpdir(), "geometryview-default-"));
  const packages = new Packages(home, { version: kVersion });
  const catalogues = new Catalogues({ home, packages, version: kVersion, platform: "darwin-arm64", fetch });
  try {
    const found = await catalogues.search("");
    assert.deepEqual(found.map((r) => [r.id, r.catalogue.checked, r.runs]).sort(),
                     [["com.aalok.geometryview.simulation", true, true], ["com.aalok.geometryview.styles", true, true]]);
    for (const { id } of found) {
      const sheet = await catalogues.prepare({ id });
      assert.equal(sheet.catalogue.name, "GeometryView");
      await catalogues.install(sheet.ticket);
      assert.deepEqual(packages.get(id).problems, []);
      assert.equal(packages.get(id).catalogue, kDefaultCatalogue);
    }
    assert.ok(packages.get("com.aalok.geometryview.simulation").manifest.inside);
    assert.equal(packages.get("com.aalok.geometryview.styles").manifest.contributes.styles.length, 2);
  } finally {
    catalogues.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("what was installed from GeometryView's catalogue at its former address is still from it: updated from it, " +
     "what it kept kept", async () => {
  const former = "https://raw.githubusercontent.com/atharvaaalok/geometryview/main/geometryview-catalogue.json";
  const manifestOf = (version) => JSON.stringify({ schema: "geometryview.extension/1", id: "com.example.tint", name: "Tint",
    publisher: "Someone", version, description: "A style.", engines: { geometryview: ">=0.10.0", api: [2] },
    contributes: { styles: ["tint.json"] } });
  const style = JSON.stringify({ schema: "geometryview.style/1", name: "Tint", base: "clay" });
  const zips = Object.fromEntries(["1.0.0", "1.1.0"].map((v) => [v, Buffer.from(zip([
    { path: "geometryview-extension.json", text: manifestOf(v) }, { path: "tint.json", text: style }]))]));
  const versionOf = (v) => ({ version: v, engines: { geometryview: ">=0.10.0" }, permissions: { network: [] },
    packages: { any: { url: `https://example.com/tint-${v}.zip`, size: zips[v].length,
                       sha256: createHash("sha256").update(zips[v]).digest("hex") } } });
  const catalogueOf = (versions) => JSON.stringify({ schema: "geometryview.catalogue/1", name: "GeometryView", extensions: [
    { id: "com.example.tint", name: "Tint", publisher: "Someone", description: "A style.", versions: versions.map(versionOf) }] });
  const files = { [former]: catalogueOf(["1.0.0"]), [kDefaultCatalogue]: catalogueOf(["1.1.0", "1.0.0"]),
                  "https://example.com/tint-1.0.0.zip": zips["1.0.0"], "https://example.com/tint-1.1.0.zip": zips["1.1.0"] };
  const fetch = async (url) => (files[url] === undefined ? new Response(null, { status: 404 })
    : new Response(files[url], { headers: { "content-length": String(Buffer.byteLength(files[url])) } }));
  const home = mkdtempSync(join(tmpdir(), "geometryview-former-"));
  const packages = new Packages(home, { version: kVersion });
  try {
    // Installed by a viewer before 0.13.1, from the address it read then; and kept something.
    const before = new Catalogues({ home, packages, version: kVersion, platform: "darwin-arm64", fetch, defaultCatalogue: former });
    await before.install((await before.prepare({ id: "com.example.tint" })).ticket);
    before.close();
    const kept = JSON.parse(readFileSync(join(home, "extensions.json"), "utf8"));
    assert.equal(kept.installed["com.example.tint"].catalogue, former);
    mkdirSync(join(home, "storage"), { recursive: true });
    writeFileSync(join(home, "storage/com.example.tint.json"), JSON.stringify({ chosen: "warm" }));

    // Now: GeometryView's own, checked, offering the update; installed as one, what it kept kept.
    const catalogues = new Catalogues({ home, packages, version: kVersion, platform: "darwin-arm64", fetch });
    try {
      assert.equal(packages.get("com.example.tint").catalogue, kDefaultCatalogue);
      assert.deepEqual(await catalogues.updates(), [{ id: "com.example.tint", name: "Tint", installed: "1.0.0",
                                                      version: "1.1.0", catalogue: kDefaultCatalogue }]);
      const sheet = await catalogues.prepare({ id: "com.example.tint" });
      assert.equal(sheet.catalogue.checked, true);
      assert.deepEqual(sheet.changes ?? [], []);
      await catalogues.install(sheet.ticket);
      assert.equal(packages.get("com.example.tint").version, "1.1.0");
      assert.deepEqual(JSON.parse(readFileSync(join(home, "storage/com.example.tint.json"), "utf8")), { chosen: "warm" });
      // Given again by its former address, it is the person's already, not another catalogue.
      assert.equal((await catalogues.add(former)).url, kDefaultCatalogue);
      assert.deepEqual(catalogues.urls(), [kDefaultCatalogue]);
    } finally {
      catalogues.close();
    }
  } finally {
    rmSync(home, { recursive: true, force: true });
  }
});
