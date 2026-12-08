// The extension API's documents (Docs/api, ADR 0020) agree with each other: every example is a valid
// layer, the reference describes the schema's tones, roles and shapes in the schema's order, the
// capability report offers what the schema defines, and the limits are the same everywhere.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { validate } from "./json-schema.mjs";

const root = new URL("../../", import.meta.url);
const read = (path) => readFileSync(new URL(path, root), "utf8");
const json = (path) => JSON.parse(read(path));

const layerSchema = json("Docs/api/annotations-1.schema.json");
const welcomeSchema = json("Docs/api/welcome-1.schema.json");
const reference = read("Docs/api/annotations-1.md");
const protocol = read("Docs/api/protocol-1.md");
const adr = read("Docs/adr/0020-extensions.md");
const examples = readdirSync(new URL("Docs/api/examples/", root)).filter((name) =>
  name.endsWith(".annotations.json"),
);

const kMaxBytes = 16 * 1024 * 1024;
const kMaxDepth = 32;
const kMaxVertices = 1_000_000;
const kMaxLabels = 10_000;

/** What the schema can't say: the reference's "Rules beyond the schema". */
function problems(layer, text) {
  const found = [];
  if (Buffer.byteLength(text) > kMaxBytes) found.push("over 16 MB");
  const depth = (value) =>
    value && typeof value === "object" ? 1 + Math.max(0, ...Object.values(value).map(depth)) : 0;
  if (depth(layer) > kMaxDepth) found.push(`nested deeper than ${kMaxDepth}`);
  const ids = layer.items.map((item) => item.id);
  if (new Set(ids).size !== ids.length) found.push("item ids repeat");
  const nonzero = (v) => v.some((x) => x !== 0);
  const ordered = (box) => box.min.every((x, i) => x <= box.max[i]);
  let vertices = 0;
  let labels = 0;
  for (const item of layer.items) {
    if (item.label) labels += 1;
    for (const shape of item.shapes ?? []) {
      const where = `${item.id}: ${shape.kind}`;
      if (shape.kind === "mesh") {
        const count = shape.positions.length / 3;
        if (shape.positions.length % 3 || shape.triangles.length % 3) found.push(`${where} is not in threes`);
        if (shape.triangles.some((i) => i >= count)) found.push(`${where} indexes past its points`);
        vertices += count;
      } else if (shape.kind === "polyline") {
        vertices += shape.points.length;
      } else {
        vertices += 2;
      }
      if (shape.kind === "box" && !ordered(shape)) found.push(`${where} has min above max`);
      if (shape.kind === "circle" && !nonzero(shape.normal)) found.push(`${where} has a zero normal`);
      if (shape.kind === "axis" && shape.from.every((x, i) => x === shape.to[i])) found.push(`${where} has one point`);
      if (shape.kind === "dimension" && shape.text) labels += 1;
    }
    const view = item.view ?? {};
    if (view.frame && !ordered(view.frame)) found.push(`${item.id}: its frame has min above max`);
    if (view.from && !nonzero(view.from)) found.push(`${item.id}: looks from nowhere`);
    if ((view.section ?? []).some((plane) => !nonzero(plane.normal))) found.push(`${item.id}: a plane has no normal`);
  }
  if (vertices > kMaxVertices) found.push(`${vertices} vertices`);
  if (labels > kMaxLabels) found.push(`${labels} labels`);
  return found;
}

const check = (text) => {
  const layer = JSON.parse(text);
  return [...validate(layerSchema, layer), ...problems(layer, text)];
};

