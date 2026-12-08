// The viewer's page in WebKit, as Safari and the iPhone shell run it: an extension inside it runs
// in its sandbox there too (ADR 0023, decision 4). A WKWebView, built from webkit/page.swift, loads
// the page with no launcher's token, so the page's own hub runs the extension.
//
// GEOMETRYVIEW_E2E_WEBKIT=1, on a Mac with Xcode's tools.

import { execFile, execFileSync } from "node:child_process";
import { createHash, generateKeyPairSync, sign } from "node:crypto";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { kVersion, startViewer } from "../src/web.mjs";
import { zip } from "./zip-writer.mjs";

const enabled = process.env.GEOMETRYVIEW_E2E_WEBKIT === "1" && process.platform === "darwin";
let viewer, folder, page;

before(async () => {
  if (!enabled) return;
  folder = mkdtempSync(join(tmpdir(), "geometry-webkit-"));
  page = join(folder, "page");
  execFileSync("xcrun", ["swiftc", "-O", fileURLToPath(new URL("webkit/page.swift", import.meta.url)), "-o", page],
               { stdio: "ignore" });
  viewer = await startViewer();
});

after(async () => {
  await viewer?.close();
  if (folder) rmSync(folder, { recursive: true, force: true });
});

// Runs `script` in the page, and gives what it left in window.__result.
async function inWebKit(script, seconds = 60) {
  const file = join(folder, "script.js");
  writeFileSync(file, `(async () => {
    try {
      for (let i = 0; i < 200 && typeof geometryViewExtensions !== "object"; ++i) await new Promise((d) => setTimeout(d, 50));
      window.__result = await (async () => { ${script} })();
    } catch (error) {
      window.__result = { error: String(error?.message ?? error) };
    }
  })()`);
  const out = await new Promise((done) => execFile(page, [`${viewer.url.split("/?")[0]}/`, file, String(seconds)],
    { encoding: "utf8", timeout: (seconds + 30) * 1000 }, (error, stdout) => done(stdout || String(error))));
  return JSON.parse(out.trim().split("\n").at(-1));
}

test("an extension inside the viewer runs in its sandbox in WebKit, and is stopped when busy", { skip: !enabled }, async () => {
  const visits = [];
  const servers = await Promise.all([0, 1].map((n) => new Promise((done) => {
    const server = createServer((request, response) => {
      visits.push(`${n}${request.url}`);
      response.writeHead(200, { "Access-Control-Allow-Origin": "*", "Cross-Origin-Resource-Policy": "cross-origin" });
      response.end("reached");
    });
    server.listen(0, "127.0.0.1", () => done(server));
  })));
  const [listed, other] = servers.map((server) => `http://127.0.0.1:${server.address().port}`);
  try {
    const module = `
      export async function activate(viewer) {
        const r = { protocol: viewer.welcome.protocol, origin: self.origin };
        try { indexedDB.open("library"); r.idb = "opened"; } catch (e) { r.idb = e.name; }
        try { await navigator.storage.getDirectory(); r.opfs = "opened"; } catch (e) { r.opfs = e.name; }
        try { await fetch(${JSON.stringify(other)} + "/no"); r.other = "reached"; } catch (e) { r.other = "refused"; }
        try { r.listed = await (await fetch(${JSON.stringify(listed)} + "/yes")).text(); } catch (e) { r.listed = e.message; }
        try { await viewer.request("open", { path: "/etc/hosts" }); r.open = "opened"; } catch (e) { r.open = e.code; }
        try { await WebAssembly.instantiate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0])); r.wasm = "ran"; } catch (e) { r.wasm = e.name; }
        try { r.eval = new Function("return 'ran'")(); } catch (e) { r.eval = e.name; }
        r.nested = typeof Worker + "/" + typeof RTCPeerConnection;
        let caught = 0;
        const original = MessagePort.prototype.postMessage;
        MessagePort.prototype.postMessage = function (...args) { caught += 1; return original.apply(this, args); };
        await viewer.request("layers.list");
        MessagePort.prototype.postMessage = original;
        r.capture = caught === 0 ? "none" : "caught";
        try { await fetch("__HOME__/"); r.home = "reached"; } catch (e) { r.home = "refused"; }
        await viewer.request("panels.set", { id: "r", title: "R", rows: [{ kind: "text", text: JSON.stringify(r) }] });
      }`;
    const result = await inWebKit(`
      // The page's own origin, listed: refused all the same.
      await geometryViewExtensions.start({ id: "dev.checks", name: "checks", version: "1",
        module: ${JSON.stringify(module)}.replace("__HOME__", location.origin),
        permissions: { network: [${JSON.stringify(listed)}, location.origin] } });
      let checks = null;
      for (let i = 0; i < 100 && !checks; ++i) {
        const text = document.querySelector(".structure .programs-view")?.textContent ?? "";
        if (text.includes("{")) checks = JSON.parse(text.slice(text.indexOf("{"), text.lastIndexOf("}") + 1));
        else await new Promise((d) => setTimeout(d, 50));
      }
      // A busy loop, stopped in its sixth second.
      const started = performance.now();
      await geometryViewExtensions.start({ id: "dev.busy", name: "busy", version: "1",
        module: "export function activate() { setTimeout(() => { for (;;) {} }, 100); }" });
      let busy = null;
      while (performance.now() - started < 9000 && busy?.state !== "stopped") {
        busy = geometryViewExtensions.list().find((e) => e.id === "dev.busy");
        await new Promise((d) => setTimeout(d, 100));
      }
      return { checks, busy, seconds: (performance.now() - started) / 1000 };`);
    assert.deepEqual(result.checks, { protocol: "2.1", origin: "null", idb: "SecurityError", opfs: "SecurityError",
                                      other: "refused", listed: "reached", open: -32005, wasm: "ran", eval: "EvalError",
                                      nested: "undefined/undefined", capture: "none", home: "refused" },
                     JSON.stringify(result));
    assert.deepEqual(visits, ["0/yes"], "the network it may reach, and no other");
    assert.equal(result.busy?.why, "It was busy for 5 seconds on end.");
    assert.ok(result.seconds > 5 && result.seconds < 8, `${result.seconds} s`);
  } finally {
    servers.forEach((server) => server.close());
  }
});

