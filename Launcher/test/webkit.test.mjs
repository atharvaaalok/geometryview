// The viewer's page in WebKit, as Safari and the iPhone shell run it: an extension inside it runs
// in its sandbox there too (ADR 0023, decision 4). A WKWebView, built from webkit/page.swift, loads
// the page with no launcher's token, so the page's own hub runs the extension.
//
// GEOMETRYVIEW_E2E_WEBKIT=1, on a Mac with Xcode's tools.

import { execFile, execFileSync } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { startViewer } from "../src/web.mjs";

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
        await viewer.request("panels.set", { id: "r", title: "R", rows: [{ kind: "text", text: JSON.stringify(r) }] });
      }`;
    const result = await inWebKit(`
      await geometryViewExtensions.start(${JSON.stringify({ id: "dev.checks", name: "checks", version: "1", module,
                                                            permissions: { network: [listed] } })});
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
    assert.deepEqual(result.checks, { protocol: "2.0", origin: "null", idb: "SecurityError", opfs: "SecurityError",
                                      other: "refused", listed: "reached", open: -32005, wasm: "ran" },
                     JSON.stringify(result));
    assert.deepEqual(visits, ["0/yes"], "the network it may reach, and no other");
    assert.equal(result.busy?.why, "It was busy for 5 seconds on end.");
    assert.ok(result.seconds > 5 && result.seconds < 8, `${result.seconds} s`);
  } finally {
    servers.forEach((server) => server.close());
  }
});
