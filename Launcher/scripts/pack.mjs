// Packs the tool server, the viewer and, on a Mac, the native engine into
// dist/geometryview.mcpb, the one-click extension format Claude Desktop installs. Run after the
// release preset and the WebAssembly presets are built (see scripts/web.mjs).
//
// --portable leaves the native engine out, for a bundle to share: pictures then come from the
// browser viewer on any computer, and nothing unsigned is downloaded to run on a Mac.
//
// The bundle carries what the npm package does (package.json's files), and is written only once
// its own tool server, started from the staged copy, has listed its tools.

import { execFileSync, spawnSync } from "node:child_process";
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const launcher = join(dirname(fileURLToPath(import.meta.url)), "..");
const build = join(launcher, "../build/release");
const stage = join(launcher, "dist/stage");
const bundle = join(launcher, "dist/geometryview.mcpb");
const portable = process.argv.includes("--portable");

execFileSync(process.execPath, [join(launcher, "scripts/web.mjs")], { stdio: "inherit" });
rmSync(join(launcher, "dist"), { recursive: true, force: true });
mkdirSync(stage, { recursive: true });
cpSync(join(launcher, "mcpb/manifest.json"), join(stage, "manifest.json"));
cpSync(join(launcher, "package.json"), join(stage, "package.json"));
cpSync(join(launcher, "web/icons/icon-512.png"), join(stage, "icon.png"));
cpSync(join(launcher, "web/LICENSE"), join(stage, "LICENSE"));
// The folders npm publishes, less what it leaves out: one list, so the two never differ.
const files = JSON.parse(readFileSync(join(launcher, "package.json"), "utf8")).files;
const left = files.filter((entry) => entry.startsWith("!**/")).map((entry) => entry.slice(4));
for (const folder of files.filter((entry) => !entry.startsWith("!"))) {
  cpSync(join(launcher, folder), join(stage, folder),
         { recursive: true, filter: (path) => !left.includes(basename(path)) });
}
// The native engine, where it was built, or the signed copies in GEOMETRYVIEW_PACK_NATIVE (a flat
// folder, as Tools/release/mac_release.sh leaves them): a Mac's pictures then need no browser.
const signed = process.env.GEOMETRYVIEW_PACK_NATIVE;
const engine = signed
  ? [join(signed, "gcli"), join(signed, "geometryview-occt-worker"), join(signed, "default.metallib")]
  : [join(build, "Tools/gcli"), join(build, "Import/geometryview-occt-worker"), join(build, "shaders/default.metallib")];
if (!portable && existsSync(engine[0])) {
  mkdirSync(join(stage, "native"), { recursive: true });
  cpSync(engine[0], join(stage, "native/gcli"));
  cpSync(engine[1], join(stage, "native/geometryview-occt-worker"));
  cpSync(engine[2], join(stage, "native/default.metallib"));
}
// The staged server, as Claude Desktop starts it (manifest.json), answers and lists its tools.
const home = mkdtempSync(join(tmpdir(), "geometryview-pack-"));
const asked = [
  { jsonrpc: "2.0", id: 0, method: "initialize",
    params: { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "pack", version: "1" } } },
  { jsonrpc: "2.0", method: "notifications/initialized" },
  { jsonrpc: "2.0", id: 1, method: "tools/list" },
].map((message) => JSON.stringify(message)).join("\n");
const native = join(stage, "native");
const started = spawnSync(process.execPath, [join(stage, "bin/geometryview.mjs"), "--mcp"], {
  input: `${asked}\n`, encoding: "utf8", timeout: 30_000,
  env: { ...process.env, GEOMETRYVIEW_HOME: home, ...(existsSync(native) ? { GEOMETRYVIEW_NATIVE_DIR: native } : {}) },
});
rmSync(home, { recursive: true, force: true });
const listed = started.stdout.split("\n").filter(Boolean).map((line) => JSON.parse(line)).find((reply) => reply.id === 1);
if (!(listed?.result?.tools?.length >= 6)) {
  console.error(started.stderr);
  throw new Error(`the packed tool server did not list its tools (exit ${started.status})`);
}
console.log(`packed server: ${listed.result.tools.map((tool) => tool.name).join(", ")}`);
execFileSync("zip", ["-qr", bundle, "."], { cwd: stage });
rmSync(stage, { recursive: true });
console.log(bundle);
