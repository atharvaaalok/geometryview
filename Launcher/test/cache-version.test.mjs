// The launcher tells an old cache file by its version, which must be the one gcli writes.

import { readFileSync } from "node:fs";
import { test } from "node:test";
import assert from "node:assert/strict";
import { kCacheVersion } from "../src/native.mjs";

test("the launcher's cache version is the format's", () => {
  const header = readFileSync(new URL("../../Import/format/blob.h", import.meta.url), "utf8");
  const version = Number(header.match(/inline constexpr u32 kVersion = (\d+);/)[1]);
  assert.equal(kCacheVersion, version);
});

test("the mesh import's revision is the format's, in the launcher and the page", async () => {
  const header = readFileSync(new URL("../../Import/format/blob.h", import.meta.url), "utf8");
  const revision = Number(header.match(/inline constexpr u32 kMeshImportRevision = (\d+);/)[1]);
  const { kMeshImportRevision } = await import("../src/native.mjs");
  const kept = await import("../../Web/viewer/kept.js");
  assert.equal(kMeshImportRevision, revision);
  assert.equal(kept.kMeshImportRevision, revision);
});