// A section of a Markdown document: from its heading to the next of the same level.
const section = (text, heading) => {
  const start = text.indexOf(`\n${heading}\n`);
  assert.ok(start >= 0, `no section "${heading}"`);
  const level = heading.match(/^#+/)[0];
  const end = text.indexOf(`\n${level} `, start + heading.length + 2);
  return text.slice(start, end < 0 ? undefined : end);
};
// The first column of a Markdown table's rows, without backticks: the names it lists, in order.
const firstColumn = (text) =>
  [...text.matchAll(/^\| `([^`]+)` \|/gm)].map((match) => match[1]);

test("every example is a valid version 1 layer", () => {
  assert.ok(examples.length >= 6, "an example for each kind of extension in ADR 0020");
  for (const name of examples) {
    assert.deepEqual(check(read(`Docs/api/examples/${name}`)), [], name);
  }
});

test("the reference's first layer is valid, and it lists every example", () => {
  const first = reference.match(/```json\n([\s\S]*?)```/)[1];
  assert.deepEqual(check(first), []);
  const listed = firstColumn(section(reference, "## A first layer")).map((name) => `${name}.annotations.json`);
  assert.deepEqual(listed.toSorted(), examples.toSorted());
});

test("the reference describes the schema's tones, roles and shapes, in its order", () => {
  const { $defs } = layerSchema;
  // Tones are listed strongest first, the order that decides which wins.
  assert.deepEqual(firstColumn(section(reference, "## Tones")), $defs.tone.enum);
  assert.match(adr, new RegExp($defs.tone.enum.join(", ")));
  const shapes = $defs.shape.oneOf.map((form) => form.properties.kind.const);
  const shapeSection = section(reference, "## Shapes");
  assert.deepEqual(firstColumn(shapeSection).filter((name) => shapes.includes(name)), shapes);
  assert.deepEqual(firstColumn(shapeSection).filter((name) => $defs.role.enum.includes(name)), $defs.role.enum);
});

test("bad layers are caught, by the schema or by the rules beyond it", () => {
  const good = JSON.parse(read("Docs/api/examples/findings.annotations.json"));
  const bad = (change) => {
    const layer = structuredClone(good);
    change(layer);
    return check(JSON.stringify(layer));
  };
  assert.notDeepEqual(bad((l) => (l.schema = "geometryview.annotations/2")), []);
  assert.notDeepEqual(bad((l) => (l.items[0].emphasis[0].tone = "red")), []);
  assert.notDeepEqual(bad((l) => (l.items[0].emphasis[0].target.part = "#55")), []); // two forms at once
  assert.notDeepEqual(bad((l) => (l.items[1].emphasis[0].target = { faces: ["#1"] })), []); // faces of nothing
  assert.notDeepEqual(bad((l) => (l.items[0].emphasis[0].target.occurrence[0] = "16")), []);
  assert.notDeepEqual(bad((l) => (l.items[0].shapes[0].kind = "blob")), []);
  assert.notDeepEqual(bad((l) => l.items[0].shapes[0].triangles.push(8, 0, 1)), []);
  assert.notDeepEqual(bad((l) => (l.items[0].shapes[0].positions[0] = 2e9)), []); // past 1e9 from 0
  assert.notDeepEqual(bad((l) => (l.items[0].shapes[0].positions[0] = -2e9)), []);
  assert.notDeepEqual(bad((l) => (l.items[1].id = l.items[0].id)), []);
  assert.notDeepEqual(bad((l) => (l.items[0].view.frame.min[0] = 99)), []);
  assert.notDeepEqual(bad((l) => (l.items[0].label = "x".repeat(257))), []);
  assert.notDeepEqual(bad((l) => (l.items[0].view.section = Array(7).fill(l.items[0].view.section[0]))), []);
  // Unknown fields are allowed: a version 1 viewer ignores them.
  assert.deepEqual(bad((l) => (l.items[0].later = { anything: true })), []);
});

test("the checker refuses a keyword it doesn't know rather than passing it", () => {
  assert.throws(() => validate({ dependentRequired: { a: ["b"] } }, {}), /doesn't know the keyword "dependentRequired"/);
});

test("an inside extension's welcome names its origins as its manifest does", () => {
  const welcome = json("Docs/api/examples/welcome.json");
  const inside = (network) => ({ ...welcome, inside: { id: "com.example.x", permissions: { network } } });
  assert.deepEqual(validate(welcomeSchema, inside(["https://api.example.com", "https://e.com:8443",
                                                   "http://localhost:8000", "http://[::1]"])), []);
  assert.notDeepEqual(validate(welcomeSchema, inside(["http://example.com"])), []);
  assert.notDeepEqual(validate(welcomeSchema, inside(["https://example.com/path"])), []);
});

test("the capability report offers what the layer schema defines", () => {
  const welcome = json("Docs/api/examples/welcome.json");
  assert.deepEqual(validate(welcomeSchema, welcome), []);
  const { $defs } = layerSchema;
  const offered = welcome.annotations;
  assert.deepEqual(offered.tones, $defs.tone.enum);
  assert.deepEqual(offered.roles, $defs.role.enum);
  assert.deepEqual(offered.shapes, $defs.shape.oneOf.map((form) => form.properties.kind.const));
  assert.deepEqual(offered.targets, Object.keys($defs.target.properties));
  // Methods and events are the protocol's.
  const methods = firstColumn(section(protocol, "### Methods"));
  const events = firstColumn(section(protocol, "### Events"));
  assert.deepEqual(welcome.methods.filter((m) => !methods.includes(m)), []);
  assert.deepEqual(welcome.events.filter((e) => !events.includes(e)), []);
  assert.ok(welcome.schemas.includes(layerSchema.properties.schema.const));
});

test("the limits are the same in the schema, the reference, the ADR and the report", () => {
  const { limits } = json("Docs/api/examples/welcome.json");
  assert.equal(limits.documentBytes, kMaxBytes);
  assert.equal(limits.items, layerSchema.properties.items.maxItems);
  assert.equal(limits.vertices, kMaxVertices);
  assert.equal(limits.labels, kMaxLabels);
  assert.equal(limits.sectionPlanes, layerSchema.$defs.view.properties.section.maxItems);
  const item = layerSchema.$defs.item.properties;
  for (const text of [reference, adr]) {
    assert.match(text, /16 MB/);
    assert.match(text, new RegExp(`${kMaxDepth} levels`));
    assert.match(text, /1,000,000/);
    assert.match(text, /10,000/);
    assert.match(text, new RegExp(`${item.label.maxLength} characters`));
    assert.match(text, new RegExp(`${item.body.maxLength.toLocaleString("en-US")} characters`));
  }
  assert.match(adr, /100,000/);
});

test("the client's types (client/index.d.mts) name what the schema and the protocol do", async () => {
  const types = read("Launcher/client/index.d.mts");
  const { welcome } = await import("../src/clients.mjs");
  const union = (name) => {
    const found = new RegExp(`export type ${name} =([^;]+);`).exec(types);
    assert.ok(found, name);
    return [...found[1].matchAll(/"([a-z]+)"/g)].map((m) => m[1]);
  };
  assert.deepEqual(union("Tone"), layerSchema.$defs.tone.enum);
  assert.deepEqual(union("Role"), layerSchema.$defs.role.enum);
  const kinds = layerSchema.$defs.shape.oneOf.map((shape) => shape.properties.kind.const);
  const shapeAt = types.indexOf("export type Shape =");
  const shapes = types.slice(shapeAt, types.indexOf("\nexport ", shapeAt + 1)); // the layer's shapes alone
  assert.deepEqual([...shapes.matchAll(/\{ kind: "([a-z]+)"; /g)].map((m) => m[1]), kinds);
  for (const form of Object.keys(layerSchema.$defs.target.properties)) assert.match(types, new RegExp(`\\b${form}\\??: `), form);
  for (const field of Object.keys(layerSchema.$defs.item.properties)) assert.match(types, new RegExp(`^  ${field}\\??: `, "m"), field);
  // Every method the launcher answers, and every event it sends.
  const methods = [...types.slice(types.indexOf("export interface Methods"), types.indexOf("/** Each event's params. */"))
    .matchAll(/^  "?([a-z.]+)"?: \[/gm)].map((m) => m[1]);
  const report = welcome("0.8.0", "browser", 2, "99.0.0"); // version 2's, to a viewer that has every method
  // And files.read, offered to the person's programs and packages that ask for it.
  assert.deepEqual(methods.toSorted(), [...report.methods.filter((m) => m !== "hello"), "files.read"].toSorted());
  const events = [...types.slice(types.indexOf("export interface Events"), types.indexOf("export type EventName"))
    .matchAll(/^  "?([a-z.]+)"?: /gm)].map((m) => m[1]);
  assert.deepEqual(events.toSorted(), report.events.toSorted());
});
