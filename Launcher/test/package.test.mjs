// What the tool server and the launcher import must ship: the npm package and the Claude Desktop
// extension (scripts/pack.mjs) both carry package.json's files, and nothing else of the launcher's.
// 0.8.0's extensions went out without client/, which src/tools.mjs imports, and did not start.

import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const launcher = fileURLToPath(new URL("..", import.meta.url));
const shipped = JSON.parse(readFileSync(join(launcher, "package.json"), "utf8")).files
  .filter((entry) => !entry.startsWith("!"));

// Every module reached from the entry point by relative imports, static or dynamic.
function reached(entry) {
  const seen = new Set();
  const visit = (file) => {
    if (seen.has(file)) return;
    seen.add(file);
    const source = readFileSync(file, "utf8");
    for (const [, path] of source.matchAll(/(?:from\s+|import\s*\(\s*|import\s+)["'](\.{1,2}\/[^"']+)["']/g)) {
      const target = resolve(dirname(file), path);
      assert.ok(existsSync(target), `${relative(launcher, file)} imports ${path}, which is missing`);
      visit(target);
    }
  };
  visit(entry);
  return [...seen].map((file) => relative(launcher, file));
}

test("everything the launcher and its tool server import is in the packages", () => {
  const modules = reached(join(launcher, "bin/geometryview.mjs"));
  assert.ok(modules.includes("src/tools.mjs") && modules.includes("client/index.mjs"), modules.join(" "));
  for (const module of modules) {
    assert.ok(shipped.some((folder) => module.startsWith(`${folder}/`)), `${module} is not shipped (${shipped})`);
  }
});

test("the extension is packed from the same list as the npm package", () => {
  const pack = readFileSync(join(launcher, "scripts/pack.mjs"), "utf8");
  assert.match(pack, /package\.json"\), "utf8"\)\)\.files/);
  assert.doesNotMatch(pack, /\["bin", "src", "web"\]/);
});
