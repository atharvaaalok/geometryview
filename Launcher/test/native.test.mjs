// Which machines run the native engine: the Mac extension bundles it, and a Mac that cannot run it
// uses the browser's engine instead.

import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { canRunNative, findNative, joiningApplication, viewerApplication } from "../src/native.mjs";

test("the native engine runs on Apple silicon with macOS 26 or later only", () => {
  assert.equal(canRunNative("darwin", "arm64", "25.0.0"), true);   // macOS 26
  assert.equal(canRunNative("darwin", "arm64", "26.1.0"), true);   // macOS 27
  assert.equal(canRunNative("darwin", "arm64", "24.6.0"), false);  // macOS 15
  assert.equal(canRunNative("darwin", "x64", "25.0.0"), false);    // an Intel Mac
  assert.equal(canRunNative("linux", "arm64", "6.8.0"), false);
  assert.equal(canRunNative("win32", "x64", "10.0.26100"), false);
});

test("the cache keeps within its budget, the files used longest ago going first", async () => {
  const { mkdtemp, writeFile, utimes, readdir, rm } = await import("node:fs/promises");
  const { tmpdir } = await import("node:os");
  const { join } = await import("node:path");
  const { sweepCache } = await import("../src/native.mjs");
  const directory = await mkdtemp(join(tmpdir(), "geometryview-cache-test-"));
  try {
    const now = Date.now();
    // Four files of 100 bytes, used 4, 3, 2 and 1 hours ago, a partial file 2 hours old and one
    // just begun.
    for (const [name, hours] of [["a.geoblob", 4], ["b.geoblob", 3], ["c.geoblob", 2], ["d.geoblob", 1],
                                 ["e.geoblob.1.partial", 2], ["f.geoblob.1.partial", 0]]) {
      await writeFile(join(directory, name), Buffer.alloc(100));
      const when = new Date(now - hours * 3600_000);
      await utimes(join(directory, name), when, when);
    }
    // A budget of 300 bytes: down to 240, so a and b go.
    assert.equal(await sweepCache(directory, 300, now), 200);
    assert.deepEqual((await readdir(directory)).sort(), ["c.geoblob", "d.geoblob", "f.geoblob.1.partial"]);
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test("programs drive the Mac app only where it has its network service", (t) => {
  const folder = mkdtempSync(join(tmpdir(), "geometryview-app-"));
  t.after(() => rmSync(folder, { recursive: true, force: true }));
  const app = join(folder, "GeometryView.app");
  mkdirSync(join(app, "Contents/MacOS"), { recursive: true });
  const was = process.env.GEOMETRYVIEW_APP;
  process.env.GEOMETRYVIEW_APP = app;
  t.after(() => { if (was === undefined) delete process.env.GEOMETRYVIEW_APP; else process.env.GEOMETRYVIEW_APP = was; });
  // An app from before it opens files for the AI tools, but can't join for programs.
  assert.equal(viewerApplication(), app);
  assert.equal(joiningApplication(), null);
  mkdirSync(join(app, "Contents/XPCServices/GeometryViewNetwork.xpc"), { recursive: true });
  assert.equal(joiningApplication(), app);
});

test("the release's engine downloaded into GeometryView's folder is used only if it is this version's", () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-native-"));
  const nowhere = join(home, "nowhere");
  const find = (env = {}) => findNative({ env, home, bundled: nowhere, source: nowhere, version: "0.8.0" });
  try {
    // None: how to get this version's, by its own URL.
    let found = find();
    assert.equal(found.directory, undefined);
    assert.match(found.problem, /The native engine was not found/);
    assert.match(found.problem, /releases\/download\/v0\.8\.0\/geometryview-native-mac\.zip/);

    // Another version's: named, and not used.
    const native = join(home, "native");
    mkdirSync(native);
    writeFileSync(join(native, "gcli"), "");
    writeFileSync(join(native, "VERSION"), "0.7.9\n");
    found = find();
    assert.equal(found.directory, undefined);
    assert.match(found.problem, /GeometryView 0\.7\.9's engine, and this is 0\.8\.0/);

    // This version's: used. GEOMETRYVIEW_NATIVE_DIR still comes first.
    writeFileSync(join(native, "VERSION"), "0.8.0\n");
    assert.equal(find().directory, native);
    const own = join(home, "own");
    mkdirSync(own);
    writeFileSync(join(own, "gcli"), "");
    assert.equal(find({ GEOMETRYVIEW_NATIVE_DIR: own }).directory, own);
  } finally {
    rmSync(home, { recursive: true, force: true });
  }
});