test("an extension's HTML panel in WebKit: beside the view, sandboxed, and off the network", { skip: !enabled }, async () => {
  const visits = [];
  const server = await new Promise((done) => {
    const s = createServer((request, response) => {
      visits.push(request.url);
      response.writeHead(200, { "Access-Control-Allow-Origin": "*", "Cross-Origin-Resource-Policy": "cross-origin" });
      response.end("reached");
    });
    s.listen(0, "127.0.0.1", () => done(s));
  });
  const other = `http://127.0.0.1:${server.address().port}`;
  // WebRTC's way out: a STUN server here, counting what reaches it.
  const { createSocket } = await import("node:dgram");
  const stun = createSocket("udp4");
  const heard = [];
  stun.on("message", (bytes) => heard.push(bytes.length));
  await new Promise((done) => stun.bind(0, "127.0.0.1", done));
  // Its page tries every way out; what it found comes back through its extension.
  const page = `<link rel="stylesheet" href="${other}/css"><script>
    const rtc = (where) => {
      try {
        const Made = where.RTCPeerConnection;
        if (!Made) return "none";
        const peer = new Made({ iceServers: [{ urls: "stun:127.0.0.1:${stun.address().port}" }] });
        peer.createDataChannel("out");
        peer.createOffer().then((offer) => peer.setLocalDescription(offer)).catch(() => {});
        return "made";
      } catch (e) { return e.name; }
    };
    const found = { origin: self.origin, rtc: rtc(window) };
    try { parent.document; found.parent = "reached"; } catch (e) { found.parent = e.name; }
    fetch("${other}/fetch").then(() => { found.fetch = "reached"; }, () => { found.fetch = "refused"; });
    new Image().src = "${other}/img";
    try { found.open = String(window.open("${other}/open")); } catch (e) { found.open = e.name; }
    geometryView.onmessage = async (message) => {
      await document.fonts.ready;
      found.fonts = document.fonts.check("12px 'Plex Mono'");
      const blank = document.createElement("iframe");
      document.body.append(blank);
      try { found.rtcFrame = blank.contentWindow ? rtc(blank.contentWindow) : "no frame"; } catch (e) { found.rtcFrame = e.name; }
      geometryView.post({ pong: message.ping, found });
      setTimeout(() => { location.href = "${other}/navigate"; }, 50);
    };
  </script><meta http-equiv="refresh" content="1;url=${other}/refresh"><p>Controls</p>`;
  const module = `export async function activate(viewer) {
    viewer.on("html.message", ({ message }) => { globalThis.found = message; });
    await viewer.request("html.show", { id: "controls", title: "Controls", html: ${JSON.stringify(page)}, height: 150 });
    await viewer.request("html.post", { id: "controls", message: { ping: 3 } });
    for (let i = 0; i < 100 && !globalThis.found; ++i) await new Promise((d) => setTimeout(d, 50));
    await viewer.request("panels.set", { id: "said", title: "Said", rows: [{ kind: "text", text: JSON.stringify(globalThis.found) }] });
  }`;
  try {
    const result = await inWebKit(`
      await geometryViewExtensions.start(${JSON.stringify({ id: "dev.panel", name: "panel", version: "1", module })});
      let said = null;
      for (let i = 0; i < 200 && !said; ++i) {
        const text = document.querySelector(".structure .programs-view")?.textContent ?? "";
        if (text.includes("pong")) said = JSON.parse(text.slice(text.indexOf("{"), text.lastIndexOf("}") + 1));
        else await new Promise((d) => setTimeout(d, 50));
      }
      await new Promise((d) => setTimeout(d, 1500)); // the page's refresh, a second on
      const card = document.querySelector(".html-panels .html-panel");
      const frame = card?.querySelector("iframe");
      return { said, title: card?.querySelector(".title").textContent, sandbox: frame?.getAttribute("sandbox"),
               height: frame?.getBoundingClientRect().height };`);
    assert.notEqual(result.said?.found?.rtcFrame, "made", "nor WebRTC from a frame it makes");
    delete result.said?.found?.rtcFrame;
    assert.deepEqual(result.said, { pong: 3, found: { origin: "null", rtc: "none", parent: "SecurityError", fetch: "refused",
                                                      open: "null", fonts: true } }, JSON.stringify(result));
    assert.deepEqual([result.title, result.sandbox, result.height], ["Controls", "allow-scripts", 150]);
    assert.deepEqual(visits, [], "nothing it tried reached the network");
    assert.deepEqual(heard, [], "nor WebRTC");
  } finally {
    server.close();
    stun.close();
  }
});

