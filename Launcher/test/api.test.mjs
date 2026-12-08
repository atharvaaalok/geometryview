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
const protocol2 = read("Docs/api/protocol-2.md");
const packagesDoc = read("Docs/api/packages.md");
const cataloguesDoc = read("Docs/api/catalogues.md");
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
// A paragraph of a Markdown document, from where it starts to the blank line after.
const paragraph = (text, start) => {
  const at = text.indexOf(start);
  assert.ok(at >= 0, `no "${start}"`);
  const end = text.indexOf("\n\n", at);
  return text.slice(at, end < 0 ? undefined : end);
};
// The rows of the first table after `marker`, each a list of its cells, without its header and rule.
const table = (text, marker = "") => {
  const at = text.indexOf(marker);
  assert.ok(at >= 0, `no "${marker}"`);
  const lines = text.slice(at).split("\n");
  const start = lines.findIndex((line) => line.startsWith("|"));
  assert.ok(start >= 0, `no table after "${marker}"`);
  const end = lines.findIndex((line, i) => i > start && !line.startsWith("|"));
  return lines.slice(start + 2, end < 0 ? undefined : end)
    .map((row) => row.split("|").slice(1, -1).map((cell) => cell.trim()));
};
// The names a cell gives in backticks: "`colour` (or `color`)" gives colour and color.
const named = (cell) => [...cell.matchAll(/`([A-Za-z]+)`/g)].map((match) => match[1]);
// The fields an item's Fields cell gives: in each part between "; ", the names before its first
// colon, past which is what they take ("`shape`: `disc` (the default), `square` …" gives shape).
const fieldsGiven = (cell) => cell.split("; ").flatMap((part) => named(part.split(":")[0]));
// The methods a passage names: "`storage.get {keys?}`" names storage.get.
const methodsNamed = (text) =>
  [...text.matchAll(/`([a-z]+\.[a-z][A-Za-z]*)(?: \{[^`]*\})?`/g)].map((match) => match[1]);

// The client's types, read as far as the tests need: a declaration, its comments left out.
const declaration = (types, name) => {
  const at = types.search(new RegExp(`^export (?:interface|type) ${name}\\b`, "m"));
  assert.ok(at >= 0, `no type ${name} in client/index.d.mts`);
  const end = types.indexOf("\nexport ", at + 1);
  return types.slice(at, end < 0 ? undefined : end).replace(/\/\*[\s\S]*?\*\//g, "").replace(/\/\/.*$/gm, "");
};
// Each `{ … }` at the top level of a declaration: an interface's body, or the members of a union.
const objects = (text) => {
  const found = [];
  let depth = 0;
  let start = 0;
  for (let i = 0; i < text.length; i += 1) {
    if (text[i] === "{" && depth++ === 0) start = i;
    if (text[i] === "}" && --depth === 0) found.push(text.slice(start, i + 1));
  }
  return found;
};
// The fields an object type names at its own level, each with its type: `{ a?: { b: X }; c: Y }`
// names a and c.
const fieldsOf = (object) => {
  const fields = new Map();
  let depth = 0;
  let field = null;
  for (const match of object.matchAll(/[{[(]|[}\])]|;|([A-Za-z]+)\??:/g)) {
    const [token, name] = match;
    const end = () => {
      if (field) fields.set(field.name, object.slice(field.from, match.index).trim());
      field = null;
    };
    if (name !== undefined) {
      if (depth === 1 && !field) field = { name, from: match.index + token.length };
    } else if (token === ";") {
      if (depth === 1) end();
    } else if ("{[(".includes(token)) {
      depth += 1;
    } else if (--depth === 0) {
      end();
    }
  }
  return fields;
};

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
  // And those a session's welcome lists only where it is offered them: files.read, storage and its
  // package's files, to a package's code (packages.md); the programs' and catalogues', the
  // launcher's, to the person's own programs (packages.md, "From a program"; catalogues.md).
  const offered = [
    methodsNamed(section(packagesDoc, "## What a package's code may reach")),
    methodsNamed(paragraph(packagesDoc, "**From a program:**")),
    table(section(cataloguesDoc, "## AI apps")).flatMap(([method]) => methodsNamed(method)),
  ];
  for (const found of offered) assert.ok(found.length > 0, "the docs name the methods they offer");
  assert.deepEqual(methods.toSorted(), [...new Set([...report.methods.filter((m) => m !== "hello"), ...offered.flat()])].toSorted());
  // protocol-2.md's list of what is in it names none the types don't.
  const at = protocol2.indexOf("**What is in it so far:**");
  const listed = methodsNamed(protocol2.slice(at, protocol2.indexOf("\n## ", at)));
  assert.ok(at >= 0 && listed.length > 0, "protocol-2.md lists what is in it");
  assert.deepEqual(listed.filter((m) => !methods.includes(m)), []);
  const events = [...types.slice(types.indexOf("export interface Events"), types.indexOf("export type EventName"))
    .matchAll(/^  "?([a-z.]+)"?: /gm)].map((m) => m[1]);
  assert.deepEqual(events.toSorted(), report.events.toSorted());
});

test("the client's drawing and appearance types give the fields protocol-2.md does, and no others", async () => {
  const types = read("Launcher/client/index.d.mts");
  const { welcome } = await import("../src/clients.mjs");
  const report = welcome("0.8.0", "browser", 2, "99.0.0"); // to a viewer that does everything
  const fields = (name) => fieldsOf(objects(declaration(types, name))[0]);
  const lacking = (wanted, has, what) => assert.deepEqual(wanted.filter((name) => !has.has(name)), [], what);
  const drawing = section(protocol2, "### Items");

  // Each kind of item has the fields its row in the Items table gives, and no others but its kind
  // and what every item has: an id, and a look's.
  const members = objects(declaration(types, "DrawItem"));
  const kindOf = (member) => /\bkind: "([a-z]+)"/.exec(member)?.[1];
  const every = members.filter((member) => !kindOf(member)).flatMap((member) => [...fieldsOf(member).keys()]);
  const forms = (kind) => members.filter((member) => kindOf(member) === kind).map(fieldsOf);
  const rows = table(drawing).map(([kind, given]) => [named(kind)[0], fieldsGiven(given)]);
  const kinds = rows.map(([kind]) => kind);
  assert.deepEqual([...new Set(members.map(kindOf).filter(Boolean))].toSorted(), kinds.toSorted());
  assert.deepEqual(report.drawing.items.toSorted(), kinds.toSorted());
  for (const [kind, given] of rows) {
    const typed = new Set(forms(kind).flatMap((form) => [...form.keys()]));
    for (const name of ["kind", ...every]) typed.delete(name);
    assert.deepEqual([...typed].toSorted(), [...new Set(given)].toSorted(),
                     `a ${kind}'s fields: in protocol-2.md's Items table, and in DrawItem's`);
  }

  // A mesh's cap, outline and edges, in each form of one, and its edges' look of their own.
  const meshTable = table(drawing, "**A mesh's cap, outline and edges**");
  for (const form of forms("mesh")) {
    lacking(meshTable.flatMap(([field]) => named(field)), form, "a mesh's cap, outline and edges");
    lacking(report.drawing.mesh, form, "the welcome's drawing.mesh");
    assert.match(form.get("edges"), /\bDrawEdges\b/);
  }
  const edges = meshTable.find(([field]) => named(field)[0] === "edges");
  const edgesLook = /`\{([^}`]+)\}`/.exec(edges?.[1] ?? "");
  assert.ok(edgesLook, "the edges row gives its look as `{…}`");
  lacking(edgesLook[1].split(/,\s*|\s+or\s+/).map((name) => name.trim()), fields("DrawEdges"), "an edges look");
  // A mesh's field, and a legend.
  lacking(table(drawing, "**A mesh's field**").flatMap(([field]) => named(field)), fields("DrawField"), "a field");
  lacking(table(drawing, "**A legend**").flatMap(([field]) => named(field)), forms("legend")[0], "a legend");

  // A look: the Looks table's fields, and no others.
  const looks = table(section(protocol2, "### Looks")).flatMap(([field]) => named(field));
  assert.deepEqual([...fields("DrawLook").keys()].toSorted(), looks.toSorted(), "a look's fields");

  // An appearance's item gives what the Appearance table does, besides the targets it names.
  const appearance = table(section(protocol2, "## Appearance")).flatMap(([field]) => named(field));
  const item = fields("AppearanceItem");
  const gives = [...item].filter(([, type]) => !/\bTarget\b/.test(type)).map(([name]) => name);
  assert.deepEqual(gives.toSorted(), appearance.toSorted(), "an appearance item's fields");
  lacking([...report.appearance.parts, ...report.appearance.faces], item, "the welcome's appearance");
});
