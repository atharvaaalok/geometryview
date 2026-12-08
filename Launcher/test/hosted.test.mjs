// The viewer's page as GitHub Pages serves it, on the hosted site: with no isolation headers, which
// the page's own service worker adds (isolation-worker.js). Extensions inside the viewer run there
// as everywhere: the frames they run and show panels in, whose navigations no service worker sees,
// are made from their pages' text (frames.js), or the browser blocks them for want of COEP. The
// page's scripted check of extensions (self-tests.js, test=extensions) runs on the gearbox it imports,
// and posts its report here.
//
// It needs Chrome and WebGPU, so it runs only with GEOMETRYVIEW_E2E=1, as page.test.mjs does.

import { spawn } from "node:child_process";
import { createReadStream, existsSync, mkdtempSync, rmSync, statSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { extname, join, normalize } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { viewerMounts } from "../src/web.mjs";

const chromePath = process.env.GEOMETRYVIEW_CHROME ?? {
  darwin: "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
  win32: "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
  linux: "/usr/bin/google-chrome",
}[process.platform];
const chromeFlags = (process.env.GEOMETRYVIEW_CHROME_FLAGS ?? "").split(" ").filter(Boolean);
const fixtures = process.env.GEOMETRYVIEW_FIXTURES ??
                 fileURLToPath(new URL("../../test-models/", import.meta.url));
const enabled = process.env.GEOMETRYVIEW_E2E === "1" && existsSync(chromePath) &&
                existsSync(join(fixtures, "models/ple120_gearbox.step"));

const kTypes = {
  ".html": "text/html; charset=utf-8", ".js": "text/javascript", ".mjs": "text/javascript",
  ".css": "text/css", ".wasm": "application/wasm", ".json": "application/json", ".ttf": "font/ttf",
  ".svg": "image/svg+xml", ".png": "image/png", ".webmanifest": "application/manifest+json",
};

let server, chrome, profile;
let reported;
const report = new Promise((resolve) => { reported = resolve; });

before(async () => {
  if (!enabled) return;
  // The viewer's files and the models, as a static host serves them: no COOP, COEP or CORP, and,
  // as GitHub Pages answers, any origin may read them.
  const mounts = [...viewerMounts(), ["/models/", join(fixtures, "models")]]
    .sort((a, b) => b[0].length - a[0].length);
  server = createServer((request, response) => {
    const path = decodeURIComponent(new URL(request.url, "http://host").pathname);
    if (request.method === "POST" && path === "/report") {
      let body = "";
      request.setEncoding("utf8");
      request.on("data", (chunk) => { body += chunk; });
      request.on("end", () => { response.end(); reported(JSON.parse(body)); });
      return;
    }
    const mount = mounts.find(([prefix]) => path.startsWith(prefix));
    const file = mount && normalize(join(mount[1], path.slice(mount[0].length) || "index.html"));
    if (!file || !file.startsWith(mount[1]) || !existsSync(file) || !statSync(file).isFile()) {
      response.writeHead(404).end();
      return;
    }
    response.writeHead(200, { "Content-Type": kTypes[extname(file)] ?? "application/octet-stream",
                              "Content-Length": statSync(file).size, "Access-Control-Allow-Origin": "*",
                              "Cache-Control": "no-cache" });
    createReadStream(file).pipe(response);
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  profile = mkdtempSync(join(tmpdir(), "geometry-hosted-"));
  const url = `http://127.0.0.1:${server.address().port}/?test=extensions&import=ple120_gearbox.step&fixtures=/models/`;
  chrome = spawn(chromePath, ["--headless=new", "--enable-unsafe-webgpu", `--user-data-dir=${profile}`,
                              "--no-first-run", "--window-size=1400,900", ...chromeFlags, url], { stdio: "ignore" });
});

after(async () => {
  if (chrome) {
    const exited = new Promise((resolve) => chrome.once("exit", resolve));
    chrome.kill();
    await exited;
  }
  await new Promise((done) => (server ? server.close(done) : done()));
  if (profile) rmSync(profile, { recursive: true, force: true });
});

test("on a page isolated by its service worker, as on GitHub Pages, extensions run inside the viewer",
     { skip: !enabled, timeout: 240_000 }, async () => {
  const found = await Promise.race([report, new Promise((resolve) => setTimeout(() => resolve(null), 200_000))]);
  assert.ok(found, "The page sent no report.");
  assert.equal(found.error, undefined, `${found.error}\n${found.stack ?? ""}`);
  // Served as GitHub Pages serves it: isolated by its worker, not by headers.
  assert.deepEqual(found.isolated, { headers: false, worker: true });

  // Its sandbox: an opaque origin, none of the page's storage, not even the page's own address.
  const { sandbox } = found;
  assert.equal(sandbox.origin, "null");
  assert.equal(sandbox.idb, "SecurityError");
  assert.equal(sandbox.opfs, "SecurityError");
  assert.equal(sandbox.page, "refused");
  assert.equal(sandbox.wasm, "ran");

  // The model measured as drawn, as gcli measure gives it.
  const near = (actual, expected) => assert.ok(Math.abs(actual - expected) < 1e-3, `${actual} vs ${expected}`);
  [-72.47531, -72.47531, -176.5].forEach((value, k) => near(found.queries.box.min[k], value));
  [72.47531, 72.47531, 55].forEach((value, k) => near(found.queries.box.max[k], value));
  near(found.queries.distance.distance, 27.75);

  // Its hooks heard, its HTML panel shown in its frame, and stopped once busy.
  assert.ok(found.hooks.click.answered > 0, JSON.stringify(found.hooks.click));
  assert.equal(found.panel.sandbox, "allow-scripts");
  assert.equal(found.panel.said.found.origin, "null");
  assert.equal(found.panel.said.found.fetch, "refused");
  assert.ok(found.panel.height > 0);
  assert.equal(found.busy.state, "stopped");
});