test("without a launcher, WebKit keeps packages itself: one found in a catalogue, its signature checked, unpacked, " +
     "installed and listed; one that isn't what its catalogue says refused", { skip: !enabled }, async () => {
  const { publicKey, privateKey } = generateKeyPairSync("ed25519");
  const publisherKey = publicKey.export({ type: "spki", format: "der" }).subarray(-32).toString("base64");
  const dusk = Buffer.from(zip([
    { path: "dusk/geometryview-extension.json", text: JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.dusk", name: "Dusk", publisher: "Example", version: "1.0.0",
      description: "A dusky style.", engines: { geometryview: ">=0.10.0", api: [2] }, contributes: { styles: ["dusk.json"] } }) },
    { path: "dusk/dusk.json", text: JSON.stringify({ schema: "geometryview.style/1", name: "Dusk", base: "clay" }) },
  ]));
  const files = { "/dusk.zip": dusk, "/dusk.zip.sig": Buffer.from(sign(null, dusk, privateKey).toString("base64")) };
  const server = createServer((request, response) => {
    const body = files[request.url];
    const headers = { "Access-Control-Allow-Origin": "*", "Cross-Origin-Resource-Policy": "cross-origin" };
    if (!body) return response.writeHead(404, headers).end();
    response.writeHead(200, { ...headers, "Content-Length": body.length }).end(body);
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  const base = `http://127.0.0.1:${server.address().port}`;
  const sha256 = createHash("sha256").update(dusk).digest("hex");
  const version = (url, digest, signature) => ({ version: "1.0.0", engines: { geometryview: ">=0.10.0" },
                                                 packages: { any: { url, size: dusk.length, sha256: digest, ...signature } } });
  files["/catalogue.json"] = Buffer.from(JSON.stringify({ schema: "geometryview.catalogue/1", name: "Test", extensions: [
    { id: "com.example.dusk", name: "Dusk", publisher: "Example", description: "A dusky style.",
      versions: [version(`${base}/dusk.zip`, sha256, { signature: { url: `${base}/dusk.zip.sig`, publisherKey } })] },
    { id: "com.example.other", name: "Other", publisher: "Example", description: "Not what it says.",
      versions: [version(`${base}/dusk.zip`, "0".repeat(64))] },
  ] }));
  try {
    const result = await inWebKit(`
      localStorage.setItem("geometryview.extensions.defaultCatalogue", ${JSON.stringify(`${base}/catalogue.json`)});
      const store = await import("/extensions-store.js");
      const backend = await store.pageBackend({ version: ${JSON.stringify(kVersion)} });
      const call = (method, params) => backend.call(method, params);
      const r = {};
      r.found = (await call("extensions.search", { query: "dusk" })).results.map((e) => [e.id, e.catalogue.checked, e.runs]);
      const sheet = await call("extensions.prepare", { id: "com.example.dusk" });
      r.signed = Boolean(sheet.signed && /^[0-9a-f]{4}( [0-9a-f]{4}){7}$/.test(sheet.signed.key));
      r.adds = sheet.contributes.styles;
      r.installed = (await call("extensions.install", { ticket: sheet.ticket })).installed.version;
      r.listed = (await call("extensions.list")).installed.map((e) => [e.id, e.enabled, e.signed]);
      r.styles = (await store.running()).styles.map((s) => s.key);
      r.anyInstalled = store.anyInstalled();
      try { await call("extensions.prepare", { id: "com.example.other" }); r.other = "prepared"; } catch (e) { r.other = e.message; }
      return r;`);
    assert.deepEqual(result, {
      found: [["com.example.dusk", true, true]], signed: true, adds: 1, installed: "1.0.0",
      listed: [["com.example.dusk", true, true]], styles: ["com.example.dusk/dusk.json"], anyInstalled: true,
      other: "Other's package isn't the one its catalogue lists: its SHA-256 doesn't match.",
    });
  } finally {
    await new Promise((done) => server.close(done));
  }
});
